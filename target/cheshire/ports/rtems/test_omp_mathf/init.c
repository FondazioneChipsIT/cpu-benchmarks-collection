/* SPDX-License-Identifier: BSD-2-Clause */

/*
 * Copyright (C) 2026 Chips-IT
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

/*
 * RTEMS -> MAGIA (GVSoC) OpenMP offload of a math.h kernel
 * (s = sinf(x), c = cosf(x)) over the shared memory (UMA).
 *
 * Host side of magia-sdk tests/magia/omp/mathf, written by hand as in
 * test_omp_axpy: RTEMS plays the HERO host (libomptarget + HERO plugin)
 * for mathf() in kernels_mathf.c, like the fake host src/test_mathf.c of the
 * magia-sdk test. The device uses the picolibc math library built for
 * rv32imc_zfinx (CV32E40P FPU); the host checks known values and
 * sin^2 + cos^2 = 1, without calling libm itself.
 *
 *   fake host flow                          | here
 *   data_alloc x + copy, s and c per run    | data_alloc + submit (s, c pre-filled)
 *   mathf() "cold" and "hot" offloads       | region mathf, each with its own s, c
 *   verify s and c                          | retrieve + verify both copies
 *
 * The whole flow runs on MAGIADEV_MEMCPY (copies to / from the L2 heap) and
 * then on MAGIADEV_SHMMEM (zero copy: buffers and mapped scalars in
 * .omp_offloaded_buffer_L2), as test_omp_axpy.
 *
 * Build with the MAGIA test test_omp_mathf embedded:
 *   make rtems MAGIA_ELF=~/magia-sdk/build_4tile/bin/test_omp_mathf
 * (any mesh size: every tile computes the whole arrays, same values).
 */

#include <rtems.h>
#include <tmacros.h>

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <rtems/magia/omptarget_minimal.h>
#include <rtems/magia/magia_api.h>   /* MAGIA_OMP_SHARED */

/* Generated at build time from the MAGIA ELF by gen_magia_omp_entries.py */
#include "magia_omp_entries.h"

const char rtems_test_name[] = "OMP MATHF";

/* MAGIA ELF embedded in the image by magia_elf.c (.incbin) */
extern const unsigned char magia_elf[];
extern const size_t magia_elf_size;

// ===========================================================================
// PART 1 - host offloading table (see test_omp_offload/init.c, PART 1).
// The kernel is the only "#pragma omp target" of mathf() in kernels_mathf.c:
// MAGIA_OMP_MATHF_0 = "__omp_offloading_<dev>_<file>_mathf_l<line>".
// ===========================================================================

#if defined( MAGIA_OMP_MATHF_COUNT ) && MAGIA_OMP_MATHF_COUNT == 1
#define REGIONS_IN_ELF 1
#define REGION_NAMES   { MAGIA_OMP_MATHF_0 }
#else
/* a note, not a #warning: RTEMS builds with -Werror */
#pragma message "MAGIA ELF without the mathf() target region: test_omp_mathf will fail at run time"
#define REGIONS_IN_ELF 0
#define REGION_NAMES   { "<missing mathf() target region>" }
#endif

// mathf() has a single target region: map(to: x_phys, s_phys, c_phys, n)
enum { K_MATHF, K_USED };

static const char *const region_names[] = REGION_NAMES;
_Static_assert( sizeof( region_names ) / sizeof( region_names[ 0 ] ) == K_USED,
                "one name per region used by the test" );

static char region_ids[ K_USED ];
static struct __tgt_offload_entry host_entries[ K_USED ];

static void build_host_entries( void )
{
  for ( size_t i = 0; i < K_USED; i++ ) {
    host_entries[ i ].addr = &region_ids[ i ];
    host_entries[ i ].name = (char *) region_names[ i ];
    host_entries[ i ].size = 0;       /* function entry */
    host_entries[ i ].flags = 0;
    host_entries[ i ].reserved = 0;
  }
}

// ===========================================================================
// PART 2 - the "host program", run on both devices. The __tgt_rtl_* calls
// are the ones libomptarget would make for the #pragma of kernels_mathf.c;
// only the plugin behaves differently:
//   MAGIADEV_MEMCPY  (device(1) as in the HERO apps): x, s and c are copied
//                    to / from the L2 heap;
//   MAGIADEV_SHMMEM  zero copy: x, s, c and the mapped scalars are the host
//                    variables themselves, in .omp_offloaded_buffer_L2.
// ===========================================================================

// Devices used by the test, initialized and loaded in this order, released
// in reverse order (the last deinit sends the STOP)
static const int32_t devices[] = { MAGIADEV_MEMCPY, MAGIADEV_SHMMEM };
#define DEVICES_USED ( sizeof( devices ) / sizeof( devices[ 0 ] ) )

