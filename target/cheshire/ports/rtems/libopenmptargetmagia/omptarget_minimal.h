/* SPDX-License-Identifier: BSD-2-Clause */

/*
 * omptarget_minimal: the subset of libomptarget's omptarget.h and
 * omptargetplugin.h needed by the MAGIA target plugin (rtl.cpp) and by its
 * callers. RTEMS has no libomptarget, so the types, return codes and the
 * __tgt_rtl_* plugin interface are declared here. Usable from C and C++.
 *
 * The data structures follow LLVM 23: the offload entry has the layout of
 * llvm::offloading::EntryTy (llvm/Frontend/Offloading/Utility.h), the image
 * and descriptor types are those of offload/include/Shared/APITypes.h. The
 * plugin interface is still the LLVM <= 16 C one (__tgt_rtl_*), as in HERO:
 * LLVM 23 has no C plugin interface, its plugins are C++ classes linked
 * into libomptarget, which does not exist on RTEMS. The MAGIA plugin is
 * built with those classes (PluginInterface.h, magia_plugin.cpp), and the
 * __tgt_rtl_* functions (rtl.cpp) forward to them.
 *
 * Copyright (C) 2026 Chips-IT
 */

#ifndef OMPTARGET_MINIMAL_H
#define OMPTARGET_MINIMAL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Return codes of the __tgt_rtl_* functions (omptarget.h) */
#define OFFLOAD_SUCCESS (0)
#define OFFLOAD_FAIL    (~0)

/*
 * Device numbers of the MAGIA plugin, as HERODEV_SVM / HERODEV_MEMCPY in the
 * HERO plugin: the same MAGIA, two ways of handling the mapped data.
 *   MAGIADEV_SHMMEM  zero copy: the host buffers must lie in the L2 section
 *                    .omp_offloaded_buffer_L2 (MAGIA_OMP_SHARED, magia_api.h),
 *                    otherwise data_alloc / submit / retrieve fail;
 *   MAGIADEV_MEMCPY  copies to / from the L2 heap (device(1) in the HERO apps).
 */
#define MAGIADEV_SHMMEM (0)
#define MAGIADEV_MEMCPY (1)

/*
 * Allocation kind passed to __tgt_rtl_data_alloc (omptarget.h, same values).
 * libomptarget uses TARGET_ALLOC_DEFAULT for map/private/firstprivate and
 * omp_target_alloc; the other kinds come only from
 * llvm_omp_target_alloc_{device,host,shared}, always with hst_ptr == NULL.
 * Accepted by the MAGIA plugin:
 *   MAGIADEV_SHMMEM  TARGET_ALLOC_DEFAULT, TARGET_ALLOC_SHARED
 *   MAGIADEV_MEMCPY  TARGET_ALLOC_DEFAULT, TARGET_ALLOC_DEVICE
 */
enum TargetAllocTy {
  TARGET_ALLOC_DEVICE = 0,
  TARGET_ALLOC_HOST,
  TARGET_ALLOC_SHARED,
  TARGET_ALLOC_DEFAULT
};

/*
 * Values of __tgt_offload_entry.Kind (llvm::object::OffloadKind,
 * llvm/Object/OffloadBinary.h) and of .Version (EntryTy). libomptarget only
 * handles OFK_OpenMP entries; Reserved is always 0 (a non-zero value marks
 * the LLVM <= 19 layout, whose first field was the address).
 */
#define OFK_OpenMP (1u)
#define OMP_OFFLOAD_ENTRY_VERSION (1u)

/*
 * Record of a kernel or global to be registered with the offloading runtime:
 * llvm::offloading::EntryTy of LLVM 23, as emitted by clang in section
 * "llvm_offload_entries". For a kernel Size is 0 and Address is the host
 * region id (a unique host address); in the device table returned by
 * __tgt_rtl_load_binary Address is the plugin kernel object (as in LLVM 23,
 * not the device address of the kernel), to be passed to
 * __tgt_rtl_run_target_region.
 * 56 bytes on the RV64 host (LP64), 48 bytes on the RV32 device (ILP32,
 * magia-sdk omp/include/omp_offload_entries.h).
 */
struct __tgt_offload_entry {
  uint64_t Reserved;  // always 0
  uint16_t Version;   // OMP_OFFLOAD_ENTRY_VERSION
  uint16_t Kind;      // OFK_OpenMP
  uint32_t Flags;     // OMP_DECLARE_TARGET_* (0 for a kernel)
  void *Address;      // host: region id or global, device: device address
  char *SymbolName;   // name of the symbol in the device image
  uint64_t Size;      // 0 for a kernel, size in bytes for a global
  uint64_t Data;      // extra data (OMP_REGISTER_REQUIRES flags, ...)
  void *AuxAddr;      // extra pointer, usually NULL
};

#ifdef __cplusplus
#define OMPTARGET_MINIMAL_ASSERT static_assert
#else
#define OMPTARGET_MINIMAL_ASSERT _Static_assert
#endif
OMPTARGET_MINIMAL_ASSERT(offsetof(struct __tgt_offload_entry, Address) == 16 &&
                         offsetof(struct __tgt_offload_entry, Size) ==
                             16 + 2 * sizeof(void *) &&
                         sizeof(struct __tgt_offload_entry) ==
                             (sizeof(void *) == 8 ? 56 : 48),
                         "__tgt_offload_entry differs from llvm::offloading::EntryTy");
