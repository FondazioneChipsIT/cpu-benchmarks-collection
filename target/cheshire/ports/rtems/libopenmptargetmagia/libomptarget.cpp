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
 * Minimal libomptarget for RTEMS ("M3"): the functions that the code compiled
 * by clang -fopenmp -fopenmp-targets=riscv32-unknown-elf calls (LLVM 23
 * offload/libomptarget/interface.cpp, omptarget.cpp, OpenMP/Mapping.cpp,
 * OpenMP/API.cpp), over the MAGIA plugin of this library.
 *
 * The upstream libomptarget cannot be ported to RTEMS (it needs libomp and
 * LLVM Support/Object); this one keeps its behaviour for what the MAGIA
 * samples use:
 *   - __tgt_register_lib / __tgt_unregister_lib: one image descriptor; all
 *     the devices are initialized and the image is loaded at registration,
 *     since the first load starts MAGIA and the mailboxes must be ready
 *     before (see __tgt_rtl_init_device);
 *   - __tgt_target_kernel: the region id selects the kernel, the arguments
 *     are mapped, the kernel is launched, the arguments are unmapped;
 *   - __tgt_target_data_{begin,end,update}_mapper: a table of the mapped
 *     host ranges per device, with reference counts; the declare target
 *     globals (to / enter) are mapped for good at registration;
 *   - map types TO, FROM, ALWAYS, DELETE, TARGET_PARAM, RETURN_PARAM
 *     (use_device_ptr / use_device_addr), PRIVATE, LITERAL, PRESENT,
 *     IMPLICIT, CLOSE, OMPX_HOLD (no hold semantics), ATTACH only when the
 *     pointer itself is not mapped (no-op, see attach());
 *   - PTR_AND_OBJ only for a pointer used in a target region without a map
 *     clause: the kernel gets the device address of the data it points to
 *     (see pointerArg());
 *   - omp_get_num_devices and the other device routines of <rtems/magia/omp.h>.
 * Not supported yet (fatal error): any other PTR_AND_OBJ, MEMBER_OF (struct
 * members), attachment to a mapped pointer, NON_CONTIG, user-defined mappers,
 * nowait, declare target link / indirect.
 *
 * The device side goes through the __tgt_rtl_* layer (rtl.cpp), which also
 * builds the device table from the host entries.
 *
 * Built as C++ without exceptions and RTTI, free of the C++ runtime, as the
 * rest of the library.
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <rtems/magia/omp.h>
#include <rtems/magia/omptarget_minimal.h>

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr int32_t MaxDevices = 4;
constexpr uint32_t MaxMappings = 64;
constexpr uint32_t MaxKernelArgs = 16;   // GenericKernelTy::MaxArgs

/* Map types handled here; any other bit is a fatal error */
constexpr uint64_t SupportedMapTypes =
    OMP_TGT_MAPTYPE_TO | OMP_TGT_MAPTYPE_FROM | OMP_TGT_MAPTYPE_ALWAYS |
    OMP_TGT_MAPTYPE_DELETE | OMP_TGT_MAPTYPE_TARGET_PARAM |
    OMP_TGT_MAPTYPE_RETURN_PARAM | OMP_TGT_MAPTYPE_PRIVATE |
    OMP_TGT_MAPTYPE_LITERAL | OMP_TGT_MAPTYPE_IMPLICIT | OMP_TGT_MAPTYPE_CLOSE |
    OMP_TGT_MAPTYPE_PRESENT | OMP_TGT_MAPTYPE_OMPX_HOLD |
    OMP_TGT_MAPTYPE_ATTACH;

/* A host range mapped on a device (HostDataToTargetTy) */
struct MappingTy {
  bool InUse;
  int32_t Device;
  uintptr_t HstBegin;
  int64_t Size;
  uintptr_t TgtBegin;
  uint32_t RefCount;
};

/* RefCount of a declare target global: never released (upstream
 * IsRefCountINF) */
