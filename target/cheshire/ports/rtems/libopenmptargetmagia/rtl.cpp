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
 * Each __tgt_rtl_* function wraps the libmagiaapi host API. The interface is
 * the LLVM <= 16 C one, the offload entries have the LLVM 23 layout
 * (omptarget_minimal.h).
 *
 * Built as C++ without exceptions and RTTI (see libopenmptargetmagia.yml):
 * keep it free of the C++ runtime, so that C programs can link it with gcc.
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <rtems/magia/omptarget_minimal.h>
#include <rtems/magia/magia_api.h>
#include <rtems/magia_elf_loader.h>   /* ELF check, symbols, load, fetch */

#include <inttypes.h>
#include <stdio.h>

/*
 * As in HERO (HERODEV_SVM 0, HERODEV_MEMCPY 1): two devices on the same MAGIA,
 * MAGIADEV_SHMMEM and MAGIADEV_MEMCPY (omptarget_minimal.h). They differ only
 * in data_alloc / delete / submit / retrieve; mailboxes, L2 heap, argument
 * buffer and loaded ELF are shared: set up by the first init_device, released
 * (STOP) by the last deinit_device.
 */
#define NUMBER_OF_DEVICES (2)

/* ELF e_machine of MAGIA (EM_RISCV), as checked by the HERO plugin */
#define MAGIA_ELF_MACHINE (243)

/*
 * Argument buffer size (words). As in HERO (rtl.cpp:41) there is only one,
 * dev_arg_buf, allocated by __tgt_rtl_init_device and reused for every
 * offload: this works because the host waits for DONE before the next region.
 */
#define ARG_BUF_SIZE 16u

/*
 * Wait for each mailbox word: without limit, as HERO does. If MAGIA does not
 * start or gets stuck the host waits forever (the QEMU + GVSoC launcher
 * --timeout still ends the run). A finite value in ms (e.g. 30000u) can be
 * set via cxxflags to get a timeout and an error instead.
 */
#ifndef OFL_MBOX_WAIT_MS
#define OFL_MBOX_WAIT_MS OFL_MBOX_WAIT_FOREVER
#endif

/*
 * Maximum number of entries (target regions) of the loaded image. HERO builds
 * the device table with new/std::vector; a static one keeps rtl.cpp free of
 * the C++ runtime.
 */
#define MAX_ENTRIES 64u

// Argument buffer in the L2 heap, used by both devices: MAGIA reads the
// argument addresses from the L2, whatever the device
static uintptr_t dev_arg_buf;

static __tgt_offload_entry device_entries[MAX_ENTRIES];
static __tgt_target_table  target_table;
static bool magia_started;   // the MAGIA fetch enable can be raised only once
static const void *loaded_image;   // ImageStart of the ELF running on MAGIA
static size_t loaded_entries;      // and its number of entries

static bool device_initialized[NUMBER_OF_DEVICES];

static bool valid_device(int32_t device_id)
{
  if (device_id >= 0 && device_id < NUMBER_OF_DEVICES)
    return true;
  printf("[host] FAIL: invalid device id %" PRId32 "\n", device_id);
  return false;
}

static bool any_device_initialized(void)
{
  for (int32_t i = 0; i < NUMBER_OF_DEVICES; i++)
    if (device_initialized[i])
      return true;
  return false;
}

/*
 * MAGIADEV_SHMMEM: the device works on the host buffer itself, which must lie
 * whole in .omp_offloaded_buffer_L2. Used by submit / retrieve, where
 * libomptarget passes the pointer returned by data_alloc (hst_ptr itself).
 * No fence needed: the L2 is never cached, and the START written in the h2a
 * ring after a fence w,w (ringbuf.h) orders the host stores before the kernel.
 */
static bool shmmem_buffer_ok(const void *tgt_ptr, const void *hst_ptr, int64_t size)
{
  if (tgt_ptr == hst_ptr && magia_is_shared(hst_ptr, (uint64_t)size))
    return true;
  printf("[host] FAIL: SHMMEM: host %p / target %p (%" PRId64 " bytes) "
         "not the same buffer in .omp_offloaded_buffer_L2\n",
         hst_ptr, tgt_ptr, size);
  return false;
}

