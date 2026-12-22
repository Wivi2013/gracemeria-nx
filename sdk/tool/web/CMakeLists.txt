# The recompiler for the browser installer: the code generator and the XEX loader without the emulated kernel
# (web/include stands in for the runtime's headers). Builds natively too, to compare with the full tool.
cmake_minimum_required(VERSION 3.25)
project(ReXGlueWeb VERSION 0.10.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
get_filename_component(REXGLUE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(SRC ${REXGLUE_ROOT}/src)
set(TP ${REXGLUE_ROOT}/thirdparty)

set(REXGLUE_FULL_VERSION "0.10.0")
set(REXGLUE_NUMERIC_VERSION "0.10.0")
set(REXGLUE_DERIVED_MAJOR 0)
set(REXGLUE_DERIVED_MINOR 10)
set(REXGLUE_DERIVED_PATCH 0)
set(REXGLUE_DERIVED_TWEAK 0)
set(REXGLUE_FLOOR_VERSION "0.10.0")
set(REXGLUE_VERSION_CHANNEL "tool")
set(REXGLUE_BUILD_TIMESTAMP "tool")
configure_file(${REXGLUE_ROOT}/include/rex/version.h.in ${CMAKE_CURRENT_BINARY_DIR}/include/rex/version.h @ONLY)

set(TEMPLATES ${CMAKE_CURRENT_BINARY_DIR}/templates)
file(GLOB_RECURSE TEMPLATE_FILES CONFIGURE_DEPENDS ${REXGLUE_ROOT}/resources/templates/*.inja)
add_custom_command(OUTPUT ${TEMPLATES}/embedded_templates.h
    COMMAND ${CMAKE_COMMAND} -DTEMPLATE_SOURCE_DIR=${REXGLUE_ROOT}/resources/templates
        -DTEMPLATE_OUTPUT_DIR=${TEMPLATES} -P ${REXGLUE_ROOT}/cmake/embed_templates.cmake
    DEPENDS ${TEMPLATE_FILES} ${REXGLUE_ROOT}/cmake/embed_templates.cmake VERBATIM)

file(GLOB CODEGEN CONFIGURE_DEPENDS ${SRC}/codegen/*.cpp ${SRC}/codegen/ppc/*.cpp ${SRC}/codegen/builders/*.cpp)
if(WIN32)
    set(PLATFORM ${SRC}/core/filesystem_win.cpp ${SRC}/core/platform/console_win.cpp ${SRC}/core/platform/env_win.cpp
        ${SRC}/core/math_msvc.cpp)
else()
    set(PLATFORM ${SRC}/core/filesystem_posix.cpp ${SRC}/core/platform/env_posix.cpp ${SRC}/core/math_gcc.cpp)
endif()
file(GLOB DISASM CONFIGURE_DEPENDS ${TP}/disasm/*.c)
file(GLOB SPDLOG CONFIGURE_DEPENDS ${TP}/spdlog/src/*.cpp)

add_library(vendor STATIC ${DISASM} ${SPDLOG} ${TP}/libmspack/cabextract/mspack/lzxd.c ${TP}/xxHash/xxhash.c
    ${TP}/fmt/src/format.cc ${TP}/fmt/src/os.cc)
target_include_directories(vendor PUBLIC ${TP}/disasm ${TP}/libmspack/cabextract/mspack ${TP}/xxHash
    ${TP}/fmt/include ${TP}/spdlog/include ${TP}/tomlplusplus/include ${TP}/simde ${TP}/simde/simde
    ${TP}/utfcpp/source ${TP}/cli11/include ${TP}/inja/single_include ${TP}/inja/third_party/include ${TP})
target_compile_definitions(vendor PUBLIC SPDLOG_COMPILED_LIB SPDLOG_FMT_EXTERNAL)
target_compile_options(vendor PRIVATE -w)

add_executable(rexglue web_runtime.cpp ${TEMPLATES}/embedded_templates.h ${CODEGEN} ${PLATFORM}
    ${SRC}/rexglue/main.cpp ${SRC}/rexglue/ui/ui.cpp ${SRC}/rexglue/ui/progress.cpp
    ${SRC}/rexglue/commands/codegen_command.cpp ${SRC}/rexglue/commands/project_scan.cpp
    ${SRC}/system/xex_module.cpp ${SRC}/system/module.cpp ${SRC}/system/export_resolver.cpp ${SRC}/system/lzx.cpp
    ${SRC}/system/guest_path.cpp
    ${SRC}/core/cvar.cpp ${SRC}/core/logging.cpp ${SRC}/core/filesystem.cpp ${SRC}/core/hash.cpp
    ${SRC}/core/string_buffer.cpp ${SRC}/core/utf8.cpp)
target_include_directories(rexglue BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_include_directories(rexglue PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/include ${REXGLUE_ROOT}/include ${SRC}
    ${SRC}/codegen ${SRC}/codegen/builders ${TEMPLATES})
target_link_libraries(rexglue PRIVATE vendor)

add_compile_definitions(REXGLUE_BUILD_CONFIG="Release" REXGLUE_TOOL_ONLY=1)
target_compile_options(rexglue PRIVATE -fno-strict-aliasing -fno-char8_t)
if(EMSCRIPTEN)
    # rex/platform.h knows no WebAssembly; its Linux branch is the POSIX one
    target_compile_definitions(rexglue PRIVATE __gnu_linux__=1 REX_PLATFORM_LINUX=1)
    target_compile_options(vendor PRIVATE -fwasm-exceptions)
    target_compile_options(rexglue PRIVATE -fwasm-exceptions -ffp-contract=off)
    separate_arguments(MODULE_FLAGS UNIX_COMMAND "$ENV{MODULE_FLAGS}")
    target_link_options(rexglue PRIVATE -fwasm-exceptions ${MODULE_FLAGS})
else()
    target_compile_options(rexglue PRIVATE -ffp-model=strict)
    if(WIN32)
        target_compile_definitions(rexglue PRIVATE REX_PLATFORM_WINDOWS=1 NOMINMAX WIN32_LEAN_AND_MEAN)
    endif()
endif()
