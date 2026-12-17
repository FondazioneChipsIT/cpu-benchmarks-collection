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
 * RTEMS -> MAGIA (GVSoC) OpenMP offload with 64-bit host pointers: the
 * mixed data model of the CV32 LLVM 23 (patches 0001-0006 of cv32-llvm-src).
 *
 * Host side of magia-sdk tests/magia/omp/host_ptr (only built with
 * omp_tc=llvm23), written by hand as test_omp_axpy. The RTEMS host is LP64:
 * the descriptor below holds real 64-bit pointers, and the device reaches it
 * and the buffers it points to only through `__host` pointers (address
 * space 1, 64 bits wide), lowered by the RISC-V host pointer legalizer to
 * rv32_host_load/store_uintN calls. The kernel (kernels_host_ptr.c) checks:
 *   - loads and stores of 8/16/32/64 bits, pointers, float and double values
 *     through __host pointers, and the LP64 layout of struct hp_desc;
 *   - memcpy host <-> device, memmove host -> host, memset of host memory;
 *   - pointer arithmetic on a host pointer with a non-zero upper half;
 *   - native <-> __host pointer casts;
 *   - firstprivate double and uint64_t passed by reference, firstprivate
 *     float by value, in 8-byte argument slots.
 * MAGIA ignores the upper 32 address bits, so the buffers are in L2 (zero
 * extended addresses): the run checks the compiler side, not an access to
 * the RTEMS DRAM, which MAGIA cannot see.
 *
 * The flow runs on MAGIADEV_MEMCPY (copies to / from the L2 heap; the
 * pointer members of the target copy of the descriptor hold the target
 * addresses, as libomptarget attaches mapped pointer members) and then on
 * MAGIADEV_SHMMEM (zero copy: everything in .omp_offloaded_buffer_L2).
 *
 * Build with the MAGIA test test_omp_host_ptr embedded:
 *   make rtems MAGIA_BIN_DIR=~/magia-sdk/build_llvm23/bin
 */

#include <rtems.h>
#include <tmacros.h>

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <rtems/magia/omptarget_minimal.h>
#include <rtems/magia/magia_api.h>   /* MAGIA_OMP_SHARED */

/* Generated at build time from the MAGIA ELF by gen_magia_omp_entries.py */
#include "magia_omp_entries.h"

const char rtems_test_name[] = "OMP HOST PTR";

/* MAGIA ELF embedded in the image by magia_elf.c (.incbin) */
extern const unsigned char magia_elf[];
extern const size_t magia_elf_size;

// ===========================================================================
// PART 1 - host offloading table (see test_omp_offload/init.c, PART 1).
// The kernel is the only "#pragma omp target" of host_ptr() in
// kernels_host_ptr.c: MAGIA_OMP_HOST_PTR_0.
// ===========================================================================

#if defined( MAGIA_OMP_HOST_PTR_COUNT ) && MAGIA_OMP_HOST_PTR_COUNT > 0
#define REGIONS_IN_ELF MAGIA_OMP_HOST_PTR_COUNT
#define REGION_COUNT   MAGIA_OMP_HOST_PTR_COUNT
#define REGION_NAMES   MAGIA_OMP_HOST_PTR_NAMES
#else
/* a note, not a #warning: RTEMS builds with -Werror */
#pragma message "MAGIA ELF without target regions in host_ptr(): test_omp_host_ptr will fail at run time"
#define REGIONS_IN_ELF 0
#define REGION_COUNT   1   /* placeholder entry: C has no zero-length arrays */
#define REGION_NAMES   { "<missing host_ptr() target region>" }
#endif

static const char *const region_names[] = REGION_NAMES;
_Static_assert( sizeof( region_names ) / sizeof( region_names[ 0 ] ) == REGION_COUNT,
                "magia_omp_entries.h: _NAMES and _COUNT disagree" );

static char region_ids[ REGION_COUNT ];
static struct __tgt_offload_entry host_entries[ REGION_COUNT ];

static void build_host_entries( void )
{
  for ( size_t i = 0; i < REGION_COUNT; i++ ) {
    host_entries[ i ].addr = &region_ids[ i ];
    host_entries[ i ].name = (char *) region_names[ i ];
    host_entries[ i ].size = 0;       /* function entry */
    host_entries[ i ].flags = 0;
    host_entries[ i ].reserved = 0;
  }
}

