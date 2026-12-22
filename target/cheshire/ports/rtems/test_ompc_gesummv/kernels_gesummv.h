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
 * tests/magia/omp/gesummv/src/kernels_gesummv.c,
 * compiled into this sample by kernels.c.
 */

#ifndef TEST_OMPC_GESUMMV_KERNELS_H
#define TEST_OMPC_GESUMMV_KERNELS_H

#include <stdint.h>

/* Target nop on device dev (HERO: init of the OpenMP runtime) */
void kernel_1( int dev );

/*
 * out = alpha * A * x + beta * B * y on device dev (A, B: d rows of n
 * elements): #pragma omp target device(dev) map(to: n_, d_, out_, A_, B_,
 * x_, y_), alpha_ and beta_ implicitly firstprivate. out_, A_, B_, x_ and y_
 * are device addresses (values). Returns -1 if n_ is too large, otherwise 0.
 */
int gesummv( int dev, uint32_t out_, uint32_t A_, uint32_t B_, uint32_t x_,
             uint32_t y_, float alpha_, float beta_, int n_, int d_ );

#endif /* TEST_OMPC_GESUMMV_KERNELS_H */
