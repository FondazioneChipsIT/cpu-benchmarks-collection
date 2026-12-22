Patches of the LLVM 23 toolchain for RTEMS 7 (BSP cheshire rv64imafdc), applied by
../../toolchain/build-llvm-toolchain.sh with git am. They are not RTEMS patches: those are
the *.patch files one level up, applied to the RTEMS sources by "make patch"
(benchmarks/rtems-bsp.mk), which does not look into this directory.

LLVM: the fork used for the MAGIA kernels (~/cv32-llvm-src, EEESlab xcv_support), commit
a2b25ab4124f7bb9998a7ee0a1587723550ea8fc, then offload/, mr308/llvm/, chips/llvm/ (if any).
newlib: the RSB tarball newlib-cygwin-a7c61498, then mr308/newlib/, chips/newlib/ (the
reverse order gives the same tree).

offload/          series 0001-0006 of the RV32 offload work (64-bit host -> riscv32 device,
                  64-bit __host pointers, kernel argument slots, __host/__device), the same
                  as in ~/cv32-llvm; 0007-0011 (linker-wrapper, plugin, device runtime) are
                  left out
mr308/            material taken from rtems-source-builder MR !308 (Daniel Kowalski), always
                  kept apart from our patches (origin, author and license; to be dropped
                  when it goes upstream)
                  https://gitlab.rtems.org/rtems/tools/rtems-source-builder/-/merge_requests/308
  original/       the files downloaded as they are, also those evaluated and not used (the
                  two stdatomic.h patches), with the sha512 declared in rtems-llvm-head.cfg
                  (SHA512SUMS.base64, "sha512  file" in base64, checked on 2026-12-21)
  llvm/           0101 = 1001 (__rtems__ on riscv32/64), 0102 = 1003 (CMake platform module
                  for RTEMS): code identical to the original, original author, message
                  rewritten with "Taken from rtems-source-builder MR !308 (patch NNNN)"
  newlib/         newlib patches of the MR used as they are (identical to original/):
                  0001 quoted #include "sys/asm.h" in memset.S, setjmp.S, strcmp.S
chips/            our patches (Chips-IT)
  newlib/         0201 no _init()/_fini() calls on RISC-V RTEMS (same idea as the SPARC patch
                  of the MR, written apart); 0202 self-contained stdatomic.h (the FreeBSD
                  patch of the MR is for newlib ae64eddc and does not apply to a7c61498)
