#include "threads/thread.h"
#include <debug.h>
#include <stddef.h>
#include <random.h>
#include <stdio.h>
#include <string.h>
#include "threads/flags.h"
#include "threads/interrupt.h"
#include "threads/intr-stubs.h"
#include "threads/palloc.h"
#include "threads/switch.h"
#include "threads/synch.h"
#include "threads/vaddr.h"
#include "threads/fixed-point.h"
#include "devices/timer.h"
#ifdef USERPROG
#include "userprog/process.h"
#endif

/* Random value for struct thread's `magic' member.
   Used to detect stack overflow.  See the big comment at the top
   of thread.h for details. */
#define THREAD_MAGIC 0xcd6abf4b

/* List of processes in THREAD_READY state, that is, processes
   that are ready to run but not actually running. */
static struct list ready_list;

/* List of all processes.  Processes are added to this list
   when they are first scheduled and removed when they exit. */
static struct list all_list;

/* Idle thread. */
static struct thread *idle_thread;

/* Initial thread, the thread running init.c:main(). */
static struct thread *initial_thread;

/* Lock used by allocate_tid(). */
static struct lock tid_lock;

/* MLFQS: System load average (fixed-point). */
static int load_avg;

/* Stack frame for kernel_thread(). */
struct kernel_thread_frame 
  {
    void *eip;                  /* Return address. */
    thread_func *function;      /* Function to call. */
    void *aux;                  /* Auxiliary data for function. */
  };

/* Statistics. */
static long long idle_ticks;    /* # of timer ticks spent idle. */
static long long kernel_ticks;  /* # of timer ticks in kernel threads. */
static long long user_ticks;    /* # of timer ticks in user programs. */

/* Scheduling. */
#define TIME_SLICE 4            /* # of timer ticks to give each thread. */
static unsigned thread_ticks;   /* # of timer ticks since last yield. */

/* If false (default), use round-robin scheduler.
   If true, use multi-level feedback queue scheduler.
   Controlled by kernel command-line option "-o mlfqs". */
bool thread_mlfqs;

static void kernel_thread (thread_func *, void *aux);

static void idle (void *aux UNUSED);
static struct thread *running_thread (void);
static struct thread *next_thread_to_run (void);
static void init_thread (struct thread *, const char *name, int priority);
static bool is_thread (struct thread *) UNUSED;
static void *alloc_frame (struct thread *, size_t size);
static void schedule (void);
void thread_schedule_tail (struct thread *prev);
static tid_t allocate_tid (void);
void check_preemption(void);
void thread_recalculate_priority(struct thread *t);
void thread_donate_priority(struct thread *t);
void thread_remove_lock_donations(struct lock *lock);

/* MLFQS static function declarations */
static void mlfqs_update_priority (struct thread *t);
static void mlfqs_update_recent_cpu (struct thread *t);
static void mlfqs_update_load_avg (void);
static void mlfqs_update_priority_foreach (struct thread *t, void *aux);
static void mlfqs_update_recent_cpu_foreach (struct thread *t, void *aux);

/* Initializes the threading system by transforming the code
   that's currently running into a thread.  This can't work in
   general and it is possible in this case only because loader.S
   was careful to put the bottom of the stack at a page boundary.

   Also initializes the run queue and the tid lock.

   After calling this function, be sure to initialize the page
   allocator before trying to create any threads with
   thread_create().

   It is not safe to call thread_current() until this function
   finishes. */
void
thread_init (void) 
{
  ASSERT (intr_get_level () == INTR_OFF);

  lock_init (&tid_lock);
  list_init (&ready_list);
  list_init (&all_list);
  /* Initialize MLFQS load_avg to 0 */
  load_avg = INT_TO_FP(0);

  /* Set up a thread structure for the running thread. */
  initial_thread = running_thread ();
  init_thread (initial_thread, "main", PRI_DEFAULT);
  initial_thread->status = THREAD_RUNNING;
  initial_thread->tid = allocate_tid ();
}

/* Starts preemptive thread scheduling by enabling interrupts.
   Also creates the idle thread. */
void
thread_start (void) 
{
  /* Create the idle thread. */
  struct semaphore idle_started;
  sema_init (&idle_started, 0);
  thread_create ("idle", PRI_MIN, idle, &idle_started);

  /* Start preemptive thread scheduling. */
  intr_enable ();

  /* Wait for the idle thread to initialize idle_thread. */
  sema_down (&idle_started);
}

