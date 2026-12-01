/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Minimal UBSan runtime for RTEMS (Chips-IT).
 *
 * The RTEMS toolchain has no libubsan. Code built with -fsanitize=undefined
 * (option UBSAN_FLAGS, make rtems UBSAN=1) calls the __ubsan_handle_* functions
 * below when a check fails. Each one prints, with printk:
 *
 *   UBSan: <check> at <file>:<line>:<column> (cpu <n>)
 *
 * and returns (recover mode, as on the host), except for the checks after which
 * execution cannot continue (__builtin_unreachable, missing return) and the
 * *_abort variants (-fno-sanitize-recover), which end with rtems_fatal().
 *
 * Every handler data structure starts with the source location of the check,
 * except nonnull_return_v1/nullability_return_v1 where the location is the
 * second argument. As in compiler-rt, a location is reported only once: its
 * column is set to ~0 after the first report (the data lives in .data).
 *
 * This file must NOT be built with -fsanitize=undefined.
 */

#include <stdint.h>

#include <rtems.h>
#include <rtems/bspIo.h>

/* rtems_fatal() code of the abort variants: 'UBSA' */
#define UBSANMIN_FATAL_CODE 0x55425341

struct ubsanmin_source_location {
  const char *file;
  uint32_t line;
  uint32_t column;
};

static volatile uint32_t ubsanmin_reports;

/* Number of UBSan reports printed so far (e.g. for a test summary). */
uint32_t ubsanmin_report_count(void);
uint32_t ubsanmin_report_count(void)
{
  return ubsanmin_reports;
}

static void ubsanmin_report(const char *check,
                            struct ubsanmin_source_location *loc)
{
  uint32_t column;

  if (loc == NULL) {
    printk("UBSan: %s at <unknown location>\n", check);
    __atomic_add_fetch(&ubsanmin_reports, 1, __ATOMIC_RELAXED);
    return;
  }

  /* Report each location once (also among processors). */
  column = __atomic_exchange_n(&loc->column, UINT32_MAX, __ATOMIC_RELAXED);
  if (column == UINT32_MAX) {
    return;
  }

  printk("UBSan: %s at %s:%u:%u (cpu %u)\n", check,
         loc->file != NULL ? loc->file : "<unknown>",
         (unsigned) loc->line, (unsigned) column,
         (unsigned) rtems_scheduler_get_processor());
  __atomic_add_fetch(&ubsanmin_reports, 1, __ATOMIC_RELAXED);
}

static void ubsanmin_abort(void) __attribute__((noreturn));
static void ubsanmin_abort(void)
{
  printk("UBSan: unrecoverable error, stopping\n");
  rtems_fatal(RTEMS_FATAL_SOURCE_APPLICATION, UBSANMIN_FATAL_CODE);
}

/*
 * The real prototypes have 1 to 3 arguments (data pointer + value handles).
 * Extra arguments in the definition are ignored: on RISC-V they are plain
 * integer registers.
 */
#define UBSANMIN_HANDLER(name, check)                                         \
  void __ubsan_handle_##name(void *data, void *a, void *b);                   \
  void __ubsan_handle_##name(void *data, void *a, void *b)                    \
  {                                                                           \
    (void) a; (void) b;                                                       \
    ubsanmin_report(check, data);                                             \
  }                                                                           \
  void __ubsan_handle_##name##_abort(void *data, void *a, void *b)            \
    __attribute__((noreturn));                                                \
  void __ubsan_handle_##name##_abort(void *data, void *a, void *b)            \
  {                                                                           \
    (void) a; (void) b;                                                       \
    ubsanmin_report(check, data);                                             \
    ubsanmin_abort();                                                         \
  }

/* Location in the second argument (the data holds the attribute location). */
#define UBSANMIN_HANDLER_LOC_ARG(name, check)                                 \
  void __ubsan_handle_##name(void *data, void *loc);                          \
  void __ubsan_handle_##name(void *data, void *loc)                           \
  {                                                                           \
    (void) data;                                                              \
    ubsanmin_report(check, loc);                                              \
  }                                                                           \
  void __ubsan_handle_##name##_abort(void *data, void *loc)                   \
    __attribute__((noreturn));                                                \
  void __ubsan_handle_##name##_abort(void *data, void *loc)                   \
  {                                                                           \
    (void) data;                                                              \
    ubsanmin_report(check, loc);                                              \
    ubsanmin_abort();                                                         \
  }

/* Checks after which execution cannot continue. */
#define UBSANMIN_HANDLER_NORETURN(name, check)                                \
  void __ubsan_handle_##name(void *data) __attribute__((noreturn));           \
  void __ubsan_handle_##name(void *data)                                      \
  {                                                                           \
    ubsanmin_report(check, data);                                             \
    ubsanmin_abort();                                                         \
  }

UBSANMIN_HANDLER(type_mismatch_v1, "type mismatch (null pointer, misaligned "
                                   "access or insufficient object size)")
UBSANMIN_HANDLER(type_mismatch, "type mismatch")
UBSANMIN_HANDLER(alignment_assumption, "alignment assumption violated")
UBSANMIN_HANDLER(add_overflow, "signed integer overflow in addition")
UBSANMIN_HANDLER(sub_overflow, "signed integer overflow in subtraction")
UBSANMIN_HANDLER(mul_overflow, "signed integer overflow in multiplication")
UBSANMIN_HANDLER(negate_overflow, "signed integer overflow in negation")
UBSANMIN_HANDLER(divrem_overflow, "division by zero or overflow in / or %")
UBSANMIN_HANDLER(shift_out_of_bounds, "shift out of bounds (exponent too large "
                                      "or negative, or shift of a negative value)")
UBSANMIN_HANDLER(out_of_bounds, "array index out of bounds")
UBSANMIN_HANDLER(vla_bound_not_positive, "variable length array bound not positive")
UBSANMIN_HANDLER(float_cast_overflow, "float to integer conversion overflow")
UBSANMIN_HANDLER(load_invalid_value, "load of an invalid value (bool or enum)")
UBSANMIN_HANDLER(implicit_conversion, "implicit conversion changed the value")
UBSANMIN_HANDLER(invalid_builtin, "invalid argument to a builtin (e.g. clz/ctz of 0)")
UBSANMIN_HANDLER(invalid_objc_cast, "invalid Objective-C cast")
UBSANMIN_HANDLER(function_type_mismatch, "call through a function pointer of "
                                         "the wrong type")
UBSANMIN_HANDLER(nonnull_arg, "null pointer passed to a nonnull argument")
UBSANMIN_HANDLER(nullability_arg, "null pointer passed to a nonnull argument")
UBSANMIN_HANDLER(pointer_overflow, "pointer arithmetic overflow")
UBSANMIN_HANDLER(dynamic_type_cache_miss, "dynamic type mismatch (vptr)")
UBSANMIN_HANDLER(cfi_check_fail, "control flow integrity check failed")
UBSANMIN_HANDLER(cfi_bad_type, "control flow integrity: bad type")
UBSANMIN_HANDLER_LOC_ARG(nonnull_return_v1, "null pointer returned from a "
                                            "returns_nonnull function")
UBSANMIN_HANDLER_LOC_ARG(nullability_return_v1, "null pointer returned from a "
                                                "returns_nonnull function")
UBSANMIN_HANDLER_NORETURN(builtin_unreachable, "__builtin_unreachable() reached")
UBSANMIN_HANDLER_NORETURN(missing_return, "end of a value-returning function "
                                          "reached without return")
