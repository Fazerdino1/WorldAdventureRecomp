#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

MINGW_SYS="/usr/x86_64-w64-mingw32/sys-root/mingw"
CXX="x86_64-w64-mingw32-g++"
STRIP="x86_64-w64-mingw32-strip"

if ! command -v "$CXX" >/dev/null 2>&1; then
    echo "Error: $CXX not found" >&2
    exit 1
fi

MK_FILE="/tmp/swa_mingw.mk"
cat > "$MK_FILE" <<EOF
CXX := $CXX
OPT_FLAGS := -fno-semantic-interposition -ffunction-sections -fdata-sections
CXXFLAGS := -std=c++20 -O3 -march=x86-64-v2 -fwrapv \$(OPT_FLAGS) -Wall -Wextra -Isrc -I$MINGW_SYS/include -I$MINGW_SYS/include/freetype2 -I$MINGW_SYS/include/libpng16
SRCS := src/main.cpp src/dol_loader.cpp src/rso_loader.cpp src/sdk_hle.cpp src/os_sched.cpp src/ios_hle.cpp src/rso_runtime.cpp src/gx.cpp src/gx_gl.cpp src/ax_hle.cpp src/dvd_hle.cpp src/video_sdl.cpp src/profiler.cpp src/gfx_config.cpp src/gx_post.cpp src/ui_graphics_menu.cpp src/ui_option_entry.cpp src/ui_game_assets.cpp src/ui_text.cpp src/logger.cpp src/input_remap.cpp src/discord_rpc.cpp src/freecam.cpp src/installer.cpp \$(wildcard src/generated/*.cpp) \$(wildcard src/generated_rso/*.cpp)
OBJS := \$(patsubst src/%.cpp,build-win/%.o,\$(SRCS))
TARGET := dist-win/SonicUnleashedRecompiled.exe
LDFLAGS := -Wl,--gc-sections -L$MINGW_SYS/lib -lfreetype -lpng16 -lz -lcomdlg32 -lgdi32 -luser32 -lshell32 -ladvapi32 -lpthread

all: \$(TARGET)

\$(TARGET): \$(OBJS)
	@mkdir -p \$(dir \$@)
	\$(CXX) \$(CXXFLAGS) -o \$@ \$^ \$(LDFLAGS)

build-win/generated/recomp_funcs.o: src/generated/recomp_funcs.cpp
	@mkdir -p \$(dir \$@)
	\$(CXX) -std=c++20 -O0 -Wa,-mbig-obj -Wall -Wextra -Isrc -c -o \$@ \$<

build-win/generated/%.o: src/generated/%.cpp
	@mkdir -p \$(dir \$@)
	\$(CXX) -std=c++20 -O2 -march=x86-64-v2 -Wa,-mbig-obj -fwrapv \$(OPT_FLAGS) -Wall -Wextra -Isrc -c -o \$@ \$<

build-win/generated_rso/%.o: src/generated_rso/%.cpp
	@mkdir -p \$(dir \$@)
	\$(CXX) -std=c++20 -O2 -march=x86-64-v2 -Wa,-mbig-obj -fwrapv \$(OPT_FLAGS) -Wall -Wextra -Isrc -c -o \$@ \$<

build-win/%.o: src/%.cpp
	@mkdir -p \$(dir \$@)
	\$(CXX) \$(CXXFLAGS) -c -o \$@ \$<
EOF

echo "[Win64] Building SonicUnleashedRecompiled.exe..."
make -f "$MK_FILE" -j"$(nproc)"
"$STRIP" --strip-unneeded dist-win/SonicUnleashedRecompiled.exe || true

mkdir -p dist-win/assets dist-win/tools
for dll in libfreetype-6.dll libpng16-16.dll zlib1.dll libbz2-1.dll libstdc++-6.dll libgcc_s_seh-1.dll libwinpthread-1.dll SDL2.dll; do
    if [[ -f "$MINGW_SYS/bin/$dll" ]]; then
        cp -u "$MINGW_SYS/bin/$dll" dist-win/
    fi
done
if [[ -d assets/installer ]]; then
    cp -r assets/installer dist-win/assets/
fi
if [[ -f tools/nodtool.exe ]]; then
    cp -u tools/nodtool.exe dist-win/tools/
fi

echo "[Win64] Done! Output in dist-win/:"
ls -lh dist-win/
