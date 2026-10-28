# =============================================================================
# splatoon_nx — Splatoon (Wii U) static-recompilation port to Nintendo Switch
#
# Two build flavours share this file:
#
#   * Switch (devkitPro / devkitA64):
#       cmake -B build-switch -G Ninja \
#             -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Switch.cmake
#       -> splatoon_nx.nro (runtime + optional recompiled game code)
#
#   * Host (Windows/Linux/macOS, any C++20 compiler):
#       cmake -B build-host -G Ninja
#       -> wua_extract, sarc_tool, rpx_info, unit tests
#
# Game-derived inputs (the .wua, Gambit.rpx, recompiled C++ and shader caches)
# are NEVER part of the repository. Point SPLATNX_GENERATED_DIR at the RebrewU
# output to link the actual game code.
# =============================================================================
cmake_minimum_required(VERSION 3.22)

project(splatoon_nx
    VERSION 0.1.0
    DESCRIPTION "Splatoon static recompilation for Nintendo Switch"
    LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)          # gnu++20: needed for __int128 and GCC builtins
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

if(NINTENDO_SWITCH)
    set(SPLATNX_SWITCH ON)
else()
    set(SPLATNX_SWITCH OFF)
endif()

option(SPLATNX_BUILD_TOOLS "Build host-side asset/loader tools" ${PROJECT_IS_TOP_LEVEL})
option(SPLATNX_BUILD_TESTS "Build host-side unit tests" ${PROJECT_IS_TOP_LEVEL})
option(SPLATNX_DEKO3D_DEBUG "Link deko3d's debug library (validation, slower)" OFF)
set(SPLATNX_GENERATED_DIR "" CACHE PATH
    "Folder with RebrewU's recompiled C++ for Gambit.rpx (generated from YOUR dump; never committed)")

# -----------------------------------------------------------------------------
# Third-party: zlib (RPX sections) and zstd (.wua blocks)
#   Switch: devkitPro portlibs (switch-zlib, switch-zstd)
#   Host:   system packages (libz-dev/libzstd-dev, msys2 mingw-w64-*-zstd, vcpkg)
# -----------------------------------------------------------------------------
find_package(ZLIB REQUIRED)
find_path(ZSTD_INCLUDE_DIR zstd.h REQUIRED)
find_library(ZSTD_LIBRARY NAMES zstd libzstd zstd_static REQUIRED)
add_library(splatnx_zstd INTERFACE)
target_include_directories(splatnx_zstd INTERFACE ${ZSTD_INCLUDE_DIR})
target_link_libraries(splatnx_zstd INTERFACE ${ZSTD_LIBRARY})

# Common warning set for *our* code (generated code gets -w, see below).
add_library(splatnx_warnings INTERFACE)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(splatnx_warnings INTERFACE -Wall -Wextra -Wno-unused-parameter)
endif()

# -----------------------------------------------------------------------------
# Platform-independent libraries (built for host *and* Switch)
# -----------------------------------------------------------------------------
add_library(splatnx_common STATIC
    src/common/log.cpp)
target_include_directories(splatnx_common PUBLIC src)
target_link_libraries(splatnx_common PRIVATE splatnx_warnings)

add_library(splatnx_assets STATIC
    src/assets/yaz0.cpp
    src/assets/sarc.cpp
    src/assets/zarchive.cpp
    src/assets/vfs.cpp)
target_link_libraries(splatnx_assets PUBLIC splatnx_common PRIVATE splatnx_zstd splatnx_warnings)

add_library(splatnx_loader STATIC
    src/loader/rpx.cpp)
target_link_libraries(splatnx_loader PUBLIC splatnx_common PRIVATE ZLIB::ZLIB splatnx_warnings)

