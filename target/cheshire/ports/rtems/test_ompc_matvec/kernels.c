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
 * Host side of the target regions of matvec: the magia-sdk source itself,
 * kernels_matvec.c of the build that made the embedded MAGIA ELF (path in
 * MAGIA_KERNELS_SRC, set by optmagiaelfpath.yml). clang names each kernel
 * after the device and inode of the file that holds its #pragma
 * (__omp_offloading_<dev>_<inode>_<function>_l<line>): only the same files
 * give the names of the kernels in the ELF. Compiled with
 * --offload-host-only: the device code (under __HERO_DEV) is left out.
 *
 * The included code comes from HERO, written for the device: the warnings
 * below (-Werror) are silenced for it alone.
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "kernels_matvec.h"   /* prototypes (-Wmissing-prototypes) */

#define STR_( x ) #x
#define STR( x ) STR_( x )

#ifndef MAGIA_KERNELS_SRC
#error "MAGIA_KERNELS_SRC not set: see optmagiaelfpath.yml"
#endif

#pragma clang diagnostic push
/* volatile copies of the arguments, read only by the device code */
#pragma clang diagnostic ignored "-Wunused-variable"
/* host pointers of the HERO interface, unused by the region */
#pragma clang diagnostic ignored "-Wunused-parameter"
/* label jumped to only by the device code */
#pragma clang diagnostic ignored "-Wunused-label"
/* size check of the HERO code (int vs sizeof) */
#pragma clang diagnostic ignored "-Wsign-compare"
#include STR( MAGIA_KERNELS_SRC )
#pragma clang diagnostic pop