void
thread_tick (void) 
{
  struct thread *t = thread_current ();

  /* Update statistics. */
  if (t == idle_thread)
    idle_ticks++;
#ifdef USERPROG
  else if (t->pagedir != NULL)
    user_ticks++;
#endif
  else
    kernel_ticks++;

  /* Enforce preemption. */
  if (++thread_ticks >= TIME_SLICE)
    intr_yield_on_return ();

  /* MLFQS Scheduler Updates. */
  if (thread_mlfqs)
    {
      /* Increment recent_cpu for the running thread. */
      if (t != idle_thread)
        t->recent_cpu = ADD_FP_INT (t->recent_cpu, 1);

      /* Every second, update load_avg and all threads' recent_cpu. */
      if (timer_ticks () % TIMER_FREQ == 0)
        {
          mlfqs_update_load_avg ();
          thread_foreach (mlfqs_update_recent_cpu_foreach, NULL);
        }
      
      /* Every 4th tick, update all threads' priorities. */
      if (timer_ticks () % TIME_SLICE == 0)
        {
          thread_foreach (mlfqs_update_priority_foreach, NULL);
        }
    }
}

/* Prints thread statistics. */
void
thread_print_stats (void) 
{
  printf ("Thread: %lld idle ticks, %lld kernel ticks, %lld user ticks\n",
          idle_ticks, kernel_ticks, user_ticks);
}

/* Creates a new kernel thread named NAME with the given initial
   PRIORITY, which executes FUNCTION passing AUX as the argument,
   and adds it to the ready queue.  Returns the thread identifier
   for the new thread, or TID_ERROR if creation fails. */
tid_t
thread_create (const char *name, int priority,
               thread_func *function, void *aux) 
{
  struct thread *t;
  struct kernel_thread_frame *kf;
  struct switch_entry_frame *ef;
  struct switch_threads_frame *sf;
  tid_t tid;

  ASSERT (function != NULL);

  /* Allocate thread. */
  t = palloc_get_page (PAL_ZERO);
  if (t == NULL)
    return TID_ERROR;

  /* Initialize thread. */
  init_thread (t, name, priority);
  tid = t->tid = allocate_tid ();

  /* Stack frame for kernel_thread(). */
  kf = alloc_frame (t, sizeof *kf);
  kf->eip = NULL;
  kf->function = function;
  kf->aux = aux;

  /* Stack frame for switch_entry(). */
  ef = alloc_frame (t, sizeof *ef);
  ef->eip = (void (*) (void)) kernel_thread;

  /* Stack frame for switch_threads(). */
  sf = alloc_frame (t, sizeof *sf);
  sf->eip = switch_entry;
  sf->ebp = 0;

  /* Add to run queue. */
  thread_unblock (t);
  
  /* Check if we should yield to the new thread. */
  if (t->priority > thread_current()->priority)
    thread_yield();

  return tid;
}

/* Puts the current thread to sleep.  It will not be scheduled
   again until awoken by thread_unblock(). */
void
thread_block (void) 
{
  ASSERT (!intr_context ());
  ASSERT (intr_get_level () == INTR_OFF);

  thread_current ()->status = THREAD_BLOCKED;
  schedule ();
}

/* Transitions a blocked thread T to the ready-to-run state. */
void
thread_unblock (struct thread *t) 
{
  enum intr_level old_level;

  ASSERT (is_thread (t));

  old_level = intr_disable ();
  ASSERT (t->status == THREAD_BLOCKED);
  list_insert_ordered(&ready_list, &t->elem, thread_priority_less_func, NULL);
  t->status = THREAD_READY;
  intr_set_level (old_level);
}

/* Returns the name of the running thread. */
const char *
thread_name (void) 
{
  return thread_current ()->name;
}

/* Returns the running thread. */
struct thread *
thread_current (void) 
{
  struct thread *t = running_thread ();
  
  ASSERT (is_thread (t));
  ASSERT (t->status == THREAD_RUNNING);

  return t;
}

/* Returns the running thread's tid. */
tid_t
thread_tid (void) 
{
  return thread_current ()->tid;
}

/* Deschedules the current thread and destroys it.  Never
   returns to the caller. */