# Cemu's Latte code (third_party/cemu_latte, MPL-2.0) that both the offline
# translator and the runtime need: fetch-shader parsing, the PS input table,
# the shader identity hashes and AddrLib (texture detiling). Compiled against the MIT shims in
# tools/latte/shim (force-included stand-in for Cemu's precompiled header).
# Consumers define the Cemu globals (LatteGPUState, g_renderer) themselves.
set(CEMU_LATTE_DIR ${CMAKE_SOURCE_DIR}/third_party/cemu_latte/src)
function(splatnx_use_cemu_latte target)
    target_include_directories(${target} PRIVATE
        ${CMAKE_SOURCE_DIR}/tools/latte/shim ${CMAKE_SOURCE_DIR}/tools/latte/shim/Cafe
        ${CEMU_LATTE_DIR} ${CEMU_LATTE_DIR}/Cafe ${CMAKE_SOURCE_DIR}/tools ${CMAKE_SOURCE_DIR}/src)
    target_compile_options(${target} PRIVATE -include ${CMAKE_SOURCE_DIR}/tools/latte/shim/cemu_pch.h -w)
endfunction()
add_library(splatnx_cemu_latte STATIC
    ${CEMU_LATTE_DIR}/Cafe/HW/Latte/Core/FetchShader.cpp
    ${CEMU_LATTE_DIR}/glue/LatteShaderGlue.cpp
    ${CEMU_LATTE_DIR}/glue/LatteShaderHash.cpp
    ${CEMU_LATTE_DIR}/glue/GX2FetchShaderGen.cpp
    ${CEMU_LATTE_DIR}/glue/GX2TextureRegs.cpp
    ${CEMU_LATTE_DIR}/Cafe/HW/Latte/LatteAddrLib/LatteAddrLib.cpp
    ${CEMU_LATTE_DIR}/Cafe/HW/Latte/LatteAddrLib/LatteAddrLib_Coord.cpp
    ${CEMU_LATTE_DIR}/glue/LatteTextureDetile.cpp
    ${CEMU_LATTE_DIR}/glue/GX2SurfaceCalc.cpp
    ${CEMU_LATTE_DIR}/glue/GX2ContextState.cpp)
splatnx_use_cemu_latte(splatnx_cemu_latte)