// Sizes come as int64_t from libomptarget, libmagiaapi works with uint32_t
static bool valid_size(int64_t size)
{
  if (size >= 0 && size <= (int64_t)UINT32_MAX)
    return true;
  printf("[host] FAIL: invalid size %" PRId64 "\n", size);
  return false;
}

/*
 * In HERO: satisfy_requested_symbols (rtl.cpp:106); in LLVM 23: the
 * translation table loop of PluginManager.cpp (get_function for a kernel).
 * The entry must have the LLVM 23 layout (Reserved 0, Version 1). An entry of
 * another Kind is copied unchanged, as libomptarget ignores it. An OpenMP
 * entry is looked up in the MAGIA .symtab by exact name, as HERO and
 * libomptarget do, then as OpenMP kernel suffix (the RTEMS host is not built
 * by clang, so the full name may be unknown). Fills dev with the host entry
 * and the device address.
 */
static int resolve_entry(const uint8_t *elf, size_t size,
                         const __tgt_offload_entry *host, __tgt_offload_entry *dev)
{
  magia_elf_sym_t sym;

  if (host->Reserved != 0 || host->Version != OMP_OFFLOAD_ENTRY_VERSION) {
    printf("[host] FAIL: entry not in the LLVM 23 layout (reserved 0x%016" PRIx64
           ", version %u)\n", host->Reserved, (unsigned)host->Version);
    return -1;
  }
  if (host->Kind != OFK_OpenMP) {
    *dev = *host;
    return 0;
  }
  if (host->Address == nullptr || host->SymbolName == nullptr) {
    printf("[host] FAIL: invalid host entry\n");
    return -1;
  }
  if (magia_elf_find_symbol(elf, size, host->SymbolName, &sym) != 0 &&
      magia_elf_find_omp_kernel(elf, size, host->SymbolName, &sym) != 0) {
    printf("[host] FAIL: entry %s not found (or ambiguous) in the MAGIA ELF\n",
           host->SymbolName);
    return -1;
  }
  // Only kernels (Size 0), inside the L2: their address is a mailbox word.
  // Globals (declare target, Size != 0) are not supported yet.
  if (host->Size != 0 || sym.value < MAGIA_L2_START || sym.value > MAGIA_L2_END) {
    printf("[host] FAIL: entry %s at 0x%08" PRIx64 " is not a MAGIA kernel\n",
           host->SymbolName, sym.value);
    return -1;
  }
  *dev = *host;
  dev->Address = (void *)(uintptr_t)sym.value;
  printf("[host]   %s -> 0x%08" PRIx64 " %s\n", host->SymbolName, sym.value, sym.name);
  return 0;
}