constexpr uint32_t RefCountInf = UINT32_MAX;

struct StateTy {
  __tgt_bin_desc *Desc;              // registered descriptor, NULL if none
  __tgt_device_image Image;          // its image, with the host entries
  __tgt_target_table *Table;         // device table, same order as the entries
  int32_t NumDevices;                // devices of the plugin
  int32_t NumInitialized;            // devices 0 .. NumInitialized - 1
  int32_t DefaultDevice;             // default-device-var
  MappingTy Mappings[MaxMappings];
};

StateTy State;

void release(void);

/*
 * An error the compiled code cannot handle: see omptarget_minimal.h.
 * One printf of the whole line, never vprintf: see error() in
 * PluginInterface.cpp.
 */
[[noreturn]] void fatal(const char *Fmt, ...)
    __attribute__((format(printf, 1, 2)));

void fatal(const char *Fmt, ...) {
  char Msg[160];
  va_list Ap;

  va_start(Ap, Fmt);
  vsnprintf(Msg, sizeof(Msg), Fmt, Ap);
  va_end(Ap);
  printf("[host] FAIL: libomptarget: %s\n", Msg);
  release();
  exit(1);
}

/* Device of a "device" clause: the default one for OFFLOAD_DEVICE_DEFAULT */
int32_t getDevice(int64_t DeviceId) {
  if (State.Desc == nullptr)
    fatal("offload to device %" PRId64 " without a registered image", DeviceId);
  if (DeviceId == OFFLOAD_DEVICE_DEFAULT)
    DeviceId = State.DefaultDevice;
  if (DeviceId < 0 || DeviceId >= State.NumInitialized)
    fatal("device %" PRId64 " does not exist (%" PRId32 " devices)", DeviceId,
          State.NumInitialized);
  return (int32_t)DeviceId;
}

void checkMapType(int64_t Type, const void *const *Mappers, int32_t I) {
  if ((uint64_t)Type & ~SupportedMapTypes)
    fatal("map type 0x%" PRIx64 " of argument %" PRId32 " not supported",
          (uint64_t)Type, I);
  if (Mappers != nullptr && Mappers[I] != nullptr)
    fatal("user-defined mapper of argument %" PRId32 " not supported", I);
}

/*
 * Mapping that contains [Hst, Hst + Size) on Device, NULL if none. With
 * Size 0 Hst may also point one past the end of a mapping (OpenMP 5.1), but
 * a mapping that starts at Hst wins, as with the upper_bound of upstream
 * lookupMapping: otherwise, with two adjacent host arrays, use_device_ptr
 * of the second one would get the end of the first one on the device.
 */
MappingTy *lookup(int32_t Device, const void *Hst, int64_t Size) {
  uintptr_t B = (uintptr_t)Hst;
  MappingTy *PastEnd = nullptr;

  for (MappingTy &M : State.Mappings) {
    if (!M.InUse || M.Device != Device || B < M.HstBegin)
      continue;
    uint64_t Off = B - M.HstBegin;
    if (Off < (uint64_t)M.Size && (uint64_t)Size <= (uint64_t)M.Size - Off)
      return &M;
    if (Off == (uint64_t)M.Size && Size == 0 && PastEnd == nullptr)
      PastEnd = &M;
  }
  return PastEnd;
}

/* 1 if [Hst, Hst + Size) overlaps a mapping of Device without lying in it */
bool overlapsPartially(int32_t Device, const void *Hst, int64_t Size) {
  uintptr_t B = (uintptr_t)Hst, E = B + (uintptr_t)Size;

  for (const MappingTy &M : State.Mappings)
    if (M.InUse && M.Device == Device && B < M.HstBegin + (uintptr_t)M.Size &&
        M.HstBegin < E)
      return true;
  return false;
}

void submit(int32_t Device, uintptr_t Tgt, const void *Hst, int64_t Size) {
  if (Size > 0 && __tgt_rtl_data_submit(Device, (void *)Tgt, (void *)Hst, Size))
    fatal("copy of %" PRId64 " bytes from host %p to device %" PRId32 " failed",
          Size, Hst, Device);
}

