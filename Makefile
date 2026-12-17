# PSSR static library for devkitARM (Nintendo 3DS).
#
#   make                  lib/libpssr.a
#   make install          headers + library into $(PREFIX) (default: devkitPro portlibs)
#   make example          example/pssr_demo.3dsx
#   make test             host tests (CMake + a host C++ compiler, no devkitPro needed)
#   make clean

ifeq ($(MAKECMDGOALS),test)
else ifeq ($(strip $(DEVKITPRO)),)
$(error Set DEVKITPRO to your devkitPro installation, e.g. export DEVKITPRO=/opt/devkitpro)
endif

DEVKITARM ?= $(DEVKITPRO)/devkitARM
CTRULIB   ?= $(DEVKITPRO)/libctru
PREFIX    ?= $(DEVKITPRO)/portlibs/3ds

CC      := $(DEVKITARM)/bin/arm-none-eabi-gcc
CXX     := $(DEVKITARM)/bin/arm-none-eabi-g++
AR      := $(DEVKITARM)/bin/arm-none-eabi-gcc-ar
PICASSO := $(DEVKITPRO)/tools/bin/picasso
BIN2S   := $(DEVKITPRO)/tools/bin/bin2s

BUILD := build
LIB   := lib/libpssr.a

ARCH     := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
CXXFLAGS := -g -O2 -Wall -Wextra -mword-relocations -ffunction-sections -fdata-sections $(ARCH) \
            -D__3DS__ -std=gnu++17 -fno-rtti -fno-exceptions
INCLUDES := -Iinclude -Isrc -I$(BUILD) -I$(CTRULIB)/include

SRCS := config.cpp drs.cpp pass.cpp pssr.cpp target.cpp
OBJS := $(addprefix $(BUILD)/,$(SRCS:.cpp=.o)) $(BUILD)/pssr_reconstruct.shbin.o

.PHONY: all install uninstall example test clean

all: $(LIB)

$(LIB): $(OBJS)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(AR) rcs $@ $^

$(BUILD)/%.o: src/%.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(INCLUDES) -MMD -MP -c $< -o $@

# Shader: assembled by picasso, embedded with bin2s (symbols pssr_reconstruct_shbin[_size]).
$(BUILD)/pssr_reconstruct.shbin: shaders/pssr_reconstruct.v.pica
	@mkdir -p $(BUILD)
	$(PICASSO) -o $@ $<

$(BUILD)/pssr_reconstruct.shbin.o: $(BUILD)/pssr_reconstruct.shbin
	cd $(BUILD) && $(BIN2S) -a 4 -H pssr_reconstruct_shbin.h pssr_reconstruct.shbin | \
		$(CC) -x assembler-with-cpp $(ARCH) -c - -o pssr_reconstruct.shbin.o

$(BUILD)/pass.o: $(BUILD)/pssr_reconstruct.shbin.o

install: $(LIB)
	install -d $(DESTDIR)$(PREFIX)/lib $(DESTDIR)$(PREFIX)/include/pssr
	install -m 644 $(LIB) $(DESTDIR)$(PREFIX)/lib/libpssr.a
	install -m 644 include/pssr/pssr.h $(DESTDIR)$(PREFIX)/include/pssr/pssr.h

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/lib/libpssr.a $(DESTDIR)$(PREFIX)/include/pssr/pssr.h
	-rmdir $(DESTDIR)$(PREFIX)/include/pssr

example: $(LIB)
	$(MAKE) -C example

test:
	cmake -S tests -B build-host -DCMAKE_BUILD_TYPE=Debug
	cmake --build build-host -j
	./build-host/pssr_tests
	./build-host/pssr_api_tests

clean:
	rm -rf $(BUILD) lib build-host
	$(MAKE) -C example clean

-include $(OBJS:.o=.d)
