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
 * RTEMS -> MAGIA (GVSoC) OpenMP offload of target regions that use host
 * pointers without a map clause, with the offload compiled by clang on the
 * host. OpenMP treats such a pointer as a zero-length array section: if it
 * points into data mapped on the device, the region gets the device address
 * of that data, otherwise the pointer unchanged. clang 23 passes it as a
 * TO | PTR_AND_OBJ | TARGET_PARAM | IMPLICIT entry (0x231), translated by
 * pointerArg() of the minimal libomptarget.
 *
 * The regions are the host functions of magia-sdk kernels_implicit_ptr.c
 * (see kernels.c), written as plain OpenMP. On each device (MAGIADEV_MEMCPY,
 * then MAGIADEV_SHMMEM with the arrays in .omp_offloaded_buffer_L2):
 *   1. target data map(tofrom: a): two regions on the same mapped data;
 *   2. target enter / exit data, pointers into the middle of the arrays;
 *   3. map(tofrom: a[0:n]) on the target itself, no enclosing target data;
 *   4. the pointer values seen by the device: inside a mapping, one past its
 *      end (the device address of a, from use_device_ptr, plus the offset)
 *      and to data that is not mapped (unchanged, low 32 bits).
 *
 * Built only with clang, with the MAGIA test test_omp_implicit_ptr of an
 * omp_tc=llvm23 build of magia-sdk:
 *   make rtems RTEMS_COMPILER=clang MAGIA_BIN_DIR=~/magia-sdk/build_llvm23/bin
 */

#include <rtems.h>
#include <tmacros.h>

#include <stdint.h>
#include <stdio.h>
#include <rtems/magia/magia_api.h>          /* MAGIA_OMP_SHARED */
#include <rtems/magia/omp.h>
#include <rtems/magia/omptarget_minimal.h>  /* MAGIADEV_*, __tgt_unregister_lib */
#include <rtems/magia/omptarget_utils.h>    /* omptarget_register_image */

#include "kernels_implicit_ptr.h"           /* IP_N, IP_OFF, ip_* */

const char rtems_test_name[] = "OMPC IMPLICIT PTR";

/* MAGIA ELF embedded in the image by magia_elf.c (.incbin) */
extern const unsigned char magia_elf[];
extern const size_t magia_elf_size;

#define K1 3
#define K2 2

/* Arrays of one device */
struct BuffersTy {
  int32_t *a, *src, *dst, *e;
  uint32_t *out;
};

/* MEMCPY: any host memory. SHMMEM: .omp_offloaded_buffer_L2, used in place */
static int32_t mc_a[ IP_N ], mc_src[ IP_N ], mc_dst[ IP_N ], mc_e[ IP_N ];
static uint32_t mc_out;
static int32_t shm_a[ IP_N ] MAGIA_OMP_SHARED;
static int32_t shm_src[ IP_N ] MAGIA_OMP_SHARED;
static int32_t shm_dst[ IP_N ] MAGIA_OMP_SHARED;
static int32_t shm_e[ IP_N ] MAGIA_OMP_SHARED;
static uint32_t shm_out MAGIA_OMP_SHARED;

/*
 * Never mapped: the address of its middle element reaches the device
 * unchanged. Not its first element: the linker may place the array right
 * after a mapped variable (out), and a pointer one past the end of a mapping
 * is translated (OpenMP 5.1, as upstream).
 */
static int32_t not_mapped[ 16 ];
#define NOT_MAPPED ( &not_mapped[ 8 ] )

static int check( const char *dev_name, const char *what, const int32_t *v,
                  int i, int32_t expected )
{
  if ( v[ i ] == expected )
    return 0;
  printf( "[host] FAIL: %s: %s[%d] = %d, expected %d\n", dev_name, what, i,
          (int) v[ i ], (int) expected );
  return 1;
}

static int check_probe( const char *dev_name, const char *what, uint32_t got,
                        uint32_t expected )
{
  if ( got == expected ) {
    printf( "[host] %s: pointer %s -> 0x%08x OK\n", dev_name, what,
            (unsigned) got );
    return 0;
  }
  printf( "[host] FAIL: %s: pointer %s -> 0x%08x, expected 0x%08x\n", dev_name,
          what, (unsigned) got, (unsigned) expected );
  return 1;
}

