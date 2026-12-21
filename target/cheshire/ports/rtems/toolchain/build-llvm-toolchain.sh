#!/usr/bin/env bash
# Toolchain LLVM 23 per RTEMS 7 su riscv64 (BSP cheshire rv64imafdc):
# clang + ld.lld + llvm-ar/llvm-ranlib, compiler-rt builtins e newlib compilati da clang.
#
# Uso:  build-llvm-toolchain.sh [stadio...]      stadi: llvm compiler-rt newlib sysroot (default: tutti)
#
# Sorgente LLVM: il fork usato per i kernel MAGIA (LLVM_REPO, commit LLVM_BASE) con la serie
# offload 0001-0006 (OFFLOAD_PATCHES; 0007-0011 escluse) e le patch per RTEMS (RTEMS_PATCHES).
# Le patch prese da rtems-source-builder MR !308 stanno in $RTEMS_PATCHES/mr308, quelle nostre in
# $RTEMS_PATCHES/chips: vedi $RTEMS_PATCHES/README.txt.
#
# Il lavoro avviene in WORK (clone locale, build); LLVM_REPO non viene modificato.
# Installazione in PREFIX (default: toolchain/llvm-23 accanto a questo script).
# 12 GB di RAM: JOBS=10 e un solo link alla volta.
set -euo pipefail

SCRIPT_DIR=$(dirname "$(readlink -f "$0")")
WORK=${WORK:-$HOME/rtems-llvm23}
PREFIX=${PREFIX:-$SCRIPT_DIR/llvm-23}
JOBS=${JOBS:-10}
LLVM_REPO=${LLVM_REPO:-$HOME/cv32-llvm-src}
LLVM_BASE=${LLVM_BASE:-a2b25ab4124f7bb9998a7ee0a1587723550ea8fc}
OFFLOAD_PATCHES=${OFFLOAD_PATCHES:-$HOME/claude_report/LLVM23}
RTEMS_PATCHES=${RTEMS_PATCHES:-$HOME/claude_report/LLVM23/RTEMS/patches}
NEWLIB_TARBALL=${NEWLIB_TARBALL:-$SCRIPT_DIR/rsb-strict/source-builder/sources/newlib-cygwin-a7c61498.tar.gz}
RSB_DEFAULTS=${RSB_DEFAULTS:-$SCRIPT_DIR/rsb-strict/source-builder/defaults.mc}

TARGET=riscv64-unknown-rtems7
# Stessa ABI delle librerie della toolchain GCC (multilib rv64imafdc/lp64d/medany, CFLAGS_FOR_TARGET
# con -mstrict-align -g -O2)
TARGET_FLAGS="-march=rv64imafdc_zicsr_zifencei -mabi=lp64d -mcmodel=medany -mstrict-align"
LIB_CFLAGS="-O2 -g"

SRC=$WORK/llvm-project
CLANG=$PREFIX/bin/clang

log() { echo "[LLVM-TOOLCHAIN] $*"; }
git_id() { git -c user.name="${GIT_AUTHOR_NAME:-rtems-llvm}" -c user.email="${GIT_AUTHOR_EMAIL:-rtems-llvm@localhost}" "$@"; }

# ---------------------------------------------------------------------------------------------
stage_llvm() {
  if [ ! -d "$SRC/.git" ]; then
    log "Clone locale di $LLVM_REPO in $SRC"
    git clone --local --no-checkout "$LLVM_REPO" "$SRC"
    git -C "$SRC" checkout -q -b rtems-llvm23 "$LLVM_BASE"
    log "Patch offload 0001-0006"
    git_id -C "$SRC" am "$OFFLOAD_PATCHES"/000[1-6]-*.patch
    log "Patch LLVM da MR !308"
    git_id -C "$SRC" am "$RTEMS_PATCHES"/mr308/llvm/*.patch
    if compgen -G "$RTEMS_PATCHES/chips/llvm/*.patch" > /dev/null; then
      log "Patch LLVM nostre"
      git_id -C "$SRC" am "$RTEMS_PATCHES"/chips/llvm/*.patch
    fi
  else
    log "$SRC esiste: uso il branch $(git -C "$SRC" branch --show-current) così com'è"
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
  log "compiler-rt builtins per $TARGET in $b"
  # Opzioni riprese da rtems-source-builder MR !308, rtems-llvm-head.cfg, stadio 2a
  # (CMAKE_SYSTEM_NAME=RTEMS richiede la patch 0102 = MR 1003). Rispetto alla MR: una sola
  # variante, builtin atomici inclusi (sostituiscono -latomic), crtbegin/crtend esclusi.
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
    log "Patch newlib da MR !308"
    git_id -C "$s" am "$RTEMS_PATCHES"/mr308/newlib/*.patch
    log "Patch newlib nostre"
    git_id -C "$s" am "$RTEMS_PATCHES"/chips/newlib/*.patch
  fi
  # Codifiche iconv come la toolchain GCC (RSB: with_iconv, _newlib_iconv_encodings)
  local enc
  enc=$(sed -n "/^_newlib_iconv_encodings/,/'''\$/p" "$RSB_DEFAULTS" | tr -d "\\\\\n '" | sed 's/.*none,none,//')
  log "newlib con clang in $b"
  mkdir -p "$b"
  # Opzioni come la newlib della toolchain GCC (newlib.h con le stesse macro, tranne
  # _HAVE_CC_INHIBIT_LOOP_TO_LIBCALL che è solo GCC). CC/AR/NM/RANLIB come nella MR !308,
  # rtems-llvm-head.cfg, stadio 2b.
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
  log "Sysroot $PREFIX/$TARGET e $TARGET.cfg"
  mkdir -p "$PREFIX/$TARGET"
  cp -a "$WORK/build-newlib/stage/$TARGET/." "$PREFIX/$TARGET/"
  # crt0.o di newlib per RTEMS contiene solo stub per i test di configure e RTEMS non lo linka.
  # Se esiste, il driver BareMetal crede di avere una toolchain GCC accanto (bin/../<triple>/lib/
  # crt0.o) e aggiunge -lgloss, che non esiste.
  rm -f -- "$PREFIX/$TARGET/lib/crt0.o"
  cat > "$PREFIX/bin/$TARGET.cfg" <<'EOF'
# riscv64-unknown-rtems7: newlib e compiler-rt compilati da clang
# (target/cheshire/ports/rtems/toolchain/build-llvm-toolchain.sh)
--sysroot=<CFGDIR>/../riscv64-unknown-rtems7
-rtlib=compiler-rt
--unwindlib=none
-fuse-ld=lld
EOF
}

# ---------------------------------------------------------------------------------------------
STAGES=${*:-llvm compiler-rt newlib sysroot}
for st in $STAGES; do
  case $st in
    llvm) stage_llvm ;;
    compiler-rt) stage_compiler_rt ;;
    newlib) stage_newlib ;;
    sysroot) stage_sysroot ;;
    *) echo "stadio sconosciuto: $st" >&2; exit 1 ;;
  esac
done
log "Fatto: $PREFIX"
