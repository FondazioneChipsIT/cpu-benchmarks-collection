# Root of the Cheshire software install (override as needed)
PLATFORM_SW_ROOT ?=

# Directories within PLATFORM_SDK_ROOT
PLAT_MEMORY      ?= dram spm
PLAT_INCLUDE_DIR := $(PLATFORM_SW_ROOT)/include
PLAT_LIB_DIR     := $(PLATFORM_SW_ROOT)/lib
PLAT_LD_DIR      := $(PLATFORM_SW_ROOT)/link

# ISA, optimisation level and further code generation flags of the benchmarks
CHS_MARCH   ?= rv64gc_zifencei
CHS_OPT     ?= -O3
CHS_CODEGEN ?= -mstrict-align -fno-builtin -fuse-linker-plugin -flto -Wl,-flto

PLAT_FLAGS   = -DOT_PLATFORM_RV32 -march=$(CHS_MARCH) -mabi=lp64d $(CHS_OPT) $(CHS_CODEGEN) -Wall -Wextra -static -ffunction-sections -fdata-sections -frandom-seed=cheshire
PLAT_CFLAGS  = $(PLAT_FLAGS) -ggdb -mcmodel=medany -mexplicit-relocs -fverbose-asm -pipe -Wno-error=return-mismatch -Wno-error=implicit-int -Wno-error=implicit-function-declaration
PLAT_LDFLAGS = $(PLAT_FLAGS) -nostartfiles -Wl,--gc-sections -Wl,-L$(PLAT_LD_DIR) -Wl,-L$(PLAT_LIB_DIR)

# Optional: a fixed core frequency in Hz instead of measuring it against the RTC,
# and the SoC scratch register marking the timed region (see chs_bench.h)
CHS_CORE_FREQ   ?=
CHS_ROI_SCRATCH ?=
ifneq ($(CHS_CORE_FREQ),)
PLAT_CFLAGS += -DCHS_CORE_FREQ=$(CHS_CORE_FREQ)
endif
ifneq ($(CHS_ROI_SCRATCH),)
PLAT_CFLAGS += -DCHS_ROI_SCRATCH=$(CHS_ROI_SCRATCH)
endif

# Include paths
PLAT_INCLUDES = \
	-I$(ROOT)/target/cheshire/include \
	-I$(PLAT_INCLUDE_DIR) \
	-I$(PLATFORM_SW_ROOT)/deps/printf \
        -I$(CHS_LLC_DIR)/sw/include \
        -I$(AXIRTROOT)/sw/lib \
        -I$(OTPROOT) \
        -I$(OTPROOT)/sw/include

# Libraries to link against
# Assumes libcheshire.a lives in $(PLAT_LIB_DIR)
PLAT_LIBS     := -lcheshire
PLAT_LIBS     += -lm
