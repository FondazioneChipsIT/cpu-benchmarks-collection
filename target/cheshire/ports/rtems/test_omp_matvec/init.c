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
 * RTEMS -> MAGIA (GVSoC) OpenMP offload of matvec (xout = w * x) over the
 * shared memory (UMA).
 *
 * Host side of magia-sdk tests/magia/omp/matvec, written by hand as in
 * test_omp_axpy: RTEMS plays the HERO host (libomptarget + HERO plugin)
 * and follows hero-tools/apps/omp/basic/matvec/main.c, like the fake host
 * src/test_matvec.c of the magia-sdk test:
 *
 *   HERO host flow                          | here
 *   kernel_1()  (target nop, runtime init)  | region kernel_1
 *   hero_dev_l3_malloc C, D, E + init       | data_alloc + submit (E pre-filled)
 *   matvec(E, D, C, width, height)  x2      | region matvec, each with its own E
 *   verify E against the host result        | retrieve + verify both copies of E
 *
 * The whole flow runs on MAGIADEV_MEMCPY (copies to / from the L2 heap) and
 * then on MAGIADEV_SHMMEM (zero copy: buffers and mapped scalars in
 * .omp_offloaded_buffer_L2), as test_omp_axpy. matvec is the HERO test with
 * "omp parallel for": the device side goes through __kmpc_fork_call and
 * __kmpc_for_static_init_4 (kmp_magia.c).
 *
 * Build with the MAGIA test test_omp_matvec embedded:
 *   make rtems MAGIA_ELF=~/magia-sdk/build_4tile/bin/test_omp_matvec
 * (any mesh size: the CORES rows of each block are split among the tiles).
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

const char rtems_test_name[] = "OMP MATVEC";

/* MAGIA ELF embedded in the image by magia_elf.c (.incbin) */
extern const unsigned char magia_elf[];
extern const size_t magia_elf_size;

// ===========================================================================
// PART 1 - host offloading table (see test_omp_offload/init.c, PART 1).
// One "#pragma omp target" in kernel_1() and one in matvec() (matvec.h):
// MAGIA_OMP_KERNEL_1_0 and MAGIA_OMP_MATVEC_0. The host table lists
// kernel_1 first, then matvec: K_INIT and K_MATVEC are their indexes.
// ===========================================================================

#if defined( MAGIA_OMP_KERNEL_1_COUNT ) && MAGIA_OMP_KERNEL_1_COUNT == 1 && \
    defined( MAGIA_OMP_MATVEC_COUNT ) && MAGIA_OMP_MATVEC_COUNT == 1
#define REGIONS_IN_ELF 2
#define REGION_NAMES   { MAGIA_OMP_KERNEL_1_0, MAGIA_OMP_MATVEC_0 }
#else
/* a note, not a #warning: RTEMS builds with -Werror */
#pragma message "MAGIA ELF without the kernel_1() / matvec() target regions: test_omp_matvec will fail at run time"
#define REGIONS_IN_ELF 0
#define REGION_NAMES   { "<missing kernel_1() target region>", \
                         "<missing matvec() target region>" }
#endif

enum { K_INIT, K_MATVEC, K_USED };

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
// PART 2 - the "host program": main.c, run on both devices. The
// __tgt_rtl_* calls are the ones libomptarget would make for the #pragma of
// kernels_matvec.c / matvec.h; only the plugin behaves differently:
//   MAGIADEV_MEMCPY  (device(1) as in the HERO apps): C, D and E are copied
//                    to / from the L2 heap (HERO: hero_dev_l3_malloc + memcpy);
//   MAGIADEV_SHMMEM  zero copy: C, D, E and the mapped scalars are the host
//                    variables themselves, in .omp_offloaded_buffer_L2.
// ===========================================================================

// Devices used by the test, initialized and loaded in this order, released
// in reverse order (the last deinit sends the STOP)
static const int32_t devices[] = { MAGIADEV_MEMCPY, MAGIADEV_SHMMEM };
#define DEVICES_USED ( sizeof( devices ) / sizeof( devices[ 0 ] ) )

static struct __tgt_target_table *table;

#define ENTRY(k) (table->EntriesBegin[(k)].addr)

#define HEIGHT  16        /* main.c default */
#define WIDTH   HEIGHT
#define E_UNSET ( -1.0f ) /* E is pre-filled to detect missing writes */

/* Inputs and host result (main.c: C_test, D_test, E_test) */
static float C_ref[ HEIGHT * WIDTH ], D_ref[ WIDTH ], E_ref[ HEIGHT ];

