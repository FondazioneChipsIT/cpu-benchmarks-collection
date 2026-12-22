/* SPDX-License-Identifier: BSD-2-Clause */

/*
 * PluginInterface: generic part of the offload plugin, as in LLVM 23
 * (offload/plugins-nextgen/common/src/PluginInterface.cpp): argument checks
 * and bookkeeping shared by every target; the target work is done by the
 * xxxImpl hooks of magia_plugin.cpp. See PluginInterface.h.
 *
 * Copyright (C) 2026 Chips-IT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "PluginInterface.h"

#include <rtems/magia_elf_loader.h>   /* magia_elf_check_machine */

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

using namespace omptarget::plugin;

/*
 * One printf of the whole line: the RTEMS samples link with
 * --wrap=printf/puts/putchar (testsuites/samples/grp.yml), so printf goes
 * straight to the console (rtems_test_printer, printk) while vprintf
 * writes to the line buffer of the newlib stdout. Mixing the two prints
 * the message out of order, and loses it at exit(): rtems_libio_exit
 * (atexit) closes fd 1 before newlib flushes stdout.
 */
Error omptarget::plugin::error(const char *Format, ...) {
  char Msg[160];
  va_list Args;

  va_start(Args, Format);
  vsnprintf(Msg, sizeof(Msg), Format, Args);
  va_end(Args);
  printf("[host] FAIL: %s\n", Msg);
  return Error::failure();
}

/*
 * The vtables of the abstract classes refer to __cxa_pure_virtual, which
 * comes from the C++ runtime: not linked by the C samples (gcc). Weak, so
 * that a C++ program keeps the one of its runtime.
 */
extern "C" __attribute__((weak)) void __cxa_pure_virtual(void) {
  printf("[host] FAIL: pure virtual call in the offload plugin\n");
  abort();
}

/* Sizes come as int64_t from libomptarget, libmagiaapi works with uint32_t */
static Error checkSize(int64_t Size) {
  if (Size >= 0 && Size <= (int64_t)UINT32_MAX)
    return Error::success();
  return error("invalid size %" PRId64, Size);
}

/* ---- GenericKernelTy ---------------------------------------------------- */

Error GenericKernelTy::init(GenericDeviceTy &GenericDevice, DeviceImageTy &Img,
                            const char *KernelName) {
  Name = KernelName;
  Image = &Img;
  return initImpl(GenericDevice, Img);
}

Error GenericKernelTy::launch(GenericDeviceTy &GenericDevice, void **ArgPtrs,
                              ptrdiff_t *ArgOffsets,
                              KernelArgsTy &KernelArgs) const {
  void *Ptrs[MaxArgs];
  KernelLaunchParamsTy LaunchParams;

  if (KernelArgs.NumArgs > MaxArgs)
    return error("%" PRIu32 " arguments, maximum %" PRIu32, KernelArgs.NumArgs,
                 MaxArgs);
  if (KernelArgs.NumArgs > 0 && (ArgPtrs == nullptr || ArgOffsets == nullptr))
    return error("%" PRIu32 " arguments without argument arrays",
                 KernelArgs.NumArgs);

  // As in LLVM 23 (prepareArgs) and HERO: the device address of each
  // argument is base + offset. Integer arithmetic: the base may be a device
  // address that is not a valid host pointer.
  for (uint32_t I = 0; I < KernelArgs.NumArgs; I++)
    Ptrs[I] = (void *)((uintptr_t)ArgPtrs[I] + (uintptr_t)ArgOffsets[I]);

  LaunchParams.Size = KernelArgs.NumArgs * sizeof(void *);
  LaunchParams.Data = Ptrs;
  LaunchParams.Ptrs = Ptrs;
  return launchImpl(GenericDevice, KernelArgs, LaunchParams);
}

/* ---- GenericDeviceTy ---------------------------------------------------- */

Error GenericDeviceTy::init(GenericPluginTy &P) {
  if (Initialized)   // nothing more to do
    return Error::success();
  if (auto Err = initImpl(P))
    return Err;
  Initialized = true;
  return Error::success();
}

Error GenericDeviceTy::deinit(GenericPluginTy &P) {
  (void)P;
  if (!Initialized)
    return error("deinit of device %" PRId32 " not initialized", DeviceId);
  Initialized = false;
  NumLoadedImages = 0;
  return deinitImpl();
}

