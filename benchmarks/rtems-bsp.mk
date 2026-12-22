# ============================================================
# RTEMS BSP 
# ============================================================
ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)

NUM_CORES ?= 2

BSP_DIR          ?= $(ROOT)/target/$(PLATFORM)/ports/rtems
RTEMS_DIR        ?= $(ROOT)/benchmarks/deps/rtems
RTEMS_BSP        := riscv/rv64imafdc

# Compiler: gcc (toolchain/compiler-strict, GCC 15.2) or clang (toolchain/llvm-23,
# built by toolchain/build-llvm-toolchain.sh). Each one has its own waf build
# directory and install prefix, so the two builds do not overwrite each other;
# waf uses the build directory of the last configure.
RTEMS_COMPILER   ?= gcc
ifeq ($(RTEMS_COMPILER),clang)
RTEMS_TOOLS      ?= $(ROOT)/target/cheshire/ports/rtems/toolchain/llvm-23
RTEMS_OUT        ?= build-clang
PREFIX           ?= $(BSP_DIR)/install-clang
else ifeq ($(RTEMS_COMPILER),gcc)
RTEMS_TOOLS      ?= $(ROOT)/target/cheshire/ports/rtems/toolchain/compiler-strict
RTEMS_OUT        ?= build
PREFIX           ?= $(BSP_DIR)/install
else
$(error RTEMS_COMPILER must be gcc or clang, not '$(RTEMS_COMPILER)')
endif

# MAGIA ELFs embedded in the Chips-IT samples (.incbin, RTEMS options
# MAGIA_ELF_PATH and MAGIA_BIN_DIR, see test_elf_loader/optmagiaelfpath.yml):
#   MAGIA_BIN_DIR  magia-sdk bin directory: each test_omp_<X> sample embeds
#                  <dir>/test_omp_<X>, e.g. make rtems MAGIA_BIN_DIR=~/magia-sdk/build_mesh/bin
#   MAGIA_ELF      ELF of test_elf_loader (any MAGIA test); if it is a
#                  test_omp_<X>, it is also used by that sample
# A sample whose ELF is missing is not built (and its old .exe is removed).
# Relative paths are resolved against the make working directory, a leading
# '~/' against $(HOME) (waf runs in RTEMS_DIR); empty stays empty.
MAGIA_BIN_DIR    ?=
MAGIA_ELF        ?=
magia_abs         = $(if $(strip $(1)),$(abspath $(patsubst ~/%,$(HOME)/%,$(strip $(1)))))
MAGIA_ELF_ABS    := $(call magia_abs,$(MAGIA_ELF))
MAGIA_BIN_DIR_ABS:= $(call magia_abs,$(MAGIA_BIN_DIR))

# OpenMP samples (ports/rtems/test_omp_<X>), host of the magia-sdk test_omp_<X>
OMP_SAMPLES      := offload axpy axpy_dma matvec gesummv gesummv_dma mathf host_ptr
# ELF of test_omp_<X>: MAGIA_ELF if it is test_omp_<X>, else <MAGIA_BIN_DIR>/test_omp_<X>
# if it exists, else empty (same choice as optmagiaelfpath.yml)
omp_elf           = $(firstword $(if $(filter test_omp_$(1),$(notdir $(MAGIA_ELF_ABS))),$(MAGIA_ELF_ABS)) \
                    $(if $(MAGIA_BIN_DIR_ABS),$(wildcard $(MAGIA_BIN_DIR_ABS)/test_omp_$(1))))
# OpenMP samples compiled by clang on the host (ports/rtems/test_ompc_<X>, clang
# only): #pragma omp of the magia-sdk kernels_<X>.c, same ELF as test_omp_<X>
OMPC_SAMPLES     := offload axpy axpy_dma matvec gesummv gesummv_dma mathf host_ptr \
                    globals implicit_ptr axpy_implicit
SAMPLES_BUILD_DIR = $(RTEMS_DIR)/$(RTEMS_OUT)/$(RTEMS_BSP)/testsuites/samples

