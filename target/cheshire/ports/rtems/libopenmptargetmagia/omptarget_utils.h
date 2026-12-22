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

/*
 * Bounds of the section "llvm_offload_entries", where clang puts the host
 * entry of every target region and declare target global of the program;
 * defined by the linker. Weak: a program without target regions has none.
 * The BSP linker script (linkcmds.yml) places the section and keeps it with
 * --gc-sections.
 */
extern struct __tgt_offload_entry __start_llvm_offload_entries[] __attribute__((weak));
extern struct __tgt_offload_entry __stop_llvm_offload_entries[] __attribute__((weak));

/*
 * For a host compiled by clang with --offload-host-only (no
 * clang-linker-wrapper): builds the descriptor of the MAGIA image elf
 * (size bytes, e.g. embedded with .incbin) with the host entries of the
 * program, and registers it, as the constructor of the linker wrapper would
 * (__tgt_register_lib initializes the devices and starts MAGIA). desc and
 * image must stay valid until __tgt_unregister_lib(desc).
 */
static inline void omptarget_register_image(struct __tgt_bin_desc *desc,
                                            struct __tgt_device_image *image,
                                            const void *elf, size_t size)
{
  image->ImageStart = (void *)elf;
  image->ImageEnd = (void *)((const char *)elf + size);
  image->EntriesBegin = __start_llvm_offload_entries;
  image->EntriesEnd = __stop_llvm_offload_entries;
  desc->NumDeviceImages = 1;
  desc->DeviceImages = image;
  desc->HostEntriesBegin = __start_llvm_offload_entries;
  desc->HostEntriesEnd = __stop_llvm_offload_entries;
  __tgt_register_lib(desc);
}

#ifdef __cplusplus
}
#endif

#endif /* OMPTARGET_UTILS_H */
