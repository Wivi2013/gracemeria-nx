# The shader tools of the browser installer (Emscripten): XenosRecomp with DXC inside, SPIRV-Cross's command line, and
# the console's shader compiler (uam) making the console's cache.
cmake_minimum_required(VERSION 3.20)
project(ac6_shader_tools C CXX)
set(CMAKE_CXX_STANDARD 20)

set(DXC_SOURCE "" CACHE PATH "DirectXShaderCompiler source")
set(DXC_BUILD "" CACHE PATH "its WebAssembly build (build_dxc_wasm.sh)")
set(SPIRV_CROSS_SOURCE "" CACHE PATH "SPIRV-Cross vulkan-sdk-1.4.321.0 source")
get_filename_component(root "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(recomp "${root}/app/thirdparty/reblue-XenosRecomp")
separate_arguments(link_flags UNIX_COMMAND "$ENV{MODULE_FLAGS}")

add_compile_options(-fwasm-exceptions)
add_link_options(-fwasm-exceptions ${link_flags})

add_executable(spirv-cross
  ${SPIRV_CROSS_SOURCE}/main.cpp ${SPIRV_CROSS_SOURCE}/spirv_cfg.cpp ${SPIRV_CROSS_SOURCE}/spirv_cpp.cpp
  ${SPIRV_CROSS_SOURCE}/spirv_cross.cpp ${SPIRV_CROSS_SOURCE}/spirv_cross_parsed_ir.cpp
  ${SPIRV_CROSS_SOURCE}/spirv_cross_util.cpp ${SPIRV_CROSS_SOURCE}/spirv_glsl.cpp ${SPIRV_CROSS_SOURCE}/spirv_hlsl.cpp
  ${SPIRV_CROSS_SOURCE}/spirv_msl.cpp ${SPIRV_CROSS_SOURCE}/spirv_parser.cpp ${SPIRV_CROSS_SOURCE}/spirv_reflect.cpp)

set(FMT_INSTALL OFF)
add_subdirectory(${recomp}/thirdparty/fmt fmt)
set(ZSTD_BUILD_PROGRAMS OFF)
set(ZSTD_BUILD_SHARED OFF)
set(ZSTD_MULTITHREAD_SUPPORT OFF)
add_subdirectory(${recomp}/thirdparty/zstd/build/cmake zstd)
add_executable(xenos-recomp
  ${recomp}/XenosRecomp/dxc_compiler.cpp ${recomp}/XenosRecomp/main.cpp ${recomp}/XenosRecomp/shader_recompiler.cpp
  ${recomp}/thirdparty/smol-v/source/smolv.cpp)
target_precompile_headers(xenos-recomp PRIVATE ${recomp}/XenosRecomp/pch.h)
target_compile_definitions(xenos-recomp PRIVATE RENUT_RECOMP XXH_INLINE_ALL)
target_compile_options(xenos-recomp PRIVATE -w -fms-extensions -fexperimental-library)
target_link_options(xenos-recomp PRIVATE -fexperimental-library)
target_include_directories(xenos-recomp PRIVATE ${recomp}/thirdparty/smol-v/source ${recomp}/thirdparty/xxHash
  ${DXC_SOURCE}/include/dxc ${DXC_SOURCE}/include ${recomp}/thirdparty/zstd/lib)
file(GLOB_RECURSE dxc_libraries "${DXC_BUILD}/lib/*.a" "${DXC_BUILD}/external/SPIRV-Tools/source/*.a")
# DXC sets itself up in DllMain, a constructor nothing refers to: only a whole archive keeps it.
target_link_libraries(xenos-recomp PRIVATE fmt::fmt libzstd_static
  -Wl,--whole-archive ${DXC_BUILD}/lib/libdxcompiler.a -Wl,--no-whole-archive -Wl,--start-group ${dxc_libraries} -Wl,--end-group)

add_subdirectory(${root}/app/thirdparty/uam uam)
add_executable(shader-cache shader_cache.cpp)
target_link_libraries(shader-cache PRIVATE uamlib)
target_compile_definitions(uamlib PRIVATE PIPE_ARCH_LITTLE_ENDIAN)  # Mesa does not know WebAssembly
