#ifndef THREADS_FIXED_POINT_H
#define THREADS_FIXED_POINT_H


/* Number of bits for fractional part */
#define F (1 << 14)

/* Convert an integer to a fixed-point value. */
#define INT_TO_FP(n) ((n) * F)

/* Convert a fixed-point value to an integer (rounding toward zero). */
#define FP_TO_INT_ZERO(x) ((x) / F)

/* Convert a fixed-point value to an integer (rounding to nearest). */
#define FP_TO_INT_NEAREST(x) ((x) >= 0? (((x) + F / 2) / F) : (((x) - F / 2) / F))

/* Add two fixed-point values. */
#define ADD_FP(x, y) ((x) + (y))

/* Subtract two fixed-point values. */
#define SUB_FP(x, y) ((x) - (y))

/* Add a fixed-point value and an integer. */
#define ADD_FP_INT(x, n) ((x) + (n) * F)

/* Subtract an integer from a fixed-point value. */
#define SUB_FP_INT(x, n) ((x) - (n) * F)

/* Multiply two fixed-point values. */
#define MUL_FP(x, y) (((int64_t) (x)) * (y) / F)

/* Multiply a fixed-point value by an integer. */
#define MUL_FP_INT(x, n) ((x) * (n))

/* Divide two fixed-point values. */
#define DIV_FP(x, y) (((int64_t) (x)) * F / (y))

/* Divide a fixed-point value by an integer. */
#define DIV_FP_INT(x, n) ((x) / (n))

#endif /* threads/fixed-point.h */