static struct __tgt_target_table *table;

#define ENTRY(k) (table->EntriesBegin[(k)].addr)

#define N       64
#define STEP    0.19634954f  /* pi/16: x = (i - 32) * pi/16, in [-2pi, 2pi) */
#define S_UNSET 2.0f         /* s and c are pre-filled to detect missing writes */
#define TOL     2e-6f        /* float rounding of x and of the result */

/* Input, never written by the device */
static float x_ref[ N ];

/*
 * Host buffers of each device: x and one s, c pair per offload, plus the
 * mapped scalars of the region. MEMCPY: any host memory. SHMMEM:
 * .omp_offloaded_buffer_L2 (NOLOAD, initialized in code).
 */
struct mathf_scalars {    /* map(to: x_phys, s_phys, c_phys, n) */
  uint64_t x_phys, s_phys, c_phys;
  uint32_t n;
};

struct mathf_buffers {
  float *x;
  float *s[ 2 ];          /* cold, hot */
  float *c[ 2 ];
  struct mathf_scalars *sc;
};

static float mc_x[ N ], mc_s[ 2 ][ N ], mc_c[ 2 ][ N ];
static struct mathf_scalars mc_sc;

static float shm_x[ N ] MAGIA_OMP_SHARED;
static float shm_s[ 2 ][ N ] MAGIA_OMP_SHARED;
static float shm_c[ 2 ][ N ] MAGIA_OMP_SHARED;
static struct mathf_scalars shm_sc MAGIA_OMP_SHARED;

/*
 * #pragma omp target device(dev) map(to: x_phys, s_phys, c_phys, n)
 * The kernel receives x, s and c as L2 addresses (values, not mapped
 * buffers): each mapped scalar gets its target copy (MEMCPY) or is used in
 * place (SHMMEM), and the kernel arguments are their target addresses, in
 * the order of the map clause.
 */
static int offload_mathf( int32_t dev, struct mathf_scalars *sc )
{
  void *hst[ 4 ] = { &sc->x_phys, &sc->s_phys, &sc->c_phys, &sc->n };
  const int64_t size[ 4 ] = { sizeof sc->x_phys, sizeof sc->s_phys,
                              sizeof sc->c_phys, sizeof sc->n };
  void *ptrs[ 4 ];
  ptrdiff_t offs[ 4 ] = { 0, 0, 0, 0 };

  for ( int i = 0; i < 4; i++ ) {
    ptrs[ i ] = __tgt_rtl_data_alloc( dev, size[ i ], hst[ i ], TARGET_ALLOC_DEFAULT );
    if ( ptrs[ i ] == NULL ||
         __tgt_rtl_data_submit( dev, ptrs[ i ], hst[ i ], size[ i ] ) )
      return -1;
  }
  if ( __tgt_rtl_run_target_region( dev, ENTRY( K_MATHF ), ptrs, offs, 4 ) )
    return -1;
  for ( int i = 0; i < 4; i++ ) {         /* "to": nothing to copy back */
    if ( __tgt_rtl_data_delete( dev, ptrs[ i ] ) )
      return -1;
  }
  return 0;
}

static float absf( float v )
{
  return v < 0.0f ? -v : v;
}

/* Prints a float as a signed fixed-point number with 6 decimals (as
 * test_mathf.c, no %f) */
static void print_f( const char *tag, float v )
{
  int neg = v < 0.0f;
  float a = neg ? -v : v;
  int ip = (int) a;
  int fp = (int) ( ( a - (float) ip ) * 1000000.0f + 0.5f );

  if ( fp >= 1000000 ) {
    ip++;
    fp -= 1000000;
  }
  printf( "%s%s%d.%06d", tag, neg ? "-" : "", ip, fp );
}

/* Known values on the pi/16 grid: index of x and expected sin, cos */
struct ref {
  int i;
  float s, c;
};
static const struct ref refs[] = {
  { 32, 0.0f, 1.0f },                 /* x = 0 */
  { 36, 0.70710678f, 0.70710678f },   /* x = pi/4 */
  { 40, 1.0f, 0.0f },                 /* x = pi/2 */
  { 24, -1.0f, 0.0f },                /* x = -pi/2 */
  { 48, 0.0f, -1.0f },                /* x = pi */
  { 56, -1.0f, 0.0f },                /* x = 3pi/2 */
};

