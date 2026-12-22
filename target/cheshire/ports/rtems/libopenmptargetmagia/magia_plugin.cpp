/* SPDX-License-Identifier: BSD-2-Clause */

/*
 * magia_plugin: the MAGIA target of the offload plugin, the counterpart of
 * the target part of an LLVM 23 plugin (offload/plugins-nextgen/<target>/
 * src/rtl.cpp) and of the HERO plugin (HERO2 plugins/hero/rtl.cpp).
 * MagiaPluginTy, MagiaDeviceTy and MagiaKernelTy implement the xxxImpl hooks
 * of PluginInterface.h with the libmagiaapi host API and libmagiaelfloader.
 *
 * Built as C++ without exceptions and RTTI (see libopenmptargetmagia.yml),
 * with static objects only: keep it free of the C++ runtime, so that C
 * programs can link it with gcc.
 *
 * Copyright (C) 2026 Chips-IT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "PluginInterface.h"
#include "magia_plugin.h"

#include <rtems/magia/magia_api.h>
#include <rtems/magia_elf_loader.h>   /* ELF symbols, load, fetch */

#include <elf.h>                       /* STT_OBJECT */
#include <inttypes.h>
#include <stdio.h>

using namespace omptarget::plugin;

namespace {

/*
 * As in HERO (HERODEV_SVM 0, HERODEV_MEMCPY 1): two devices on the same MAGIA,
 * MAGIADEV_SHMMEM and MAGIADEV_MEMCPY (omptarget_minimal.h). They differ only
 * in allocate / free / dataSubmitImpl / dataRetrieveImpl; mailboxes, L2 heap,
 * argument buffer, loaded ELF and kernels are shared (MagiaPluginTy): set up
 * by the first device initialized, released (STOP) by the last deinitialized.
 */
constexpr int32_t NumberOfDevices = 2;

/* ELF e_machine of MAGIA (EM_RISCV), as checked by the HERO plugin */
constexpr uint16_t MagiaElfMachine = 243;

/*
 * Argument buffer size (8-byte slots, clang patch 0005). As in HERO
 * (rtl.cpp:41) there is only one, allocated by the first device initialized
 * and reused for every offload: this works because the host waits for DONE
 * before the next region.
 */
constexpr uint32_t ArgBufSlots = GenericKernelTy::MaxArgs;

/*
 * Maximum number of kernels (target regions) of the loaded image. HERO builds
 * the device table with new/std::vector; a static pool keeps the plugin free
 * of the C++ runtime.
 */
constexpr uint32_t MaxKernels = 64;

} // namespace

/*
 * Wait for each mailbox word: without limit, as HERO does. If MAGIA does not
 * start or gets stuck the host waits forever (the QEMU + GVSoC launcher
 * --timeout still ends the run). A finite value in ms (e.g. 30000u) can be
 * set via cxxflags to get a timeout and an error instead.
 */
#ifndef OFL_MBOX_WAIT_MS
#define OFL_MBOX_WAIT_MS OFL_MBOX_WAIT_FOREVER
#endif

// The host stores one host pointer per 8-byte argument slot of the MAGIA
// kernel (void k(ptr args), slots sized by clang patch 0005)
static_assert(sizeof(void *) == sizeof(uint64_t),
              "the MAGIA argument slots hold 64-bit host pointers");

namespace {

struct MagiaPluginTy;

/* Kernel: an OpenMP target region of the MAGIA ELF */
struct MagiaKernelTy : public GenericKernelTy {
  constexpr MagiaKernelTy() = default;

  /*
   * In HERO: satisfy_requested_symbols (rtl.cpp:106); in LLVM 23: the device
   * part of get_function. Looked up in the MAGIA .symtab by exact name, as
   * HERO and libomptarget do, then as OpenMP kernel suffix (the RTEMS host is
   * not built by clang, so the full name may be unknown).
   */
  Error initImpl(GenericDeviceTy &GenericDevice, DeviceImageTy &Img) override;

  /*
   * In HERO: rtl.cpp:457-519. Copies the argument addresses into the argument
   * buffer, sends START, kernel, argbuf, no. of miss handlers, then WAITS for
   * DONE and the 6 words that follow it. Teams, thread limit and trip count
   * are ignored, as in HERO.
   */
  Error launchImpl(GenericDeviceTy &GenericDevice, KernelArgsTy &KernelArgs,
                   KernelLaunchParamsTy LaunchParams) const override;