void retrieve(int32_t Device, void *Hst, uintptr_t Tgt, int64_t Size) {
  if (Size > 0 && __tgt_rtl_data_retrieve(Device, Hst, (void *)Tgt, Size))
    fatal("copy of %" PRId64 " bytes from device %" PRId32 " to host %p failed",
          Size, Device, Hst);
}

/*
 * Map entry (DeviceTy::getTargetPointer): returns the device address of Hst.
 * A new mapping is allocated and, with TO, initialized from the host; an
 * existing one gets one more reference and, with ALWAYS TO, is updated.
 */
uintptr_t mapEnter(int32_t Device, void *Hst, int64_t Size, int64_t Type) {
  MappingTy *M = lookup(Device, Hst, Size);

  if (M != nullptr) {
    uintptr_t Tgt = M->TgtBegin + ((uintptr_t)Hst - M->HstBegin);

    if (M->RefCount != RefCountInf)
      M->RefCount++;
    if ((Type & OMP_TGT_MAPTYPE_TO) && (Type & OMP_TGT_MAPTYPE_ALWAYS))
      submit(Device, Tgt, Hst, Size);
    return Tgt;
  }
  if (Type & OMP_TGT_MAPTYPE_PRESENT)
    fatal("host %p (%" PRId64 " bytes) not present on device %" PRId32, Hst,
          Size, Device);
  if (Hst == nullptr)   // e.g. a null pointer mapped as an array section
    return 0;
  if (overlapsPartially(Device, Hst, Size))
    fatal("host %p (%" PRId64 " bytes) extends a mapping of device %" PRId32,
          Hst, Size, Device);

  MappingTy *Free = nullptr;
  for (MappingTy &F : State.Mappings)
    if (!F.InUse) {
      Free = &F;
      break;
    }
  if (Free == nullptr)
    fatal("more than %" PRIu32 " mapped ranges", MaxMappings);

  // a zero-length range still needs a unique device address
  void *Tgt = __tgt_rtl_data_alloc(Device, Size > 0 ? Size : 1, Hst,
                                   TARGET_ALLOC_DEFAULT);
  if (Tgt == nullptr)
    fatal("allocation of %" PRId64 " bytes on device %" PRId32 " failed", Size,
          Device);
  *Free = MappingTy{true, Device, (uintptr_t)Hst, Size, (uintptr_t)Tgt, 1};
  if (Type & OMP_TGT_MAPTYPE_TO)
    submit(Device, (uintptr_t)Tgt, Hst, Size);
  return (uintptr_t)Tgt;
}

/*
 * Map exit (targetDataEnd): one reference less (all with DELETE); FROM
 * copies back when the last reference goes, or always with ALWAYS. A range
 * that is not mapped is ignored, as upstream.
 */
void mapExit(int32_t Device, void *Hst, int64_t Size, int64_t Type) {
  MappingTy *M = lookup(Device, Hst, Size);

  if (M == nullptr)
    return;
  if (M->RefCount == RefCountInf) {
    // declare target global: never released, FROM only with ALWAYS
    if ((Type & OMP_TGT_MAPTYPE_FROM) && (Type & OMP_TGT_MAPTYPE_ALWAYS))
      retrieve(Device, Hst, M->TgtBegin + ((uintptr_t)Hst - M->HstBegin), Size);
    return;
  }
  if (Type & OMP_TGT_MAPTYPE_DELETE)
    M->RefCount = 0;
  else if (M->RefCount > 0)
    M->RefCount--;
  if ((Type & OMP_TGT_MAPTYPE_FROM) &&
      (M->RefCount == 0 || (Type & OMP_TGT_MAPTYPE_ALWAYS)))
    retrieve(Device, Hst, M->TgtBegin + ((uintptr_t)Hst - M->HstBegin), Size);
  if (M->RefCount == 0) {
    M->InUse = false;
    if (__tgt_rtl_data_delete(Device, (void *)M->TgtBegin))
      fatal("release of device %" PRId32 " address 0x%08" PRIxPTR " failed",
            Device, M->TgtBegin);
  }
}