Expected<DeviceImageTy *>
GenericDeviceTy::loadBinary(GenericPluginTy &P,
                            const __tgt_device_image *TgtImage) {
  if (!P.checkELFImage(TgtImage->ImageStart,
                       (size_t)((uintptr_t)TgtImage->ImageEnd -
                                (uintptr_t)TgtImage->ImageStart)))
    return error("the image is not a %s ELF", P.getName());
  if (!Initialized)
    return error("load_binary before init_device");

  // Use the next available id: the number of images already loaded
  auto ImageOrErr = loadBinaryImpl(
      TgtImage->ImageStart,
      (size_t)((uintptr_t)TgtImage->ImageEnd - (uintptr_t)TgtImage->ImageStart),
      NumLoadedImages);
  if (!ImageOrErr)
    return ImageOrErr.takeError();
  NumLoadedImages++;
  return *ImageOrErr;
}

Expected<void *> GenericDeviceTy::dataAlloc(int64_t Size, void *HostPtr,
                                            TargetAllocTy Kind) {
  if (auto Err = checkSize(Size))
    return Err;
  return allocate((size_t)Size, HostPtr, Kind);
}

Error GenericDeviceTy::dataDelete(void *TgtPtr, TargetAllocTy Kind) {
  return free(TgtPtr, Kind);
}

Error GenericDeviceTy::dataSubmit(void *TgtPtr, const void *HstPtr,
                                  int64_t Size) {
  if (auto Err = checkSize(Size))
    return Err;
  return dataSubmitImpl(TgtPtr, HstPtr, Size);
}

Error GenericDeviceTy::dataRetrieve(void *HstPtr, const void *TgtPtr,
                                    int64_t Size) {
  if (auto Err = checkSize(Size))
    return Err;
  return dataRetrieveImpl(HstPtr, TgtPtr, Size);
}

Error GenericDeviceTy::launchKernel(void *EntryPtr, void **ArgPtrs,
                                    ptrdiff_t *ArgOffsets,
                                    KernelArgsTy &KernelArgs) {
  const GenericKernelTy &Kernel = *static_cast<GenericKernelTy *>(EntryPtr);
  return Kernel.launch(*this, ArgPtrs, ArgOffsets, KernelArgs);
}

/* ---- GenericPluginTy ---------------------------------------------------- */

Error GenericPluginTy::init() {
  if (Initialized)
    return Error::success();

  auto NumDevicesOrErr = initImpl();
  if (!NumDevicesOrErr)
    return NumDevicesOrErr.takeError();
  if (*NumDevicesOrErr < 0 || *NumDevicesOrErr > MaxDevices)
    return error("%s: %" PRId32 " devices, maximum %" PRId32, getName(),
                 *NumDevicesOrErr, MaxDevices);

  NumDevices = *NumDevicesOrErr;
  for (int32_t I = 0; I < NumDevices; I++) {
    Devices[I] = createDevice(I);
    if (Devices[I] == nullptr)
      return error("%s: no object for device %" PRId32, getName(), I);
  }
  Initialized = true;
  return Error::success();
}

Error GenericPluginTy::deinit() {
  for (int32_t I = 0; I < NumDevices; I++)
    if (Devices[I]->isInitialized())
      if (auto Err = Devices[I]->deinit(*this))
        return Err;
  if (auto Err = deinitImpl())
    return Err;
  Initialized = false;
  return Error::success();
}

bool GenericPluginTy::isValidDeviceId(int32_t DeviceId) const {
  if (DeviceId >= 0 && DeviceId < NumDevices)
    return true;
  printf("[host] FAIL: invalid device id %" PRId32 "\n", DeviceId);
  return false;
}

Error GenericPluginTy::initDevice(int32_t DeviceId) {
  return getDevice(DeviceId).init(*this);
}

Error GenericPluginTy::deinitDevice(int32_t DeviceId) {
  return getDevice(DeviceId).deinit(*this);
}

bool GenericPluginTy::checkELFImage(const void *Image, size_t Size) const {
  if (Image == nullptr || Size == 0)
    return false;
  return magia_elf_check_machine((const uint8_t *)Image, Size,
                                 getMagicElfBits()) != 0;
}

int32_t GenericPluginTy::is_initialized() const { return Initialized; }

int32_t GenericPluginTy::is_plugin_compatible(__tgt_device_image *Image) {
  if (Image == nullptr || Image->ImageStart == nullptr ||
      (uintptr_t)Image->ImageEnd <= (uintptr_t)Image->ImageStart)
    return 0;
  return checkELFImage(Image->ImageStart, (size_t)((uintptr_t)Image->ImageEnd -
                                                   (uintptr_t)Image->ImageStart));
}

int32_t GenericPluginTy::number_of_devices() { return NumDevices; }

int32_t GenericPluginTy::init_device(int32_t DeviceId) {
  if (!isValidDeviceId(DeviceId))
    return OFFLOAD_FAIL;
  return initDevice(DeviceId).code();
}

int32_t GenericPluginTy::is_device_initialized(int32_t DeviceId) const {
  return DeviceId >= 0 && DeviceId < NumDevices &&
         Devices[DeviceId]->isInitialized();
}