  uint32_t getDeviceAddress() const { return Address; }

private:
  uint32_t Address = 0;   // MAGIA is a 32-bit device: one mailbox word
};

/* Device: MAGIA seen through one way of handling the mapped data */
struct MagiaDeviceTy : public GenericDeviceTy {
  constexpr MagiaDeviceTy(GenericPluginTy &Plugin, int32_t DeviceId)
      : GenericDeviceTy(Plugin, DeviceId) {}

  Error initImpl(GenericPluginTy &Plugin) override;
  Error deinitImpl() override;
  Expected<DeviceImageTy *> loadBinaryImpl(const void *ImageStart,
                                           size_t ImageSize,
                                           int32_t ImageId) override;
  Expected<GenericKernelTy *> constructKernel(const char *Name) override;
  Expected<void *> getGlobalAddress(DeviceImageTy &Img, const char *Name,
                                    uint64_t Size) override;

  MagiaPluginTy &getMagiaPlugin() const;
};

/*
 * MAGIADEV_SHMMEM: zero copy, the device works on the host buffer itself,
 * which must lie whole in .omp_offloaded_buffer_L2. No fence needed: the L2
 * is never cached, and the START written in the h2a ring after a fence w,w
 * (ringbuf.h) orders the host stores before the kernel.
 */
struct MagiaShmmemDeviceTy : public MagiaDeviceTy {
  constexpr MagiaShmmemDeviceTy(GenericPluginTy &Plugin)
      : MagiaDeviceTy(Plugin, MAGIADEV_SHMMEM) {}

  Expected<void *> allocate(size_t Size, void *HostPtr,
                            TargetAllocTy Kind) override;
  Error free(void *TgtPtr, TargetAllocTy Kind) override;
  Error dataSubmitImpl(void *TgtPtr, const void *HstPtr, int64_t Size) override;
  Error dataRetrieveImpl(void *HstPtr, const void *TgtPtr,
                         int64_t Size) override;
};

/* MAGIADEV_MEMCPY: copies to / from the L2 heap (device(1) in the HERO apps) */
struct MagiaMemcpyDeviceTy : public MagiaDeviceTy {
  constexpr MagiaMemcpyDeviceTy(GenericPluginTy &Plugin)
      : MagiaDeviceTy(Plugin, MAGIADEV_MEMCPY) {}

  Expected<void *> allocate(size_t Size, void *HostPtr,
                            TargetAllocTy Kind) override;
  Error free(void *TgtPtr, TargetAllocTy Kind) override;
  Error dataSubmitImpl(void *TgtPtr, const void *HstPtr, int64_t Size) override;
  Error dataRetrieveImpl(void *HstPtr, const void *TgtPtr,
                         int64_t Size) override;
};

/*
 * Plugin: the devices and the state they share. One MAGIA runs one ELF:
 * the first loadBinaryImpl loads it and raises the fetch enable, a later one
 * (other device) gets the image already running.
 */
struct MagiaPluginTy : public GenericPluginTy {
  constexpr MagiaPluginTy() : Shmmem(*this), Memcpy(*this) {}

  Expected<int32_t> initImpl() override { return NumberOfDevices; }
  Error deinitImpl() override { return Error::success(); }

  GenericDeviceTy *createDevice(int32_t DeviceId) override {
    switch (DeviceId) {
    case MAGIADEV_SHMMEM: return &Shmmem;
    case MAGIADEV_MEMCPY: return &Memcpy;
    default:              return nullptr;
    }
  }

  uint16_t getMagicElfBits() const override { return MagiaElfMachine; }
  const char *getName() const override { return "MAGIA"; }

  bool isKernel(const void *EntryPtr) const override {
    for (uint32_t I = 0; I < NumKernels; I++)
      if (EntryPtr == &Kernels[I])
        return true;
    return false;
  }

  /* Shared state: set up by the first device, released by the last one */
  Error initShared();
  Error deinitShared();
  bool anyDeviceInitialized() const {
    for (int32_t I = 0; I < NumberOfDevices; I++)
      if (is_device_initialized(I))
        return true;
    return false;
  }

  MagiaShmmemDeviceTy Shmmem;
  MagiaMemcpyDeviceTy Memcpy;

