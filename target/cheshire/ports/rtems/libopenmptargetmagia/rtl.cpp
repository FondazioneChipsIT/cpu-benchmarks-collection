/* SPDX-License-Identifier: BSD-2-Clause */

/*
 *  COPYRIGHT (c) 1989-2012.
 *  On-Line Applications Research Corporation (OAR).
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
 * libopenmptargetmagia: OpenMP target plugin (libomptarget RTL) for MAGIA,
 * the RTEMS counterpart of the HERO plugin (HERO2 plugins/hero/rtl.cpp).
 *
 * The plugin has the structure of an LLVM 23 one: generic classes in
 * PluginInterface.h/.cpp, MAGIA classes in magia_plugin.cpp. This file is the
 * thin LLVM <= 16 C interface (__tgt_rtl_*) still used by the RTEMS samples:
 * each function forwards to the C-like methods of GenericPluginTy, which
 * libomptarget calls directly in LLVM 23. __tgt_rtl_load_binary also does
 * the part of libomptarget that turns the host entries into the device table
 * (PluginManager.cpp: entry checks, get_function for each kernel).
 *
 * Built as C++ without exceptions and RTTI (see libopenmptargetmagia.yml):
 * keep it free of the C++ runtime, so that C programs can link it with gcc.
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "PluginInterface.h"
#include "magia_plugin.h"

#include <rtems/magia/omptarget_minimal.h>

#include <inttypes.h>
#include <stdio.h>

using namespace omptarget::plugin;

/* Maximum number of entries of the loaded image (static device table) */
#define MAX_ENTRIES 64u

static __tgt_offload_entry device_entries[MAX_ENTRIES];
static __tgt_target_table  target_table;
// Image whose table is target_table: the devices share one MAGIA and its ELF,
// so a later load of the same image (other device) returns the same table
static __tgt_device_binary loaded_binary;
static const __tgt_offload_entry *loaded_entries;
static size_t loaded_num_entries;

/* The plugin, initialized by its first user (libomptarget: at load time) */
static GenericPluginTy &plugin(void)
{
  GenericPluginTy &P = magiaPlugin();

  if (!P.is_initialized() && P.init())
    printf("[host] FAIL: the %s plugin did not initialize\n", P.getName());
  return P;
}

static bool any_device_initialized(GenericPluginTy &P)
{
  for (int32_t i = 0; i < P.number_of_devices(); i++)
    if (P.is_device_initialized(i))
      return true;
  return false;
}

/*
 * libomptarget checks the host entries when the image is registered: LLVM 23
 * layout only (Reserved 0, Version 1). Every entry is checked, so that every
 * wrong one gets reported.
 */
static bool check_entry_layout(const __tgt_offload_entry *begin, size_t n)
{
  bool ok = true;

  for (size_t i = 0; i < n; i++) {
    if (begin[i].Reserved != 0 || begin[i].Version != OMP_OFFLOAD_ENTRY_VERSION) {
      printf("[host] FAIL: entry not in the LLVM 23 layout (reserved 0x%016" PRIx64
             ", version %u)\n", begin[i].Reserved, (unsigned)begin[i].Version);
      ok = false;
    }
  }
  return ok;
}

/*
 * In LLVM 23: the translation table loop of PluginManager.cpp. An entry of
 * another Kind is copied unchanged, as libomptarget ignores it; a kernel
 * (Size 0) gets the kernel object of get_function as Address, a global
 * (Size != 0) the device address of get_global.
 */
static int resolve_entry(GenericPluginTy &P, __tgt_device_binary binary,
                         const __tgt_offload_entry *host, __tgt_offload_entry *dev)
{
  void *address = nullptr;

  *dev = *host;
  if (host->Kind != OFK_OpenMP)
    return 0;
  if (host->Address == nullptr || host->SymbolName == nullptr) {
    printf("[host] FAIL: invalid host entry\n");
    return -1;
  }
  if (host->Size == 0 ? P.get_function(binary, host->SymbolName, &address)
                      : P.get_global(binary, host->Size, host->SymbolName, &address))
    return -1;
  dev->Address = address;
  return 0;
}

