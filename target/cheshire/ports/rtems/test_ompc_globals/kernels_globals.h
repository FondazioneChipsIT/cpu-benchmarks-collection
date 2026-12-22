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

/*
 * Host functions of magia-sdk
 * tests/magia/omp/globals/src/kernels_globals.c,
 * compiled into this sample by kernels.c.
 */

#ifndef TEST_OMPC_GLOBALS_KERNELS_H
#define TEST_OMPC_GLOBALS_KERNELS_H

#include <stdint.h>

/*
 * Sizes and initial values of the globals: globals.h of magia-sdk, next to
 * MAGIA_KERNELS_SRC (MAGIA_KERNELS_DIR, set by optmagiaelfpath.yml)
 */
#define KERNELS_GLOBALS_STR_( x ) #x
#define KERNELS_GLOBALS_STR( x ) KERNELS_GLOBALS_STR_( x )
#include KERNELS_GLOBALS_STR( MAGIA_KERNELS_DIR/globals.h )

/*
 * The declare target globals, defined (and initialized in the MAGIA ELF) by
 * kernels_globals.c: libomptarget maps each one to its device copy at
 * registration.
 */
#pragma omp declare target
extern int32_t g_in[ G_N ];
extern int32_t g_out[ G_N ];
extern int32_t g_k;
#pragma omp end declare target

/*
 * g_out[i] = g_in[i] * g_k + add on device dev, with the device copies of
 * the globals: #pragma omp target device(dev) map(to: add). Returns 0.
 */
int globals( int dev, int32_t add );

#endif /* TEST_OMPC_GLOBALS_KERNELS_H */