  uintptr_t ArgBuf = 0;             // argument buffer in the L2 heap
  bool Started = false;             // the MAGIA fetch enable can be raised once
  DeviceImageTy Image;              // the ELF running on MAGIA
  MagiaKernelTy Kernels[MaxKernels];
  uint32_t NumKernels = 0;
};

// Constant initialization (no global constructor): the samples are C
MagiaPluginTy MagiaPlugin;

MagiaPluginTy &MagiaDeviceTy::getMagiaPlugin() const {
  return static_cast<MagiaPluginTy &>(Plugin);
}

const char *allocKindName(TargetAllocTy Kind) {
  switch (Kind) {
  case TARGET_ALLOC_DEVICE:  return "DEVICE";
  case TARGET_ALLOC_HOST:    return "HOST";
  case TARGET_ALLOC_SHARED:  return "SHARED";
  case TARGET_ALLOC_DEFAULT: return "DEFAULT";
  default:                   return "unknown";
  }
}

} // namespace

/* ---- MagiaPluginTy ------------------------------------------------------- */

Error MagiaPluginTy::initShared() {
  // In HERO: init_hero_device() once, guarded by "initialized"
  magia_dev_init();
  ArgBuf = ::data_alloc(ArgBufSlots * sizeof(uint64_t));   // libmagiaapi, not GenericPluginTy::data_alloc
  if (ArgBuf == 0)
    return error("no L2 heap for the argument buffer");
  return Error::success();
}

Error MagiaPluginTy::deinitShared() {
  ArgBuf = 0;
  Started = false;
  Image = DeviceImageTy();
  NumKernels = 0;
  return magia_dev_stop(OFL_MBOX_WAIT_MS) == 0 ? Error::success()
                                               : Error::failure();
}

/* ---- MagiaDeviceTy ------------------------------------------------------- */

Error MagiaDeviceTy::initImpl(GenericPluginTy &P) {
  (void)P;
  MagiaPluginTy &MP = getMagiaPlugin();
  // This device is not marked initialized yet: are we the first one?
  if (!MP.anyDeviceInitialized())
    return MP.initShared();
  return Error::success();
}

Error MagiaDeviceTy::deinitImpl() {
  MagiaPluginTy &MP = getMagiaPlugin();
  // This device is already marked not initialized: are we the last one?
  if (MP.anyDeviceInitialized())   // MAGIA still used by the other device
    return Error::success();
  return MP.deinitShared();
}

Expected<DeviceImageTy *> MagiaDeviceTy::loadBinaryImpl(const void *ImageStart,
                                                        size_t ImageSize,
                                                        int32_t ImageId) {
  MagiaPluginTy &MP = getMagiaPlugin();
  const uint8_t *Elf = (const uint8_t *)ImageStart;
  elf_info_t Info = {};

  // One MAGIA, one ELF: the second device gets the image already running
  if (MP.Started) {
    if (MP.Image.getStart() == ImageStart && MP.Image.getSize() == ImageSize) {
      printf("[host] device %" PRId32 ": MAGIA ELF already loaded\n", DeviceId);
      return &MP.Image;
    }
    return error("MAGIA already running another image");
  }

  printf("[host] OpenMP kernels in the MAGIA .symtab:\n");
  if (magia_elf_foreach_symbol(Elf, ImageSize, print_omp_kernel, nullptr) < 0)
    // In HERO: "Symbols section not found" -> return false
    return error("no .symtab (MAGIA ELF stripped?)");

  // In HERO: map_to_mem + hero_dev_exe_start.
  // load_elf_from_memory() calls rtems_panic() on a malformed image.
  load_elf_from_memory(Elf, ImageSize, &Info);
  set_entry_point_and_enable_fetch(&Info);
  MP.Started = true;
  MP.Image.assign(ImageId, *this, ImageStart, ImageSize);
  return &MP.Image;
}

Expected<GenericKernelTy *> MagiaDeviceTy::constructKernel(const char *Name) {
  MagiaPluginTy &MP = getMagiaPlugin();
  if (MP.NumKernels >= MaxKernels)
    return error("kernel %s: more than %" PRIu32 " kernels", Name, MaxKernels);
  return &MP.Kernels[MP.NumKernels++];
}

/*
 * A declare target global of the MAGIA ELF, by exact name: the device data
 * section is in the L2 (also for the "l1_" buffers of the HERO apps), so its
 * address is what the host maps the host copy to. The ELF initializes it:
 * nothing is copied at load, as upstream.
 */
