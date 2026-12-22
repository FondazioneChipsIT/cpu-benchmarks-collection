/* SPDX-License-Identifier: BSD-2-Clause */

/*
 * PluginInterface: the generic part of an offload plugin, with the shape of
 * the LLVM 23 one (offload/plugins-nextgen/common/include/PluginInterface.h):
 * GenericPluginTy, GenericDeviceTy, GenericKernelTy and DeviceImageTy, whose
 * xxxImpl virtual hooks are implemented by the target (magia_plugin.cpp).
 *
 * Same split of the work and same names as in LLVM 23, but without its
 * dependencies (LLVM Support/Object, libomptarget, the C++ runtime), which do
 * not exist on RTEMS:
 *   - Error / Expected<T> are minimal stand-ins of llvm::Error / Expected:
 *     the message is printed where the error is created, only the outcome is
 *     carried back;
 *   - no new / delete: plugin, devices, images and kernels are static objects
 *     of the target plugin, and no class has a (virtual) destructor;
 *   - only the synchronous subset used on RTEMS: no async info, events,
 *     record/replay, RPC, JIT, interop, pinned memory, info tree;
 *   - all the devices are created by GenericPluginTy::init (LLVM: by
 *     initDevice), so that the data functions keep working on a device that
 *     is not initialized, as with the previous __tgt_rtl_* plugin.
 *
 * The C-like methods of GenericPluginTy (number_of_devices, init_device,
 * load_binary, get_function, data_*, launch_kernel) are what libomptarget
 * calls in LLVM 23; on RTEMS they are called by the __tgt_rtl_* layer of
 * rtl.cpp.
 *
 * Copyright (C) 2026 Chips-IT
 */

#ifndef OMPTARGET_MAGIA_PLUGIN_INTERFACE_H
#define OMPTARGET_MAGIA_PLUGIN_INTERFACE_H

#include <rtems/magia/omptarget_minimal.h>

#include <stddef.h>
#include <stdint.h>

namespace omptarget {
namespace plugin {

struct GenericPluginTy;
struct GenericDeviceTy;
struct GenericKernelTy;

/*
 * Outcome of an operation, as llvm::Error: converts to true on failure, so
 * that "if (auto Err = f()) return Err;" reads as in LLVM. The message has
 * already been printed by error().
 */
class [[nodiscard]] Error {
  int32_t Code;

public:
  constexpr explicit Error(int32_t Code) : Code(Code) {}
  static constexpr Error success() { return Error(OFFLOAD_SUCCESS); }
  static constexpr Error failure() { return Error(OFFLOAD_FAIL); }
  constexpr explicit operator bool() const { return Code != OFFLOAD_SUCCESS; }
  constexpr int32_t code() const { return Code; }
};

/* Prints "[host] FAIL: <message>" and returns a failure */
Error error(const char *Format, ...) __attribute__((format(printf, 1, 2)));

/* A value or a failure, as llvm::Expected: converts to true on success */
template <typename T> class [[nodiscard]] Expected {
  T Value;
  Error Err;

public:
  constexpr Expected(T Value) : Value(Value), Err(Error::success()) {}
  constexpr Expected(Error Err) : Value(), Err(Err) {}
  constexpr explicit operator bool() const { return !Err; }
  constexpr T operator*() const { return Value; }
  constexpr Error takeError() const { return Err; }
};

/*
 * Subset of KernelArgsTy (offload/include/Shared/APITypes.h) used by the
 * launch: the __tgt_rtl_run_target_* arguments of the LLVM <= 16 interface.
 */
struct KernelArgsTy {
  uint32_t NumArgs = 0;
  uint64_t Tripcount = 0;
  uint32_t NumTeams[3] = {0, 0, 0};
  uint32_t ThreadLimit[3] = {0, 0, 0};
};

/*
 * Kernel arguments as passed to launchImpl (KernelLaunchParamsTy): Data
 * points to Size bytes, one host pointer (device address of an argument) per
 * argument; Ptrs points to the same pointers.
 */
struct KernelLaunchParamsTy {
  size_t Size = 0;
  void *Data = nullptr;
  void **Ptrs = nullptr;
};

/* Image loaded on a device (LLVM: holds a copy in a MemoryBuffer) */
class DeviceImageTy {
  int32_t ImageId = -1;
  GenericDeviceTy *Device = nullptr;
  const void *Start = nullptr;
  size_t Size = 0;

public:
  constexpr DeviceImageTy() = default;

