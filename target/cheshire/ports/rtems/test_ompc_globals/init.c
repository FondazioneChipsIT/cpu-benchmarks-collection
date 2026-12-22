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
 * RTEMS -> MAGIA (GVSoC) OpenMP offload with "declare target" globals, with
 * the offload compiled by clang on the host. g_in, g_out and g_k are defined
 * by magia-sdk kernels_globals.c (see kernels.c): the device code uses its
 * copies in the MAGIA L2, initialized by the ELF, and libomptarget maps each
 * host global to its device copy for good at registration (upstream:
 * IsRefCountINF). Checked here, on MAGIADEV_MEMCPY and then MAGIADEV_SHMMEM
 * (the device copies are the same, MAGIA has one ELF):
 *
 *   1. target update from(g_in, g_k), once: the values of the ELF;
 *   2. omp_target_is_present of the three globals;
 *   3. target update to(g_in, g_k) with host values, globals(dev, add),
 *      target update from(g_out): g_out = g_in * g_k + add;
 *   4. target data map(tofrom: g_out) around globals(): the mapping is
 *      permanent, so neither the entry nor the exit copies (host g_out
 *      unchanged);
 *   5. target data map(always, tofrom: g_out): copied both ways.
 *
 * Built only with clang, with the MAGIA test test_omp_globals of an
 * omp_tc=llvm23 build of magia-sdk:
 *   make rtems RTEMS_COMPILER=clang MAGIA_BIN_DIR=~/magia-sdk/build_llvm23/bin
 */

#include <rtems.h>
#include <tmacros.h>

#include <stdint.h>
#include <stdio.h>
#include <rtems/magia/omp.h>
#include <rtems/magia/omptarget_minimal.h>  /* MAGIADEV_*, __tgt_unregister_lib */
#include <rtems/magia/omptarget_utils.h>    /* omptarget_register_image */

#include "kernels_globals.h"

const char rtems_test_name[] = "OMPC GLOBALS";

/* MAGIA ELF embedded in the image by magia_elf.c (.incbin) */
extern const unsigned char magia_elf[];
extern const size_t magia_elf_size;

#define UNSET   ( -1 )   /* host values that the device must overwrite */
#define K_HOST  7

static int check( const char *name, const int32_t *got, int32_t k, int32_t add,
                  const int32_t *in )
{
  for ( int i = 0; i < G_N; i++ ) {
    int32_t exp = in[ i ] * k + add;
    if ( got[ i ] != exp ) {
      printf( "[host] FAIL %s: g_out[%d] = %d, expected %d\n", name, i,
              (int) got[ i ], (int) exp );
      return -1;
    }
  }
  printf( "[host] %s: %d values OK\n", name, G_N );
  return 0;
}

static void fill( int32_t *a, int32_t v )
{
  for ( int i = 0; i < G_N; i++ )
    a[ i ] = v;
}

/* 1: the device copies hold the values of the ELF */
static int check_elf_values( int dev )
{
  fill( g_in, UNSET );
  g_k = UNSET;
#pragma omp target update device( dev ) from( g_in, g_k )
  for ( int i = 0; i < G_N; i++ ) {
    if ( g_in[ i ] != G_IN_ELF( i ) ) {
      printf( "[host] FAIL: ELF g_in[%d] = %d, expected %d\n", i,
              (int) g_in[ i ], (int) G_IN_ELF( i ) );
      return -1;
    }
  }
  if ( g_k != G_K_INIT ) {
    printf( "[host] FAIL: ELF g_k = %d, expected %d\n", (int) g_k, G_K_INIT );
    return -1;
  }
  printf( "[host] ELF values of g_in and g_k OK\n" );
  return 0;
}

static int run_globals( int dev, const char *dev_name )
{
  int32_t in[ G_N ], saved[ G_N ], probe[ G_N ];
  char name[ 40 ];
  int rc = 0;

  printf( "[host] --- %s ---\n", dev_name );

  /* 2 */
  if ( !omp_target_is_present( g_in, dev ) || !omp_target_is_present( g_out, dev ) ||
       !omp_target_is_present( &g_k, dev ) ) {
    printf( "[host] FAIL: %s: globals not present\n", dev_name );
    return -1;
  }

  /* 3: host values to the device, result back */
  for ( int i = 0; i < G_N; i++ )
    in[ i ] = g_in[ i ] = 1000 - 7 * i - dev;
  g_k = K_HOST;
#pragma omp target update device( dev ) to( g_in, g_k )
  fill( g_out, UNSET );
  rc |= globals( dev, 100 );
#pragma omp target update device( dev ) from( g_out )
  snprintf( name, sizeof name, "%s update", dev_name );
  if ( rc != 0 || check( name, g_out, K_HOST, 100, in ) )
    return -1;

  /* 4: permanent mapping, no copy at entry or exit */
  fill( g_out, UNSET );
#pragma omp target data device( dev ) map( tofrom : g_out )
  {
    rc |= globals( dev, 200 );
  }
  for ( int i = 0; i < G_N; i++ ) {
    if ( g_out[ i ] != UNSET ) {
      printf( "[host] FAIL: %s: map(tofrom) of a global copied g_out[%d] = %d\n",
              dev_name, i, (int) g_out[ i ] );
      return -1;
    }
  }
  printf( "[host] %s map tofrom: no copy, as upstream\n", dev_name );

  /* 5: always copies both ways; the device result overwrites what went in */
  for ( int i = 0; i < G_N; i++ )
    saved[ i ] = g_out[ i ] = 5 * i;
#pragma omp target data device( dev ) map( always, tofrom : g_out )
  {
    /* what the entry copied to the device (checked below: no return from
     * an OpenMP region) */
#pragma omp target update device( dev ) from( g_out )
    for ( int i = 0; i < G_N; i++ )
      probe[ i ] = g_out[ i ];
    rc |= globals( dev, 300 );
    fill( g_out, UNSET );
  }   /* always from: the device result back */
  for ( int i = 0; i < G_N; i++ ) {
    if ( probe[ i ] != saved[ i ] ) {
      printf( "[host] FAIL: %s: map(always, to) g_out[%d] = %d, expected %d\n",
              dev_name, i, (int) probe[ i ], (int) saved[ i ] );
      return -1;
    }
  }
  snprintf( name, sizeof name, "%s map always", dev_name );
  if ( rc != 0 ) {
    printf( "[host] FAIL: %s: globals() returned %d\n", dev_name, rc );
    return -1;
  }
  return check( name, g_out, K_HOST, 300, in );
}

static rtems_task Init( rtems_task_argument ignored )
{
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
       check_elf_values( MAGIADEV_MEMCPY ) ||
       run_globals( MAGIADEV_MEMCPY, "MEMCPY" ) ||
       run_globals( MAGIADEV_SHMMEM, "SHMMEM" ) ) {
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
