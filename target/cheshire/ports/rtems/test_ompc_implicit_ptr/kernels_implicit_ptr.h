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
 * tests/magia/omp/implicit_ptr/src/kernels_implicit_ptr.c,
 * compiled into this sample by kernels.c: their prototypes and sizes are in
 * implicit_ptr.h of magia-sdk, next to MAGIA_KERNELS_SRC (MAGIA_KERNELS_DIR,
 * set by optmagiaelfpath.yml).
 */

#ifndef TEST_OMPC_IMPLICIT_PTR_KERNELS_H
#define TEST_OMPC_IMPLICIT_PTR_KERNELS_H

#define KERNELS_IMPLICIT_PTR_STR_( x ) #x
#define KERNELS_IMPLICIT_PTR_STR( x ) KERNELS_IMPLICIT_PTR_STR_( x )
#include KERNELS_IMPLICIT_PTR_STR( MAGIA_KERNELS_DIR/implicit_ptr.h )

#endif /* TEST_OMPC_IMPLICIT_PTR_KERNELS_H */
