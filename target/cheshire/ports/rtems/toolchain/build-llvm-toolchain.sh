#!/usr/bin/env bash
# LLVM 23 toolchain for RTEMS 7 on riscv64 (BSP cheshire rv64imafdc):
# clang + ld.lld + llvm-ar/llvm-ranlib, compiler-rt builtins and newlib built by clang.
#
# Usage: build-llvm-toolchain.sh [stage...]      stages: llvm compiler-rt newlib sysroot (default: all)
#
# LLVM sources: the fork used for the MAGIA kernels (LLVM_REPO, commit LLVM_BASE) with the
# offload series 0001-0006 (OFFLOAD_PATCHES; 0007-0011 left out) and the patches for RTEMS
# (RTEMS_PATCHES), all in ../patches/toolchain by default. The patches taken from
# rtems-source-builder MR !308 are in $RTEMS_PATCHES/mr308, ours in $RTEMS_PATCHES/chips:
# see $RTEMS_PATCHES/README.txt.
#
# The work is done in WORK (local clone, builds); LLVM_REPO is not modified.
# Installed in PREFIX (default: toolchain/llvm-23 next to this script).
# 12 GB of RAM: JOBS=10 and one link at a time.
set -euo pipefail

SCRIPT_DIR=$(dirname "$(readlink -f "$0")")
WORK=${WORK:-$HOME/rtems-llvm23}
PREFIX=${PREFIX:-$SCRIPT_DIR/llvm-23}
JOBS=${JOBS:-10}
LLVM_REPO=${LLVM_REPO:-$HOME/cv32-llvm-src}
LLVM_BASE=${LLVM_BASE:-a2b25ab4124f7bb9998a7ee0a1587723550ea8fc}
RTEMS_PATCHES=${RTEMS_PATCHES:-$(dirname "$SCRIPT_DIR")/patches/toolchain}
OFFLOAD_PATCHES=${OFFLOAD_PATCHES:-$RTEMS_PATCHES/offload}
NEWLIB_TARBALL=${NEWLIB_TARBALL:-$SCRIPT_DIR/rsb-strict/source-builder/sources/newlib-cygwin-a7c61498.tar.gz}
RSB_DEFAULTS=${RSB_DEFAULTS:-$SCRIPT_DIR/rsb-strict/source-builder/defaults.mc}

TARGET=riscv64-unknown-rtems7
# Same ABI as the libraries of the GCC toolchain (multilib rv64imafdc/lp64d/medany,
# CFLAGS_FOR_TARGET with -mstrict-align -g -O2)
TARGET_FLAGS="-march=rv64imafdc_zicsr_zifencei -mabi=lp64d -mcmodel=medany -mstrict-align"
LIB_CFLAGS="-O2 -g"

SRC=$WORK/llvm-project
CLANG=$PREFIX/bin/clang

log() { echo "[LLVM-TOOLCHAIN] $*"; }
git_id() { git -c user.name="${GIT_AUTHOR_NAME:-rtems-llvm}" -c user.email="${GIT_AUTHOR_EMAIL:-rtems-llvm@localhost}" "$@"; }