/*
 * ATTACH entry (LLVM 23: clang emits one after the data of map(p[a:n]) with
 * p a pointer): Base is &p, Size its size. Upstream writes the device
 * address of the data into the device copy of p, only if p itself is
 * mapped; otherwise nothing happens. The MAGIA pointers have 32 bits,
 * the host ones 64: attaching to a mapped pointer is not supported.
 */
void attach(int32_t Device, void *Base, int64_t Size) {
  if (lookup(Device, Base, Size) != nullptr)
    fatal("attach to the pointer at %p mapped on device %" PRId32
          " not supported", Base, Device);
}

/*
 * Map type of a pointer used in a target region without a map clause
 * (implicitly firstprivate). Clang passes the pointer by reference: with the
 * mixed data model (patch 0003) a capture is passed by value only if it fits
 * the 32-bit device uintptr, and the host pointer has 64 bits. The entry is
 * &p, &p, sizeof(p), TO | PTR_AND_OBJ | TARGET_PARAM | IMPLICIT (0x231).
 * The device kernel, whose pointers fit, reads p by value from its slot.
 * An explicit firstprivate(p) is a LITERAL instead: p keeps its host value.
 */
constexpr uint64_t PointerArgType = OMP_TGT_MAPTYPE_TO |
                                    OMP_TGT_MAPTYPE_PTR_AND_OBJ |
                                    OMP_TGT_MAPTYPE_TARGET_PARAM;

bool isPointerArg(int64_t Type) {
  return ((uint64_t)Type & ~(uint64_t)OMP_TGT_MAPTYPE_IMPLICIT) == PointerArgType;
}

/*
 * Kernel argument of a pointer entry (see PointerArgType): the value of the
 * host pointer p at Base, translated to the device address of the data it
 * points to (OpenMP: the pointer is treated as a zero-length array section,
 * corresponding-pointer-initialization). p may point inside a mapping, or
 * one past its end. If the data is not mapped, p is passed unchanged, as
 * upstream: the device sees its low 32 bits.
 */
uintptr_t pointerArg(int32_t Device, void *Base, void *Begin, int64_t Size,
                     uint32_t I) {
  void *P;

  if (Base != Begin || Size != (int64_t)sizeof(P))
    fatal("pointer argument %" PRIu32 " at %p: unexpected entry (begin %p, %" PRId64
          " bytes)", I, Base, Begin, Size);
  memcpy(&P, Base, sizeof(P));
  MappingTy *M = lookup(Device, P, 0);
  if (M == nullptr)
    return (uintptr_t)P;
  return M->TgtBegin + ((uintptr_t)P - M->HstBegin);
}

/* Device table entry (plugin kernel object) of the region id HostPtr */
void *findKernel(const void *HostPtr) {
  const __tgt_offload_entry *Begin = State.Image.EntriesBegin;
  size_t N = (size_t)(State.Image.EntriesEnd - Begin);

  for (size_t I = 0; I < N; I++)
    if (Begin[I].Kind == OFK_OpenMP && Begin[I].Size == 0 &&
        Begin[I].Address == HostPtr)
      return State.Table->EntriesBegin[I].Address;
  fatal("target region %p not in the registered entries", HostPtr);
}

/* Releases all the mappings and the devices, in reverse order (the last one
 * stops MAGIA). Errors are only reported: used on the fatal path too. */