/*
 * Host buffers of each device: C (matrix w), D (vector x) and one E (xout)
 * per matvec offload, plus the mapped scalars of the region. MEMCPY: any
 * host memory. SHMMEM: .omp_offloaded_buffer_L2 (NOLOAD, initialized in
 * code).
 */
struct matvec_scalars {   /* map(to: n_, d_, xout_p_, x_p_, w_p_) */
  int32_t n, d;
  uint32_t xout_p, x_p, w_p;
};

struct matvec_buffers {
  float *C;
  float *D;
  float *E[ 2 ];
  struct matvec_scalars *s;
};

static float mc_C[ HEIGHT * WIDTH ], mc_D[ WIDTH ], mc_E[ 2 ][ HEIGHT ];
static struct matvec_scalars mc_s;

static float shm_C[ HEIGHT * WIDTH ] MAGIA_OMP_SHARED;
static float shm_D[ WIDTH ] MAGIA_OMP_SHARED;
static float shm_E[ 2 ][ HEIGHT ] MAGIA_OMP_SHARED;
static struct matvec_scalars shm_s MAGIA_OMP_SHARED;

/*
 * #pragma omp target device(dev) map(to: n_, d_, xout_p_, x_p_, w_p_)
 * The kernel receives C, D and E as L2 addresses (values, not mapped
 * buffers): each mapped scalar gets its target copy (MEMCPY) or is used in
 * place (SHMMEM), and the kernel arguments are their target addresses, in
 * the order of the map clause.
 */
static int offload_matvec( int32_t dev, struct matvec_scalars *s )
{
  void *hst[ 5 ] = { &s->n, &s->d, &s->xout_p, &s->x_p, &s->w_p };
  const int64_t size[ 5 ] = { sizeof s->n, sizeof s->d, sizeof s->xout_p,
                              sizeof s->x_p, sizeof s->w_p };
  void *ptrs[ 5 ];
  ptrdiff_t offs[ 5 ] = { 0, 0, 0, 0, 0 };

  for ( int i = 0; i < 5; i++ ) {
    ptrs[ i ] = __tgt_rtl_data_alloc( dev, size[ i ], hst[ i ], TARGET_ALLOC_DEFAULT );
    if ( ptrs[ i ] == NULL ||
         __tgt_rtl_data_submit( dev, ptrs[ i ], hst[ i ], size[ i ] ) )
      return -1;
  }
  if ( __tgt_rtl_run_target_region( dev, ENTRY( K_MATVEC ), ptrs, offs, 5 ) )
    return -1;
  for ( int i = 0; i < 5; i++ ) {         /* "to": nothing to copy back */
    if ( __tgt_rtl_data_delete( dev, ptrs[ i ] ) )
      return -1;
  }
  return 0;
}

static int verify( const char *name, const float *E )
{
  for ( int i = 0; i < HEIGHT; i++ ) {
    if ( E[ i ] != E_ref[ i ] ) {
      printf( "[host] FAIL %s: row %d (%d != %d)\n", name, i, (int) E_ref[ i ], (int) E[ i ] );
      return -1;
    }
  }
  printf( "[host] %s: %d rows OK\n", name, HEIGHT );
  return 0;
}

/*
 * main.c on one device: kernel_1, then C, D and the two E are mapped as
 * libomptarget would do for a "target data map(to: C, D) map(tofrom: E)"
 * around each region; the kernel gets their target addresses as values.
 */