void
thread_exit (void) 
{
  ASSERT (!intr_context ());

#ifdef USERPROG
  process_exit ();
#endif

  /* Remove thread from all threads list, set our status to dying,
     and schedule another process. */
  intr_disable ();
  list_remove (&thread_current()->allelem);
  thread_current ()->status = THREAD_DYING;
  schedule ();
  NOT_REACHED ();
}

/* Yields the CPU. */
void
thread_yield (void) 
{
  struct thread *cur = thread_current ();
  enum intr_level old_level;
  
  ASSERT (!intr_context ());

  old_level = intr_disable ();
  if (cur != idle_thread) 
    list_insert_ordered (&ready_list, &cur->elem, thread_priority_less_func, NULL);
  cur->status = THREAD_READY;
  schedule ();
  intr_set_level (old_level);
}

/* Invoke function 'func' on all threads, passing along 'aux'. */
void
thread_foreach (thread_action_func *func, void *aux)
{
  struct list_elem *e;

  ASSERT (intr_get_level () == INTR_OFF);

  for (e = list_begin (&all_list); e != list_end (&all_list);
       e = list_next (e))
    {
      struct thread *t = list_entry (e, struct thread, allelem);
      func (t, aux);
    }
}

/* Sets the current thread's priority to NEW_PRIORITY. */
void
thread_set_priority (int new_priority) 
{
  if (thread_mlfqs)
    return;
    
  enum intr_level old_level = intr_disable ();
  
  struct thread *cur = thread_current ();
  cur->base_priority = new_priority;
  
  thread_recalculate_priority(cur);
  check_preemption();
  
  intr_set_level (old_level);
}

/* Returns the current thread's priority. */
int
thread_get_priority (void) 
{
  return thread_current ()->priority;
}

/* Sets the current thread's nice value to NICE. */
void
thread_set_nice (int nice) 
{
  enum intr_level old_level = intr_disable ();
  thread_current ()->nice = nice;
  mlfqs_update_priority (thread_current ());
  intr_set_level (old_level);
  check_preemption ();
}

/* Returns the current thread's nice value. */
int
thread_get_nice (void) 
{
  enum intr_level old_level = intr_disable ();
  int nice = thread_current ()->nice;
  intr_set_level (old_level);
  return nice;
}

/* Returns 100 times the system load average. */
int
thread_get_load_avg (void) 
{
  enum intr_level old_level = intr_disable ();
  int result = FP_TO_INT_NEAREST (MUL_FP_INT (load_avg, 100));
  intr_set_level (old_level);
  return result;
}

/* Returns 100 times the current thread's recent_cpu value. */
int
thread_get_recent_cpu (void) 
{
  enum intr_level old_level = intr_disable ();
  int result = FP_TO_INT_NEAREST (MUL_FP_INT (thread_current ()->recent_cpu, 100));
  intr_set_level (old_level);
  return result;
}

/* Idle thread.  Executes when no other thread is ready to run. */
static void
idle (void *idle_started_ UNUSED) 
{
  struct semaphore *idle_started = idle_started_;
  idle_thread = thread_current ();
  sema_up (idle_started);

  for (;;) 
    {
      intr_disable ();
      thread_block ();
      asm volatile ("sti; hlt" : : : "memory");
    }
}

/* Function used as the basis for a kernel thread. */
static void
kernel_thread (thread_func *function, void *aux) 
{
  ASSERT (function != NULL);

  intr_enable ();
  function (aux);
  thread_exit ();
}

/* Returns the running thread. */
struct thread *
running_thread (void) 
{
  uint32_t *esp;
  asm ("mov %%esp, %0" : "=g" (esp));
  return pg_round_down (esp);
}

/* Returns true if T appears to point to a valid thread. */
static bool
is_thread (struct thread *t)
{
  return t != NULL && t->magic == THREAD_MAGIC;
}

