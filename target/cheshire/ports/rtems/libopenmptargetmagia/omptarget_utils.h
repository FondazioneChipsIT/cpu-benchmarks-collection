/* SPDX-License-Identifier: BSD-2-Clause */

/*
 * omptarget_utils: helpers for the callers of the MAGIA target plugin
 * (rtl.cpp). They are not part of libomptarget: on a clang-compiled host the
 * same work is done by the compiler and by the linker-wrapper. The RTEMS
 * host is not built by clang, so the OpenMP samples (ports/rtems/test_omp_*)
 * do it by hand with these functions. Header only (static inline), usable
 * from C and C++.
 *
 * Copyright (C) 2026 Chips-IT
 */

#ifndef OMPTARGET_UTILS_H
#define OMPTARGET_UTILS_H

#include <stddef.h>

#include <rtems/magia/omptarget_minimal.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Builds the host offloading table of n kernels, as clang emits it in the
 * section "llvm_offload_entries" (llvm::offloading::EntryTy, LLVM 23):
 *   entries[i].Address    = &region_ids[i], the host id of the i-th kernel
 *                           (on a clang-compiled host the ".region_id"
 *                           global of the kernel): any unique address;
 *   entries[i].SymbolName = names[i], the kernel name in the MAGIA ELF, e.g.
 *                           from magia_omp_entries.h;
 *   entries[i].Size       = 0 (kernel), Flags = 0, Kind = OFK_OpenMP.
 * entries and region_ids must have n elements, and must stay valid while the
 * table is used (__tgt_rtl_load_binary keeps no copy of the host table, but
 * returns a device table with the same entries in the same order).
 */
static inline void omptarget_build_kernel_entries(struct __tgt_offload_entry *entries,
                                                  char *region_ids,
                                                  const char *const *names,
                                                  size_t n)
{
  // Field by field: designated initializers are C++20 only
  for (size_t i = 0; i < n; i++) {
    struct __tgt_offload_entry *e = &entries[i];

    e->Reserved = 0;
    e->Version = OMP_OFFLOAD_ENTRY_VERSION;
    e->Kind = OFK_OpenMP;
    e->Flags = 0;
    e->Address = &region_ids[i];
    e->SymbolName = (char *)names[i];
    e->Size = 0;
    e->Data = 0;
    e->AuxAddr = NULL;
  }
}

#ifdef __cplusplus
}
#endif

#endif /* OMPTARGET_UTILS_H */
