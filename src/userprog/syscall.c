#include "userprog/syscall.h"
#include <stdio.h>
#include <syscall-nr.h>
#include <string.h>
#include "threads/interrupt.h"
#include "threads/thread.h"
#include "threads/vaddr.h"
#include "threads/synch.h"
#include "userprog/process.h"
#include "userprog/pagedir.h"
#include "filesys/filesys.h"
#include "filesys/file.h"
#include "devices/shutdown.h"
#include "devices/input.h"

static void syscall_handler (struct intr_frame *);
static struct lock filesys_lock;

static bool
is_valid_ptr (const void *ptr)
{
  return ptr != NULL && is_user_vaddr (ptr) 
         && pagedir_get_page (thread_current ()->pagedir, ptr) != NULL;
}

static bool
is_valid_buffer (const void *buffer, unsigned size)
{
  const char *buf = buffer;
  unsigned i;
  for (i = 0; i < size; i++)
    if (!is_valid_ptr (buf + i))
      return false;
  return true;
}

static bool
is_valid_string (const char *str)
{
  if (!is_valid_ptr (str))
    return false;
  while (*str != '\0')
    {
      str++;
      if (!is_valid_ptr (str))
        return false;
    }
  return true;
}

static void
exit_error (void)
{
  thread_current ()->exit_status = -1;
  thread_exit ();
}

static uint32_t
get_arg (struct intr_frame *f, int n)
{
  uint32_t *arg = (uint32_t *) f->esp + n + 1;
  if (!is_valid_ptr (arg) || !is_valid_ptr ((char *) arg + 3))
    exit_error ();
  return *arg;
}

void
syscall_init (void) 
{
  intr_register_int (0x30, 3, INTR_ON, syscall_handler, "syscall");
  lock_init (&filesys_lock);
}

static void
sys_halt (void)
{
  shutdown_power_off ();
}

static void
sys_exit (int status)
{
  thread_current ()->exit_status = status;
  thread_exit ();
}

static tid_t
sys_exec (const char *cmd_line)
{
  if (!is_valid_string (cmd_line))
    exit_error ();
  
  lock_acquire (&filesys_lock);
  tid_t tid = process_execute (cmd_line);
  lock_release (&filesys_lock);
  
  return tid;
}

static int
sys_wait (tid_t pid)
{
  return process_wait (pid);
}

static bool
sys_create (const char *file, unsigned initial_size)
{
  if (!is_valid_string (file))
    exit_error ();
  
  lock_acquire (&filesys_lock);
  bool success = filesys_create (file, initial_size);
  lock_release (&filesys_lock);
  
  return success;
}

static bool
sys_remove (const char *file)
{
  if (!is_valid_string (file))
    exit_error ();
  
  lock_acquire (&filesys_lock);
  bool success = filesys_remove (file);
  lock_release (&filesys_lock);
  
  return success;
}

static int
sys_open (const char *file)
{
  if (!is_valid_string (file))
    exit_error ();
  
  lock_acquire (&filesys_lock);
  struct file *f = filesys_open (file);
  lock_release (&filesys_lock);
  
  if (f == NULL)
    return -1;
  
  struct thread *cur = thread_current ();
  int fd;
  for (fd = 2; fd < 128; fd++)
    {
      if (cur->fd_table[fd] == NULL)
        {
          cur->fd_table[fd] = f;
          return fd;
        }
    }
  
  file_close (f);
  return -1;
}

static int
sys_filesize (int fd)
{
  struct thread *cur = thread_current ();
  if (fd < 2 || fd >= 128 || cur->fd_table[fd] == NULL)
    return -1;
  
  lock_acquire (&filesys_lock);
  int size = file_length (cur->fd_table[fd]);
  lock_release (&filesys_lock);
  
  return size;
}