static int verify( const char *name, const float *s, const float *c )
{
  int err = 0;

  for ( int i = 0; i < N; i++ ) {
    float one = s[ i ] * s[ i ] + c[ i ] * c[ i ];
    if ( absf( one - 1.0f ) > TOL || absf( s[ i ] ) > 1.0f + TOL ||
         absf( c[ i ] ) > 1.0f + TOL ) {
      printf( "[host] FAIL %s: i=%d", name, i );
      print_f( " sin=", s[ i ] );
      print_f( " cos=", c[ i ] );
      printf( "\n" );
      err = -1;
    }
  }
  for ( unsigned k = 0; k < sizeof refs / sizeof refs[ 0 ]; k++ ) {
    int i = refs[ k ].i;
    if ( absf( s[ i ] - refs[ k ].s ) > TOL || absf( c[ i ] - refs[ k ].c ) > TOL ) {
      printf( "[host] FAIL %s: ref i=%d", name, i );
      print_f( " sin=", s[ i ] );
      print_f( " cos=", c[ i ] );
      printf( "\n" );
      err = -1;
    }
  }
  if ( err == 0 ) {
    printf( "[host] %s: %d values OK", name, N );
    print_f( " (sin(pi/4)=", s[ 36 ] );
    print_f( ", cos(pi/4)=", c[ 36 ] );
    printf( ")\n" );
  }
  return err;
}

/*
 * mathf on one device: x and the two (s, c) pairs are mapped as libomptarget
 * would do for a "target data map(to: x) map(tofrom: s, c)" around the
 * region; the kernel gets their target addresses as values.
 */
static int run_mathf( int32_t dev, const char *dev_name, const struct mathf_buffers *b )
{
  static const char *const phase[ 2 ] = { "cold", "hot" };
  const int64_t vsize = N * sizeof( float );
  const bool zero_copy = ( dev == MAGIADEV_SHMMEM );
  void *x_dev, *s_dev[ 2 ], *c_dev[ 2 ];
  bool same = true;
  char name[ 32 ];

  printf( "[host] --- %s ---\n", dev_name );
  for ( int i = 0; i < N; i++ ) {
    b->x[ i ] = x_ref[ i ];
    for ( int r = 0; r < 2; r++ )
      b->s[ r ][ i ] = b->c[ r ][ i ] = S_UNSET;
  }

  x_dev = __tgt_rtl_data_alloc( dev, vsize, b->x, TARGET_ALLOC_DEFAULT );
  if ( x_dev == NULL || __tgt_rtl_data_submit( dev, x_dev, b->x, vsize ) ) {
    printf( "[host] FAIL: %s: allocation or copy of x\n", dev_name );
    return -1;
  }
  same = same && x_dev == (void *) b->x;
  for ( int r = 0; r < 2; r++ ) {
    s_dev[ r ] = __tgt_rtl_data_alloc( dev, vsize, b->s[ r ], TARGET_ALLOC_DEFAULT );
    c_dev[ r ] = __tgt_rtl_data_alloc( dev, vsize, b->c[ r ], TARGET_ALLOC_DEFAULT );
    if ( s_dev[ r ] == NULL || c_dev[ r ] == NULL ||
         __tgt_rtl_data_submit( dev, s_dev[ r ], b->s[ r ], vsize ) ||
         __tgt_rtl_data_submit( dev, c_dev[ r ], b->c[ r ], vsize ) ) {
      printf( "[host] FAIL: %s: allocation or copy of s / c\n", dev_name );
      return -1;
    }
    same = same && s_dev[ r ] == (void *) b->s[ r ] && c_dev[ r ] == (void *) b->c[ r ];
  }
  printf( "[host] %s: x at %p, s at %p and %p, c at %p and %p, n = %d\n",
          dev_name, x_dev, s_dev[ 0 ], s_dev[ 1 ], c_dev[ 0 ], c_dev[ 1 ], N );

  /* SHMMEM must give back the host buffers, MEMCPY its own L2 copies */
  if ( zero_copy != same ) {
    printf( "[host] FAIL: %s: target pointers %s the host ones\n", dev_name,
            zero_copy ? "differ from" : "equal to" );
    return -1;
  }

  for ( int r = 0; r < 2; r++ ) {
    /* Offload 1 pre-heats the instruction caches, offload 2 is measured */
    b->sc->x_phys = (uint64_t) (uintptr_t) x_dev;
    b->sc->s_phys = (uint64_t) (uintptr_t) s_dev[ r ];
    b->sc->c_phys = (uint64_t) (uintptr_t) c_dev[ r ];
    b->sc->n = N;
    snprintf( name, sizeof name, "%s mathf %s", dev_name, phase[ r ] );
    if ( offload_mathf( dev, b->sc ) ) {
      printf( "[host] FAIL: %s offload\n", name );
      return -1;
    }
    /* "from" part of tofrom: s and c back into the host buffers (no copy on SHMMEM) */
    if ( __tgt_rtl_data_retrieve( dev, b->s[ r ], s_dev[ r ], vsize ) ||
         __tgt_rtl_data_retrieve( dev, b->c[ r ], c_dev[ r ], vsize ) ||
         verify( name, b->s[ r ], b->c[ r ] ) )
      return -1;
  }

  if ( __tgt_rtl_data_delete( dev, x_dev ) )
    return -1;
  for ( int r = 0; r < 2; r++ ) {
    if ( __tgt_rtl_data_delete( dev, s_dev[ r ] ) ||
         __tgt_rtl_data_delete( dev, c_dev[ r ] ) )
      return -1;
  }
  return 0;
}