# UBSan on the Chips-IT code (test_omp_offload + magia_api, magia_elf_loader,
# openmptargetmagia), RTEMS option UBSAN_FLAGS: make rtems UBSAN=1. The failed
# checks are printed with printk by the ubsanmin library (minimal runtime: the
# toolchain has no libubsan). Empty by default: no instrumentation.
UBSAN            ?=
UBSAN_FLAGS_VAL  := $(if $(strip $(UBSAN)),-fsanitize=undefined -fno-sanitize=vptr)

DTC              := dtc
PYTHON           := python3
# Writes magia_omp_entries.h (OpenMP kernel names) of the OMP samples from the MAGIA ELF
GEN_OMP_ENTRIES  := $(BSP_DIR)/scripts/gen_magia_omp_entries.py

ifeq ($(findstring astral,$(BSP_DIR)),astral)
    DTS_BASENAME := astral
else
    DTS_BASENAME := cheshire
endif

DTS_SRC         := $(BSP_DIR)/$(DTS_BASENAME).dts
DTB_OUT         := $(BSP_DIR)/$(DTS_BASENAME).dtb
DTB_HEADER      := $(BSP_DIR)/$(DTS_BASENAME)-dtb.h

CPU_FREQ_HZ ?= 600000000
DTS_GEN     := $(BSP_DIR)/$(DTS_BASENAME).gen.dts
FREQ_STAMP  := $(BSP_DIR)/.cpu_freq_$(CPU_FREQ_HZ)

GEN_SCRIPT      := $(BSP_DIR)/gen_dtb_header.py
GEN_SCRIPT       := $(BSP_DIR)/gen_dtb_header.py

.DEFAULT_GOAL := all


$(FREQ_STAMP):
	rm -f $(BSP_DIR)/.cpu_freq_*
	touch $@

$(DTS_GEN): $(DTS_SRC) $(FREQ_STAMP)
	sed 's/CPU_FREQ_HZ/$(CPU_FREQ_HZ)/g' $< > $@

$(DTB_OUT): $(DTS_GEN)
	@echo "[DTB] Compiling DTS -> DTB (CPU_FREQ_HZ=$(CPU_FREQ_HZ))"
	$(DTC) -I dts -O dtb -o $@ $<
# ============================================================
# DTB & header generation
# ============================================================
# $(DTB_OUT): $(DTS_SRC)
# 	@echo "[DTB] Compiling DTS -> DTB"
# 	$(DTC) -I dts -O dtb -o $@ $<

$(DTB_HEADER): $(DTB_OUT) $(GEN_SCRIPT)
	@echo "[DTB] Generating C header from DTB"
	$(PYTHON) $(GEN_SCRIPT) $< $@
# ============================================================
# RTEMS config.ini
# ============================================================
CONFIG_INI := $(RTEMS_DIR)/config.ini

ifeq ($(shell test $(NUM_CORES) -gt 1 && echo yes),yes)
    RTEMS_SMP_VAL := True
else
    RTEMS_SMP_VAL := False
endif

.PHONY: gen-config-ini
gen-config-ini:
	@echo "[$(RTEMS_BSP)]" > $(CONFIG_INI)
	@echo "COMPILER = $(RTEMS_COMPILER)" >> $(CONFIG_INI)
	@echo "RTEMS_SMP = $(RTEMS_SMP_VAL)" >> $(CONFIG_INI)
	@echo "BUILD_TESTS = False" >> $(CONFIG_INI)
	@echo "BUILD_SAMPLES = True" >> $(CONFIG_INI)
	@echo "RTEMS_DEBUG = False" >> $(CONFIG_INI)
	@echo "LDFLAGS = -Wl,--gc-sections" >> $(CONFIG_INI)
	@echo "MAGIA_ELF_PATH = $(MAGIA_ELF_ABS)" >> $(CONFIG_INI)
	@echo "MAGIA_BIN_DIR = $(MAGIA_BIN_DIR_ABS)" >> $(CONFIG_INI)
	@echo "UBSAN_FLAGS = $(UBSAN_FLAGS_VAL)" >> $(CONFIG_INI)