// host_ptr() has a single target region:
//   map(to: desc) firstprivate(d, k, f)
enum { K_HOST_PTR, K_USED };

// ===========================================================================
// PART 2 - data shared with the device. Same values and layout as
// magia-sdk tests/magia/omp/host_ptr/src/host_ptr.h: there the pointer
// members are `T __host *` (device) or uint64_t (32-bit fake host), here
// plain LP64 pointers.
// ===========================================================================

#define HP_N          64u
#define HP_TAG        0xA5u
#define HP_MAGIC      UINT64_C( 0x0123456789ABCDEF )
#define HP_TAGGED     UINT64_C( 0xCAFE000000001000 )
#define HP_TAGGED_IDX 3u
#define HP_BLK_WORDS  16u
#define HP_BLKS       3u   /* blk[0] input, cleared; blk[1] = blk[0] + 1; blk[2] = blk[1] */
#define HP_ST_ALL     0x3Fu  /* one bit per device-side check (HP_ST_* in host_ptr.h) */

struct hp_blk {
  uint32_t w[ HP_BLK_WORDS ];
};

struct hp_desc {
  uint32_t n;
  float *src;
  uint8_t tag;
  float *dst;
  uint32_t *tagged;           /* HP_TAGGED: never dereferenced */
  uint64_t magic;
  struct hp_blk *blk;
  uint64_t src_copy;          /* src as an integer */
  /* Outputs, written by tile 0 */
  uint64_t out_d;
  uint64_t out_k;
  uint64_t out_tagged;
  uint32_t out_status;
  uint16_t out_h[ 2 ];
  uint8_t out_b[ 4 ];
  uint32_t out_f_bits;
};

/* LP64 layout: the device computes the same offsets (host_ptr.h) */
_Static_assert( offsetof( struct hp_desc, src ) == 8, "hp_desc layout" );
_Static_assert( offsetof( struct hp_desc, tag ) == 16, "hp_desc layout" );
_Static_assert( offsetof( struct hp_desc, dst ) == 24, "hp_desc layout" );
_Static_assert( offsetof( struct hp_desc, tagged ) == 32, "hp_desc layout" );
_Static_assert( offsetof( struct hp_desc, magic ) == 40, "hp_desc layout" );
_Static_assert( offsetof( struct hp_desc, blk ) == 48, "hp_desc layout" );
_Static_assert( offsetof( struct hp_desc, out_d ) == 64, "hp_desc layout" );
_Static_assert( offsetof( struct hp_desc, out_status ) == 88, "hp_desc layout" );
_Static_assert( offsetof( struct hp_desc, out_b ) == 96, "hp_desc layout" );
_Static_assert( sizeof( struct hp_desc ) == 104, "hp_desc layout" );

static float hp_src_value( uint32_t i )
{
  return (float) ( i % 13u );
}

static uint32_t hp_blk_value( uint32_t i )
{
  return 0x01010101u * ( i + 1u );
}

static const double D_VAL = -1234.5625;                       /* exact in binary */
static const uint64_t K_VAL = UINT64_C( 0x8000000180000003 ); /* both halves non-zero */
static const float F_VAL = 2.0f;

/* Host buffers of each device. SHMMEM: .omp_offloaded_buffer_L2 (NOLOAD,
 * initialized in code), including the mapped and firstprivate scalars. */
struct hp_buffers {
  struct hp_desc *desc;
  float *src;
  float *dst;
  struct hp_blk *blk;
  uint64_t *desc_arg;   /* map(to: desc): the target address of the descriptor */
  double *d;            /* firstprivate, by reference */
  uint64_t *k;          /* firstprivate, by reference */
};

static struct hp_desc mc_desc;
static float mc_src[ HP_N ], mc_dst[ HP_N ];
static struct hp_blk mc_blk[ HP_BLKS ];
static uint64_t mc_desc_arg;
static double mc_d;
static uint64_t mc_k;

