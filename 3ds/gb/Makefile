# GB Studio 4.x Game Boy ROM linker using the original GBVM engine.
# PROJECT_BUILD_ROOT must contain the original compiler's generated src/data
# and include/data trees. GBDK_HOME must point to a compatible GBDK release.

GBVM_ROOT ?= $(abspath ../../appData/engine/gbvm)
GBDK_HOME ?=
PROJECT_BUILD_ROOT ?=
ROM_NAME ?= game
ROM_TITLE ?= GBSTUDIO
CART_TYPE ?= mbc5
COLOR_MODE ?= mono
SGB ?= 0
BATTERYLESS ?= 0
COMPILER_PRESET ?= 3000
BUILD_DIR ?= build
OBJ_DIR := $(BUILD_DIR)/obj
ROM_DIR := $(BUILD_DIR)/rom
LINK_FILE := $(BUILD_DIR)/linkfile.lk
ROM := $(ROM_DIR)/$(ROM_NAME).gb
LCC := $(GBDK_HOME)/bin/lcc

ifeq ($(strip $(GBDK_HOME)),)
$(error Set GBDK_HOME to the GBDK toolchain directory)
endif
ifeq ($(strip $(PROJECT_BUILD_ROOT)),)
$(error Set PROJECT_BUILD_ROOT to the generated GB Studio build directory)
endif
ifeq ($(wildcard $(GBVM_ROOT)/src/core/vm.c),)
$(error Original GBVM source is missing; initialize repository submodules)
endif
ifeq ($(wildcard $(PROJECT_BUILD_ROOT)/src/data),)
$(error Generated GB Studio project source directory is missing)
endif

ENGINE_SOURCES := $(shell find $(GBVM_ROOT)/src -type f \( -name '*.c' -o -name '*.s' \) | sort)
PROJECT_SOURCES := $(shell find $(PROJECT_BUILD_ROOT)/src/data -type f \( -name '*.c' -o -name '*.s' \) | sort)
SOURCES := $(ENGINE_SOURCES) $(PROJECT_SOURCES)
ENGINE_OBJECTS := $(patsubst $(GBVM_ROOT)/%,$(OBJ_DIR)/engine/%,$(ENGINE_SOURCES))
PROJECT_OBJECTS := $(patsubst $(PROJECT_BUILD_ROOT)/%,$(OBJ_DIR)/project/%,$(PROJECT_SOURCES))
OBJECTS := $(ENGINE_OBJECTS) $(PROJECT_OBJECTS)

CFLAGS := -I$(GBVM_ROOT)/include -I$(PROJECT_BUILD_ROOT)/include
CFLAGS += -I$(PROJECT_BUILD_ROOT)/include/data
CFLAGS += -Wa-I$(GBVM_ROOT)/include -Wa-I$(PROJECT_BUILD_ROOT)/include
CFLAGS += -Wa-I$(GBDK_HOME)/lib/small/asxxxx
CFLAGS += -Wf"--max-allocs-per-node $(COMPILER_PRESET)" -DHUGE_TRACKER
CFLAGS += $(if $(filter color color-only,$(COLOR_MODE)),-DCGB,)
CFLAGS += $(if $(filter 1,$(SGB)),-DSGB,)
CFLAGS += -DRUMBLE_ENABLE=$(if $(filter mbc3,$(CART_TYPE)),0x20u,0x08u)
LFLAGS := -autobank -Wb-ext=.rel -Wm-yoA -Wm-ya4 -Wl-j -Wl-m -Wl-w -Wm-yS
LFLAGS += -Wl-klib -Wl-g.STACK=0xDF00 -Wi-e
LFLAGS += -Wm-yn"$(shell echo $(ROM_TITLE) | tr -cd 'A-Za-z0-9' | cut -c1-15)"
LFLAGS += -Wl-l$(GBVM_ROOT)/lib/hUGEDriver.lib
LFLAGS += $(if $(filter mbc3,$(CART_TYPE)),-Wm-yt0x10,-Wm-yt0x1E)
LFLAGS += $(if $(filter color,$(COLOR_MODE)),-Wm-yc,)
LFLAGS += $(if $(filter color-only,$(COLOR_MODE)),-Wm-yC,)
LFLAGS += $(if $(filter 1,$(SGB)),-Wm-ys,)
LFLAGS += $(if $(filter 1,$(BATTERYLESS)),-DBATTERYLESS -Wb-reserve=15:4000 -Wb-reserve=14:4000 -Wb-reserve=13:4000 -Wb-reserve=12:4000 -Wl-g__start_save=12,-Wl-g__start_save=0)

.PHONY: all clean info
all: $(ROM)

info:
	@echo "GBVM: $(GBVM_ROOT)"
	@echo "GBDK: $(GBDK_HOME)"
	@echo "Project build: $(PROJECT_BUILD_ROOT)"
	@echo "Engine and project sources: $(words $(SOURCES))"

$(OBJ_DIR)/engine/%.o: $(GBVM_ROOT)/%
	@mkdir -p $(dir $@)
	GBDKDIR="$(GBDK_HOME)/" $(LCC) $(CFLAGS) -Wf-MMD -c -o "$@" "$<"

$(OBJ_DIR)/project/%.o: $(PROJECT_BUILD_ROOT)/%
	@mkdir -p $(dir $@)
	GBDKDIR="$(GBDK_HOME)/" $(LCC) $(CFLAGS) -Wf-MMD -c -o "$@" "$<"

$(LINK_FILE): $(OBJECTS)
	@mkdir -p $(dir $@)
	@rm -f "$@"
	@for object in $(OBJECTS); do echo "$$object" >> "$@"; done

$(ROM): $(LINK_FILE)
	@mkdir -p $(ROM_DIR)
	GBDKDIR="$(GBDK_HOME)/" $(LCC) $(LFLAGS) -o "$@" -Wl-f"$(LINK_FILE)"

clean:
	rm -rf "$(BUILD_DIR)"