static int run( int dev, const char *dev_name, const struct BuffersTy *b )
{
  const int zero_copy = ( dev == MAGIADEV_SHMMEM );
  int32_t *a = b->a, *src = b->src, *dst = b->dst, *e = b->e;
  uint32_t *out = b->out;
  int err = 0, rc = 0;

  printf( "[host] --- %s ---\n", dev_name );
  for ( int i = 0; i < IP_N; i++ ) {
    a[ i ] = i;
    src[ i ] = 10 * i;
    dst[ i ] = -1;
    e[ i ] = i + 1;
  }

  /* 1. Two regions on the data of one target data: a is copied once */
#pragma omp target data device( dev ) map( tofrom : a[ 0:IP_N ] )
  {
    rc |= ip_scale( dev, a, K1, IP_N );
    rc |= ip_scale( dev, a, K2, IP_N );
  }
  for ( int i = 0; i < IP_N; i++ )
    err |= check( dev_name, "ip_scale a", a, i, ( i * K1 + i ) * K2 + i );
  if ( omp_target_is_present( a, dev ) ) {
    printf( "[host] FAIL: %s: a still mapped after target data\n", dev_name );
    err = 1;
  }

  /* 2. Unstructured mapping; the pointers point into the middle */
#pragma omp target enter data device( dev ) map( to : src[ 0:IP_N ], dst[ 0:IP_N ] )
  rc |= ip_copy( dev, src + IP_OFF, dst + IP_OFF, IP_N - 2 * IP_OFF );
#pragma omp target exit data device( dev ) map( from : dst[ 0:IP_N ] ) \
                             map( release : src[ 0:IP_N ] )
  for ( int i = 0; i < IP_N; i++ )
    err |= check( dev_name, "ip_copy dst", dst, i,
                  ( i >= IP_OFF && i < IP_N - IP_OFF ) ? 10 * i + 1 : -1 );

  /* 3. map(tofrom: a[0:n]) on the target itself */
  rc |= ip_explicit( dev, e, IP_N );
  for ( int i = 0; i < IP_N; i++ )
    err |= check( dev_name, "ip_explicit e", e, i, -( i + 1 ) );

  /* 4. Pointer values seen by the device */
  *out = 0;
#pragma omp target data device( dev ) map( to : a[ 0:IP_N ] ) map( tofrom : out[ 0:1 ] )
  {
    int32_t *a_dev = a;
    uintptr_t a_tgt = 0;
    uint32_t got_in, got_end, got_none;

#pragma omp target data device( dev ) use_device_ptr( a_dev )
    {
      /* a_dev is the device address only inside this construct */
      a_tgt = (uintptr_t) a_dev;
      printf( "[host] %s: a at %p on the host, %p on the device\n", dev_name,
              (void *) a, (void *) a_dev );
      if ( ( a_dev == a ) != zero_copy ) {
        printf( "[host] FAIL: %s: device address of a %s the host one\n",
                dev_name, zero_copy ? "differs from" : "equal to" );
        err = 1;
      }
    }
    rc |= ip_probe( dev, a + 3, out );
#pragma omp target update device( dev ) from( out[ 0:1 ] )
    got_in = *out;
    rc |= ip_probe( dev, a + IP_N, out );
#pragma omp target update device( dev ) from( out[ 0:1 ] )
    got_end = *out;
    rc |= ip_probe( dev, NOT_MAPPED, out );
#pragma omp target update device( dev ) from( out[ 0:1 ] )
    got_none = *out;

    err |= check_probe( dev_name, "a + 3", got_in,
                        (uint32_t) ( a_tgt + 3 * sizeof( int32_t ) ) );
    err |= check_probe( dev_name, "a + IP_N", got_end,
                        (uint32_t) ( a_tgt + IP_N * sizeof( int32_t ) ) );
    err |= check_probe( dev_name, "not mapped", got_none,
                        (uint32_t) (uintptr_t) NOT_MAPPED );
  }

  if ( rc != 0 ) {
    printf( "[host] FAIL: %s: an ip_* function returned %d\n", dev_name, rc );
    err = 1;
  }
  if ( err == 0 )
    printf( "[host] %s: all checks OK\n", dev_name );
  return err;
}

static rtems_task Init( rtems_task_argument ignored )
{
  static struct __tgt_bin_desc desc;
  static struct __tgt_device_image image;
  static const struct BuffersTy mc = { mc_a, mc_src, mc_dst, mc_e, &mc_out };
  static const struct BuffersTy shm = { shm_a, shm_src, shm_dst, shm_e, &shm_out };
  int errors = 0;

  (void) ignored;

  TEST_BEGIN();

  /* What the constructor of clang-linker-wrapper would do: on error the
   * minimal libomptarget prints the reason and exits (TEST FAIL) */
  omptarget_register_image( &desc, &image, magia_elf, magia_elf_size );
  printf( "[host] %d devices, %d host entries\n", omp_get_num_devices(),
          (int) ( desc.HostEntriesEnd - desc.HostEntriesBegin ) );

  if ( omp_get_num_devices() != 2 ) {
    printf( "[host] FAIL: %d devices, expected 2\n", omp_get_num_devices() );
    errors = 1;
  } else {
    errors |= run( MAGIADEV_MEMCPY, "MEMCPY", &mc );
    errors |= run( MAGIADEV_SHMMEM, "SHMMEM", &shm );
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