# ---------------------------------------------------------------------------------------------
stage_llvm() {
  if [ ! -d "$SRC/.git" ]; then
    log "Local clone of $LLVM_REPO in $SRC"
    git clone --local --no-checkout "$LLVM_REPO" "$SRC"
    git -C "$SRC" checkout -q -b rtems-llvm23 "$LLVM_BASE"
    log "Offload patches 0001-0006"
    git_id -C "$SRC" am "$OFFLOAD_PATCHES"/000[1-6]-*.patch
    log "LLVM patches from MR !308"
    git_id -C "$SRC" am "$RTEMS_PATCHES"/mr308/llvm/*.patch
    if compgen -G "$RTEMS_PATCHES/chips/llvm/*.patch" > /dev/null; then
      log "Chips-IT LLVM patches"
      git_id -C "$SRC" am "$RTEMS_PATCHES"/chips/llvm/*.patch
    fi
  else
    log "$SRC exists: using branch $(git -C "$SRC" branch --show-current) as it is"
  fi

  log "Build clang + lld (Release, RISCV) in $WORK/build"
  cmake -G Ninja -S "$SRC/llvm" -B "$WORK/build" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$PREFIX" \
    -DLLVM_ENABLE_PROJECTS="clang;lld" \
    -DLLVM_TARGETS_TO_BUILD=RISCV \
    -DLLVM_INSTALL_TOOLCHAIN_ONLY=ON \
    -DCLANG_DEFAULT_LINKER=lld \
    -DCLANG_ENABLE_STATIC_ANALYZER=OFF \
    -DCLANG_ENABLE_ARCMT=OFF \
    -DLLVM_PARALLEL_LINK_JOBS=1 \
    -DLLVM_ENABLE_ASSERTIONS=OFF \
    -DLLVM_INCLUDE_TESTS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF \
    -DLLVM_ENABLE_ZSTD=OFF -DLLVM_ENABLE_LIBXML2=OFF
  ninja -C "$WORK/build" -j"$JOBS" install
}

# ---------------------------------------------------------------------------------------------
stage_compiler_rt() {
  local b=$WORK/build-compiler-rt
  log "compiler-rt builtins for $TARGET in $b"
  # Options taken from rtems-source-builder MR !308, rtems-llvm-head.cfg, stage 2a
  # (CMAKE_SYSTEM_NAME=RTEMS needs patch 0102 = MR 1003). Unlike the MR: a single variant,
  # atomic builtins included (they replace -latomic), no crtbegin/crtend.
  cmake -G Ninja -S "$SRC/runtimes" -B "$b" -Wno-dev \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$b/stage" \
    -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY -DCMAKE_SYSTEM_NAME=RTEMS \
    -DCMAKE_MODULE_PATH="$SRC/cmake/Modules" \
    -DCMAKE_C_COMPILER="$CLANG" -DCMAKE_CXX_COMPILER="$CLANG++" -DCMAKE_ASM_COMPILER="$CLANG" \
    -DCMAKE_C_COMPILER_TARGET=$TARGET -DCMAKE_CXX_COMPILER_TARGET=$TARGET \
    -DCMAKE_ASM_COMPILER_TARGET=$TARGET \
    -DCMAKE_C_FLAGS="$TARGET_FLAGS $LIB_CFLAGS" -DCMAKE_CXX_FLAGS="$TARGET_FLAGS $LIB_CFLAGS" \
    -DCMAKE_ASM_FLAGS="$TARGET_FLAGS $LIB_CFLAGS" \
    -DCMAKE_AR="$PREFIX/bin/llvm-ar" -DCMAKE_NM="$PREFIX/bin/llvm-nm" \
    -DCMAKE_RANLIB="$PREFIX/bin/llvm-ranlib" \
    -DLLVM_ENABLE_RUNTIMES=compiler-rt -DLLVM_ENABLE_PER_TARGET_RUNTIME_DIR=ON \
    -DCOMPILER_RT_BAREMETAL_BUILD=ON -DCOMPILER_RT_DEFAULT_TARGET_ONLY=ON \
    -DCOMPILER_RT_BUILD_BUILTINS=ON -DCOMPILER_RT_BUILD_CRT=OFF \
    -DCOMPILER_RT_EXCLUDE_ATOMIC_BUILTIN=OFF \
    -DCOMPILER_RT_BUILD_SANITIZERS=OFF -DCOMPILER_RT_BUILD_XRAY=OFF \
    -DCOMPILER_RT_BUILD_LIBFUZZER=OFF -DCOMPILER_RT_BUILD_PROFILE=OFF \
    -DCOMPILER_RT_BUILD_CTX_PROFILE=OFF -DCOMPILER_RT_BUILD_MEMPROF=OFF \
    -DCOMPILER_RT_BUILD_ORC=OFF -DCOMPILER_RT_BUILD_GWP_ASAN=OFF
  ninja -C "$b" -j"$JOBS" install
  local dest
  dest=$("$CLANG" --target=$TARGET -print-resource-dir)/lib/$TARGET
  mkdir -p "$dest"
  cp "$b/stage/lib/$TARGET/libclang_rt.builtins.a" "$dest/"
}

# ---------------------------------------------------------------------------------------------
stage_newlib() {
  local s=$WORK/newlib-src b=$WORK/build-newlib
  if [ ! -d "$s/.git" ]; then
    log "newlib: $NEWLIB_TARBALL in $s"
    mkdir -p "$s"
    tar -xzf "$NEWLIB_TARBALL" -C "$s" --strip-components=1
    git -C "$s" init -q
    git -C "$s" add -A
    git_id -C "$s" commit -q -m "newlib-cygwin a7c61498 ($(basename "$NEWLIB_TARBALL"))"
    log "newlib patches from MR !308"
    git_id -C "$s" am "$RTEMS_PATCHES"/mr308/newlib/*.patch
    log "Chips-IT newlib patches"
    git_id -C "$s" am "$RTEMS_PATCHES"/chips/newlib/*.patch
  fi
  # iconv encodings as in the GCC toolchain (RSB: with_iconv, _newlib_iconv_encodings)
  local enc
  enc=$(sed -n "/^_newlib_iconv_encodings/,/'''\$/p" "$RSB_DEFAULTS" | tr -d "\\\\\n '" | sed 's/.*none,none,//')
  log "newlib with clang in $b"
  mkdir -p "$b"
  # Options as in the newlib of the GCC toolchain (newlib.h with the same macros, except
  # _HAVE_CC_INHIBIT_LOOP_TO_LIBCALL, GCC only). CC/AR/NM/RANLIB as in MR !308,
  # rtems-llvm-head.cfg, stage 2b.
  (cd "$b" && \
   CC="$CLANG --target=$TARGET $TARGET_FLAGS" CFLAGS="$LIB_CFLAGS" \
   AR="$PREFIX/bin/llvm-ar" NM="$PREFIX/bin/llvm-nm" RANLIB="$PREFIX/bin/llvm-ranlib" \
   "$s/newlib/configure" --host=$TARGET --prefix="$b/stage" \
     --disable-multilib --disable-newlib-supplied-syscalls \
     --enable-newlib-io-c99-formats --enable-newlib-reent-thread-local \
     --enable-newlib-iconv --enable-newlib-iconv-encodings="$enc")
  make -C "$b" -j"$JOBS"
  make -C "$b" install
}

# ---------------------------------------------------------------------------------------------
stage_sysroot() {
  log "Sysroot $PREFIX/$TARGET and $TARGET.cfg"
  mkdir -p "$PREFIX/$TARGET"
  cp -a "$WORK/build-newlib/stage/$TARGET/." "$PREFIX/$TARGET/"
  # The newlib crt0.o for RTEMS holds only stubs for the configure tests and RTEMS does not
  # link it. If it exists, the BareMetal driver assumes a GCC toolchain next to it
  # (bin/../<triple>/lib/crt0.o) and adds -lgloss, which does not exist.
  rm -f -- "$PREFIX/$TARGET/lib/crt0.o"
  # <gcov.h> is a GCC header (lib/gcc/<triple>/<ver>/include) included by rtems/test-gcov.h
  # in the rtemstest library. Only the declarations here: the functions are in libgcov, which
  # exists only with GCC, and only coverage builds need them (-lgcov, optcoverage*.yml).
  cat > "$PREFIX/$TARGET/include/gcov.h" <<'EOF'
/* Declarations of the gcov interface of GCC used by RTEMS (rtems/test-gcov.h).
   The functions are in the libgcov of GCC: with this toolchain they are only
   declared, so code that calls them (coverage builds) does not link. */
#ifndef GCOV_H_CLANG_RTEMS
#define GCOV_H_CLANG_RTEMS

#ifdef __cplusplus
extern "C" {
#endif

struct gcov_info;

void __gcov_reset(void);
void __gcov_dump(void);
void __gcov_info_to_gcda(const struct gcov_info *info,
                         void (*filename_fn)(const char *, void *),
                         void (*dump_fn)(const void *, unsigned, void *),
                         void *(*allocate_fn)(unsigned, void *), void *arg);
void __gcov_filename_to_gcfn(const char *filename,
                             void (*dump_fn)(const void *, unsigned, void *),
                             void *arg);

#ifdef __cplusplus
}
#endif

#endif
EOF
  cat > "$PREFIX/bin/$TARGET.cfg" <<'EOF'
# riscv64-unknown-rtems7: newlib and compiler-rt built by clang
# (target/cheshire/ports/rtems/toolchain/build-llvm-toolchain.sh)
--sysroot=<CFGDIR>/../riscv64-unknown-rtems7
-rtlib=compiler-rt
--unwindlib=none
-fuse-ld=lld
EOF
  # The default target is empty (LLVM_DEFAULT_TARGET_TRIPLE is empty: the x86 host target is
  # not built) and waf checks the compiler with "clang -dM -E -" without --target. clang.cfg
  # and clang++.cfg give the default; a --target on the command line wins.
  local m
  for m in clang clang++; do
    printf '%s\n' "# Default target (LLVM_DEFAULT_TARGET_TRIPLE is empty: the host target is not built);" \
      "# an explicit --target on the command line wins" "--target=$TARGET" > "$PREFIX/bin/$m.cfg"
  done
}

# ---------------------------------------------------------------------------------------------
STAGES=${*:-llvm compiler-rt newlib sysroot}
for st in $STAGES; do
  case $st in
    llvm) stage_llvm ;;
    compiler-rt) stage_compiler_rt ;;
    newlib) stage_newlib ;;
    sysroot) stage_sysroot ;;
    *) echo "unknown stage: $st" >&2; exit 1 ;;
  esac
done
log "Done: $PREFIX"