/* Does basic initialization of T as a blocked thread named NAME. */
static void
init_thread (struct thread *t, const char *name, int priority)
{
  enum intr_level old_level;

  ASSERT (t != NULL);
  ASSERT (PRI_MIN <= priority && priority <= PRI_MAX);
  ASSERT (name != NULL);

  memset (t, 0, sizeof *t);
  t->status = THREAD_BLOCKED;
  strlcpy (t->name, name, sizeof t->name);
  t->stack = (uint8_t *) t + PGSIZE;
  
  /* Initialize MLFQS fields */
  if (thread_mlfqs)
  {
    if (t == initial_thread)
    {
      t->nice = 0;
      t->recent_cpu = INT_TO_FP(0);
    }
    else
    {
      struct thread *cur = thread_current();
      t->nice = cur->nice;
      t->recent_cpu = cur->recent_cpu;
    }
    mlfqs_update_priority(t);
  }
  else
  {
    t->priority = priority;
    t->base_priority = priority;
    t->nice = 0;
    t->recent_cpu = INT_TO_FP(0);
  }
  
  list_init(&t->donations);
  t->waiting_lock = NULL;
  t->magic = THREAD_MAGIC;

#ifdef USERPROG
  int i;
  for (i = 0; i < 128; i++)
    t->fd_table[i] = NULL;
  t->next_fd = 2;
  
  t->parent = running_thread ();
  list_init (&t->children);
  if (is_thread (t->parent) && t != initial_thread)
    list_push_back (&t->parent->children, &t->child_elem);
  
  sema_init (&t->wait_sema, 0);
  sema_init (&t->exit_sema, 0);
  sema_init (&t->load_sema, 0);
  t->load_success = false;
  t->exit_status = 0;
  t->waited = false;
  t->exited = false;
  t->executable = NULL;
#endif

  old_level = intr_disable ();
  list_push_back (&all_list, &t->allelem);
  intr_set_level (old_level);
}

/* Comparator used for ordered lists: higher priority first. */
bool 
thread_priority_less_func(const struct list_elem *a, const struct list_elem *b, void *aux UNUSED)
{
  const struct thread *thread_a = list_entry (a, struct thread, elem);
  const struct thread *thread_b = list_entry (b, struct thread, elem);
  return thread_a->priority > thread_b->priority;
}

/* If the currently running thread should yield to a higher-priority
   ready thread, do so. */
void 
check_preemption(void)
{
  if (intr_context ())
    return;

  enum intr_level old_level = intr_disable();
  if (!list_empty(&ready_list))
    {
      struct thread *cur = thread_current();
      struct list_elem *e = list_front(&ready_list);
      struct thread *front = list_entry(e, struct thread, elem);
      if (front->priority > cur->priority)
        thread_yield();
    }
  intr_set_level(old_level);
}

/* Recalculate effective priority from base and donations. */
void 
thread_recalculate_priority(struct thread *t)
{
  int max = t->base_priority;
  struct list_elem *e;
  for (e = list_begin(&t->donations); e != list_end(&t->donations); e = list_next(e))
    {
      struct thread *donor = list_entry(e, struct thread, donation_elem);
      if (donor->priority > max)
        max = donor->priority;
    }
  t->priority = max;
}

/* Donate priority from current thread to t. */
void 
thread_donate_priority(struct thread *t)
{
  struct thread *cur = thread_current();
  if (cur->priority > t->priority)
    {
      if (cur->donation_elem.prev == NULL && cur->donation_elem.next == NULL)
        list_push_back(&t->donations, &cur->donation_elem);
      thread_recalculate_priority(t);
      if (t->waiting_lock && t->waiting_lock->holder)
        thread_donate_priority(t->waiting_lock->holder);
    }
}

/* Remove donations made for a released lock. */
void 
thread_remove_lock_donations(struct lock *lock)
{
  struct list_elem *e, *next;
  struct thread *cur = thread_current();

  for (e = list_begin(&cur->donations); e != list_end(&cur->donations); e = next)
    {
      next = list_next(e);
      struct thread *donor = list_entry(e, struct thread, donation_elem);
      if (donor->waiting_lock == lock)
        list_remove(&donor->donation_elem);
    }
  thread_recalculate_priority(cur);
}

/* Allocates a SIZE-byte frame at the top of thread T's stack. */
static void *
alloc_frame (struct thread *t, size_t size) 
{
  ASSERT (is_thread (t));
  ASSERT (size % sizeof (uint32_t) == 0);

  t->stack -= size;
  return t->stack;
}

/* Chooses and returns the next thread to be scheduled. */
static struct thread *
next_thread_to_run (void) 
{
  if (list_empty (&ready_list))
    return idle_thread;
  else
    {
      struct list_elem *e = list_pop_front (&ready_list);
      return list_entry (e, struct thread, elem);
    }
}

