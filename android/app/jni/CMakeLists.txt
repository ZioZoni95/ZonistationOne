# ZoniStation One — the native half of the Android app: libmain.so.
#
# The same sources the desktop Makefile builds, minus the OpenGL backend
# (Android has OpenGL ES, not desktop GL 3.3 Core, and no GLEW), plus the
# Android module in src/android/. Vulkan is the only renderer: ENABLE_VULKAN and
# ZS1_NO_GL are set below, and renderer.c reports GL as "not compiled in".
#
# The source lists are globbed rather than copied from the Makefile: every .c in
# src/ is part of the emulator (checked 2026-12-14 — the Makefile lists all of
# them), so a new file needs no edit here. renderer_gl.c is the one exclusion.
cmake_minimum_required(VERSION 3.22)
project(ZoniStationOne C CXX)

get_filename_component(ZS1_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)

if(NOT ZS1_SDL3_DIR OR NOT EXISTS "${ZS1_SDL3_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "ZS1_SDL3_DIR must name the SDL3 source tree (app/build.gradle passes it)")
endif()

# --- SDL3, built from source as libSDL3.so -------------------------------------
set(SDL_SHARED ON  CACHE BOOL "" FORCE)
set(SDL_STATIC OFF CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory("${ZS1_SDL3_DIR}" "${CMAKE_BINARY_DIR}/SDL3")

# --- Shaders: GLSL -> SPIR-V -> C arrays (the Makefile's rule, in CMake) --------
# glslangValidator if the host has it, otherwise the glslc the NDK ships.
find_program(ZS1_GLSLANG glslangValidator)
if(NOT ZS1_GLSLANG)
    file(GLOB ZS1_GLSLC "${ANDROID_NDK}/shader-tools/*/glslc")
    list(GET ZS1_GLSLC 0 ZS1_GLSLC)
    if(NOT ZS1_GLSLC)
        message(FATAL_ERROR "No shader compiler: install glslang-tools, or use an NDK with shader-tools/")
    endif()
endif()

set(ZS1_SHADER_DIR "${ZS1_ROOT}/src/gpu/shaders")
set(ZS1_GEN_DIR "${CMAKE_BINARY_DIR}/zs1_shaders")
file(MAKE_DIRECTORY "${ZS1_GEN_DIR}")
set(ZS1_SHADER_HDRS "")
foreach(stage ps1.vert ps1.frag fullscreen.vert scanout.frag vram_view.frag)
    set(src "${ZS1_SHADER_DIR}/${stage}")
    set(spv "${ZS1_GEN_DIR}/${stage}.spv")
    set(hdr "${ZS1_GEN_DIR}/${stage}.spv.h")
    string(REPLACE "." "_" sym "zs1_shader_${stage}")
    if(ZS1_GLSLANG)
        set(compile_cmd "${ZS1_GLSLANG}" -V --target-env vulkan1.3 "-I${ZS1_SHADER_DIR}" -o "${spv}" "${src}")
    else()
        set(compile_cmd "${ZS1_GLSLC}" --target-env=vulkan1.3 "-I${ZS1_SHADER_DIR}" -o "${spv}" "${src}")
    endif()
    add_custom_command(
        OUTPUT "${hdr}"
        COMMAND ${compile_cmd}
        COMMAND "${CMAKE_COMMAND}" "-DIN=${spv}" "-DOUT=${hdr}" "-DSYM=${sym}"
                -P "${CMAKE_CURRENT_LIST_DIR}/bin2h.cmake"
        DEPENDS "${src}" "${ZS1_SHADER_DIR}/ps1_common.glsl" "${CMAKE_CURRENT_LIST_DIR}/bin2h.cmake"
        COMMENT "Shader ${stage}"
        VERBATIM)
    list(APPEND ZS1_SHADER_HDRS "${hdr}")
endforeach()
add_custom_target(zs1_shaders DEPENDS ${ZS1_SHADER_HDRS})

# --- Sources -------------------------------------------------------------------
file(GLOB ZS1_C_SRCS CONFIGURE_DEPENDS
     "${ZS1_ROOT}/src/*.c" "${ZS1_ROOT}/src/*/*.c" "${ZS1_ROOT}/src/gpu/vk/*.c")
list(FILTER ZS1_C_SRCS EXCLUDE REGEX "/renderer_gl\\.c$")

file(GLOB ZS1_CXX_SRCS CONFIGURE_DEPENDS
     "${ZS1_ROOT}/src/*.cpp" "${ZS1_ROOT}/src/android/*.cpp" "${ZS1_ROOT}/src/gpu/vk/*.cpp")

set(ZS1_IMGUI_DIR "${ZS1_ROOT}/third_party/imgui")
set(ZS1_IMGUI_SRCS
    "${ZS1_IMGUI_DIR}/imgui.cpp" "${ZS1_IMGUI_DIR}/imgui_draw.cpp"
    "${ZS1_IMGUI_DIR}/imgui_widgets.cpp" "${ZS1_IMGUI_DIR}/imgui_tables.cpp"
    "${ZS1_IMGUI_DIR}/backends/imgui_impl_sdl3.cpp"
    "${ZS1_IMGUI_DIR}/backends/imgui_impl_vulkan.cpp")

# Lua: lua.c/luac.c define main(), loadlib.c is dynamic module loading and
# linit.c is replaced by lua_debug.c's own library list — as in the Makefile.
file(GLOB ZS1_LUA_SRCS "${ZS1_ROOT}/third_party/lua/*.c")
list(FILTER ZS1_LUA_SRCS EXCLUDE REGEX "/(lua|luac|loadlib|linit)\\.c$")

add_library(main SHARED ${ZS1_C_SRCS} ${ZS1_CXX_SRCS} ${ZS1_IMGUI_SRCS} ${ZS1_LUA_SRCS})
add_dependencies(main zs1_shaders)

set_target_properties(main PROPERTIES
    C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF
    CXX_STANDARD 11 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

target_include_directories(main PRIVATE
    "${ZS1_ROOT}/include"
    "${ZS1_IMGUI_DIR}" "${ZS1_IMGUI_DIR}/backends"
    "${ZS1_ROOT}/third_party/lua"
    "${ZS1_ROOT}/src/gpu/vk" "${ZS1_SHADER_DIR}" "${ZS1_GEN_DIR}")

target_compile_definitions(main PRIVATE ENABLE_VULKAN=1 ZS1_NO_GL=1 NDEBUG)
# ImGui must not pull in Vulkan prototypes: the process links no libvulkan.
target_compile_definitions(main PRIVATE $<$<COMPILE_LANGUAGE:CXX>:IMGUI_IMPL_VULKAN_NO_PROTOTYPES>)
if(ZS1_LOG_MAX_LEVEL)
    target_compile_definitions(main PRIVATE ZS1_LOG_MAX_LEVEL=LOG_LEVEL_${ZS1_LOG_MAX_LEVEL})
endif()

# -O3 as on the desktop: the emulator is an interpreter and an unoptimised
# build is several times slower than the machine. The project's own sources
# warn with -Wall -Wextra; the vendored ones are left at the toolchain default,
# as the Makefile's zero-warnings rule covers only this project's code.
target_compile_options(main PRIVATE -O3 -g)
set(ZS1_OWN_SRCS ${ZS1_C_SRCS} ${ZS1_CXX_SRCS})
set_source_files_properties(${ZS1_OWN_SRCS} PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra")

target_link_libraries(main PRIVATE SDL3::SDL3 android log m)