#ifdef __cplusplus
extern "C" {
#endif

int32_t __tgt_rtl_is_valid_binary(__tgt_device_image *image) {

  return plugin().is_plugin_compatible(image);
}

int32_t __tgt_rtl_number_of_devices(void) {

  return plugin().number_of_devices();
}

int32_t __tgt_rtl_init_device(int32_t device_id) {

  return plugin().init_device(device_id);
}

__tgt_target_table *__tgt_rtl_load_binary(int32_t device_id,
                                          __tgt_device_image *image) {

  GenericPluginTy &P = plugin();
  __tgt_device_binary binary = {0};

  if (!P.isValidDeviceId(device_id))
    return nullptr;
  if (image == nullptr) {
    printf("[host] FAIL: load_binary without image\n");
    return nullptr;
  }

  size_t n = (size_t)(image->EntriesEnd - image->EntriesBegin);
  if (image->EntriesBegin == nullptr || image->EntriesEnd < image->EntriesBegin ||
      n > MAX_ENTRIES) {
    printf("[host] FAIL: invalid entry table (%zu entries, maximum %u)\n",
           n, MAX_ENTRIES);
    return nullptr;
  }
  if (!check_entry_layout(image->EntriesBegin, n))
    return nullptr;

  // Load the ELF (the first time also starts MAGIA), then look up the kernels
  if (P.load_binary(device_id, image, &binary))
    return nullptr;

  if (binary.handle == loaded_binary.handle) {
    if (image->EntriesBegin == loaded_entries && n == loaded_num_entries)
      return &target_table;
    printf("[host] FAIL: MAGIA ELF already loaded with another entry table\n");
    return nullptr;
  }

  printf("[host] resolving %zu entries:\n", n);
  int missing = 0;
  for (size_t i = 0; i < n; i++)
    if (resolve_entry(P, binary, &image->EntriesBegin[i], &device_entries[i]))
      missing++;
  if (missing)
    return nullptr;

  // Device table, same order as the host entries
  target_table.EntriesBegin = device_entries;
  target_table.EntriesEnd   = device_entries + n;
  loaded_binary = binary;
  loaded_entries = image->EntriesBegin;
  loaded_num_entries = n;
  return &target_table;
}

int32_t __tgt_rtl_deinit_device(int32_t device_id) {

  GenericPluginTy &P = plugin();
  int32_t rc = P.deinit_device(device_id);

  // MAGIA stopped by the last device: the next load starts a new image
  if (!any_device_initialized(P)) {
    loaded_binary.handle = 0;
    loaded_entries = nullptr;
    loaded_num_entries = 0;
  }
  return rc;
}

void *__tgt_rtl_data_alloc(int32_t device_id, int64_t size, void *hst_ptr, int32_t kind) {

  return plugin().data_alloc(device_id, size, hst_ptr, kind);
}

/* LLVM <= 16 signature, without kind: memory allocated as TARGET_ALLOC_DEFAULT */
int32_t __tgt_rtl_data_delete(int32_t device_id, void *tgt_ptr) {

  return plugin().data_delete(device_id, tgt_ptr, TARGET_ALLOC_DEFAULT);
}

int32_t __tgt_rtl_data_submit(int32_t device_id, void *tgt_ptr, void *hst_ptr,
                              int64_t size) {

  return plugin().data_submit(device_id, tgt_ptr, hst_ptr, size);
}

int32_t __tgt_rtl_data_retrieve(int32_t device_id, void *hst_ptr, void *tgt_ptr,
                                int64_t size) {

  return plugin().data_retrieve(device_id, hst_ptr, tgt_ptr, size);
}

int32_t __tgt_rtl_run_target_team_region(int32_t device_id, void *tgt_entry_ptr,
                                         void **tgt_args,
                                         ptrdiff_t *tgt_offsets,
                                         int32_t arg_num, int32_t team_num,
                                         int32_t thread_limit,
                                         uint64_t loop_tripcount) {

  KernelArgsTy kernel_args;

  if (arg_num < 0) {
    printf("[host] FAIL: %" PRId32 " arguments, maximum %" PRIu32 "\n", arg_num,
           GenericKernelTy::MaxArgs);
    return OFFLOAD_FAIL;
  }
  kernel_args.NumArgs = (uint32_t)arg_num;
  kernel_args.Tripcount = loop_tripcount;
  kernel_args.NumTeams[0] = (uint32_t)team_num;
  kernel_args.ThreadLimit[0] = (uint32_t)thread_limit;
  return plugin().launch_kernel(device_id, tgt_entry_ptr, tgt_args, tgt_offsets,
                                &kernel_args);
}

int32_t __tgt_rtl_run_target_region(int32_t device_id, void *tgt_entry_ptr,
                                    void **tgt_args, ptrdiff_t *tgt_offsets,
                                    int32_t arg_num) {

  // use one team and the default number of threads.
  const int32_t team_num = 1;
  const int32_t thread_limit = 0;
  return __tgt_rtl_run_target_team_region(device_id, tgt_entry_ptr, tgt_args,
                                          tgt_offsets, arg_num, team_num,
                                          thread_limit, 0);
}

#ifdef __cplusplus
}
#endif