  /* Static storage instead of new: the target plugin (re)assigns it */
  void assign(int32_t Id, GenericDeviceTy &Dev, const void *ImageStart,
              size_t ImageSize) {
    ImageId = Id;
    Device = &Dev;
    Start = ImageStart;
    Size = ImageSize;
  }

  int32_t getId() const { return ImageId; }
  GenericDeviceTy &getDevice() const { return *Device; }
  const void *getStart() const { return Start; }
  size_t getSize() const { return Size; }
};

/* Kernel of a loaded image, found by name (get_function) */
struct GenericKernelTy {
  /* Maximum number of arguments: GenericKernelTy::launch builds them on the stack */
  static constexpr uint32_t MaxArgs = 16;

  constexpr GenericKernelTy() = default;

  /* Initialize the kernel object from a specific device and image */
  Error init(GenericDeviceTy &GenericDevice, DeviceImageTy &Image,
             const char *KernelName);
  virtual Error initImpl(GenericDeviceTy &GenericDevice,
                         DeviceImageTy &Image) = 0;

  /*
   * Launch the kernel: computes the device address of each argument
   * (ArgPtrs[i] + ArgOffsets[i]), then calls launchImpl.
   */
  Error launch(GenericDeviceTy &GenericDevice, void **ArgPtrs,
               ptrdiff_t *ArgOffsets, KernelArgsTy &KernelArgs) const;
  virtual Error launchImpl(GenericDeviceTy &GenericDevice,
                           KernelArgsTy &KernelArgs,
                           KernelLaunchParamsTy LaunchParams) const = 0;

  const char *getName() const { return Name; }
  DeviceImageTy *getImage() const { return Image; }

protected:
  const char *Name = nullptr;
  DeviceImageTy *Image = nullptr;
};

/* One device of the plugin */
struct GenericDeviceTy {
  constexpr GenericDeviceTy(GenericPluginTy &Plugin, int32_t DeviceId)
      : Plugin(Plugin), DeviceId(DeviceId) {}

  Error init(GenericPluginTy &Plugin);
  virtual Error initImpl(GenericPluginTy &Plugin) = 0;

  Error deinit(GenericPluginTy &Plugin);
  virtual Error deinitImpl() = 0;

  /* Load the image (ELF) and return its handle */
  Expected<DeviceImageTy *> loadBinary(GenericPluginTy &Plugin,
                                       const __tgt_device_image *TgtImage);
  virtual Expected<DeviceImageTy *> loadBinaryImpl(const void *ImageStart,
                                                   size_t ImageSize,
                                                   int32_t ImageId) = 0;

  /* Allocate / free device memory (LLVM: DeviceAllocatorTy) */
  Expected<void *> dataAlloc(int64_t Size, void *HostPtr, TargetAllocTy Kind);
  virtual Expected<void *> allocate(size_t Size, void *HostPtr,
                                    TargetAllocTy Kind) = 0;
  Error dataDelete(void *TgtPtr, TargetAllocTy Kind);
  virtual Error free(void *TgtPtr, TargetAllocTy Kind) = 0;

  /* Copy host -> device and device -> host */
  Error dataSubmit(void *TgtPtr, const void *HstPtr, int64_t Size);
  virtual Error dataSubmitImpl(void *TgtPtr, const void *HstPtr,
                               int64_t Size) = 0;
  Error dataRetrieve(void *HstPtr, const void *TgtPtr, int64_t Size);
  virtual Error dataRetrieveImpl(void *HstPtr, const void *TgtPtr,
                                 int64_t Size) = 0;

  /* EntryPtr is a GenericKernelTy returned by get_function */
  Error launchKernel(void *EntryPtr, void **ArgPtrs, ptrdiff_t *ArgOffsets,
                     KernelArgsTy &KernelArgs);