static int run_matvec( int32_t dev, const char *dev_name, const struct matvec_buffers *b )
{
  const int64_t csize = HEIGHT * WIDTH * sizeof( float );
  const int64_t dsize = WIDTH * sizeof( float );
  const int64_t esize = HEIGHT * sizeof( float );
  const bool zero_copy = ( dev == MAGIADEV_SHMMEM );
  void *C_dev, *D_dev, *E_dev[ 2 ];
  char name[ 32 ];

  printf( "[host] --- %s ---\n", dev_name );

  /* Init Hero OpenMP runtime: kernel_1() */
  if ( __tgt_rtl_run_target_region( dev, ENTRY( K_INIT ), NULL, NULL, 0 ) ) {
    printf( "[host] FAIL: %s: kernel_1 offload\n", dev_name );
    return -1;
  }
  printf( "[host] %s kernel_1: done\n", dev_name );

  for ( int i = 0; i < HEIGHT * WIDTH; i++ )
    b->C[ i ] = C_ref[ i ];
  for ( int j = 0; j < WIDTH; j++ )
    b->D[ j ] = D_ref[ j ];
  for ( int k = 0; k < 2; k++ )
    for ( int i = 0; i < HEIGHT; i++ )
      b->E[ k ][ i ] = E_UNSET;

  C_dev = __tgt_rtl_data_alloc( dev, csize, b->C, TARGET_ALLOC_DEFAULT );
  D_dev = __tgt_rtl_data_alloc( dev, dsize, b->D, TARGET_ALLOC_DEFAULT );
  E_dev[ 0 ] = __tgt_rtl_data_alloc( dev, esize, b->E[ 0 ], TARGET_ALLOC_DEFAULT );
  E_dev[ 1 ] = __tgt_rtl_data_alloc( dev, esize, b->E[ 1 ], TARGET_ALLOC_DEFAULT );
  if ( C_dev == NULL || D_dev == NULL || E_dev[ 0 ] == NULL || E_dev[ 1 ] == NULL ||
       __tgt_rtl_data_submit( dev, C_dev, b->C, csize ) ||
       __tgt_rtl_data_submit( dev, D_dev, b->D, dsize ) ||
       __tgt_rtl_data_submit( dev, E_dev[ 0 ], b->E[ 0 ], esize ) ||
       __tgt_rtl_data_submit( dev, E_dev[ 1 ], b->E[ 1 ], esize ) ) {
    printf( "[host] FAIL: %s: allocation or copy of C / D / E\n", dev_name );
    return -1;
  }
  printf( "[host] %s: C at %p, D at %p, E at %p and %p, %dx%d\n",
          dev_name, C_dev, D_dev, E_dev[ 0 ], E_dev[ 1 ], HEIGHT, WIDTH );

  /* SHMMEM must give back the host buffers, MEMCPY its own L2 copies */
  if ( zero_copy != ( C_dev == (void *) b->C && D_dev == (void *) b->D &&
                      E_dev[ 0 ] == (void *) b->E[ 0 ] &&
                      E_dev[ 1 ] == (void *) b->E[ 1 ] ) ) {
    printf( "[host] FAIL: %s: target pointers %s the host ones\n", dev_name,
            zero_copy ? "differ from" : "equal to" );
    return -1;
  }

  for ( int r = 0; r < 2; r++ ) {
    /* matvec(E, E_phys, D, D_phys, C, C_phys, width, height) */
    b->s->n = WIDTH;
    b->s->d = HEIGHT;
    b->s->xout_p = (uint32_t) (uintptr_t) E_dev[ r ];
    b->s->x_p = (uint32_t) (uintptr_t) D_dev;
    b->s->w_p = (uint32_t) (uintptr_t) C_dev;
    snprintf( name, sizeof name, "%s matvec %d", dev_name, r + 1 );
    if ( offload_matvec( dev, b->s ) ) {
      printf( "[host] FAIL: %s offload\n", name );
      return -1;
    }
    /* "from" part of tofrom: E back into the host buffer (no copy on SHMMEM) */
    if ( __tgt_rtl_data_retrieve( dev, b->E[ r ], E_dev[ r ], esize ) ||
         verify( name, b->E[ r ] ) )
      return -1;
  }

  if ( __tgt_rtl_data_delete( dev, C_dev ) ||
       __tgt_rtl_data_delete( dev, D_dev ) ||
       __tgt_rtl_data_delete( dev, E_dev[ 0 ] ) ||
       __tgt_rtl_data_delete( dev, E_dev[ 1 ] ) )
    return -1;
  return 0;
}

static int regions( void )
{
  static const struct matvec_buffers mc = {
    mc_C, mc_D, { mc_E[ 0 ], mc_E[ 1 ] }, &mc_s
  };
  static const struct matvec_buffers shm = {
    shm_C, shm_D, { shm_E[ 0 ], shm_E[ 1 ] }, &shm_s
  };

  /* Prepare data (main.c): D selects column 0, so E[i] = C[i][0] */
  for ( int i = 0; i < HEIGHT; i++ )
    for ( int j = 0; j < WIDTH; j++ )
      C_ref[ i * WIDTH + j ] = (float) ( i * WIDTH + j );
  for ( int j = 0; j < WIDTH; j++ )
    D_ref[ j ] = ( j == 0 ) ? 1.0f : 0.0f;

  /* Execution on host */
  for ( int i = 0; i < HEIGHT; i++ ) {
    float val = 0.0f;
    for ( int j = 0; j < WIDTH; j++ )
      val += C_ref[ i * WIDTH + j ] * D_ref[ j ];
    E_ref[ i ] = val;
  }

  if ( run_matvec( MAGIADEV_MEMCPY, "MEMCPY", &mc ) ||
       run_matvec( MAGIADEV_SHMMEM, "SHMMEM", &shm ) )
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
    printf( "[host] FAIL: the MAGIA ELF lacks the kernel_1() / matvec() "
            "target regions (is it test_omp_matvec?)\n" );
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
