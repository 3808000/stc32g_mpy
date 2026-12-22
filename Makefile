# STC32G144K246 MicroPython-compatible firmware
#
# Targets:
#   make host       - build PC simulator/REPL and run host tests
#   make test       - build host runner and execute test suite
#   make firmware   - build STC32G144K246 firmware (MCS-251, SDCC)
#   make keil       - build STC32G144K246 firmware with Keil C251 (tools/keil/build.py)
#   make size       - show target firmware memory usage
#   make clean      - remove build outputs
#
# Requirements:
#   - host: gcc, make, python3
#   - firmware: SDCC mcs251 toolchain at $(MCS251_BIN) (default ~/.local/sdcc-mcs251/bin)
#   - keil: Keil C251 at $(KEIL_ROOT) (default D:/KEIL5/KEIL251 on Windows)
#   - sibling library: ../Seekfree_STC32G144K_100Pin_Opensource_Library

ROOT       := $(patsubst %/,%,$(dir $(abspath $(lastword $(MAKEFILE_LIST)))))
LIBROOT    ?= $(abspath $(ROOT)/../Seekfree_STC32G144K_100Pin_Opensource_Library)
PYTHON     ?= python3
MCS251_BIN ?= $(HOME)/.local/sdcc-mcs251/bin

SDCC       ?= $(MCS251_BIN)/sdcc
SDAR       ?= $(MCS251_BIN)/sdar
SDAS251    ?= $(MCS251_BIN)/sdas251
PACKIHX    ?= $(MCS251_BIN)/packihx

BUILD      ?= $(ROOT)/build-mpy
INC_LIB    := $(LIBROOT)/sdcc/include
TOOLS_LIB  := $(LIBROOT)/sdcc/tools

WARN_FLAGS ?= --disable-warning 85 --disable-warning 93 --disable-warning 94 \
              --disable-warning 110 --disable-warning 126 --disable-warning 158 \
              --disable-warning 165 --disable-warning 196 --disable-warning 211 \
              --disable-warning 283 --disable-warning 291 --disable-warning 322 \
              --disable-warning 356 --disable-warning 357 --disable-warning 360

SDCC_FLAGS := -mmcs251 --model-large --std-c11 --opt-code-size --stack-auto \
              --int-long-reent $(WARN_FLAGS)
CPP_DEFS   := --include $(INC_LIB)/sdcc_compat.h \
              -Dedata= -Dxdata=__xdata -Dcode=__code -Dbit=__bit -Dfar=__far

LIB_INC_DIRS := $(sort $(shell find "$(LIBROOT)/sdcc/port/libraries" -type d))
INCLUDES   := -I$(ROOT)/src -I$(ROOT)/firmware -I$(ROOT)/firmware/override \
              -I$(INC_LIB) $(addprefix -I,$(LIB_INC_DIRS))

CFLAGS     := $(SDCC_FLAGS) $(CPP_DEFS) $(INCLUDES)
# Extended-flash layout for the full interpreter:
#   CSEG starts after user EEPROM at FC:3000 or higher (default FC:6800).
#   CSEG2 starts above HOME/GSINIT at FF:0000.
# STC-ISP requires at least 2 KiB of user EEPROM even without internal files.
ifneq ($(filter-out host test keil keil-clean clean help,$(or $(MAKECMDGOALS),all)),)
ifeq ($(origin MCS251_CSEG_BASE),undefined)
MCS251_CSEG_BASE := $(shell $(PYTHON) "$(ROOT)/tools/keil/build.py" --print-code-base)
ifeq ($(strip $(MCS251_CSEG_BASE)),)
  $(error Cannot determine EEPROM reservation. Check PYTHON and src/mpy_config.h)
endif
endif
endif
MCS251_CSEG2_BASE ?= 0xFF0700

ifeq ($(strip $(MCS251_CSEG_BASE)),)
  MCS251_EXTRA_LDFLAGS :=
  MCS251_EXTRA_HEXFLAGS :=
else
  MCS251_EXTRA_LDFLAGS := '-Wl-b CSEG=$(MCS251_CSEG_BASE)'
  MCS251_EXTRA_HEXFLAGS := --code-base $(MCS251_CSEG_BASE)
endif
ifneq ($(strip $(MCS251_CSEG2_BASE)),)
  MCS251_EXTRA_LDFLAGS += '-Wl-b CSEG2=$(MCS251_CSEG2_BASE)'
