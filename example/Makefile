# PSSR demo for the Nintendo 3DS: builds pssr_demo.3dsx against ../lib/libpssr.a (run `make` in the
# repository root first, or `make example` there).

ifeq ($(strip $(DEVKITPRO)),)
$(error Set DEVKITPRO to your devkitPro installation, e.g. export DEVKITPRO=/opt/devkitpro)
endif

DEVKITARM ?= $(DEVKITPRO)/devkitARM
CTRULIB   ?= $(DEVKITPRO)/libctru
TOOLS     := $(DEVKITPRO)/tools/bin

CC       := $(DEVKITARM)/bin/arm-none-eabi-gcc
PICASSO  := $(TOOLS)/picasso
BIN2S    := $(TOOLS)/bin2s
SMDHTOOL := $(TOOLS)/smdhtool
3DSXTOOL := $(TOOLS)/3dsxtool

TARGET := pssr_demo
BUILD  := build
PSSR   := ..

ARCH    := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
CFLAGS  := -g -O2 -Wall -Wextra -mword-relocations -ffunction-sections $(ARCH) -D__3DS__ -std=gnu11 \
           -I$(PSSR)/include -I$(CTRULIB)/include -I$(BUILD)
LDFLAGS := -specs=3dsx.specs -g $(ARCH) -Wl,-Map,$(BUILD)/$(TARGET).map
LIBS    := $(PSSR)/lib/libpssr.a -L$(CTRULIB)/lib -lcitro3d -lctru -lm

.PHONY: all clean

all: $(TARGET).3dsx

$(TARGET).3dsx: $(TARGET).elf $(BUILD)/$(TARGET).smdh
	$(3DSXTOOL) $< $@ --smdh=$(BUILD)/$(TARGET).smdh

$(TARGET).elf: $(BUILD)/main.o $(BUILD)/scene.shbin.o $(PSSR)/lib/libpssr.a
	$(CC) $(LDFLAGS) $(BUILD)/main.o $(BUILD)/scene.shbin.o $(LIBS) -o $@

$(BUILD)/main.o: source/main.c $(BUILD)/scene.shbin.o $(PSSR)/include/pssr/pssr.h
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/scene.shbin: source/scene.v.pica
	@mkdir -p $(BUILD)
	$(PICASSO) -o $@ $<

$(BUILD)/scene.shbin.o: $(BUILD)/scene.shbin
	cd $(BUILD) && $(BIN2S) -a 4 -H scene_shbin.h scene.shbin | $(CC) -x assembler-with-cpp $(ARCH) -c - -o scene.shbin.o

$(BUILD)/$(TARGET).smdh:
	@mkdir -p $(BUILD)
	$(SMDHTOOL) --create "PSSR demo" "Pica Scaled Resolution demo" "bukovinianforest" $(CTRULIB)/default_icon.png $@

$(PSSR)/lib/libpssr.a:
	$(MAKE) -C $(PSSR)

clean:
	rm -rf $(BUILD) $(TARGET).elf $(TARGET).3dsx
