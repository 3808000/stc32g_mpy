# Host build for the STC32G MicroPython-compatible firmware.
# Run from the project root with: make -C host

CC      = gcc
CFLAGS  ?= -std=c11 -Wall -Wextra -g -O3 -DHOST_TEST
CPPFLAGS ?= -I../src -I.
LDFLAGS ?=
LDLIBS  ?= -lm
PYTHON  ?= python3

BUILD_DIR := build
SRC_DIR   := ../src
SRC_C     := $(wildcard $(SRC_DIR)/*.c)

# Internal-flash backend (default)
INT_DIR       := $(BUILD_DIR)/internal
INT_DEF       := -DMP_FS_BACKEND=2
INT_SRC_OBJS  := $(patsubst $(SRC_DIR)/%.c,$(INT_DIR)/src_%.o,$(SRC_C))
INT_HOST_OBJS := $(INT_DIR)/hal_host.o $(INT_DIR)/main.o

# W25Q64 backend
W25_DIR       := $(BUILD_DIR)/w25
W25_DEF       := -DMP_FS_BACKEND=1
W25_SRC_OBJS  := $(patsubst $(SRC_DIR)/%.c,$(W25_DIR)/src_%.o,$(SRC_C))
W25_HOST_OBJS := $(W25_DIR)/hal_host.o $(W25_DIR)/main.o

# Standalone REPL unit test
REPL_DIR  := $(BUILD_DIR)/repl
REPL_OBJS := $(REPL_DIR)/test_repl.o $(REPL_DIR)/mp_repl.o

HAL_TEST_OBJS := $(INT_DIR)/test_host_hal.o $(INT_DIR)/hal_host.o
BOOT_INT_OBJS := $(INT_DIR)/test_boot.o $(INT_DIR)/hal_host.o $(INT_SRC_OBJS)
BOOT_W25_OBJS := $(W25_DIR)/test_boot.o $(W25_DIR)/hal_host.o $(W25_SRC_OBJS)
BOOT_INT_BIN  := $(BUILD_DIR)/test_boot_internal
BOOT_W25_BIN  := $(BUILD_DIR)/test_boot_w25
PROBE_BIN     := $(BUILD_DIR)/test_boot_probe
PROBE_OBJS    := $(filter-out $(INT_DIR)/src_mp_fs.o $(INT_DIR)/src_mp_vfs.o $(INT_DIR)/test_boot.o,$(BOOT_INT_OBJS)) \
                 $(INT_DIR)/probe_fs.o $(INT_DIR)/probe_vfs.o $(INT_DIR)/probe_boot.o

DEPS := $(INT_SRC_OBJS:.o=.d) $(INT_HOST_OBJS:.o=.d) \
        $(W25_SRC_OBJS:.o=.d) $(W25_HOST_OBJS:.o=.d) \
        $(HAL_TEST_OBJS:.o=.d) $(REPL_OBJS:.o=.d) \
        $(INT_DIR)/test_boot.d $(W25_DIR)/test_boot.d \
        $(INT_DIR)/probe_fs.d $(INT_DIR)/probe_vfs.d $(INT_DIR)/probe_boot.d

ifneq ($(strip $(MPY_HOST)),)
TEST_HOSTS  := $(MPY_HOST)
SCRIPT_DEPS :=
else
TEST_HOSTS  := $(abspath mpy_host) $(abspath mpy_host_w25)
SCRIPT_DEPS := mpy_host mpy_host_w25
endif

.PHONY: all clean test test_hal test_repl test_boot test_scripts

all: mpy_host

mpy_host: $(INT_SRC_OBJS) $(INT_HOST_OBJS)
	$(CC) $(CFLAGS) $(INT_HOST_OBJS) $(INT_SRC_OBJS) -o $@ $(LDFLAGS) $(LDLIBS)

mpy_host_w25: $(W25_SRC_OBJS) $(W25_HOST_OBJS)
	$(CC) $(CFLAGS) $(W25_HOST_OBJS) $(W25_SRC_OBJS) -o $@ $(LDFLAGS) $(LDLIBS)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(INT_DIR) $(W25_DIR) $(REPL_DIR): | $(BUILD_DIR)
	mkdir -p $@

$(INT_DIR)/src_%.o: $(SRC_DIR)/%.c | $(INT_DIR)
	$(CC) $(CFLAGS) $(CPPFLAGS) $(INT_DEF) -MMD -MP -c $< -o $@

$(W25_DIR)/src_%.o: $(SRC_DIR)/%.c | $(W25_DIR)
	$(CC) $(CFLAGS) $(CPPFLAGS) $(W25_DEF) -MMD -MP -c $< -o $@

$(INT_DIR)/%.o: %.c | $(INT_DIR)
	$(CC) $(CFLAGS) $(CPPFLAGS) $(INT_DEF) -MMD -MP -c $< -o $@

$(W25_DIR)/%.o: %.c | $(W25_DIR)
	$(CC) $(CFLAGS) $(CPPFLAGS) $(W25_DEF) -MMD -MP -c $< -o $@

$(REPL_DIR)/%.o: %.c | $(REPL_DIR)
	$(CC) $(CFLAGS) $(CPPFLAGS) -MMD -MP -c $< -o $@

$(INT_DIR)/test_host_hal.o: ../tests/test_host_hal.c | $(INT_DIR)
	$(CC) $(CFLAGS) $(CPPFLAGS) $(INT_DEF) -MMD -MP -c $< -o $@

$(INT_DIR)/test_boot.o: ../tests/test_boot.c | $(INT_DIR)
	$(CC) $(CFLAGS) $(CPPFLAGS) $(INT_DEF) -MMD -MP -c $< -o $@

$(W25_DIR)/test_boot.o: ../tests/test_boot.c | $(W25_DIR)
	$(CC) $(CFLAGS) $(CPPFLAGS) $(W25_DEF) -MMD -MP -c $< -o $@

$(REPL_DIR)/test_repl.o: ../tests/test_repl.c | $(REPL_DIR)
	$(CC) $(CFLAGS) $(CPPFLAGS) -MMD -MP -c $< -o $@

$(REPL_DIR)/mp_repl.o: $(SRC_DIR)/mp_repl.c | $(REPL_DIR)
	$(CC) $(CFLAGS) $(CPPFLAGS) -MMD -MP -c $< -o $@

$(BOOT_INT_BIN): $(BOOT_INT_OBJS)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS) $(LDLIBS)

$(BOOT_W25_BIN): $(BOOT_W25_OBJS)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS) $(LDLIBS)

test_hal: $(HAL_TEST_OBJS)
	$(CC) $(CFLAGS) $(HAL_TEST_OBJS) -o $(BUILD_DIR)/test_host_hal $(LDFLAGS) $(LDLIBS)
	./$(BUILD_DIR)/test_host_hal

test_repl: $(REPL_OBJS)
	$(CC) $(CFLAGS) $(REPL_OBJS) -o $(BUILD_DIR)/test_repl $(LDFLAGS) $(LDLIBS)
	./$(BUILD_DIR)/test_repl

$(INT_DIR)/probe_%.o: $(SRC_DIR)/mp_%.c | $(INT_DIR)
	$(CC) $(CFLAGS) $(CPPFLAGS) $(INT_DEF) -DMP_FS_PROBE=1 -MMD -MP -c $< -o $@

$(INT_DIR)/probe_boot.o: ../tests/test_boot.c | $(INT_DIR)
	$(CC) $(CFLAGS) $(CPPFLAGS) $(INT_DEF) -DMP_FS_PROBE=1 -MMD -MP -c $< -o $@

$(PROBE_BIN): $(PROBE_OBJS)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS) $(LDLIBS)

test_boot: $(BOOT_INT_BIN) $(BOOT_W25_BIN) $(PROBE_BIN)
	./$(BOOT_INT_BIN)
	./$(BOOT_W25_BIN)
	./$(PROBE_BIN)

test_scripts: $(SCRIPT_DEPS)
	@for h in $(TEST_HOSTS); do \
		if [ ! -f "$$h" ] && [ -f "$$h.exe" ]; then h="$$h.exe"; fi; \
		echo "== host scripts: $$h =="; \
		MPY_HOST="$$h" $(PYTHON) ../tests/run_tests.py || exit 1; \
	done

test: test_hal test_repl test_boot test_scripts

clean:
	rm -rf $(BUILD_DIR) mpy_host mpy_host.exe mpy_host_w25 mpy_host_w25.exe

-include $(DEPS)