  /* A kernel object for Name, initialized by the caller (get_function) */
  virtual Expected<GenericKernelTy *> constructKernel(const char *Name) = 0;

  /* Device address of the declare target global Name of Size bytes in Image
   * (in LLVM 23: GenericGlobalHandlerTy::getGlobalMetadataFromDevice) */
  virtual Expected<void *> getGlobalAddress(DeviceImageTy &Image,
                                            const char *Name,
                                            uint64_t Size) = 0;

  int32_t getDeviceId() const { return DeviceId; }
  bool isInitialized() const { return Initialized; }
  GenericPluginTy &getPlugin() const { return Plugin; }

protected:
  GenericPluginTy &Plugin;
  const int32_t DeviceId;
  bool Initialized = false;
  int32_t NumLoadedImages = 0;   // LLVM: LoadedImages.size()
};

/* The plugin: owns the devices and offers the interface used by libomptarget */
struct GenericPluginTy {
  static constexpr int32_t MaxDevices = 8;

  constexpr GenericPluginTy() = default;

  /* Initialize the plugin: number of devices (initImpl) and their objects */
  Error init();
  virtual Expected<int32_t> initImpl() = 0;

  Error deinit();
  virtual Error deinitImpl() = 0;

  /* The (static) object of device DeviceId */
  virtual GenericDeviceTy *createDevice(int32_t DeviceId) = 0;

  /* ELF e_machine of the device images */
  virtual uint16_t getMagicElfBits() const = 0;
  virtual const char *getName() const = 0;

  /*
   * Whether EntryPtr is a kernel object of this plugin (not in LLVM 23, where
   * libomptarget only passes what get_function returned): launch_kernel
   * checks it before using the object.
   */
  virtual bool isKernel(const void *EntryPtr) const = 0;

  GenericDeviceTy &getDevice(int32_t DeviceId) { return *Devices[DeviceId]; }
  int32_t getNumDevices() const { return NumDevices; }
  bool isValidDeviceId(int32_t DeviceId) const;

  Error initDevice(int32_t DeviceId);
  Error deinitDevice(int32_t DeviceId);

  /* ELF of this target (little-endian, e_machine getMagicElfBits()) */
  bool checkELFImage(const void *Image, size_t Size) const;

  /* ---- Interface used by libomptarget (here: by rtl.cpp) ---------------- */
  int32_t is_initialized() const;
  int32_t is_plugin_compatible(__tgt_device_image *Image);
  int32_t number_of_devices();
  int32_t init_device(int32_t DeviceId);
  int32_t is_device_initialized(int32_t DeviceId) const;
  /* Not in LLVM 23 (devices are released by deinit): kept for __tgt_rtl_deinit_device */
  int32_t deinit_device(int32_t DeviceId);
  int32_t load_binary(int32_t DeviceId, __tgt_device_image *TgtImage,
                      __tgt_device_binary *Binary);
  void *data_alloc(int32_t DeviceId, int64_t Size, void *HostPtr, int32_t Kind);
  int32_t data_delete(int32_t DeviceId, void *TgtPtr, int32_t Kind);
  int32_t data_submit(int32_t DeviceId, void *TgtPtr, void *HstPtr, int64_t Size);
  int32_t data_retrieve(int32_t DeviceId, void *HstPtr, void *TgtPtr,
                        int64_t Size);
  int32_t launch_kernel(int32_t DeviceId, void *TgtEntryPtr, void **TgtArgs,
                        ptrdiff_t *TgtOffsets, KernelArgsTy *KernelArgs);
  /* KernelPtr: the kernel object (not the device address of the kernel) */
  int32_t get_function(__tgt_device_binary Binary, const char *Name,
                       void **KernelPtr);
  int32_t get_global(__tgt_device_binary Binary, uint64_t Size,
                     const char *Name, void **DevicePtr);

private:
  bool Initialized = false;
  int32_t NumDevices = 0;
  GenericDeviceTy *Devices[MaxDevices] = {};
};

} // namespace plugin
} // namespace omptarget

#endif /* OMPTARGET_MAGIA_PLUGIN_INTERFACE_H */