void release(void) {
  for (MappingTy &M : State.Mappings)
    if (M.InUse) {
      M.InUse = false;
      if (M.RefCount != RefCountInf)   // a global is part of the ELF
        (void)__tgt_rtl_data_delete(M.Device, (void *)M.TgtBegin);
    }
  while (State.NumInitialized > 0) {
    State.NumInitialized--;
    if (__tgt_rtl_deinit_device(State.NumInitialized) != OFFLOAD_SUCCESS)
      printf("[host] FAIL: libomptarget: release of device %" PRId32 " failed\n",
             State.NumInitialized);
  }
  State.Desc = nullptr;
  State.Table = nullptr;
}

/*
 * Declare target globals of the image (entries with a size): permanent
 * mappings of Device, from the host global to its device copy found by the
 * plugin, as upstream after the load of an image. The device copy is
 * initialized by the ELF: nothing is copied.
 */
void mapGlobals(int32_t Device) {
  size_t N = (size_t)(State.Image.EntriesEnd - State.Image.EntriesBegin);

  for (size_t I = 0; I < N; I++) {
    const __tgt_offload_entry &E = State.Image.EntriesBegin[I];

    if (E.Kind != OFK_OpenMP || E.Size == 0)
      continue;
    if (E.Flags != 0)
      fatal("global %s: declare target flags 0x%" PRIx32 " not supported",
            E.SymbolName, E.Flags);

    MappingTy *Free = nullptr;
    for (MappingTy &F : State.Mappings)
      if (!F.InUse) {
        Free = &F;
        break;
      }
    if (Free == nullptr)
      fatal("more than %" PRIu32 " mapped ranges", MaxMappings);
    *Free = MappingTy{true, Device, (uintptr_t)E.Address, (int64_t)E.Size,
                      (uintptr_t)State.Table->EntriesBegin[I].Address,
                      RefCountInf};
  }
}

/* Data of a target region that are not mapped: private copies */
struct PrivateTy {
  int32_t Device;
  void *Tgt;
};

} // namespace

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Registration --------------------------------------------------------- */

void __tgt_register_lib(__tgt_bin_desc *Desc) {
  if (State.Desc != nullptr)
    fatal("an image is already registered");
  if (Desc == nullptr || Desc->NumDeviceImages != 1 || Desc->DeviceImages == nullptr)
    fatal("the descriptor must have exactly one device image");

  // State.Desc first: fatal() then releases what has been initialized
  State.Desc = Desc;
  State.Image = Desc->DeviceImages[0];
  State.Image.EntriesBegin = Desc->HostEntriesBegin;
  State.Image.EntriesEnd = Desc->HostEntriesEnd;
  State.DefaultDevice = 0;

  if (!__tgt_rtl_is_valid_binary(&State.Image))
    fatal("the device image is not a valid MAGIA ELF");
  State.NumDevices = __tgt_rtl_number_of_devices();
  if (State.NumDevices <= 0 || State.NumDevices > MaxDevices)
    fatal("%" PRId32 " devices, maximum %" PRId32, State.NumDevices, MaxDevices);

  // Mailboxes of every device before the MAGIA fetch enable (first load)
  while (State.NumInitialized < State.NumDevices) {
    if (__tgt_rtl_init_device(State.NumInitialized) != OFFLOAD_SUCCESS)
      fatal("init of device %" PRId32 " failed", State.NumInitialized);
    State.NumInitialized++;
  }
  for (int32_t D = 0; D < State.NumDevices; D++) {
    __tgt_target_table *T = __tgt_rtl_load_binary(D, &State.Image);

    if (T == nullptr || (State.Table != nullptr && T != State.Table))
      fatal("load of the image on device %" PRId32 " failed", D);
    State.Table = T;
    mapGlobals(D);
  }
}

void __tgt_unregister_lib(__tgt_bin_desc *Desc) {
  if (Desc != State.Desc)
    fatal("unregister of an image that is not registered");
  release();
}

/* ---- Data mapping --------------------------------------------------------- */

