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
 * RTEMS -> MAGIA (GVSoC) OpenMP offload with 64-bit host pointers (mixed
 * data model of the CV32 LLVM 23), with the offload compiled by clang on the
 * host: the same checks as test_omp_host_ptr, whose __tgt_rtl_* calls
 * written by hand are here the code that clang generates for the
 * #pragma omp, run by the minimal libomptarget of libopenmptargetmagia.
 *
 * host_ptr() is the host function of magia-sdk kernels_host_ptr.c (see
 * kernels.c), with the device as parameter:
 *   #pragma omp target device(dev) map(to: desc) firstprivate(d, k, f)
 * clang passes desc by reference (mapped), d and k by reference to private
 * copies (64 bits, wider than the 32-bit minimum pointer width of the
 * device) and f by value: the kernel checks all of them.
 *
 * The flow, on MAGIADEV_MEMCPY (copies to / from the L2 heap) and then on
 * MAGIADEV_SHMMEM (descriptor and buffers in .omp_offloaded_buffer_L2, used
 * in place; desc, d and k, on the host stack, are copied):
 *   target data map(to: src) map(tofrom: dst, blk), use_device_ptr: the
 *     device addresses of the buffers go into the pointer members of the
 *     descriptor (64-bit, zero extended), as test_omp_host_ptr does;
 *   target data map(tofrom: desc[0:1]), use_device_ptr: host_ptr() gets the
 *     device address of the descriptor as a value;
 *   end of both target data: verify the descriptor outputs, dst and blk.
 * MAGIA ignores the upper 32 address bits, so the buffers are in L2: the run
 * checks the compiler side, not an access to the RTEMS DRAM.
 *
 * Built only with clang, with the MAGIA test test_omp_host_ptr of an
 * omp_tc=llvm23 build of magia-sdk:
 *   make rtems RTEMS_COMPILER=clang MAGIA_BIN_DIR=~/magia-sdk/build_llvm23/bin
 */

#include <rtems.h>
#include <tmacros.h>

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <rtems/magia/magia_api.h>          /* MAGIA_OMP_SHARED */
#include <rtems/magia/omp.h>
#include <rtems/magia/omptarget_minimal.h>  /* MAGIADEV_*, __tgt_unregister_lib */
#include <rtems/magia/omptarget_utils.h>    /* omptarget_register_image */

#include "kernels_host_ptr.h"

const char rtems_test_name[] = "OMPC HOST PTR";

/* MAGIA ELF embedded in the image by magia_elf.c (.incbin) */
extern const unsigned char magia_elf[];
extern const size_t magia_elf_size;

// ===========================================================================
// Data shared with the device: same values and layout as magia-sdk
// tests/magia/omp/host_ptr/src/host_ptr.h (copied from test_omp_host_ptr)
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
 * initialized in code), so that they are used in place. */
struct hp_buffers {
  struct hp_desc *desc;
  float *src;
  float *dst;
  struct hp_blk *blk;
};

static struct hp_desc mc_desc;
static float mc_src[ HP_N ], mc_dst[ HP_N ];
static struct hp_blk mc_blk[ HP_BLKS ];

static struct hp_desc shm_desc MAGIA_OMP_SHARED;
static float shm_src[ HP_N ] MAGIA_OMP_SHARED;
static float shm_dst[ HP_N ] MAGIA_OMP_SHARED;
static struct hp_blk shm_blk[ HP_BLKS ] MAGIA_OMP_SHARED;

