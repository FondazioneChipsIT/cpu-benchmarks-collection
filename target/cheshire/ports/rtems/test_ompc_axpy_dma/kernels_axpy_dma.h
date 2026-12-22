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
 * tests/magia/omp/axpy_dma/src/kernels_axpy_dma.c,
 * compiled into this sample by kernels.c.
 */

#ifndef TEST_OMPC_AXPY_DMA_KERNELS_H
#define TEST_OMPC_AXPY_DMA_KERNELS_H

#include <stdint.h>

/*
 * y = alpha * x + y on device dev, through the L1 of each tile (iDMA):
 * #pragma omp target device(dev) map(to: x_phys, y_phys, alpha, n). x_phys
 * and y_phys are the device addresses of x and y. Returns 0.
 */
int axpy_dma( int dev, uint64_t x_phys, uint64_t y_phys, float alpha,
              uint32_t n );

#endif /* TEST_OMPC_AXPY_DMA_KERNELS_H */