void __tgt_target_data_begin_mapper(ident_t *Loc, int64_t DeviceId,
                                    int32_t ArgNum, void **ArgsBase,
                                    void **Args, int64_t *ArgSizes,
                                    int64_t *ArgTypes, void **ArgNames,
                                    void **ArgMappers) {
  (void)Loc;
  (void)ArgNames;
  int32_t Device = getDevice(DeviceId);

  for (int32_t I = 0; I < ArgNum; I++) {
    checkMapType(ArgTypes[I], ArgMappers, I);
    if (ArgTypes[I] & OMP_TGT_MAPTYPE_LITERAL)
      continue;
    if (ArgTypes[I] & OMP_TGT_MAPTYPE_ATTACH) {
      attach(Device, ArgsBase[I], ArgSizes[I]);
      continue;
    }
    if (ArgTypes[I] & OMP_TGT_MAPTYPE_RETURN_PARAM) {
      // use_device_ptr / use_device_addr: the device base address goes back
      // to the host code in ArgsBase (host address kept if not mapped)
      MappingTy *M = lookup(Device, Args[I], 0);
      if (M != nullptr)
        ArgsBase[I] = (void *)(M->TgtBegin + ((uintptr_t)Args[I] - M->HstBegin) -
                               ((uintptr_t)Args[I] - (uintptr_t)ArgsBase[I]));
      continue;
    }
    (void)mapEnter(Device, Args[I], ArgSizes[I], ArgTypes[I]);
  }
}

void __tgt_target_data_end_mapper(ident_t *Loc, int64_t DeviceId,
                                  int32_t ArgNum, void **ArgsBase,
                                  void **Args, int64_t *ArgSizes,
                                  int64_t *ArgTypes, void **ArgNames,
                                  void **ArgMappers) {
  (void)Loc;
  (void)ArgsBase;
  (void)ArgNames;
  int32_t Device = getDevice(DeviceId);

  for (int32_t I = ArgNum - 1; I >= 0; I--) {
    checkMapType(ArgTypes[I], ArgMappers, I);
    if (ArgTypes[I] & (OMP_TGT_MAPTYPE_LITERAL | OMP_TGT_MAPTYPE_RETURN_PARAM |
                       OMP_TGT_MAPTYPE_ATTACH))
      continue;
    mapExit(Device, Args[I], ArgSizes[I], ArgTypes[I]);
  }
}

void __tgt_target_data_update_mapper(ident_t *Loc, int64_t DeviceId,
                                     int32_t ArgNum, void **ArgsBase,
                                     void **Args, int64_t *ArgSizes,
                                     int64_t *ArgTypes, void **ArgNames,
                                     void **ArgMappers) {
  (void)Loc;
  (void)ArgsBase;
  (void)ArgNames;
  int32_t Device = getDevice(DeviceId);

  for (int32_t I = 0; I < ArgNum; I++) {
    checkMapType(ArgTypes[I], ArgMappers, I);
    if (ArgTypes[I] & OMP_TGT_MAPTYPE_ATTACH)
      continue;
    MappingTy *M = lookup(Device, Args[I], ArgSizes[I]);
    if (M == nullptr) {   // motion clause on data that is not mapped
      if (ArgTypes[I] & OMP_TGT_MAPTYPE_PRESENT)
        fatal("host %p (%" PRId64 " bytes) not present on device %" PRId32,
              Args[I], ArgSizes[I], Device);
      continue;
    }
    uintptr_t Tgt = M->TgtBegin + ((uintptr_t)Args[I] - M->HstBegin);
    if (ArgTypes[I] & OMP_TGT_MAPTYPE_TO)
      submit(Device, Tgt, Args[I], ArgSizes[I]);
    if (ArgTypes[I] & OMP_TGT_MAPTYPE_FROM)
      retrieve(Device, Args[I], Tgt, ArgSizes[I]);
  }
}

/* ---- Kernel launch -------------------------------------------------------- */