static uint32_t float_bits( float f )
{
  uint32_t bits;

  memcpy( &bits, &f, sizeof bits );
  return bits;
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

/* One offload on one device: the buffers, then the descriptor, mapped
 * around host_ptr() */
static int run_host_ptr( int dev, const char *dev_name, const struct hp_buffers *b )
{
  const int zero_copy = ( dev == MAGIADEV_SHMMEM );
  struct hp_desc *desc = b->desc;
  float *src = b->src, *dst = b->dst;
  struct hp_blk *blk = b->blk;
  int rc = 0, same = 0;

  printf( "[host] --- %s ---\n", dev_name );
  for ( uint32_t i = 0; i < HP_N; i++ ) {
    src[ i ] = hp_src_value( i );
    dst[ i ] = -1.0f;
  }
  for ( uint32_t k = 0; k < HP_BLKS; k++ )
    for ( uint32_t i = 0; i < HP_BLK_WORDS; i++ )
      blk[ k ].w[ i ] = k == 0 ? hp_blk_value( i ) : 0xDEADBEEFu;

#pragma omp target data device( dev ) map( to : src[ 0:HP_N ] ) \
    map( tofrom : dst[ 0:HP_N ], blk[ 0:HP_BLKS ] )
  {
    float *src_dev = src, *dst_dev = dst;
    struct hp_blk *blk_dev = blk;

#pragma omp target data device( dev ) use_device_ptr( src_dev, dst_dev, blk_dev )
    {
      /* Descriptor: pointer members = device addresses (64-bit, zero extended) */
      memset( desc, 0, sizeof *desc );
      desc->n = HP_N;
      desc->src = src_dev;
      desc->tag = HP_TAG;
      desc->dst = dst_dev;
      desc->tagged = (uint32_t *) (uintptr_t) HP_TAGGED;
      desc->magic = HP_MAGIC;
      desc->blk = blk_dev;
      desc->src_copy = (uint64_t) (uintptr_t) src_dev;

#pragma omp target data device( dev ) map( tofrom : desc[ 0:1 ] )
      {
        struct hp_desc *desc_dev = desc;

#pragma omp target data device( dev ) use_device_ptr( desc_dev )
        {
          printf( "[host] %s: desc at %p, src at %p, dst at %p, blk at %p\n",
                  dev_name, (void *) desc_dev, (void *) src_dev, (void *) dst_dev,
                  (void *) blk_dev );
          same = ( desc_dev == desc && src_dev == src && dst_dev == dst &&
                   blk_dev == blk );
          rc = host_ptr( dev, (uint64_t) (uintptr_t) desc_dev, D_VAL, K_VAL, F_VAL );
        }
      }   /* "from": the descriptor outputs back (no copy on SHMMEM) */
    }
  }   /* "from": dst and blk back (no copy on SHMMEM) */

  /* SHMMEM must use the host buffers, MEMCPY its own L2 copies */
  if ( same != zero_copy ) {
    printf( "[host] FAIL: %s: device addresses %s the host ones\n", dev_name,
            zero_copy ? "differ from" : "equal to" );
    return -1;
  }
  if ( rc != 0 ) {
    printf( "[host] FAIL: %s: host_ptr() returned %d\n", dev_name, rc );
    return -1;
  }
  /* The pointer members of the descriptor are device addresses: verify()
   * does not use them */
  return verify( dev_name, b );
}

static rtems_task Init( rtems_task_argument ignored )
{
  static const struct hp_buffers mc = { &mc_desc, mc_src, mc_dst, mc_blk };
  static const struct hp_buffers shm = { &shm_desc, shm_src, shm_dst, shm_blk };
  static struct __tgt_bin_desc desc;
  static struct __tgt_device_image image;
  int errors = 0;

  (void) ignored;

  TEST_BEGIN();

  /* What the constructor of clang-linker-wrapper would do: on error the
   * minimal libomptarget prints the reason and exits (TEST FAIL) */
  omptarget_register_image( &desc, &image, magia_elf, magia_elf_size );
  printf( "[host] %d devices, %d host entries\n", omp_get_num_devices(),
          (int) ( desc.HostEntriesEnd - desc.HostEntriesBegin ) );

  if ( omp_get_num_devices() != 2 ||
       run_host_ptr( MAGIADEV_MEMCPY, "MEMCPY", &mc ) ||
       run_host_ptr( MAGIADEV_SHMMEM, "SHMMEM", &shm ) ) {
    errors = 1;
  }

  /* Always: releases the devices, the last one stops MAGIA (GVSoC ends) */
  __tgt_unregister_lib( &desc );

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