static int regions( void )
{
  static const struct mathf_buffers mc = {
    mc_x, { mc_s[ 0 ], mc_s[ 1 ] }, { mc_c[ 0 ], mc_c[ 1 ] }, &mc_sc
  };
  static const struct mathf_buffers shm = {
    shm_x, { shm_s[ 0 ], shm_s[ 1 ] }, { shm_c[ 0 ], shm_c[ 1 ] }, &shm_sc
  };

  for ( int i = 0; i < N; ++i )
    x_ref[ i ] = (float) ( i - 32 ) * STEP;

  if ( run_mathf( MAGIADEV_MEMCPY, "MEMCPY", &mc ) ||
       run_mathf( MAGIADEV_SHMMEM, "SHMMEM", &shm ) )
    return -1;
  return 0;
}

static rtems_task Init( rtems_task_argument ignored )
{
  int errors = 0;
  size_t initialized = 0;
  struct __tgt_device_image image = {
    (void *) magia_elf, (void *) ( magia_elf + magia_elf_size ),
    host_entries, host_entries + K_USED
  };

  (void) ignored;

  TEST_BEGIN();

  build_host_entries();

  if ( REGIONS_IN_ELF != K_USED ) {
    /* no TEST_END(): "*** END OF TEST" means success for the RTEMS tester */
    printf( "[host] FAIL: the MAGIA ELF lacks the mathf() "
            "target region (is it test_omp_mathf?)\n" );
    printf( "[host] TEST FAIL\n" );
    rtems_test_exit( 1 );
  }

  if ( !__tgt_rtl_is_valid_binary( &image ) ) {
    printf( "[host] FAIL: embedded MAGIA ELF is not a valid RISC-V ELF\n" );
    printf( "[host] TEST FAIL\n" );
    rtems_test_exit( 1 );
  }

  /*
   * Mailboxes and "ready" cell first, MAGIA fetch enable (in load_binary)
   * last. The first init_device sets everything up, the next one only
   * enables its device; the first load starts MAGIA, the next one must
   * return the same table (see test_omp_offload).
   */
  while ( initialized < DEVICES_USED &&
          __tgt_rtl_init_device( devices[ initialized ] ) == OFFLOAD_SUCCESS ) {
    initialized++;
  }
  if ( initialized < DEVICES_USED ) {
    printf( "[host] FAIL: init of device %" PRId32 " failed\n",
            devices[ initialized ] );
    errors = 1;
  }
  for ( size_t i = 0; errors == 0 && i < DEVICES_USED; i++ ) {
    struct __tgt_target_table *t = __tgt_rtl_load_binary( devices[ i ], &image );

    if ( t == NULL || ( table != NULL && t != table ) ) {
      printf( "[host] FAIL: MAGIA ELF load on device %" PRId32 " aborted\n",
              devices[ i ] );
      errors = 1;
    }
    table = t;
  }

  if ( errors == 0 && regions() != 0 ) {
    errors = 1;
  }

  /* Always deinit, also on failure, so that MAGIA leaves and GVSoC ends:
   * reverse order, the last one sends the STOP */
  while ( initialized > 0 ) {
    initialized--;
    if ( __tgt_rtl_deinit_device( devices[ initialized ] ) != OFFLOAD_SUCCESS ) {
      errors = 1;
    }
  }

  if ( errors != 0 ) {
    printf( "[host] TEST FAIL\n" );
    rtems_test_exit( 1 );
  }

  printf( "[host] TEST PASS\n" );
  TEST_END();
  rtems_test_exit( 0 );
}

/* NOTICE: the clock driver is explicitly disabled */
#define CONFIGURE_APPLICATION_DOES_NOT_NEED_CLOCK_DRIVER
#define CONFIGURE_APPLICATION_NEEDS_SIMPLE_CONSOLE_DRIVER

#define CONFIGURE_MAXIMUM_TASKS 1

#define CONFIGURE_RTEMS_INIT_TASKS_TABLE

#define CONFIGURE_INIT_TASK_ATTRIBUTES RTEMS_FLOATING_POINT

#define CONFIGURE_INITIAL_EXTENSIONS RTEMS_TEST_INITIAL_EXTENSION

#define CONFIGURE_INIT
#include <rtems/confdefs.h>