Expected<void *> MagiaDeviceTy::getGlobalAddress(DeviceImageTy &Img,
                                                 const char *Name,
                                                 uint64_t Size) {
  const uint8_t *Elf = (const uint8_t *)Img.getStart();
  magia_elf_sym_t Sym;

  if (magia_elf_find_symbol(Elf, Img.getSize(), Name, &Sym) != 0 ||
      Sym.type != STT_OBJECT)
    return error("global %s not found in the MAGIA ELF", Name);
  if (Sym.size != Size)
    return error("global %s: %" PRIu64 " bytes in the MAGIA ELF, %" PRIu64
                 " on the host", Name, Sym.size, Size);
  if (Sym.value < MAGIA_L2_START || Sym.value + Size - 1 > MAGIA_L2_END)
    return error("global %s at 0x%08" PRIx64 " is not in the MAGIA L2", Name,
                 Sym.value);
  printf("[host]   %s -> 0x%08" PRIx64 " (%" PRIu64 " bytes)\n", Name,
         Sym.value, Size);
  return (void *)(uintptr_t)Sym.value;
}

/* ---- MagiaShmmemDeviceTy ------------------------------------------------- */

/*
 * kind coherence check (HERO accepts only TARGET_ALLOC_DEFAULT):
 *   MAGIADEV_SHMMEM  DEFAULT or SHARED: memory seen by host and device
 *   MAGIADEV_MEMCPY  DEFAULT or DEVICE: device memory (L2 heap)
 *
 * SHMMEM is zero copy where it can be: a host buffer that lies whole in
 * .omp_offloaded_buffer_L2 is used in place (target pointer = host pointer,
 * as in HERO with SVM). Any other buffer, which MAGIA cannot see (e.g. a
 * mapped scalar on the host stack, or private / firstprivate copies made by
 * libomptarget), gets a copy in the L2 heap, as on MEMCPY; omp_target_alloc
 * (no host buffer) also allocates in the L2 heap, which host and device both
 * see. The two areas do not overlap (offload_layout.h): magia_is_shared()
 * tells which one a target pointer belongs to.
 */
Expected<void *> MagiaShmmemDeviceTy::allocate(size_t Size, void *HostPtr,
                                               TargetAllocTy Kind) {
  if (Kind != TARGET_ALLOC_DEFAULT && Kind != TARGET_ALLOC_SHARED)
    return error("SHMMEM: kind %d (%s) not supported", (int)Kind,
                 allocKindName(Kind));
  if (HostPtr != nullptr && magia_is_shared(HostPtr, (uint64_t)Size))
    return HostPtr;   // in place
  void *Ptr = (void *)data_alloc((uint32_t)Size);
  if (Ptr == nullptr)   // heap exhausted: no message, as on MEMCPY
    return Error::failure();
  return Ptr;
}

Error MagiaShmmemDeviceTy::free(void *TgtPtr, TargetAllocTy Kind) {
  (void)Kind;
  if (magia_is_shared(TgtPtr, 0))
    return Error::success();   // in place: nothing was allocated
  return data_free((uintptr_t)TgtPtr) == 0 ? Error::success()
                                           : Error::failure();
}

/*
 * submit / retrieve get the pointer returned by allocate: the host buffer
 * itself (in place, no copy) or an L2 heap copy (copied as on MEMCPY).
 */
static Error checkShmmemInPlace(const void *HstPtr, int64_t Size) {
  if (magia_is_shared(HstPtr, (uint64_t)Size))
    return Error::success();
  return error("SHMMEM: host %p (%" PRId64 " bytes) used as target buffer, "
               "not in .omp_offloaded_buffer_L2", HstPtr, Size);
}

Error MagiaShmmemDeviceTy::dataSubmitImpl(void *TgtPtr, const void *HstPtr,
                                          int64_t Size) {
  if (TgtPtr == HstPtr)
    return checkShmmemInPlace(HstPtr, Size);   // the device reads HstPtr
  data_submit((uintptr_t)TgtPtr, HstPtr, (uint32_t)Size);
  return Error::success();
}

Error MagiaShmmemDeviceTy::dataRetrieveImpl(void *HstPtr, const void *TgtPtr,
                                            int64_t Size) {
  if (TgtPtr == HstPtr)
    return checkShmmemInPlace(HstPtr, Size);   // the device wrote HstPtr
  data_retrieve(HstPtr, (uintptr_t)TgtPtr, (uint32_t)Size);
  return Error::success();
}

/* ---- MagiaMemcpyDeviceTy ------------------------------------------------- */

Expected<void *> MagiaMemcpyDeviceTy::allocate(size_t Size, void *HostPtr,
                                               TargetAllocTy Kind) {
  (void)HostPtr;
  if (Kind != TARGET_ALLOC_DEFAULT && Kind != TARGET_ALLOC_DEVICE)
    return error("MEMCPY: kind %d (%s) not supported", (int)Kind,
                 allocKindName(Kind));
  void *Ptr = (void *)data_alloc((uint32_t)Size);
  if (Ptr == nullptr)   // heap exhausted: no message, as before
    return Error::failure();
  return Ptr;
}