# -----------------------------------------------------------------------------
# Switch runtime + NRO
# -----------------------------------------------------------------------------
if(SPLATNX_SWITCH)
    add_executable(splatoon_nx
        # Cafe OS compatibility layer (coreinit HLE)
        src/os/memory/guest_memory.cpp
        src/os/memory/guest_heap.cpp
        src/os/hle/hle.cpp
        src/os/hle/system_libs.cpp
        # Runtime interface of the recompiled code (CPUState, dispatch, PS ops)
        src/runtime/rebrewu_runtime.cpp
        src/os/coreinit/os_thread.cpp
        src/os/coreinit/os_sync.cpp
        src/os/coreinit/os_time.cpp
        src/os/coreinit/os_dynload.cpp
        src/os/coreinit/coreinit_memory.cpp
        src/os/coreinit/coreinit_fs.cpp
        # GX2 -> deko3d
        src/gfx/gx2/gx2_state.cpp
        src/gfx/gx2/gx2_api.cpp
        src/gfx/gx2/gx2_formats.cpp
        src/gfx/gx2/pm4.cpp
        src/gfx/deko/dk_renderer.cpp
        src/gfx/deko/dk_textures.cpp
        src/gfx/deko/dk_dump.cpp
        src/gfx/deko/shader_cache.cpp
        # Input
        src/input/input_mapper.cpp
        src/input/gamepad_screen.cpp
        src/input/vpad_hle.cpp
        # Audio (AX)
        src/audio/ax_hle.cpp
        # Entry point
        src/platform/switch/main.cpp)

    # Bridge to Cemu's shader identity (src/gfx/latte): built with Cemu's
    # headers, exposes plain types to the rest of the runtime.
    add_library(splatnx_latte_bridge STATIC src/gfx/latte/shader_identity.cpp src/gfx/latte/texture_info.cpp)
    splatnx_use_cemu_latte(splatnx_latte_bridge)
    target_link_libraries(splatnx_latte_bridge PUBLIC splatnx_cemu_latte)

    target_link_libraries(splatoon_nx PRIVATE
        splatnx_assets splatnx_loader splatnx_common splatnx_warnings splatnx_latte_bridge)

    if(SPLATNX_DEKO3D_DEBUG)
        target_link_libraries(splatoon_nx PRIVATE deko3dd)
    else()
        target_link_libraries(splatoon_nx PRIVATE deko3d)
    endif()

    # --- Recompiled game code (optional until RebrewU output is available) ---
    if(SPLATNX_GENERATED_DIR)
        file(GLOB SPLATNX_GEN_SOURCES CONFIGURE_DEPENDS "${SPLATNX_GENERATED_DIR}/*.cpp")
        # *_data.cpp holds RebrewU's copy of .rodata/.data; the loader maps
        # those sections from the RPX instead (with our import handling).
        list(FILTER SPLATNX_GEN_SOURCES EXCLUDE REGEX "_data[.]cpp$")
        add_library(splatnx_game STATIC ${SPLATNX_GEN_SOURCES})
        # <rebrewu_runtime.h> resolves to our implementation in src/runtime.
        target_include_directories(splatnx_game PRIVATE src/runtime src "${SPLATNX_GENERATED_DIR}")
        # PowerPC semantics: no FMA contraction (PPC rounds mul and add
        # separately unless the code used fmadd), wrapping signed overflow,
        # no strict-aliasing assumptions over guest memory. -w: generated
        # code is huge and noisy.
        set(SPLATNX_GAME_OPT "-O2" CACHE STRING "Optimisation level for the recompiled code")
        target_compile_options(splatnx_game PRIVATE
            ${SPLATNX_GAME_OPT} -ffp-contract=off -fno-strict-aliasing -fwrapv -w)
        target_compile_definitions(splatnx_game PRIVATE SPLATNX_GENERATED=1)
        target_link_libraries(splatoon_nx PRIVATE splatnx_game)
        target_compile_definitions(splatoon_nx PRIVATE SPLATNX_HAS_GAME_CODE=1)
    else()
        message(STATUS "splatoon_nx: SPLATNX_GENERATED_DIR not set — building the runtime "
                       "in bootstrap mode (no game code linked).")
    endif()

    # --- deko3d shaders (GLSL -> DKSH with uam), packed into RomFS ----------
    set(SPLATNX_ROMFS "${CMAKE_CURRENT_BINARY_DIR}/romfs")
    nx_add_shader_program(splatnx_fallback_vsh src/gfx/shaders/fallback_vsh.glsl vert)
    nx_add_shader_program(splatnx_fallback_fsh src/gfx/shaders/fallback_fsh.glsl frag)
    dkp_add_asset_target(splatnx_romfs "${SPLATNX_ROMFS}")
    dkp_install_assets(splatnx_romfs
        DESTINATION shaders
        TARGETS splatnx_fallback_vsh splatnx_fallback_fsh)

    # --- NRO packaging -------------------------------------------------------
    if(SPLATNX_GENERATED_DIR)
        set(SPLATNX_TITLE "Splatoon")
    else()
        set(SPLATNX_TITLE "Splatoon (bootstrap)")   # tells the two apart in hbmenu
    endif()
    nx_generate_nacp(splatoon_nx.nacp
        NAME "${SPLATNX_TITLE}"
        AUTHOR "hazevauks"
        VERSION "${PROJECT_VERSION}")
    # hbmenu icon: 256x256 JPEG. res/icon.jpg is game artwork and therefore
    # git-ignored; without it the NRO gets the libnx default icon (CI).
    set(SPLATNX_ICON "${CMAKE_SOURCE_DIR}/res/icon.jpg" CACHE FILEPATH "hbmenu icon (256x256 JPEG)")
    if(EXISTS "${SPLATNX_ICON}")
        set(SPLATNX_ICON_ARGS ICON "${SPLATNX_ICON}")
    else()
        set(SPLATNX_ICON_ARGS)
    endif()
    nx_create_nro(splatoon_nx
        NACP splatoon_nx.nacp
        ${SPLATNX_ICON_ARGS}
        ROMFS splatnx_romfs)

    # --- SD card staging -----------------------------------------------------
    # Mirrors the SD card layout so the folder can be copied as-is to the root
    # of the card. The game build and the bootstrap build get distinct names
    # so both can sit side by side in hbmenu. Empty value disables staging.
    set(SPLATNX_SD_CARD_DIR "${CMAKE_SOURCE_DIR}/SD_CARD" CACHE PATH
        "SD card staging folder (copy its contents to the root of the card)")
    if(SPLATNX_SD_CARD_DIR)
        if(SPLATNX_GENERATED_DIR)
            set(SPLATNX_SD_NRO splatoon_nx.nro)
        else()
            set(SPLATNX_SD_NRO splatoon_nx_bootstrap.nro)
        endif()
        add_custom_command(TARGET splatoon_nx_nro POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${SPLATNX_SD_CARD_DIR}/switch/splatoon_nx"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_BINARY_DIR}/splatoon_nx.nro"
                "${SPLATNX_SD_CARD_DIR}/switch/splatoon_nx/${SPLATNX_SD_NRO}"
            COMMENT "Staging ${SPLATNX_SD_NRO} in ${SPLATNX_SD_CARD_DIR}")
    endif()