int __tgt_target_kernel(ident_t *Loc, int64_t DeviceId, int32_t NumTeams,
                        int32_t ThreadLimit, void *HostPtr,
                        __tgt_kernel_arguments *KA) {
  (void)Loc;
  void *TgtArgs[MaxKernelArgs];
  ptrdiff_t TgtOffsets[MaxKernelArgs];
  PrivateTy Privates[MaxKernelArgs];
  uint32_t NumTgtArgs = 0, NumPrivates = 0;

  int32_t Device = getDevice(DeviceId);
  if (KA == nullptr || KA->Version != OMP_KERNEL_ARG_VERSION)
    fatal("kernel arguments of version %" PRIu32 ", expected %d",
          KA != nullptr ? KA->Version : 0u, OMP_KERNEL_ARG_VERSION);
  if (KA->Flags & 1u)
    fatal("target nowait not supported");
  void *Kernel = findKernel(HostPtr);

  // Map the arguments; the TARGET_PARAM ones are the kernel arguments
  for (uint32_t I = 0; I < KA->NumArgs; I++) {
    int64_t Type = KA->ArgTypes[I];
    void *Hst = KA->ArgPtrs[I];
    uintptr_t Tgt;

    // PTR_AND_OBJ is accepted here only for a pointer entry
    checkMapType(isPointerArg(Type) ? Type & ~OMP_TGT_MAPTYPE_PTR_AND_OBJ : Type,
                 (const void *const *)KA->ArgMappers, (int32_t)I);
    if (Type & OMP_TGT_MAPTYPE_ATTACH) {
      attach(Device, KA->ArgBasePtrs[I], KA->ArgSizes[I]);
      continue;
    }
    if (isPointerArg(Type)) {
      // translated pointer value, passed in the slot: no offset
      if (NumTgtArgs == MaxKernelArgs)
        fatal("more than %" PRIu32 " kernel arguments", MaxKernelArgs);
      Tgt = pointerArg(Device, KA->ArgBasePtrs[I], Hst, KA->ArgSizes[I], I);
      TgtArgs[NumTgtArgs] = (void *)Tgt;
      TgtOffsets[NumTgtArgs] = 0;
      NumTgtArgs++;
      continue;
    }
    if (Type & OMP_TGT_MAPTYPE_LITERAL) {
      Tgt = (uintptr_t)Hst;   // passed by value
    } else if (Type & OMP_TGT_MAPTYPE_PRIVATE) {
      // private copy for this region only; firstprivate (TO) initialized
      void *P = __tgt_rtl_data_alloc(Device, KA->ArgSizes[I] > 0 ? KA->ArgSizes[I] : 1,
                                     nullptr, TARGET_ALLOC_DEFAULT);
      if (P == nullptr)
        fatal("allocation of the private copy of argument %" PRIu32 " failed", I);
      Privates[NumPrivates++] = PrivateTy{Device, P};
      Tgt = (uintptr_t)P;
      if (Type & OMP_TGT_MAPTYPE_TO)
        submit(Device, Tgt, Hst, KA->ArgSizes[I]);
    } else {
      Tgt = mapEnter(Device, Hst, KA->ArgSizes[I], Type);
    }
    if (Type & OMP_TGT_MAPTYPE_TARGET_PARAM) {
      if (NumTgtArgs == MaxKernelArgs)
        fatal("more than %" PRIu32 " kernel arguments", MaxKernelArgs);
      // device base address: device address of the data, moved back as far
      // as the host base is from the host data (struct members)
      TgtArgs[NumTgtArgs] = (void *)Tgt;
      TgtOffsets[NumTgtArgs] =
          (Type & OMP_TGT_MAPTYPE_LITERAL)
              ? 0
              : (ptrdiff_t)((uintptr_t)KA->ArgBasePtrs[I] - (uintptr_t)Hst);
      NumTgtArgs++;
    }
  }

  if (__tgt_rtl_run_target_team_region(Device, Kernel, TgtArgs, TgtOffsets,
                                       (int32_t)NumTgtArgs, NumTeams, ThreadLimit,
                                       KA->Tripcount) != OFFLOAD_SUCCESS)
    fatal("target region %p on device %" PRId32 " failed", HostPtr, Device);

  // Unmap in reverse order; the private copies are not copied back, the
  // pointer entries mapped nothing
  for (uint32_t I = KA->NumArgs; I-- > 0;) {
    int64_t Type = KA->ArgTypes[I];

    if (!isPointerArg(Type) &&
        !(Type & (OMP_TGT_MAPTYPE_LITERAL | OMP_TGT_MAPTYPE_PRIVATE |
                  OMP_TGT_MAPTYPE_ATTACH)))
      mapExit(Device, KA->ArgPtrs[I], KA->ArgSizes[I], Type);
  }
  while (NumPrivates > 0) {
    NumPrivates--;
    if (__tgt_rtl_data_delete(Privates[NumPrivates].Device,
                              Privates[NumPrivates].Tgt))
      fatal("release of a private copy failed");
  }
  return OFFLOAD_SUCCESS;
}