static struct hp_desc shm_desc MAGIA_OMP_SHARED;
static float shm_src[ HP_N ] MAGIA_OMP_SHARED;
static float shm_dst[ HP_N ] MAGIA_OMP_SHARED;
static struct hp_blk shm_blk[ HP_BLKS ] MAGIA_OMP_SHARED;
static uint64_t shm_desc_arg MAGIA_OMP_SHARED;
static double shm_d MAGIA_OMP_SHARED;
static uint64_t shm_k MAGIA_OMP_SHARED;

// ===========================================================================
// PART 3 - the "host program", run on both devices
// ===========================================================================

static const int32_t devices[] = { MAGIADEV_MEMCPY, MAGIADEV_SHMMEM };
#define DEVICES_USED ( sizeof( devices ) / sizeof( devices[ 0 ] ) )

static struct __tgt_target_table *table;

#define ENTRY(k) (table->EntriesBegin[(k)].addr)

/* firstprivate float: the argument is the value itself, as a 32-bit word */
static void *float_arg( float f )
{
  uint32_t bits;

  memcpy( &bits, &f, sizeof bits );
  return (void *) (uintptr_t) bits;
}

static uint32_t float_bits( float f )
{
  uint32_t bits;

  memcpy( &bits, &f, sizeof bits );
  return bits;
}

/*
 * #pragma omp target device(dev) map(to: desc) firstprivate(d, k, f)
 * Kernel arguments, in the order the region uses the variables:
 *   desc : map(to)                    -> target address of the scalar
 *   d, k : firstprivate, 64-bit       -> target address of a copy (by
 *          reference: wider than the 32-bit minimum pointer width)
 *   f    : firstprivate, 32-bit float -> the value itself (float bits)
 */
static int offload_host_ptr( int32_t dev, const struct hp_buffers *b )
{
  enum { NARGS = 4 };
  /* NULL: firstprivate by value, not mapped */
  void *hst[ NARGS ] = { b->desc_arg, b->d, b->k, NULL };
  const int64_t size[ NARGS ] = { sizeof *b->desc_arg, sizeof *b->d, sizeof *b->k, 0 };
  void *ptrs[ NARGS ];
  ptrdiff_t offs[ NARGS ] = { 0 };

  for ( int i = 0; i < NARGS; i++ ) {
    if ( hst[ i ] == NULL )
      continue;
    ptrs[ i ] = __tgt_rtl_data_alloc( dev, size[ i ], hst[ i ], TARGET_ALLOC_DEFAULT );
    if ( ptrs[ i ] == NULL ||
         __tgt_rtl_data_submit( dev, ptrs[ i ], hst[ i ], size[ i ] ) )
      return -1;
  }
  ptrs[ 3 ] = float_arg( F_VAL );
  if ( __tgt_rtl_run_target_region( dev, ENTRY( K_HOST_PTR ), ptrs, offs, NARGS ) )
    return -1;
  for ( int i = 0; i < NARGS; i++ ) {     /* "to": nothing to copy back */
    if ( hst[ i ] != NULL && __tgt_rtl_data_delete( dev, ptrs[ i ] ) )
      return -1;
  }
  return 0;
}

static int check( const char *dev_name, const char *what, uint64_t got, uint64_t exp )
{
  if ( got == exp )
    return 0;
  printf( "[host] FAIL %s %s: 0x%016" PRIx64 " != 0x%016" PRIx64 "\n",
          dev_name, what, got, exp );
  return 1;
}

