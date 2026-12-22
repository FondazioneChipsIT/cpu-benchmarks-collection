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
 *   MAGIADEV_SHMMEM  zero copy for the host buffers in the L2 section
 *                    .omp_offloaded_buffer_L2 (MAGIA_OMP_SHARED, magia_api.h),
 *                    used in place; any other buffer (e.g. a scalar on the
 *                    host stack) is copied to / from the L2 heap;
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

/*
 * Returns NULL when the L2 heap is exhausted or kind is not accepted.
 * SHMMEM returns hst_ptr itself if it lies in .omp_offloaded_buffer_L2.
 */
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

/* ---- libomptarget interface (libomptarget.cpp) --------------------------
 *
 * What the code compiled by clang -fopenmp -fopenmp-targets=riscv32-unknown-elf
 * calls (LLVM 23 interface.cpp), over the MAGIA plugin: a minimal
 * libomptarget for RTEMS. With --offload-host-only clang does not build the
 * image descriptor: the program registers it (omptarget_register_image() of
 * omptarget_utils.h), as the constructor of clang-linker-wrapper would.
 */

/* Map types of the mapping arrays (omptarget.h, same values) */
#define OMP_TGT_MAPTYPE_TO           0x001
#define OMP_TGT_MAPTYPE_FROM         0x002
#define OMP_TGT_MAPTYPE_ALWAYS       0x004
#define OMP_TGT_MAPTYPE_DELETE       0x008
#define OMP_TGT_MAPTYPE_PTR_AND_OBJ  0x010
#define OMP_TGT_MAPTYPE_TARGET_PARAM 0x020
#define OMP_TGT_MAPTYPE_RETURN_PARAM 0x040
#define OMP_TGT_MAPTYPE_PRIVATE      0x080
#define OMP_TGT_MAPTYPE_LITERAL      0x100
#define OMP_TGT_MAPTYPE_IMPLICIT     0x200
#define OMP_TGT_MAPTYPE_CLOSE        0x400
#define OMP_TGT_MAPTYPE_PRESENT      0x1000
#define OMP_TGT_MAPTYPE_OMPX_HOLD    0x2000
#define OMP_TGT_MAPTYPE_ATTACH       0x4000
#define OMP_TGT_MAPTYPE_FB_NULLIFY   0x8000
#define OMP_TGT_MAPTYPE_NON_CONTIG   0x100000000000ull
#define OMP_TGT_MAPTYPE_MEMBER_OF    0xffff000000000000ull

/* Device number of the "device" clause when there is none (omptarget.h) */
#define OFFLOAD_DEVICE_DEFAULT (-1)

/* Version of __tgt_kernel_arguments emitted by clang 23 */
#define OMP_KERNEL_ARG_VERSION 4

/*
 * Arguments of __tgt_target_kernel: KernelArgsTy of LLVM 23 (Shared/
 * APITypes.h), the layout clang emits. Flags bit 0 is NoWait.
 */
struct __tgt_kernel_arguments {
  uint32_t Version;       // OMP_KERNEL_ARG_VERSION
  uint32_t NumArgs;       // entries of each array below
  void **ArgBasePtrs;     // base of each argument (e.g. a struct)
  void **ArgPtrs;         // data of each argument
  int64_t *ArgSizes;      // size of the data in bytes
  int64_t *ArgTypes;      // OMP_TGT_MAPTYPE_*
  void **ArgNames;        // names for debugging, possibly NULL
  void **ArgMappers;      // user-defined mappers, possibly NULL
  uint64_t Tripcount;     // teams / distribute loop trip count, 0 otherwise
  uint64_t Flags;         // bit 0 NoWait, bit 1 IsCUDA, ...
  uint32_t NumTeams[3];   // requested teams (x, y, z)
  uint32_t ThreadLimit[3];// requested threads (x, y, z)
  uint32_t DynCGroupMem;  // dynamic group memory in bytes
};

#ifdef __cplusplus
#define OMPTARGET_MINIMAL_ASSERT static_assert
#else
#define OMPTARGET_MINIMAL_ASSERT _Static_assert
#endif
OMPTARGET_MINIMAL_ASSERT(sizeof(struct __tgt_kernel_arguments) ==
                             8 * sizeof(int32_t) + 3 * sizeof(int64_t) +
                                 4 * sizeof(void **) + 2 * sizeof(int64_t *),
                         "__tgt_kernel_arguments differs from KernelArgsTy");
#undef OMPTARGET_MINIMAL_ASSERT

typedef struct ident_t ident_t;   // source location, not used

/*
 * Registers the MAGIA image and its host entries: initializes both MAGIA
 * devices and loads the image on them (the first load starts MAGIA).
 * Only one descriptor, with one image, can be registered at a time.
 */
void __tgt_register_lib(struct __tgt_bin_desc *desc);

/* Releases the mapped data and the devices: the last one stops MAGIA */
void __tgt_unregister_lib(struct __tgt_bin_desc *desc);

/*
 * The __tgt_target_* functions below have no way to report an error to the
 * compiled code (-fopenmp-offload-mandatory: no host fallback). As
 * libomptarget does, an error is fatal: "[host] FAIL: libomptarget: ..." is
 * printed, the devices are released (MAGIA stops) and the program exits
 * with status 1.
 */

int __tgt_target_kernel(ident_t *loc, int64_t device_id, int32_t num_teams,
                        int32_t thread_limit, void *host_ptr,
                        struct __tgt_kernel_arguments *args);

void __tgt_target_data_begin_mapper(ident_t *loc, int64_t device_id,
                                    int32_t arg_num, void **args_base,
                                    void **args, int64_t *arg_sizes,
                                    int64_t *arg_types, void **arg_names,
                                    void **arg_mappers);

void __tgt_target_data_end_mapper(ident_t *loc, int64_t device_id,
                                  int32_t arg_num, void **args_base,
                                  void **args, int64_t *arg_sizes,
                                  int64_t *arg_types, void **arg_names,
                                  void **arg_mappers);

void __tgt_target_data_update_mapper(ident_t *loc, int64_t device_id,
                                     int32_t arg_num, void **args_base,
                                     void **args, int64_t *arg_sizes,
                                     int64_t *arg_types, void **arg_names,
                                     void **arg_mappers);

#ifdef __cplusplus
}
#endif

#endif /* OMPTARGET_MINIMAL_H */
