# Embench DSP 1.0: the benchmarks, the CMSIS-DSP subset and the common support
# from the submodule, the board support from the platform port

bmarks := $(notdir $(wildcard $(BENCH_DIR)/src/*))

EMBENCH_DSP_LIB_DIRS := BasicMathFunctions CommonTables ComplexMathFunctions \
                        FilteringFunctions TransformFunctions

define get-bmark-srcs
$(wildcard $(BENCH_DIR)/src/$(1)/*.c)
endef

BENCH_COMMON_SRCS := $(wildcard $(BENCH_DIR)/support/*.c) \
                     $(foreach d,$(EMBENCH_DSP_LIB_DIRS),$(wildcard $(BENCH_DIR)/lib/src/$(d)/*.c))
BENCH_INCLUDES    := -I$(BENCH_DIR)/support -I$(BENCH_DIR)/lib/include
BENCH_CFLAGS      := -std=gnu17 -include printf.h -Wl,--wrap=main