endif()

# -----------------------------------------------------------------------------
# Host tools & tests
# -----------------------------------------------------------------------------
if(NOT SPLATNX_SWITCH)
    if(SPLATNX_BUILD_TOOLS)
        foreach(tool wua_extract sarc_tool rpx_info)
            add_executable(${tool} tools/${tool}.cpp)
            target_link_libraries(${tool} PRIVATE splatnx_assets splatnx_loader splatnx_warnings)
        endforeach()
        # Offline shader pipeline: reader for Cemu's transferable shader cache.
        add_executable(cemu_shader_cache tools/cemu_shader_cache.cpp)
        target_include_directories(cemu_shader_cache PRIVATE tools)
        target_link_libraries(cemu_shader_cache PRIVATE ZLIB::ZLIB splatnx_zstd splatnx_warnings)

        # Latte -> GLSL translator: Cemu's decompiler on top of splatnx_cemu_latte.
        # Host only, never linked into the NRO.
        add_executable(latte_translate
            tools/latte/latte_translate.cpp
            tools/latte/shim/gs_copy_shader_stub.cpp
            ${CEMU_LATTE_DIR}/Cafe/HW/Latte/LegacyShaderDecompiler/LatteDecompiler.cpp
            ${CEMU_LATTE_DIR}/Cafe/HW/Latte/LegacyShaderDecompiler/LatteDecompilerAnalyzer.cpp
            ${CEMU_LATTE_DIR}/Cafe/HW/Latte/LegacyShaderDecompiler/LatteDecompilerEmitGLSL.cpp
            ${CEMU_LATTE_DIR}/Cafe/HW/Latte/LegacyShaderDecompiler/LatteDecompilerEmitGLSLAttrDecoder.cpp
            ${CEMU_LATTE_DIR}/Cafe/HW/Latte/LegacyShaderDecompiler/LatteDecompilerRegisterDataTypeTracker.cpp)
        splatnx_use_cemu_latte(latte_translate)
        # ENABLE_DEKO3D: Cemu only emits GLSL when built with a GLSL backend.
        target_compile_definitions(latte_translate PRIVATE ENABLE_DEKO3D)
        target_link_libraries(latte_translate PRIVATE splatnx_cemu_latte)
    endif()

    if(SPLATNX_BUILD_TESTS)
        enable_testing()
        # guest_heap is platform-independent: test it on the host too.
        add_executable(splatnx_tests tests/test_main.cpp src/os/memory/guest_heap.cpp)
        target_link_libraries(splatnx_tests PRIVATE splatnx_assets splatnx_loader splatnx_warnings)
        splatnx_use_cemu_latte(splatnx_tests)
        target_link_libraries(splatnx_tests PRIVATE splatnx_cemu_latte)
        add_test(NAME splatnx_tests COMMAND splatnx_tests)
    endif()
endif()
