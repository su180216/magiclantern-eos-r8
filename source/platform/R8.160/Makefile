MODEL = R8
FW_VERSION = 160

TOP_DIR = ../..

AUTOEXEC_BASE = 0x800000
FIR_BASE = 0x800120

FIRMWARE_ID = 0x80000487
MAIN_FIRMWARE_ADDR = 0xE0100000

# user_mem_start from 1.6.0 cstart struct (0x18fed7 & ~7 + 0x800)
RESTARTSTART = 0x1906d0

# Cortex A9, binaries loaded as Thumb
CFLAGS_PLATFORM = -mthumb -mlong-calls
PLATFORM_ARCH = armv7-a

ML_BOOT_OBJ = boot-d678.o
ML_SRC_EXTRA_OBJS += $(BUILD_DIR)/function_overrides.o

include ../Makefile
.DEFAULT_GOAL := $(BUILD_DIR)/cam_complete