ifeq ($(RTEMS_COMPILER),clang)
	@# Warning flags of optwarncc.yml without -Wold-style-declaration (GCC only).
	@# WARNING_FLAGS keeps its default (-Werror included): the clang warnings
	@# of the RTEMS sources are fixed by patches/0001-rtems-clang-23-warnings.patch
	@echo "CC_WARNING_FLAGS = -Wmissing-prototypes -Wimplicit-function-declaration -Wstrict-prototypes -Wnested-externs" >> $(CONFIG_INI)
endif
	@echo "[CONFIG] Written $(CONFIG_INI) with RTEMS_SMP = $(RTEMS_SMP_VAL)"
ifeq ($(DTS_BASENAME),astral)
	@echo "RISCV_RAM_REGION_BEGIN = 0x10000000" >> $(CONFIG_INI)
	@echo "RISCV_RAM_REGION_SIZE = 0x00020000" >> $(CONFIG_INI)
	@echo "RISCV_L2_REGION_BEGIN = 0x78000000" >> $(CONFIG_INI)
	@echo "RISCV_L2_REGION_SIZE = 0x00010000" >> $(CONFIG_INI)
	@echo "RISCV_WORK_REGION_BEGIN = 0x50000000" >> $(CONFIG_INI)
	@echo "RISCV_WORK_REGION_SIZE = 0x00020000" >> $(CONFIG_INI)
endif
	