#undef OMPTARGET_MINIMAL_ASSERT

/// This struct is a record of the device image information
struct __tgt_device_image {
  void *ImageStart;                         // Pointer to the target code start
  void *ImageEnd;                           // Pointer to the target code end
  struct __tgt_offload_entry *EntriesBegin; // Begin of table with all target entries
  struct __tgt_offload_entry *EntriesEnd;   // End of table (non inclusive)
};

/// This struct is a record of all the host code that may be offloaded to a
/// target: what the linker-wrapper builds for __tgt_register_lib. Not used by
/// the plugin; on RTEMS the callers of __tgt_rtl_* play libomptarget.
struct __tgt_bin_desc {
  int32_t NumDeviceImages;                      // Number of device images
  struct __tgt_device_image *DeviceImages;      // Array of device images
  struct __tgt_offload_entry *HostEntriesBegin; // Begin of table with all host entries
  struct __tgt_offload_entry *HostEntriesEnd;   // End of table (non inclusive)
};

/// This struct contains the offload entries identified by the target runtime
struct __tgt_target_table {
  struct __tgt_offload_entry *EntriesBegin; // Begin of the table with all the entries
  struct __tgt_offload_entry *EntriesEnd;   // End of the table with all the entries (non inclusive)
};

/// Handle of an image loaded by the plugin (APITypes.h): returned by
/// GenericPluginTy::load_binary, passed to get_function / get_global
struct __tgt_device_binary {
  uintptr_t handle;
};

/* ---- Plugin interface (omptargetplugin.h) -------------------------------- */

/* 1 if image is a little-endian RISC-V ELF (e_machine 243), 0 otherwise */
int32_t __tgt_rtl_is_valid_binary(struct __tgt_device_image *image);

int32_t __tgt_rtl_number_of_devices(void);

/*
 * Resets the L2 heap, sets up the mailboxes and allocates the argument buffer.
 * Must be called BEFORE the MAGIA fetch enable.
 */
int32_t __tgt_rtl_init_device(int32_t device_id);

/*
 * Checks that every host entry of image has the LLVM 23 layout (Reserved 0,
 * Version 1), loads the ELF in the L2 and enables the MAGIA fetch, then
 * resolves every OpenMP host entry in the MAGIA ELF .symtab (exact name
 * first, then OpenMP kernel suffix, e.g. "_l28"), in this order as in LLVM 23.
 * Returns NULL if the layout is wrong (MAGIA not started) or if an entry is
 * missing (MAGIA already started: __tgt_rtl_deinit_device stops it). In the
 * returned table each OpenMP host entry has the kernel object as Address, in
 * the same order; entries of another Kind are copied unchanged. Only one
 * image can be loaded: a later load of the same image (other device) returns
 * the same table.
 * Must be called AFTER __tgt_rtl_init_device (mailboxes before fetch enable).
 */
struct __tgt_target_table *__tgt_rtl_load_binary(int32_t device_id,
                                                 struct __tgt_device_image *image);

/* Sends STOP to MAGIA and releases the mailboxes */
int32_t __tgt_rtl_deinit_device(int32_t device_id);

/* Returns NULL when the L2 heap is exhausted. hst_ptr and kind are ignored. */
void *__tgt_rtl_data_alloc(int32_t device_id, int64_t size, void *hst_ptr,
                           int32_t kind);

/*
 * Releases tgt_ptr, returned by __tgt_rtl_data_alloc. The L2 heap is a bump
 * allocator: memory is not reclaimed, the pointer is only validated.
 * LLVM <= 16 signature (no kind argument), as in the HERO plugin.
 */
int32_t __tgt_rtl_data_delete(int32_t device_id, void *tgt_ptr);

int32_t __tgt_rtl_data_submit(int32_t device_id, void *tgt_ptr, void *hst_ptr,
                              int64_t size);

int32_t __tgt_rtl_data_retrieve(int32_t device_id, void *hst_ptr, void *tgt_ptr,
                                int64_t size);

/*
 * tgt_entry_ptr: Address of the kernel entry in the table of
 * __tgt_rtl_load_binary (the plugin kernel object).
 * tgt_args[i] + tgt_offsets[i]: device address of the i-th argument.
 */
int32_t __tgt_rtl_run_target_team_region(int32_t device_id, void *tgt_entry_ptr,
                                         void **tgt_args,
                                         ptrdiff_t *tgt_offsets,
                                         int32_t arg_num, int32_t team_num,
                                         int32_t thread_limit,
                                         uint64_t loop_tripcount);

int32_t __tgt_rtl_run_target_region(int32_t device_id, void *tgt_entry_ptr,
                                    void **tgt_args, ptrdiff_t *tgt_offsets,
                                    int32_t arg_num);

#ifdef __cplusplus
}
#endif

#endif /* OMPTARGET_MINIMAL_H */