static int verify( const char *dev_name, const struct hp_buffers *b )
{
  const struct hp_desc *desc = b->desc;
  uint64_t d_bits;
  int errors = 0;

  memcpy( &d_bits, &D_VAL, sizeof d_bits );

  errors += check( dev_name, "out_status", desc->out_status, HP_ST_ALL );
  errors += check( dev_name, "out_d (firstprivate double)", desc->out_d, d_bits );
  errors += check( dev_name, "out_k (firstprivate uint64_t)", desc->out_k, ~K_VAL );
  errors += check( dev_name, "out_f_bits (firstprivate float)", desc->out_f_bits,
                   float_bits( F_VAL ) );
  errors += check( dev_name, "out_tagged (gep on a host pointer)", desc->out_tagged,
                   HP_TAGGED + HP_TAGGED_IDX * sizeof( uint32_t ) );
  errors += check( dev_name, "out_h[0]", desc->out_h[ 0 ], (uint16_t) ( HP_N + 0x1000u ) );
  errors += check( dev_name, "out_h[1]", desc->out_h[ 1 ], (uint16_t) ( HP_MAGIC >> 16 ) );
  for ( uint32_t i = 0; i < 4; i++ )
    errors += check( dev_name, "out_b[i]", desc->out_b[ i ], (uint8_t) ( HP_MAGIC >> ( 8 * i ) ) );

  for ( uint32_t i = 0; i < HP_N; i++ ) {
    float ref = hp_src_value( i ) * F_VAL + (float) HP_TAG;
    if ( b->dst[ i ] != ref ) {
      printf( "[host] FAIL %s dst[%" PRIu32 "]: %d != %d\n", dev_name, i,
              (int) b->dst[ i ], (int) ref );
      errors++;
      break;
    }
  }
  for ( uint32_t i = 0; i < HP_BLK_WORDS; i++ ) {
    if ( check( dev_name, "blk[0] (memset)", b->blk[ 0 ].w[ i ], 0 ) ||
         check( dev_name, "blk[1] (memcpy to host)", b->blk[ 1 ].w[ i ], hp_blk_value( i ) + 1 ) ||
         check( dev_name, "blk[2] (memmove host to host)", b->blk[ 2 ].w[ i ],
                hp_blk_value( i ) + 1 ) ) {
      errors++;
      break;
    }
  }
  if ( errors == 0 )
    printf( "[host] %s: status 0x%" PRIx32 ", %u elements, scalars and blocks OK\n",
            dev_name, desc->out_status, HP_N );
  return errors ? -1 : 0;
}

/*
 * One offload on one device. src, dst, blk and the descriptor are mapped as
 * libomptarget would do for "target data map(to: src) map(tofrom: dst, blk,
 * desc[0:1])"; the pointer members of the target descriptor get the target
 * addresses of the buffers (attach), and the kernel gets the target address
 * of the descriptor as a value.
 */