#ifdef __cplusplus
extern "C" {
#endif

int32_t __tgt_rtl_is_valid_binary(__tgt_device_image *image) {

  uintptr_t start, end;

  if (image == nullptr)
    return 0;
  start = (uintptr_t)image->ImageStart;
  end   = (uintptr_t)image->ImageEnd;
  if (start == 0 || end <= start)
    return 0;

  return magia_elf_check_machine((const uint8_t *)start, (size_t)(end - start),
                                 MAGIA_ELF_MACHINE);
}

int32_t __tgt_rtl_number_of_devices(void) {

  return NUMBER_OF_DEVICES;
}

int32_t __tgt_rtl_init_device(int32_t device_id) {

  if (!valid_device(device_id))
    return OFFLOAD_FAIL;
  if (device_initialized[device_id])   // nothing more to do
    return OFFLOAD_SUCCESS;

  // In HERO: init_hero_device() once, guarded by "initialized"
  if (!any_device_initialized()) {
    magia_dev_init();
    dev_arg_buf = data_alloc(ARG_BUF_SIZE * sizeof(uint64_t));
    if (dev_arg_buf == 0)
      return OFFLOAD_FAIL;
  }

  device_initialized[device_id] = true;
  return OFFLOAD_SUCCESS;
}

__tgt_target_table *__tgt_rtl_load_binary(int32_t device_id,
                                          __tgt_device_image *image) {

  elf_info_t info = {};

  if (!valid_device(device_id))
    return nullptr;
  if (!__tgt_rtl_is_valid_binary(image)) {
    printf("[host] FAIL: the image is not a RISC-V ELF\n");
    return nullptr;
  }
  if (!device_initialized[device_id]) {   // contract: mailboxes BEFORE the fetch enable
    printf("[host] FAIL: load_binary before init_device\n");
    return nullptr;
  }

  const uint8_t *elf = (const uint8_t *)image->ImageStart;
  size_t size = (size_t)((uintptr_t)image->ImageEnd - (uintptr_t)image->ImageStart);
  size_t n = (size_t)(image->EntriesEnd - image->EntriesBegin);

  if (image->EntriesBegin == nullptr || image->EntriesEnd < image->EntriesBegin ||
      n > MAX_ENTRIES) {
    printf("[host] FAIL: invalid entry table (%zu entries, maximum %u)\n",
           n, MAX_ENTRIES);
    return nullptr;
  }

  // One MAGIA, one ELF: libomptarget loads the image once per device, the
  // second device gets the table of the ELF already running
  if (magia_started) {
    if (image->ImageStart == loaded_image && n == loaded_entries) {
      printf("[host] device %" PRId32 ": MAGIA ELF already loaded\n", device_id);
      return &target_table;
    }
    printf("[host] FAIL: MAGIA already running another image\n");
    return nullptr;
  }

  // 1. Resolve everything first: all or nothing, MAGIA not touched yet.
  //    Every entry is looked up, so that every missing one gets reported.
  printf("[host] OpenMP kernels in the MAGIA .symtab:\n");
  if (magia_elf_foreach_symbol(elf, size, print_omp_kernel, nullptr) < 0) {
    // In HERO: "Symbols section not found" -> return false
    printf("[host] FAIL: no .symtab (MAGIA ELF stripped?)\n");
    return nullptr;
  }
  printf("[host] resolving %zu entries:\n", n);
  int missing = 0;
  for (size_t i = 0; i < n; i++)
    if (resolve_entry(elf, size, &image->EntriesBegin[i], &device_entries[i]))
      missing++;
  if (missing)
    return nullptr;

  // 2. Load and start. In HERO: map_to_mem + hero_dev_exe_start.
  //    load_elf_from_memory() calls rtems_panic() on a malformed image.
  load_elf_from_memory(elf, size, &info);
  set_entry_point_and_enable_fetch(&info);
  magia_started = true;
  loaded_image = image->ImageStart;
  loaded_entries = n;

  // 3. Device table, same order as the host entries
  target_table.EntriesBegin = device_entries;
  target_table.EntriesEnd   = device_entries + n;
  return &target_table;
}

int32_t __tgt_rtl_deinit_device(int32_t device_id) {

  if (!valid_device(device_id))
    return OFFLOAD_FAIL;
  if (!device_initialized[device_id]) {
    printf("[host] FAIL: deinit of device %" PRId32 " not initialized\n", device_id);
    return OFFLOAD_FAIL;
  }

  device_initialized[device_id] = false;
  if (any_device_initialized())   // MAGIA still used by the other device
    return OFFLOAD_SUCCESS;

  dev_arg_buf = 0;
  magia_started = false;
  loaded_image = nullptr;
  loaded_entries = 0;
  return magia_dev_stop(OFL_MBOX_WAIT_MS) == 0 ? OFFLOAD_SUCCESS : OFFLOAD_FAIL;
}

static const char *alloc_kind_name(int32_t kind)
{
  switch (kind) {
  case TARGET_ALLOC_DEVICE:  return "DEVICE";
  case TARGET_ALLOC_HOST:    return "HOST";
  case TARGET_ALLOC_SHARED:  return "SHARED";
  case TARGET_ALLOC_DEFAULT: return "DEFAULT";
  default:                   return "unknown";
  }
}

/*
 * kind coherence check (HERO accepts only TARGET_ALLOC_DEFAULT):
 *   MAGIADEV_SHMMEM  DEFAULT or SHARED: memory seen by host and device
 *   MAGIADEV_MEMCPY  DEFAULT or DEVICE: device memory (L2 heap)
 * Note: private / firstprivate arguments also come as DEFAULT; on SHMMEM a
 * private buffer would alias the host one, and the firstprivate buffer of
 * libomptarget is outside .omp_offloaded_buffer_L2: not usable on SHMMEM.
 */
void *__tgt_rtl_data_alloc(int32_t device_id, int64_t size, void *hst_ptr, int32_t kind) {

  if (!valid_device(device_id) || !valid_size(size))
    return nullptr;

  if (device_id == MAGIADEV_SHMMEM) {
    if (kind != TARGET_ALLOC_DEFAULT && kind != TARGET_ALLOC_SHARED) {
      printf("[host] FAIL: SHMMEM: kind %" PRId32 " (%s) not supported\n",
             kind, alloc_kind_name(kind));
      return nullptr;
    }
    // In HERO (SVM): ptr = hst_ptr. Here only if the device can see it.
    // hst_ptr == nullptr (omp_target_alloc, llvm_omp_target_alloc_shared)
    // would need an allocation: not supported yet.
    if (hst_ptr == nullptr || !magia_is_shared(hst_ptr, (uint64_t)size)) {
      if (kind == TARGET_ALLOC_SHARED)
        printf("[host] SHMMEM: kind SHARED without valid host buffer "
               "(llvm_omp_target_alloc_shared) not supported yet\n");
      else
        printf("[host] SHMMEM: refused host buffer %p (%" PRId64 " bytes), not "
               "in .omp_offloaded_buffer_L2\n", hst_ptr, size);
      return nullptr;
    }
    return hst_ptr;
  }

  if (kind != TARGET_ALLOC_DEFAULT && kind != TARGET_ALLOC_DEVICE) {
    printf("[host] FAIL: MEMCPY: kind %" PRId32 " (%s) not supported\n",
           kind, alloc_kind_name(kind));
    return nullptr;
  }

  return (void *)data_alloc((uint32_t)size);   // 0 (heap exhausted) -> nullptr
}

int32_t __tgt_rtl_data_delete(int32_t device_id, void *tgt_ptr) {

  if (!valid_device(device_id))
    return OFFLOAD_FAIL;

  if (device_id == MAGIADEV_SHMMEM) {
    // nothing was allocated: tgt_ptr is the host buffer
    if (!magia_is_shared(tgt_ptr, 0)) {
      printf("[host] FAIL: SHMMEM: delete of %p, not in "
             ".omp_offloaded_buffer_L2\n", tgt_ptr);
      return OFFLOAD_FAIL;
    }
    return OFFLOAD_SUCCESS;
  }

  return data_free((uintptr_t)tgt_ptr) == 0 ? OFFLOAD_SUCCESS : OFFLOAD_FAIL;
}

int32_t __tgt_rtl_data_submit(int32_t device_id, void *tgt_ptr, void *hst_ptr,
                              int64_t size) {

  if (!valid_device(device_id) || !valid_size(size))
    return OFFLOAD_FAIL;

  if (device_id == MAGIADEV_SHMMEM)   // no copy: the device reads hst_ptr
    return shmmem_buffer_ok(tgt_ptr, hst_ptr, size) ? OFFLOAD_SUCCESS : OFFLOAD_FAIL;

  data_submit((uintptr_t)tgt_ptr, hst_ptr, (uint32_t)size);
  return OFFLOAD_SUCCESS;
}

int32_t __tgt_rtl_data_retrieve(int32_t device_id, void *hst_ptr, void *tgt_ptr,
                                int64_t size) {

  if (!valid_device(device_id) || !valid_size(size))
    return OFFLOAD_FAIL;

  if (device_id == MAGIADEV_SHMMEM)   // no copy: the device wrote hst_ptr
    return shmmem_buffer_ok(tgt_ptr, hst_ptr, size) ? OFFLOAD_SUCCESS : OFFLOAD_FAIL;

  data_retrieve(hst_ptr, (uintptr_t)tgt_ptr, (uint32_t)size);
  return OFFLOAD_SUCCESS;
}

/*
 * In HERO: rtl.cpp:457-519. Copies the argument addresses into dev_arg_buf,
 * sends START, kernel, argbuf, no. of miss handlers, then WAITS for DONE and
 * the 6 words that follow it. team_num, thread_limit and loop_tripcount are
 * ignored, as in HERO.
 */
int32_t __tgt_rtl_run_target_team_region(int32_t device_id, void *tgt_entry_ptr,
                                         void **tgt_args,
                                         ptrdiff_t *tgt_offsets,
                                         int32_t arg_num, int32_t team_num,
                                         int32_t thread_limit,
                                         uint64_t loop_tripcount) {

  uint64_t args[ARG_BUF_SIZE];
  uint32_t done[MBOX_DONE_WORDS];
  // MAGIA is a 32-bit device: its addresses fit in one mailbox word
  uint32_t kernel = (uint32_t)(uintptr_t)tgt_entry_ptr;

  (void)team_num;
  (void)thread_limit;
  (void)loop_tripcount;

  if (!valid_device(device_id))
    return OFFLOAD_FAIL;
  if (!device_initialized[device_id] || !magia_started) {
    printf("[host] FAIL: device %" PRId32 " not initialized or ELF not loaded\n",
           device_id);
    return OFFLOAD_FAIL;
  }
  if (arg_num < 0 || (uint32_t)arg_num > ARG_BUF_SIZE) {
    printf("[host] FAIL: %" PRId32 " arguments, maximum %u\n", arg_num, ARG_BUF_SIZE);
    return OFFLOAD_FAIL;
  }

  // As in HERO: the device address of each argument is base + offset
  for (int32_t i = 0; i < arg_num; i++)
    args[i] = (uint64_t)((uintptr_t)tgt_args[i] + tgt_offsets[i]);
  data_submit(dev_arg_buf, args, (uint32_t)arg_num * sizeof(uint64_t));

  if (host_mbox_write(MBOX_DEVICE_START, OFL_MBOX_WAIT_MS) ||
      host_mbox_write(kernel, OFL_MBOX_WAIT_MS) ||                  // wrapper address
      host_mbox_write((uint32_t)dev_arg_buf, OFL_MBOX_WAIT_MS) ||   // argument buffer address
      host_mbox_write(0, OFL_MBOX_WAIT_MS))                         // no. of miss handlers (unused)
    return OFFLOAD_FAIL;

  // HERO discards words other than DONE only for MBOX_DEVICE_PRINT, which the
  // MAGIA device does not use: any other word is a protocol error.
  if (host_mbox_read(&done[0], OFL_MBOX_WAIT_MS))
    return OFFLOAD_FAIL;
  if (done[0] != MBOX_DEVICE_DONE) {
    printf("[host] FAIL: expected DONE (0x%02x), read 0x%08" PRIx32 "\n",
           MBOX_DEVICE_DONE, done[0]);
    return OFFLOAD_FAIL;
  }
  for (uint32_t i = 1; i < MBOX_DONE_WORDS; i++) {      // cycles, dma + 4 counters
    if (host_mbox_read(&done[i], OFL_MBOX_WAIT_MS)) {
      printf("[host] FAIL: incomplete DONE\n");
      return OFFLOAD_FAIL;
    }
  }
  // Data written by the kernel is read only after DONE has been seen
  __asm__ volatile("fence r,r" ::: "memory");
  printf("[host] region 0x%08" PRIx32 " DONE, kernel cycles = %" PRIu32 "\n",
         kernel, done[1]);
  return OFFLOAD_SUCCESS;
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
