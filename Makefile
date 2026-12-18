CXX := g++
LTO_FLAGS := $(if $(filter 1,$(LTO)),-flto=auto,)
OPT_FLAGS := -fno-semantic-interposition -fno-plt -ffunction-sections -fdata-sections -fno-math-errno -fno-trapping-math -fno-stack-protector $(LTO_FLAGS) $(PGO_FLAGS)
ARCH_FLAGS ?= -march=native
CXXFLAGS := -std=c++20 -O3 $(ARCH_FLAGS) -fwrapv $(OPT_FLAGS) -Wall -Wextra -Isrc $(shell pkg-config --cflags freetype2 libpng)

SRCS := src/main.cpp src/dol_loader.cpp src/rso_loader.cpp src/sdk_hle.cpp src/os_sched.cpp src/ios_hle.cpp src/rso_runtime.cpp src/gx.cpp src/gx_gl.cpp src/ax_hle.cpp src/dvd_hle.cpp src/video_sdl.cpp src/profiler.cpp src/gfx_config.cpp src/gx_post.cpp src/ui_graphics_menu.cpp src/ui_option_entry.cpp src/ui_game_assets.cpp src/ui_text.cpp src/logger.cpp src/input_remap.cpp src/discord_rpc.cpp src/freecam.cpp src/installer.cpp $(wildcard src/generated/*.cpp) $(wildcard src/generated_rso/*.cpp)
OBJS := $(patsubst src/%.cpp,build/%.o,$(SRCS))
TARGET := build/swa_recomp
LDFLAGS := -Wl,--gc-sections -ldl -pthread $(shell pkg-config --libs freetype2 libpng) $(LTO_FLAGS) $(PGO_LDFLAGS)

HEADERS := $(wildcard src/*.hpp src/generated/*.hpp)

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDFLAGS)

build/generated/recomp_funcs.o: src/generated/recomp_funcs.cpp $(HEADERS)
	@mkdir -p $(dir $@)
	$(CXX) -std=c++20 -O0 -Wall -Wextra -Isrc -c -o $@ $<

build/generated/%.o: src/generated/%.cpp src/ppc_context.hpp src/memory.hpp src/sdk_hle.hpp
	@mkdir -p $(dir $@)
	$(CXX) -std=c++20 -O3 $(ARCH_FLAGS) -fwrapv $(OPT_FLAGS) -Wall -Wextra -Isrc -c -o $@ $<

build/generated_rso/%.o: src/generated_rso/%.cpp src/rso_runtime.hpp src/ppc_context.hpp src/memory.hpp src/sdk_hle.hpp
	@mkdir -p $(dir $@)
	$(CXX) -std=c++20 -O3 $(ARCH_FLAGS) -fwrapv $(OPT_FLAGS) -Wall -Wextra -Isrc -c -o $@ $<

build/%.o: src/%.cpp $(HEADERS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

test: $(TARGET)
	timeout 10 ./$(TARGET) --test extracted/DATA

clean:
	rm -rf build

pgo-gen:
	$(MAKE) clean
	$(MAKE) -j$$(nproc) PGO_FLAGS="-fprofile-generate=build/pgo" PGO_LDFLAGS="-fprofile-generate=build/pgo"

pgo-use:
	rm -f $(OBJS)
	$(MAKE) -j$$(nproc) PGO_FLAGS="-fprofile-use=build/pgo -fprofile-correction"

.PHONY: all test clean pgo-gen pgo-use
