CXX := g++
CXXFLAGS := -std=c++20 -O2 -fwrapv -Wall -Wextra -Isrc

SRCS := src/main.cpp src/dol_loader.cpp src/rso_loader.cpp src/sdk_hle.cpp src/os_sched.cpp src/ios_hle.cpp src/rso_runtime.cpp src/gx.cpp src/gx_gl.cpp src/ax_hle.cpp src/dvd_hle.cpp src/video_sdl.cpp src/profiler.cpp $(wildcard src/generated/*.cpp) $(wildcard src/generated_rso/*.cpp)
OBJS := $(patsubst src/%.cpp,build/%.o,$(SRCS))
TARGET := build/swa_recomp
LDFLAGS := -ldl -pthread

HEADERS := $(wildcard src/*.hpp src/generated/*.hpp)

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDFLAGS)

build/generated/recomp_funcs.o: src/generated/recomp_funcs.cpp $(HEADERS)
	@mkdir -p $(dir $@)
	$(CXX) -std=c++20 -O0 -Wall -Wextra -Isrc -c -o $@ $<

build/generated/%.o: src/generated/%.cpp src/ppc_context.hpp src/memory.hpp src/sdk_hle.hpp
	@mkdir -p $(dir $@)
	$(CXX) -std=c++20 -O2 -fwrapv -Wall -Wextra -Isrc -c -o $@ $<

build/generated_rso/%.o: src/generated_rso/%.cpp src/rso_runtime.hpp src/ppc_context.hpp src/memory.hpp src/sdk_hle.hpp
	@mkdir -p $(dir $@)
	$(CXX) -std=c++20 -O2 -fwrapv -Wall -Wextra -Isrc -c -o $@ $<

build/%.o: src/%.cpp $(HEADERS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

test: $(TARGET)
	timeout 10 ./$(TARGET) --test extracted/DATA

clean:
	rm -rf build

.PHONY: all test clean
