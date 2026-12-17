cmake_minimum_required(VERSION 3.20)
project(swa_recomp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Freetype REQUIRED)
find_package(PNG REQUIRED)
find_package(Threads REQUIRED)

file(GLOB GENERATED_SRCS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/generated/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/generated_rso/*.cpp"
)

set(CORE_SRCS
    src/main.cpp
    src/dol_loader.cpp
    src/rso_loader.cpp
    src/sdk_hle.cpp
    src/os_sched.cpp
    src/ios_hle.cpp
    src/rso_loader.cpp
    src/rso_runtime.cpp
    src/gx.cpp
    src/gx_gl.cpp
    src/ax_hle.cpp
    src/dvd_hle.cpp
    src/video_sdl.cpp
    src/profiler.cpp
    src/gfx_config.cpp
    src/gx_post.cpp
    src/ui_graphics_menu.cpp
    src/ui_option_entry.cpp
    src/ui_game_assets.cpp
    src/ui_text.cpp
    src/logger.cpp
    src/input_remap.cpp
    src/discord_rpc.cpp
    src/freecam.cpp
    src/installer.cpp
)
list(REMOVE_DUPLICATES CORE_SRCS)

add_executable(swa_recomp ${CORE_SRCS} ${GENERATED_SRCS})
target_include_directories(swa_recomp PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_options(swa_recomp PRIVATE -fwrapv -Wall -Wextra)

if(WIN32)
    target_compile_options(swa_recomp PRIVATE -Wa,-mbig-obj)
    target_link_libraries(swa_recomp PRIVATE
        Freetype::Freetype
        PNG::PNG
        Threads::Threads
        comdlg32
        gdi32
        user32
        shell32
        advapi32
    )
    set_target_properties(swa_recomp PROPERTIES OUTPUT_NAME "SonicUnleashedRecompiled")
else()
    target_link_libraries(swa_recomp PRIVATE
        Freetype::Freetype
        PNG::PNG
        Threads::Threads
        ${CMAKE_DL_LIBS}
    )
endif()