/* Completes a thread switch by activating the new thread's page tables. */
void
thread_schedule_tail (struct thread *prev)
{
  struct thread *cur = running_thread ();
  
  ASSERT (intr_get_level () == INTR_OFF);

  cur->status = THREAD_RUNNING;
  thread_ticks = 0;

#ifdef USERPROG
  process_activate ();
#endif

  if (prev != NULL && prev->status == THREAD_DYING && prev != initial_thread) 
    {
      ASSERT (prev != cur);
      palloc_free_page (prev);
    }
}

/* Schedules a new process. */
static void
schedule (void) 
{
  struct thread *cur = running_thread ();
  struct thread *next = next_thread_to_run ();
  struct thread *prev = NULL;

  ASSERT (intr_get_level () == INTR_OFF);
  ASSERT (cur->status != THREAD_RUNNING);
  ASSERT (is_thread (next));

  if (cur != next)
    prev = switch_threads (cur, next);
  thread_schedule_tail (prev);
}

/* Returns a tid to use for a new thread. */
static tid_t
allocate_tid (void) 
{
  static tid_t next_tid = 1;
  tid_t tid;

  lock_acquire (&tid_lock);
  tid = next_tid++;
  lock_release (&tid_lock);

  return tid;
}

/* MLFQS: Update priority for thread t. */
static void
mlfqs_update_priority (struct thread *t)
{
  if (t == idle_thread)
    return;

  int priority = PRI_MAX - FP_TO_INT_NEAREST (DIV_FP_INT (t->recent_cpu, 4)) - (t->nice * 2);
  
  if (priority > PRI_MAX)
    t->priority = PRI_MAX;
  else if (priority < PRI_MIN)
    t->priority = PRI_MIN;
  else
    t->priority = priority;
}

/* MLFQS: Updates the recent_cpu value of thread T. */
static void
mlfqs_update_recent_cpu (struct thread *t)
{
  if (t == idle_thread)
    return;

  int load_factor = MUL_FP_INT (load_avg, 2);
  int decay = DIV_FP (load_factor, ADD_FP_INT (load_factor, 1));
  
  t->recent_cpu = ADD_FP_INT (MUL_FP (decay, t->recent_cpu), t->nice);
}

/* MLFQS: Updates the system-wide load_avg. */
static void
mlfqs_update_load_avg (void)
{
  int ready_threads = list_size (&ready_list);
  if (thread_current () != idle_thread)
    ready_threads++;

  load_avg = ADD_FP (MUL_FP (DIV_FP_INT (INT_TO_FP (59), 60), load_avg),
                     MUL_FP_INT (DIV_FP_INT (INT_TO_FP (1), 60), ready_threads));
}

/* Action function to update priority for thread_foreach. */
static void
mlfqs_update_priority_foreach (struct thread *t, void *aux UNUSED)
{
  mlfqs_update_priority (t);
}

/* Action function to update recent_cpu for thread_foreach. */
static void
mlfqs_update_recent_cpu_foreach (struct thread *t, void *aux UNUSED)
{
  mlfqs_update_recent_cpu (t);
}

/* MLFQS: Increment recent_cpu for running thread. */
void
thread_mlfqs_increment_recent_cpu (void)
{
  struct thread *t = thread_current();
  if (t != idle_thread)
    t->recent_cpu = ADD_FP_INT(t->recent_cpu, 1);
}

/* MLFQS: Update priority (public wrapper). */
void
thread_mlfqs_update_priority (struct thread *t)
{
  mlfqs_update_priority (t);
}

/* MLFQS: Update recent_cpu (public wrapper). */
void
thread_mlfqs_update_recent_cpu (struct thread *t)
{
  mlfqs_update_recent_cpu (t);
}

/* MLFQS: Update load_avg (public wrapper). */
void
thread_mlfqs_update_load_avg (void)
{
  mlfqs_update_load_avg ();
}

/* Offset of `stack' member within `struct thread'.
   Used by switch.S, which can't figure it out on its own. */
uint32_t thread_stack_ofs = offsetof (struct thread, stack);

#ifdef USERPROG
struct thread *
get_child_by_tid (tid_t tid)
{
  struct thread *cur = thread_current ();
  struct list_elem *e;
  
  for (e = list_begin (&cur->children); e != list_end (&cur->children);
       e = list_next (e))
    {
      struct thread *t = list_entry (e, struct thread, child_elem);
      if (t->tid == tid)
        return t;
    }
  return NULL;
}
#endif