/* ---- Device routines (OpenMP API, <rtems/magia/omp.h>) -------------------- */

int omp_get_num_devices(void) {
  return State.Desc != nullptr ? State.NumInitialized
                               : __tgt_rtl_number_of_devices();
}

/* The host is the device after the last target device (OpenMP 5.x) */
int omp_get_initial_device(void) { return omp_get_num_devices(); }

int omp_get_device_num(void) { return omp_get_initial_device(); }

int omp_is_initial_device(void) { return 1; }

int omp_get_default_device(void) { return State.DefaultDevice; }

void omp_set_default_device(int DeviceNum) { State.DefaultDevice = DeviceNum; }

void *omp_target_alloc(size_t Size, int DeviceNum) {
  if (DeviceNum == omp_get_initial_device())
    return malloc(Size);
  if (State.Desc == nullptr || DeviceNum < 0 || DeviceNum >= State.NumInitialized ||
      Size == 0)
    return nullptr;
  return __tgt_rtl_data_alloc(DeviceNum, (int64_t)Size, nullptr,
                              TARGET_ALLOC_DEFAULT);
}

void omp_target_free(void *DevicePtr, int DeviceNum) {
  if (DevicePtr == nullptr)
    return;
  if (DeviceNum == omp_get_initial_device()) {
    free(DevicePtr);
    return;
  }
  if (State.Desc != nullptr && DeviceNum >= 0 && DeviceNum < State.NumInitialized)
    (void)__tgt_rtl_data_delete(DeviceNum, DevicePtr);
}

int omp_target_is_present(const void *Ptr, int DeviceNum) {
  if (DeviceNum == omp_get_initial_device())
    return 1;
  if (State.Desc == nullptr || DeviceNum < 0 || DeviceNum >= State.NumInitialized)
    return 0;
  return lookup(DeviceNum, Ptr, 0) != nullptr;
}

/* Host <-> device copies; device <-> device is not supported (returns -1) */
int omp_target_memcpy(void *Dst, const void *Src, size_t Length,
                      size_t DstOffset, size_t SrcOffset, int DstDevice,
                      int SrcDevice) {
  const int Host = omp_get_initial_device();
  char *D = (char *)Dst + DstOffset;
  const char *S = (const char *)Src + SrcOffset;

  if (Dst == nullptr || Src == nullptr)
    return -1;
  if (DstDevice == Host && SrcDevice == Host) {
    memcpy(D, S, Length);
    return 0;
  }
  if (State.Desc == nullptr)
    return -1;
  if (SrcDevice == Host && DstDevice >= 0 && DstDevice < State.NumInitialized)
    return __tgt_rtl_data_submit(DstDevice, D, (void *)S, (int64_t)Length) ? -1 : 0;
  if (DstDevice == Host && SrcDevice >= 0 && SrcDevice < State.NumInitialized)
    return __tgt_rtl_data_retrieve(SrcDevice, D, (void *)S, (int64_t)Length) ? -1 : 0;
  return -1;
}

#ifdef __cplusplus
}
#endif