static int run_host_ptr( int32_t dev, const char *dev_name, const struct hp_buffers *b )
{
  const int64_t vsize = HP_N * sizeof( float );
  const int64_t bsize = HP_BLKS * sizeof( struct hp_blk );
  const int64_t dsize = sizeof( struct hp_desc );
  const bool zero_copy = ( dev == MAGIADEV_SHMMEM );
  void *src_dev, *dst_dev, *blk_dev, *desc_dev;

  printf( "[host] --- %s ---\n", dev_name );
  for ( uint32_t i = 0; i < HP_N; i++ ) {
    b->src[ i ] = hp_src_value( i );
    b->dst[ i ] = -1.0f;
  }
  for ( uint32_t k = 0; k < HP_BLKS; k++ )
    for ( uint32_t i = 0; i < HP_BLK_WORDS; i++ )
      b->blk[ k ].w[ i ] = k == 0 ? hp_blk_value( i ) : 0xDEADBEEFu;

  src_dev = __tgt_rtl_data_alloc( dev, vsize, b->src, TARGET_ALLOC_DEFAULT );
  dst_dev = __tgt_rtl_data_alloc( dev, vsize, b->dst, TARGET_ALLOC_DEFAULT );
  blk_dev = __tgt_rtl_data_alloc( dev, bsize, b->blk, TARGET_ALLOC_DEFAULT );
  desc_dev = __tgt_rtl_data_alloc( dev, dsize, b->desc, TARGET_ALLOC_DEFAULT );
  if ( src_dev == NULL || dst_dev == NULL || blk_dev == NULL || desc_dev == NULL ) {
    printf( "[host] FAIL: %s: allocation\n", dev_name );
    return -1;
  }
  /* SHMMEM must give back the host buffers, MEMCPY its own L2 copies */
  if ( zero_copy != ( src_dev == (void *) b->src && dst_dev == (void *) b->dst &&
                      blk_dev == (void *) b->blk && desc_dev == (void *) b->desc ) ) {
    printf( "[host] FAIL: %s: target pointers %s the host ones\n", dev_name,
            zero_copy ? "differ from" : "equal to" );
    return -1;
  }

  /* Descriptor: pointer members = target addresses (64-bit, zero extended) */
  memset( b->desc, 0, sizeof *b->desc );
  b->desc->n = HP_N;
  b->desc->src = src_dev;
  b->desc->tag = HP_TAG;
  b->desc->dst = dst_dev;
  b->desc->tagged = (uint32_t *) (uintptr_t) HP_TAGGED;
  b->desc->magic = HP_MAGIC;
  b->desc->blk = blk_dev;
  b->desc->src_copy = (uint64_t) (uintptr_t) src_dev;
  printf( "[host] %s: desc at %p, src at %p, dst at %p, blk at %p\n",
          dev_name, desc_dev, src_dev, dst_dev, blk_dev );

  if ( __tgt_rtl_data_submit( dev, src_dev, b->src, vsize ) ||
       __tgt_rtl_data_submit( dev, dst_dev, b->dst, vsize ) ||
       __tgt_rtl_data_submit( dev, blk_dev, b->blk, bsize ) ||
       __tgt_rtl_data_submit( dev, desc_dev, b->desc, dsize ) ) {
    printf( "[host] FAIL: %s: copy to the target\n", dev_name );
    return -1;
  }

  *b->desc_arg = (uint64_t) (uintptr_t) desc_dev;
  *b->d = D_VAL;
  *b->k = K_VAL;
  if ( offload_host_ptr( dev, b ) ) {
    printf( "[host] FAIL: %s: host_ptr offload\n", dev_name );
    return -1;
  }

  /* "from" part of tofrom (no copy on SHMMEM). The pointer members of the
   * retrieved descriptor are target addresses: verify() does not use them. */
  if ( __tgt_rtl_data_retrieve( dev, b->dst, dst_dev, vsize ) ||
       __tgt_rtl_data_retrieve( dev, b->blk, blk_dev, bsize ) ||
       __tgt_rtl_data_retrieve( dev, b->desc, desc_dev, dsize ) ||
       verify( dev_name, b ) )
    return -1;

  if ( __tgt_rtl_data_delete( dev, src_dev ) || __tgt_rtl_data_delete( dev, dst_dev ) ||
       __tgt_rtl_data_delete( dev, blk_dev ) || __tgt_rtl_data_delete( dev, desc_dev ) )
    return -1;
  return 0;
}

static int regions( void )
{
  static const struct hp_buffers mc = {
    &mc_desc, mc_src, mc_dst, mc_blk, &mc_desc_arg, &mc_d, &mc_k
  };
  static const struct hp_buffers shm = {
    &shm_desc, shm_src, shm_dst, shm_blk, &shm_desc_arg, &shm_d, &shm_k
  };

  if ( run_host_ptr( MAGIADEV_MEMCPY, "MEMCPY", &mc ) ||
       run_host_ptr( MAGIADEV_SHMMEM, "SHMMEM", &shm ) )
    return -1;
  return 0;
}

static rtems_task Init( rtems_task_argument ignored )
{
  int errors = 0;
  size_t initialized = 0;
  struct __tgt_device_image image = {
    (void *) magia_elf, (void *) ( magia_elf + magia_elf_size ),
    host_entries, host_entries + REGION_COUNT
  };

  (void) ignored;

  TEST_BEGIN();

  build_host_entries();

  if ( REGIONS_IN_ELF != K_USED ) {
    /* no TEST_END(): "*** END OF TEST" means success for the RTEMS tester */
    printf( "[host] FAIL: the MAGIA ELF has %u target regions in host_ptr(), "
            "this test is written for %u (is it test_omp_host_ptr?)\n",
            (unsigned) REGIONS_IN_ELF, (unsigned) K_USED );
    printf( "[host] TEST FAIL\n" );
    rtems_test_exit( 1 );
  }

  if ( !__tgt_rtl_is_valid_binary( &image ) ) {
    printf( "[host] FAIL: embedded MAGIA ELF is not a valid RISC-V ELF\n" );
    printf( "[host] TEST FAIL\n" );
    rtems_test_exit( 1 );
  }

  /* Mailboxes and "ready" cell first, MAGIA fetch enable (in load_binary)
   * last: see test_omp_axpy */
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