endif

LDFLAGS    := $(SDCC_FLAGS) --code-loc 0xFF0000 --iram-size 0x4000 \
              --xram-loc 0x010000 --xram-size 0x20000 --stack-size 1 \
              $(MCS251_EXTRA_LDFLAGS)

# --- source lists -----------------------------------------------------------
# Large optional modules compiled into the second code segment (CSEG2).
CSEG2_NAMES       ?= mp_builtins.c mp_extra_modules.c mp_error.c mp_machine.c mp_repl.c mp_mem.c
CSEG2_FW_NAMES    ?= hal_timer.c

CORE_ALL_SRCS := $(sort $(wildcard $(ROOT)/src/*.c))
CSEG2_SRCS    := $(addprefix $(ROOT)/src/,$(CSEG2_NAMES))
CORE_SRCS     := $(filter-out $(CSEG2_SRCS),$(CORE_ALL_SRCS))
FW_ALL_SRCS   := $(sort $(wildcard $(ROOT)/firmware/*.c))
CSEG2_FW_SRCS := $(addprefix $(ROOT)/firmware/,$(CSEG2_FW_NAMES))
FW_SRCS       := $(filter-out $(CSEG2_FW_SRCS),$(FW_ALL_SRCS))
PORT_SRCS  := $(LIBROOT)/sdcc/src/xfr.c $(LIBROOT)/sdcc/src/closed_lib_stubs.c

# Only link the peripheral modules actually used by the firmware.  Keeping this
# list tight matters: all selected objects go into the 64KB FF:0000 image and
# the MCU has a 16KB edata stack / 64KB code window in the default layout.
LIB_REL_SRCS := \
    zf_driver/zf_driver_gpio.c \
    zf_driver/zf_driver_delay.c \
    zf_driver/zf_driver_timer.c \
    zf_driver/zf_driver_adc.c \
    zf_driver/zf_driver_pwm.c \
    zf_driver/zf_driver_uart.c \
    zf_driver/zf_driver_usb_cdc.c \
    zf_common/zf_common_clock.c \
    zf_components/stc32g_usb_lib/usb.c \
    zf_components/stc32g_usb_lib/usb_desc.c \
    zf_components/stc32g_usb_lib/usb_req_std.c \
    zf_components/stc32g_usb_lib/usb_req_class.c \
    zf_components/stc32g_usb_lib/usb_req_vendor.c \
    zf_components/stc32g_usb_lib/util.c

LIB_SRCS   := $(addprefix $(LIBROOT)/sdcc/port/libraries/,$(LIB_REL_SRCS))
ASM_SRC    := $(LIBROOT)/sdcc/src/mcs251_startup.asm

CORE_OBJS  := $(addprefix $(BUILD)/obj/core/,$(notdir $(CORE_SRCS:.c=.rel)))
CSEG2_OBJS := $(addprefix $(BUILD)/obj/cseg2/,$(notdir $(CSEG2_SRCS:.c=.rel)))
FW_OBJS    := $(addprefix $(BUILD)/obj/fw/,$(notdir $(FW_SRCS:.c=.rel)))
CSEG2_FW_OBJS := $(addprefix $(BUILD)/obj/cseg2fw/,$(notdir $(CSEG2_FW_SRCS:.c=.rel)))
PORT_OBJS  := $(addprefix $(BUILD)/obj/port/,$(notdir $(PORT_SRCS:.c=.rel)))
LIB_OBJS   := $(addprefix $(BUILD)/obj/lib/,$(LIB_REL_SRCS:.c=.rel))
ASM_OBJ    := $(BUILD)/obj/port/mcs251_startup.rel

LIB_FILE   := $(BUILD)/stc_mpy.lib
IHX        := $(BUILD)/firmware.ihx
HEX        := $(BUILD)/firmware.hex
BIN        := $(BUILD)/firmware.bin
MAP        := $(BUILD)/firmware.map

.PHONY: all host test firmware keil keil-clean size clean help

all: firmware

help:
	@sed -n '2,17p' $(firstword $(MAKEFILE_LIST))

# --- host simulator ---------------------------------------------------------
host:
	@$(MAKE) -C host

test: host
	@$(MAKE) -C host test PYTHON="$(PYTHON)" $(if $(strip $(MPY_HOST)),MPY_HOST="$(abspath $(MPY_HOST))")

# --- firmware build ---------------------------------------------------------
firmware: $(HEX) $(BIN)

$(BUILD)/obj/core/%.rel: $(ROOT)/src/%.c
	@mkdir -p $(dir $@)
	@printf '  CC  src/%s\n' $(notdir $<)
	@SDCC_REAL='$(SDCC)' $(TOOLS_LIB)/mcs251-cc.sh $(CFLAGS) -c $< -o $@

$(BUILD)/obj/cseg2/%.rel: $(ROOT)/src/%.c
	@mkdir -p $(dir $@)
	@printf '  CC  src/%s [CSEG2]\n' $(notdir $<)
	@SDCC_REAL='$(SDCC)' $(TOOLS_LIB)/mcs251-cc.sh $(CFLAGS) --codeseg CSEG2 -c $< -o $@

$(BUILD)/obj/cseg2fw/%.rel: $(ROOT)/firmware/%.c
	@mkdir -p $(dir $@)
	@printf '  CC  firmware/%s [CSEG2]\n' $(notdir $<)
	@SDCC_REAL='$(SDCC)' $(TOOLS_LIB)/mcs251-cc.sh $(CFLAGS) --codeseg CSEG2 -c $< -o $@

$(BUILD)/obj/fw/%.rel: $(ROOT)/firmware/%.c
	@mkdir -p $(dir $@)
	@printf '  CC  firmware/%s\n' $(notdir $<)
	@SDCC_REAL='$(SDCC)' $(TOOLS_LIB)/mcs251-cc.sh $(CFLAGS) -c $< -o $@

$(BUILD)/obj/port/%.rel: $(LIBROOT)/sdcc/src/%.c
	@mkdir -p $(dir $@)
	@printf '  CC  sdcc/src/%s\n' $(notdir $<)
	@SDCC_REAL='$(SDCC)' $(TOOLS_LIB)/mcs251-cc.sh $(CFLAGS) -c $< -o $@

$(BUILD)/obj/lib/%.rel: $(LIBROOT)/sdcc/port/libraries/%.c
	@mkdir -p $(dir $@)
	@printf '  CC  lib/%s\n' $(notdir $<)
	@SDCC_REAL='$(SDCC)' $(TOOLS_LIB)/mcs251-cc.sh $(CFLAGS) -c $< -o $@

$(ASM_OBJ): $(ASM_SRC)
	@mkdir -p $(dir $@)
	@printf '  AS  mcs251_startup.asm\n'
	@$(SDAS251) -ols $@ $<

$(LIB_FILE): $(CORE_OBJS) $(CSEG2_OBJS) $(PORT_OBJS) $(LIB_OBJS)
	@mkdir -p $(BUILD)
	@rm -f $@
	@printf '  AR  %s\n' $(notdir $@)
	@$(SDAR) -rc $@ $^

$(IHX): $(FW_OBJS) $(CSEG2_FW_OBJS) $(ASM_OBJ) $(LIB_FILE)
	@printf '  LD  %s\n' $(notdir $@)
	@$(SDCC) $(LDFLAGS) -L$(BUILD) -lstc_mpy $(FW_OBJS) $(CSEG2_FW_OBJS) $(ASM_OBJ) -o $@

$(HEX) $(BIN) &: $(IHX) $(TOOLS_LIB)/mcs251_firmware.py
	@printf '  HEX %s\n' $(notdir $@)
	@$(PYTHON) $(TOOLS_LIB)/mcs251_firmware.py $(IHX) --map $(MAP) \
	    --hex $(HEX) --bin $(BIN) --packihx $(PACKIHX) $(MCS251_EXTRA_HEXFLAGS)

size: $(IHX)
	@echo "=== STC32G144K246 mpy firmware memory ==="
	@awk '/Other memory:/{show=1} show' $(BUILD)/firmware.mem

# --- Keil C251 alternate build (higher code density) -----------------------
KEIL_ROOT ?= D:/KEIL5/KEIL251

keil:
	@$(PYTHON) $(ROOT)/tools/keil/build.py

keil-clean:
	@rm -rf $(ROOT)/build-keil

clean:
	@rm -rf $(BUILD)
	@$(MAKE) -C host clean 2>/dev/null || true