int32_t GenericPluginTy::deinit_device(int32_t DeviceId) {
  if (!isValidDeviceId(DeviceId))
    return OFFLOAD_FAIL;
  return deinitDevice(DeviceId).code();
}

int32_t GenericPluginTy::load_binary(int32_t DeviceId,
                                     __tgt_device_image *TgtImage,
                                     __tgt_device_binary *Binary) {
  if (!isValidDeviceId(DeviceId))
    return OFFLOAD_FAIL;
  if (TgtImage == nullptr || Binary == nullptr)
    return error("load_binary without image or binary handle").code();

  auto ImageOrErr = getDevice(DeviceId).loadBinary(*this, TgtImage);
  if (!ImageOrErr)
    return ImageOrErr.takeError().code();

  Binary->handle = (uintptr_t)*ImageOrErr;
  return OFFLOAD_SUCCESS;
}

void *GenericPluginTy::data_alloc(int32_t DeviceId, int64_t Size,
                                  void *HostPtr, int32_t Kind) {
  if (!isValidDeviceId(DeviceId))
    return nullptr;
  auto AllocOrErr =
      getDevice(DeviceId).dataAlloc(Size, HostPtr, (TargetAllocTy)Kind);
  return AllocOrErr ? *AllocOrErr : nullptr;
}

int32_t GenericPluginTy::data_delete(int32_t DeviceId, void *TgtPtr,
                                     int32_t Kind) {
  if (!isValidDeviceId(DeviceId))
    return OFFLOAD_FAIL;
  return getDevice(DeviceId).dataDelete(TgtPtr, (TargetAllocTy)Kind).code();
}

int32_t GenericPluginTy::data_submit(int32_t DeviceId, void *TgtPtr,
                                     void *HstPtr, int64_t Size) {
  if (!isValidDeviceId(DeviceId))
    return OFFLOAD_FAIL;
  return getDevice(DeviceId).dataSubmit(TgtPtr, HstPtr, Size).code();
}

int32_t GenericPluginTy::data_retrieve(int32_t DeviceId, void *HstPtr,
                                       void *TgtPtr, int64_t Size) {
  if (!isValidDeviceId(DeviceId))
    return OFFLOAD_FAIL;
  return getDevice(DeviceId).dataRetrieve(HstPtr, TgtPtr, Size).code();
}

int32_t GenericPluginTy::launch_kernel(int32_t DeviceId, void *TgtEntryPtr,
                                       void **TgtArgs, ptrdiff_t *TgtOffsets,
                                       KernelArgsTy *KernelArgs) {
  if (!isValidDeviceId(DeviceId))
    return OFFLOAD_FAIL;
  if (KernelArgs == nullptr)
    return error("launch_kernel without kernel arguments").code();
  if (!Devices[DeviceId]->isInitialized())
    return error("device %" PRId32 " not initialized", DeviceId).code();
  if (!isKernel(TgtEntryPtr))
    return error("%p is not a kernel of the %s plugin", TgtEntryPtr, getName())
        .code();
  return getDevice(DeviceId)
      .launchKernel(TgtEntryPtr, TgtArgs, TgtOffsets, *KernelArgs)
      .code();
}

int32_t GenericPluginTy::get_function(__tgt_device_binary Binary,
                                      const char *Name, void **KernelPtr) {
  if (Binary.handle == 0 || Name == nullptr || KernelPtr == nullptr)
    return error("get_function: invalid binary, name or result").code();

  DeviceImageTy &Image = *(DeviceImageTy *)Binary.handle;
  GenericDeviceTy &Device = Image.getDevice();

  auto KernelOrErr = Device.constructKernel(Name);
  if (!KernelOrErr)
    return KernelOrErr.takeError().code();

  GenericKernelTy &Kernel = **KernelOrErr;
  if (auto Err = Kernel.init(Device, Image, Name))
    return Err.code();

  // Note that this is not the kernel's device address
  *KernelPtr = &Kernel;
  return OFFLOAD_SUCCESS;
}

int32_t GenericPluginTy::get_global(__tgt_device_binary Binary, uint64_t Size,
                                    const char *Name, void **DevicePtr) {
  if (Binary.handle == 0 || Name == nullptr || DevicePtr == nullptr)
    return error("get_global: invalid binary, name or result").code();

  DeviceImageTy &Image = *(DeviceImageTy *)Binary.handle;
  auto AddrOrErr = Image.getDevice().getGlobalAddress(Image, Name, Size);
  if (!AddrOrErr)
    return AddrOrErr.takeError().code();
  *DevicePtr = *AddrOrErr;
  return OFFLOAD_SUCCESS;
}
