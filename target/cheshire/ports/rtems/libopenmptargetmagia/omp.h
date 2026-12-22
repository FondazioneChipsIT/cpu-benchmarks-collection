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
 * Reduced <omp.h> for the RTEMS host of MAGIA: only the device routines of
 * the OpenMP API implemented by the minimal libomptarget of
 * libopenmptargetmagia (libomptarget.cpp). There is no OpenMP runtime for
 * the host threads (libomp): host parallel regions are not supported.
 * Installed as <rtems/magia/omp.h>, so that it never shadows the <omp.h> of
 * GCC (libgomp).
 */

#ifndef RTEMS_MAGIA_OMP_H
#define RTEMS_MAGIA_OMP_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Number of MAGIA devices (MAGIADEV_SHMMEM, MAGIADEV_MEMCPY) */
int omp_get_num_devices(void);

/* The host: omp_get_num_devices() */
int omp_get_initial_device(void);
int omp_get_device_num(void);
int omp_is_initial_device(void);

/* Device of the target constructs without a device clause (0 at start) */
int omp_get_default_device(void);
void omp_set_default_device(int device_num);

/*
 * Device memory: in the MAGIA L2 heap (bump allocator: freed memory is not
 * reused until the devices are released). On the initial device: malloc.
 */
void *omp_target_alloc(size_t size, int device_num);
void omp_target_free(void *device_ptr, int device_num);

/* 1 if ptr is mapped on device_num (always 1 on the initial device) */
int omp_target_is_present(const void *ptr, int device_num);

/*
 * Copies length bytes from src + src_offset on src_device to dst + dst_offset
 * on dst_device: host <-> device or host <-> host. Returns 0, or -1 on
 * error (device <-> device not supported).
 */
int omp_target_memcpy(void *dst, const void *src, size_t length,
                      size_t dst_offset, size_t src_offset, int dst_device,
                      int src_device);

#ifdef __cplusplus
}
#endif

#endif /* RTEMS_MAGIA_OMP_H */