# ============================================================
# Patch RTEMS
# ============================================================
.PHONY: patch
patch: $(DTB_HEADER)
	@# Patches to the RTEMS sources (ports/rtems/patches), for gcc and clang;
	@# a patch already applied is skipped
	@for p in $(sort $(wildcard $(BSP_DIR)/patches/*.patch)); do \
		if git -C $(RTEMS_DIR) apply --reverse --check $$p 2>/dev/null; then \
			echo "[BSP] $$(basename $$p): already applied"; \
		else \
			echo "[BSP] Applying $$(basename $$p)..."; \
			git -C $(RTEMS_DIR) apply $$p || exit 1; \
		fi; \
	done
	@echo "[BSP] Copying Cheshire BSP files into RTEMS..."
	install -Dm644 $(DTS_SRC) \
		$(RTEMS_DIR)/bsps/riscv/riscv/dts/$(notdir $(DTS_SRC))
	install -Dm644 $(DTB_HEADER) \
		$(RTEMS_DIR)/bsps/riscv/riscv/include/bsp/$(notdir $(DTB_HEADER))
	install -Dm644 $(BSP_DIR)/optdtb.yml \
		$(RTEMS_DIR)/spec/build/bsps/optdtb.yml
	install -Dm644 $(BSP_DIR)/optdtbheaderpath.yml \
		$(RTEMS_DIR)/spec/build/bsps/optdtbheaderpath.yml
	install -Dm644 $(BSP_DIR)/optfdtuboot.yml \
		$(RTEMS_DIR)/spec/build/bsps/optfdtuboot.yml
	install -Dm644 $(BSP_DIR)/optramsize.yml \
		$(RTEMS_DIR)/spec/build/bsps/riscv/optramsize.yml
	install -Dm644 $(BSP_DIR)/optrambegin.yml \
		$(RTEMS_DIR)/spec/build/bsps/riscv/optrambegin.yml
	install -Dm644 $(BSP_DIR)/bsprv64imafdc.yml \
		$(RTEMS_DIR)/spec/build/bsps/riscv/riscv/bsprv64imafdc.yml
	install -Dm644 $(BSP_DIR)/optclangcheshire.yml \
		$(RTEMS_DIR)/spec/build/bsps/riscv/riscv/optclangcheshire.yml
	#install -Dm644 $(BSP_DIR)/opthtif.yml \
	#		$(RTEMS_DIR)/spec/build/bsps/riscv/riscv/opthtif.yml
	install -Dm644 $(BSP_DIR)/start.S \
		$(RTEMS_DIR)/bsps/riscv/shared/start/start.S
	install -Dm644 $(BSP_DIR)/init.c \
		$(RTEMS_DIR)/testsuites/samples/hello/init.c
	[ -f $(BSP_DIR)/abi.yml ] && install -Dm644 $(BSP_DIR)/abi.yml \
		$(RTEMS_DIR)/spec/build/bsps/riscv/riscv/abi.yml || true
	[ -f $(BSP_DIR)/linkcmds.yml ] && install -Dm644 $(BSP_DIR)/linkcmds.yml \
		$(RTEMS_DIR)/spec/build/bsps/riscv/linkcmds.yml || true
	[ -f $(BSP_DIR)/optworkbegin.yml ] && install -Dm644 $(BSP_DIR)/optworkbegin.yml \
		$(RTEMS_DIR)/spec/build/bsps/riscv/optworkbegin.yml || true
	[ -f $(BSP_DIR)/optworksize.yml ] && install -Dm644 $(BSP_DIR)/optworksize.yml \
		$(RTEMS_DIR)/spec/build/bsps/riscv/optworksize.yml || true
	[ -f $(BSP_DIR)/optL2begin.yml ] && install -Dm644 $(BSP_DIR)/optL2begin.yml \
		$(RTEMS_DIR)/spec/build/bsps/riscv/optL2begin.yml || true
	[ -f $(BSP_DIR)/optL2size.yml ] && install -Dm644 $(BSP_DIR)/optL2size.yml \
		$(RTEMS_DIR)/spec/build/bsps/riscv/optL2size.yml || true
	[ -f $(BSP_DIR)/bspgetworkarea.c ] && install -Dm644 $(BSP_DIR)/bspgetworkarea.c \
		$(RTEMS_DIR)/bsps/riscv/shared/start/bspgetworkarea.c || true
ifneq ($(wildcard $(BSP_DIR)/test_fetch_enable),)
	@echo "[BSP] Copying test_fetch_enable sample into RTEMS..."
	install -Dm644 $(BSP_DIR)/test_fetch_enable/init.c \
		$(RTEMS_DIR)/testsuites/samples/test_fetch_enable/init.c
	install -Dm644 $(BSP_DIR)/test_fetch_enable/test_fetch_enable.yml \
		$(RTEMS_DIR)/spec/build/testsuites/samples/test_fetch_enable.yml
	@echo "[BSP] Copying magia_elf_loader static library into RTEMS cpukit..."
	install -Dm644 $(BSP_DIR)/libmagiaelfloader/magia_elf_loader.c \
		$(RTEMS_DIR)/cpukit/libmagiaelfloader/magia_elf_loader.c
	install -Dm644 $(BSP_DIR)/libmagiaelfloader/magia_elf_loader.h \
		$(RTEMS_DIR)/cpukit/include/rtems/magia_elf_loader.h
	install -Dm644 $(BSP_DIR)/libmagiaelfloader/libmagiaelfloader.yml \
		$(RTEMS_DIR)/spec/build/cpukit/libmagiaelfloader.yml
	@echo "[BSP] Copying magia_api static library into RTEMS cpukit..."
	install -Dm644 $(BSP_DIR)/libmagiaapi/magia_api.c \
		$(RTEMS_DIR)/cpukit/libmagiaapi/magia_api.c
	install -Dm644 $(BSP_DIR)/libmagiaapi/mailbox.c \
		$(RTEMS_DIR)/cpukit/libmagiaapi/mailbox.c
	install -Dm644 $(BSP_DIR)/libmagiaapi/magia_api.h \
		$(RTEMS_DIR)/cpukit/include/rtems/magia/magia_api.h
	install -Dm644 $(BSP_DIR)/libmagiaapi/mailbox.h \
		$(RTEMS_DIR)/cpukit/include/rtems/magia/mailbox.h
	install -Dm644 $(BSP_DIR)/libmagiaapi/ringbuf.h \
		$(RTEMS_DIR)/cpukit/include/rtems/magia/ringbuf.h
	install -Dm644 $(BSP_DIR)/libmagiaapi/offload_layout.h \
		$(RTEMS_DIR)/cpukit/include/rtems/magia/offload_layout.h
	install -Dm644 $(BSP_DIR)/libmagiaapi/libmagiaapi.yml \
		$(RTEMS_DIR)/spec/build/cpukit/libmagiaapi.yml
	@echo "[BSP] Copying openmptargetmagia static library into RTEMS cpukit..."
	install -Dm644 $(BSP_DIR)/libopenmptargetmagia/rtl.cpp \
		$(RTEMS_DIR)/cpukit/libopenmptargetmagia/rtl.cpp
	install -Dm644 $(BSP_DIR)/libopenmptargetmagia/PluginInterface.cpp \
		$(RTEMS_DIR)/cpukit/libopenmptargetmagia/PluginInterface.cpp
	install -Dm644 $(BSP_DIR)/libopenmptargetmagia/libomptarget.cpp \
		$(RTEMS_DIR)/cpukit/libopenmptargetmagia/libomptarget.cpp
	install -Dm644 $(BSP_DIR)/libopenmptargetmagia/omp.h \
		$(RTEMS_DIR)/cpukit/include/rtems/magia/omp.h
	install -Dm644 $(BSP_DIR)/libopenmptargetmagia/PluginInterface.h \
		$(RTEMS_DIR)/cpukit/libopenmptargetmagia/PluginInterface.h
	install -Dm644 $(BSP_DIR)/libopenmptargetmagia/magia_plugin.cpp \
		$(RTEMS_DIR)/cpukit/libopenmptargetmagia/magia_plugin.cpp
	install -Dm644 $(BSP_DIR)/libopenmptargetmagia/magia_plugin.h \
		$(RTEMS_DIR)/cpukit/libopenmptargetmagia/magia_plugin.h
	install -Dm644 $(BSP_DIR)/libopenmptargetmagia/omptarget_minimal.h \
		$(RTEMS_DIR)/cpukit/include/rtems/magia/omptarget_minimal.h
	install -Dm644 $(BSP_DIR)/libopenmptargetmagia/omptarget_utils.h \
		$(RTEMS_DIR)/cpukit/include/rtems/magia/omptarget_utils.h
	install -Dm644 $(BSP_DIR)/libopenmptargetmagia/libopenmptargetmagia.yml \
		$(RTEMS_DIR)/spec/build/cpukit/libopenmptargetmagia.yml
	@echo "[BSP] Copying ubsanmin (minimal UBSan runtime) and option UBSAN_FLAGS into RTEMS cpukit..."
	install -Dm644 $(BSP_DIR)/libubsanmin/ubsan_minimal.c \
		$(RTEMS_DIR)/cpukit/libubsanmin/ubsan_minimal.c
	install -Dm644 $(BSP_DIR)/libubsanmin/libubsanmin.yml \
		$(RTEMS_DIR)/spec/build/cpukit/libubsanmin.yml
	install -Dm644 $(BSP_DIR)/libubsanmin/optubsanflags.yml \
		$(RTEMS_DIR)/spec/build/cpukit/optubsanflags.yml
	@echo "[BSP] Installing cpukit group (RTEMS libraries + Chips-IT libraries)..."
	install -Dm644 $(BSP_DIR)/cpukit-grp.yml \
		$(RTEMS_DIR)/spec/build/cpukit/grp.yml
	install -Dm644 $(BSP_DIR)/grpcxxgcc.yml \
		$(RTEMS_DIR)/spec/build/cpukit/grpcxxgcc.yml
	@echo "[BSP] Copying test_elf_loader sample into RTEMS..."
	install -Dm644 $(BSP_DIR)/test_elf_loader/init.c \
		$(RTEMS_DIR)/testsuites/samples/test_elf_loader/init.c
	install -Dm644 $(BSP_DIR)/test_elf_loader/magia_elf.c \
		$(RTEMS_DIR)/testsuites/samples/test_elf_loader/magia_elf.c
	install -Dm644 $(BSP_DIR)/test_elf_loader/test_elf_loader.yml \
		$(RTEMS_DIR)/spec/build/testsuites/samples/test_elf_loader.yml
	install -Dm644 $(BSP_DIR)/test_elf_loader/optmagiaelfpath.yml \
		$(RTEMS_DIR)/spec/build/testsuites/samples/optmagiaelfpath.yml
	install -Dm644 $(BSP_DIR)/test_elf_loader/optmagiabindir.yml \
		$(RTEMS_DIR)/spec/build/testsuites/samples/optmagiabindir.yml
	@for x in $(OMP_SAMPLES); do \
		echo "[BSP] Copying test_omp_$$x sample into RTEMS..."; \
		install -Dm644 $(BSP_DIR)/test_omp_$$x/init.c \
			$(RTEMS_DIR)/testsuites/samples/test_omp_$$x/init.c && \
		install -Dm644 $(BSP_DIR)/test_omp_$$x/magia_elf.c \
			$(RTEMS_DIR)/testsuites/samples/test_omp_$$x/magia_elf.c && \
		install -Dm644 $(BSP_DIR)/test_omp_$$x/test_omp_$$x.yml \
			$(RTEMS_DIR)/spec/build/testsuites/samples/test_omp_$$x.yml || exit 1; \
	done
	@for x in $(OMPC_SAMPLES); do \
		echo "[BSP] Copying test_ompc_$$x sample into RTEMS..."; \
		for f in $(BSP_DIR)/test_ompc_$$x/*.[ch]; do \
			install -Dm644 $$f \
				$(RTEMS_DIR)/testsuites/samples/test_ompc_$$x/$$(basename $$f) || exit 1; \
		done; \
		install -Dm644 $(BSP_DIR)/test_ompc_$$x/test_ompc_$$x.yml \
			$(RTEMS_DIR)/spec/build/testsuites/samples/test_ompc_$$x.yml || exit 1; \
	done
	@echo "[BSP] Generating the OpenMP entry names of each sample from its MAGIA ELF..."
	$(foreach x,$(OMP_SAMPLES),$(PYTHON) $(GEN_OMP_ENTRIES) \
		$(RTEMS_DIR)/testsuites/samples/test_omp_$(x)/magia_omp_entries.h \
		$(call omp_elf,$(x)) &&) true
	@echo "[BSP] Installing samples group (RTEMS samples + Chips-IT samples)..."
	install -Dm644 $(BSP_DIR)/samples-grp.yml \
		$(RTEMS_DIR)/spec/build/testsuites/samples/grp.yml
	install -Dm644 $(BSP_DIR)/samplesgrpcxxgcc.yml \
		$(RTEMS_DIR)/spec/build/testsuites/samples/samplesgrpcxxgcc.yml
endif

# ============================================================
# Configure — run waf configure (depends on patch + config.ini)
# ============================================================		
.PHONY: configure
configure: gen-config-ini patch
	cd $(RTEMS_DIR) && \
	PATH=$(RTEMS_TOOLS)/bin:$$PATH \
	./waf configure \
		--out=$(RTEMS_OUT) \
		--prefix=$(PREFIX) \
		--rtems-bsps=$(RTEMS_BSP) \
		--rtems-tools=$(RTEMS_TOOLS) 

# ============================================================
# Build / install
# ============================================================
.PHONY: build
build: configure
	@# waf does not delete the .exe of a sample that is no longer enabled: remove
	@# the MAGIA samples, the enabled ones are linked again
	rm -f $(SAMPLES_BUILD_DIR)/test_elf_loader.exe \
		$(foreach x,$(OMP_SAMPLES),$(SAMPLES_BUILD_DIR)/test_omp_$(x).exe) \
		$(foreach x,$(OMPC_SAMPLES),$(SAMPLES_BUILD_DIR)/test_ompc_$(x).exe)
	cd $(RTEMS_DIR) && \
	PATH=$(RTEMS_TOOLS)/bin:$$PATH \
	./waf

.PHONY: install
install: build
	cd $(RTEMS_DIR) && \
	PATH=$(RTEMS_TOOLS)/bin:$$PATH \
	./waf install

.PHONY: all
all: install

# ============================================================
# Clean
# ============================================================
.PHONY: clean
clean:
	rm -f $(DTB_OUT) $(DTB_HEADER) $(DTS_GEN) $(BSP_DIR)/.cpu_freq_*
	rm -rf $(PREFIX)

.PHONY: distclean
distclean: clean
	cd $(RTEMS_DIR) && ./waf clean || true