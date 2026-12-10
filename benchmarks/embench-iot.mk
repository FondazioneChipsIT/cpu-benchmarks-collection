# Embench IoT 2.0: the benchmarks and the common support from the submodule,
# the board support from the platform port

bmarks := $(notdir $(wildcard $(BENCH_DIR)/src/*))

# Global scale factor and warm-up iterations (Embench defaults: 1 and 1)
EMBENCH_GSF    ?= 1
EMBENCH_WARMUP ?= 1

define get-bmark-srcs
$(wildcard $(BENCH_DIR)/src/$(1)/*.c)
endef

BENCH_COMMON_SRCS := $(BENCH_DIR)/support/main.c $(BENCH_DIR)/support/beebsc.c
BENCH_INCLUDES    := -I$(BENCH_DIR)/support
BENCH_CFLAGS      := -std=gnu17 -DHAVE_BOARDSUPPORT_H \
                     -DGLOBAL_SCALE_FACTOR=$(EMBENCH_GSF) -DWARMUP_HEAT=$(EMBENCH_WARMUP)