Error MagiaMemcpyDeviceTy::free(void *TgtPtr, TargetAllocTy Kind) {
  (void)Kind;
  return data_free((uintptr_t)TgtPtr) == 0 ? Error::success()
                                           : Error::failure();
}

Error MagiaMemcpyDeviceTy::dataSubmitImpl(void *TgtPtr, const void *HstPtr,
                                          int64_t Size) {
  data_submit((uintptr_t)TgtPtr, HstPtr, (uint32_t)Size);
  return Error::success();
}

Error MagiaMemcpyDeviceTy::dataRetrieveImpl(void *HstPtr, const void *TgtPtr,
                                            int64_t Size) {
  data_retrieve(HstPtr, (uintptr_t)TgtPtr, (uint32_t)Size);
  return Error::success();
}

/* ---- MagiaKernelTy ------------------------------------------------------- */

Error MagiaKernelTy::initImpl(GenericDeviceTy &GenericDevice,
                              DeviceImageTy &Img) {
  (void)GenericDevice;
  const uint8_t *Elf = (const uint8_t *)Img.getStart();
  magia_elf_sym_t Sym;

  if (magia_elf_find_symbol(Elf, Img.getSize(), Name, &Sym) != 0 &&
      magia_elf_find_omp_kernel(Elf, Img.getSize(), Name, &Sym) != 0)
    return error("entry %s not found (or ambiguous) in the MAGIA ELF", Name);
  // Inside the L2: its address is a mailbox word
  if (Sym.value < MAGIA_L2_START || Sym.value > MAGIA_L2_END)
    return error("entry %s at 0x%08" PRIx64 " is not a MAGIA kernel", Name,
                 Sym.value);
  Address = (uint32_t)Sym.value;
  printf("[host]   %s -> 0x%08" PRIx64 " %s\n", Name, Sym.value, Sym.name);
  return Error::success();
}

Error MagiaKernelTy::launchImpl(GenericDeviceTy &GenericDevice,
                                KernelArgsTy &KernelArgs,
                                KernelLaunchParamsTy LaunchParams) const {
  MagiaPluginTy &MP = static_cast<MagiaDeviceTy &>(GenericDevice).getMagiaPlugin();
  uint32_t Done[MBOX_DONE_WORDS];

  (void)KernelArgs;
  if (!MP.Started)
    return error("device %" PRId32 ": ELF not loaded",
                 GenericDevice.getDeviceId());
  if (LaunchParams.Size > ArgBufSlots * sizeof(uint64_t))
    return error("%zu bytes of arguments, maximum %zu", LaunchParams.Size,
                 (size_t)(ArgBufSlots * sizeof(uint64_t)));

  // One 8-byte slot per argument: the MAGIA reads the argument addresses
  // from the L2, whatever the device
  data_submit(MP.ArgBuf, LaunchParams.Data, (uint32_t)LaunchParams.Size);

  if (host_mbox_write(MBOX_DEVICE_START, OFL_MBOX_WAIT_MS) ||
      host_mbox_write(Address, OFL_MBOX_WAIT_MS) ||                 // wrapper address
      host_mbox_write((uint32_t)MP.ArgBuf, OFL_MBOX_WAIT_MS) ||     // argument buffer address
      host_mbox_write(0, OFL_MBOX_WAIT_MS))                         // no. of miss handlers (unused)
    return Error::failure();

  // HERO discards words other than DONE only for MBOX_DEVICE_PRINT, which the
  // MAGIA device does not use: any other word is a protocol error.
  if (host_mbox_read(&Done[0], OFL_MBOX_WAIT_MS))
    return Error::failure();
  if (Done[0] != MBOX_DEVICE_DONE)
    return error("expected DONE (0x%02x), read 0x%08" PRIx32, MBOX_DEVICE_DONE,
                 Done[0]);
  for (uint32_t I = 1; I < MBOX_DONE_WORDS; I++)   // cycles, dma + 4 counters
    if (host_mbox_read(&Done[I], OFL_MBOX_WAIT_MS))
      return error("incomplete DONE");

  // Data written by the kernel is read only after DONE has been seen
  __asm__ volatile("fence r,r" ::: "memory");
  printf("[host] region 0x%08" PRIx32 " DONE, kernel cycles = %" PRIu32 "\n",
         Address, Done[1]);
  return Error::success();
}

/* ---- Entry point -------------------------------------------------------- */

GenericPluginTy &omptarget::plugin::magiaPlugin() { return MagiaPlugin; }