static int
sys_read (int fd, void *buffer, unsigned size)
{
  if (!is_valid_buffer (buffer, size))
    exit_error ();
  
  struct thread *cur = thread_current ();
  
  if (fd == 0)
    {
      unsigned i;
      uint8_t *buf = buffer;
      for (i = 0; i < size; i++)
        buf[i] = input_getc ();
      return size;
    }
  
  if (fd == 1 || fd < 0 || fd >= 128 || cur->fd_table[fd] == NULL)
    return -1;
  
  lock_acquire (&filesys_lock);
  int bytes_read = file_read (cur->fd_table[fd], buffer, size);
  lock_release (&filesys_lock);
  
  return bytes_read;
}

static int
sys_write (int fd, const void *buffer, unsigned size)
{
  if (!is_valid_buffer (buffer, size))
    exit_error ();
  
  struct thread *cur = thread_current ();
  
  if (fd == 1)
    {
      putbuf (buffer, size);
      return size;
    }
  
  if (fd == 0 || fd < 0 || fd >= 128 || cur->fd_table[fd] == NULL)
    return -1;
  
  lock_acquire (&filesys_lock);
  int bytes_written = file_write (cur->fd_table[fd], buffer, size);
  lock_release (&filesys_lock);
  
  return bytes_written;
}

static void
sys_seek (int fd, unsigned position)
{
  struct thread *cur = thread_current ();
  if (fd < 2 || fd >= 128 || cur->fd_table[fd] == NULL)
    return;
  
  lock_acquire (&filesys_lock);
  file_seek (cur->fd_table[fd], position);
  lock_release (&filesys_lock);
}

static unsigned
sys_tell (int fd)
{
  struct thread *cur = thread_current ();
  if (fd < 2 || fd >= 128 || cur->fd_table[fd] == NULL)
    return 0;
  
  lock_acquire (&filesys_lock);
  unsigned pos = file_tell (cur->fd_table[fd]);
  lock_release (&filesys_lock);
  
  return pos;
}

static void
sys_close (int fd)
{
  struct thread *cur = thread_current ();
  if (fd < 2 || fd >= 128 || cur->fd_table[fd] == NULL)
    return;
  
  lock_acquire (&filesys_lock);
  file_close (cur->fd_table[fd]);
  lock_release (&filesys_lock);
  
  cur->fd_table[fd] = NULL;
}

static void
syscall_handler (struct intr_frame *f) 
{
  if (!is_valid_ptr (f->esp) || !is_valid_ptr ((char *) f->esp + 3))
    exit_error ();
  int syscall_num = *(int *) f->esp;
  
  switch (syscall_num)
    {
    case SYS_HALT:
      sys_halt ();
      break;
    case SYS_EXIT:
      sys_exit ((int) get_arg (f, 0));
      break;
    case SYS_EXEC:
      f->eax = sys_exec ((const char *) get_arg (f, 0));
      break;
    case SYS_WAIT:
      f->eax = sys_wait ((tid_t) get_arg (f, 0));
      break;
    case SYS_CREATE:
      f->eax = sys_create ((const char *) get_arg (f, 0), (unsigned) get_arg (f, 1));
      break;
    case SYS_REMOVE:
      f->eax = sys_remove ((const char *) get_arg (f, 0));
      break;
    case SYS_OPEN:
      f->eax = sys_open ((const char *) get_arg (f, 0));
      break;
    case SYS_FILESIZE:
      f->eax = sys_filesize ((int) get_arg (f, 0));
      break;
    case SYS_READ:
      f->eax = sys_read ((int) get_arg (f, 0), (void *) get_arg (f, 1), (unsigned) get_arg (f, 2));
      break;
    case SYS_WRITE:
      f->eax = sys_write ((int) get_arg (f, 0), (const void *) get_arg (f, 1), (unsigned) get_arg (f, 2));
      break;
    case SYS_SEEK:
      sys_seek ((int) get_arg (f, 0), (unsigned) get_arg (f, 1));
      break;
    case SYS_TELL:
      f->eax = sys_tell ((int) get_arg (f, 0));
      break;
    case SYS_CLOSE:
      sys_close ((int) get_arg (f, 0));
      break;
    default:
      exit_error ();
    }
}