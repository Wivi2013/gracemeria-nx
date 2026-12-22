set(RENUT_SHADER_DUMP_DIR "${CMAKE_SOURCE_DIR}/../out/renut_shader_dump")
set(RENUT_ASSETS_DIR "${CMAKE_SOURCE_DIR}/assets" CACHE PATH "Game assets (default.xex and Bundle/)")

set(BANJO_RENUT_XENOS_RECOMP_ARGS "")
foreach(_banjo_var CMAKE_C_COMPILER_TARGET CMAKE_CXX_COMPILER_TARGET CMAKE_LINKER_TYPE CMAKE_C_FLAGS CMAKE_CXX_FLAGS
                   CMAKE_AR CMAKE_RC_COMPILER CMAKE_MT)
    if(DEFINED ${_banjo_var} AND NOT "${${_banjo_var}}" STREQUAL "")
        list(APPEND BANJO_RENUT_XENOS_RECOMP_ARGS "-D${_banjo_var}=${${_banjo_var}}")
    endif()
endforeach()

if(TARGET o1heap AND NOT TARGET rex::o1heap)
    add_library(rex::o1heap ALIAS o1heap)
endif()

if(REXGLUE_PLATFORM_SWITCH)
    set(PLUME_PLATFORM_SWITCH ON CACHE BOOL "" FORCE)
    set(PLUME_SWITCH_DEVKITPRO "${DEVKITPRO}" CACHE PATH "" FORCE)
    set(PLUME_SWITCH_NVK_ROOT "${REXGLUE_SWITCH_NVK_SDK}" CACHE PATH "" FORCE)
    set(PLUME_SWITCH_NVK_LIBRARY "${REXGLUE_SWITCH_NVK_SDK}/lib/libvulkan.a" CACHE FILEPATH "" FORCE)
    set(PLUME_SWITCH_NVK_LINK ${REXGLUE_SWITCH_NVK} CACHE BOOL "" FORCE)
    set(PLUME_SWITCH_UAM_DIR "${CMAKE_SOURCE_DIR}/thirdparty/uam" CACHE PATH "" FORCE)
    set(PLUME_DEKO3D ON CACHE BOOL "deko3d back end (Switch)" FORCE)
    set(BANJO_DEKO3D_HOST_SHADERS ON)
    set(BANJO_DEKO3D_SPIRV_CROSS "${CMAKE_SOURCE_DIR}/../out/deko3d_tools/spirv-cross-build/spirv-cross.exe" CACHE FILEPATH
        "SPIRV-Cross for the deko3d host shaders (tools/deko3d_build_tools.sh)")
    set(BANJO_DEKO3D_UAM "${CMAKE_SOURCE_DIR}/../out/deko3d_tools/uam-build/uam.exe" CACHE FILEPATH
        "uam (thirdparty/uam built for the PC) for the deko3d host shaders (tools/deko3d_build_tools.sh)")
    foreach(_banjo_tool BANJO_DEKO3D_SPIRV_CROSS BANJO_DEKO3D_UAM)
        if(NOT EXISTS "${${_banjo_tool}}")
            message(FATAL_ERROR "No ${${_banjo_tool}}: run tools/deko3d_build_tools.sh first")
        endif()
    endforeach()
    option(BANJO_RENUT_RELEASE_SHADERS "Switch: no translated game shader in the NRO (deko3d_glsl.bin beside it)" OFF)
    if(BANJO_RENUT_RELEASE_SHADERS)
        set(_banjo_renut_shaders "${CMAKE_SOURCE_DIR}/out/renut_switch_release")
    else()
        set(_banjo_renut_shaders "${CMAKE_SOURCE_DIR}/out/renut_switch")
    endif()
    set(BANJO_DEKO3D_GLSL_CPP "${_banjo_renut_shaders}/deko3d_glsl_switch.cpp" CACHE FILEPATH
        "The deko3d GLSL package's source (tools/deko3d_shader_package.py)" FORCE)
    set(BANJO_RENUT_SHADER_CACHE_CPP "${_banjo_renut_shaders}/shader_cache_switch.cpp" CACHE FILEPATH
        "Renut's shader cache for the Switch build (from a PC build: tools/renut_switch_shader_cache.py)" FORCE)
    function(banjo_renut_shader_cache_override TARGET)
        if(NOT EXISTS "${BANJO_RENUT_SHADER_CACHE_CPP}")
            message(FATAL_ERROR "No ${BANJO_RENUT_SHADER_CACHE_CPP}: build the PC tree first, then run "
                                "tools/renut_switch_shader_cache.py (Renut's XenosRecomp runs on the host)")
        endif()
        target_sources(${TARGET} PRIVATE "${BANJO_RENUT_SHADER_CACHE_CPP}")
        set_source_files_properties("${BANJO_RENUT_SHADER_CACHE_CPP}" PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
    endfunction()
endif()

include("${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/gpu.cmake")

add_library(banjo_renut_gpu OBJECT
    "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/banjo_renut_select.cpp"
    "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/banjo_renut_tuning.cpp"
    "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/ultimate.cpp"
    "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/sasrt_gpu_round.cpp"
    "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/ssasr_host50.cpp"
    "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/banjo_renut_checks.cpp"
    "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/banjo_renut_record.cpp"
    "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/guest/gracemeria_vblank.cpp"
    "${CMAKE_SOURCE_DIR}/src/renut_engine/display_sync.cpp"
    "${CMAKE_SOURCE_DIR}/src/renut_engine/perf/frame_stats.cpp")
target_include_directories(banjo_renut_gpu PRIVATE
    "${CMAKE_SOURCE_DIR}"
    "${CMAKE_SOURCE_DIR}/src"
    "${REXGLUE_ENTRYPOINT_INCLUDE_DIR}"
    "${REXSDK_DIR}/src/core")
target_link_libraries(banjo_renut_gpu PRIVATE rex::runtime)
if(REXGLUE_PLATFORM_SWITCH)
    target_sources(banjo_renut_gpu PRIVATE "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/banjo_renut_deko3d.cpp")
    if(EXISTS "${BANJO_DEKO3D_GLSL_CPP}")
        target_sources(banjo_renut_gpu PRIVATE "${BANJO_DEKO3D_GLSL_CPP}")
        set_source_files_properties("${BANJO_DEKO3D_GLSL_CPP}" PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
    elseif(BANJO_RENUT_RELEASE_SHADERS)
        message(STATUS "banjo: no GLSL package in the NRO (BANJO_RENUT_RELEASE_SHADERS): deko3d_glsl.bin beside it")
    else()
        message(WARNING "No ${BANJO_DEKO3D_GLSL_CPP}: renut_gpu_backend = deko3d will have no game shaders "
                        "(tools/deko3d_shader_package.py)")
    endif()
endif()
if(COMMAND rexglue_apply_target_settings)
    rexglue_apply_target_settings(banjo_renut_gpu)
endif()
renut_gpu_setup(banjo_renut_gpu)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    set_property(SOURCE
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/render/draw.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/guest/command_buffers.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/ultimate.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/banjo_renut_tuning.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/backend/render_thread.cpp"
        TARGET_DIRECTORY banjo_renut_gpu APPEND PROPERTY COMPILE_OPTIONS "-fno-threadsafe-statics")
option(SSASR_NO_THREADSAFE_STATICS_MORE "Ten more of the game thread's renderer files without thread-safe statics" OFF)
if(SSASR_NO_THREADSAFE_STATICS_MORE)
    set_property(SOURCE
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/backend/queued.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/backend/present.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/d3d/d3d_native_state.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/d3d/hooks/state.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/d3d/hooks/shader.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/d3d/hooks/draw.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/d3d/hooks/device.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/guest/callbacks.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/render/surfaces.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/ssasr_host50.cpp"
        TARGET_DIRECTORY banjo_renut_gpu APPEND PROPERTY COMPILE_OPTIONS "-fno-threadsafe-statics")
endif()
endif()
if(REXGLUE_PLATFORM_SWITCH AND BANJO_SWITCH_RENDERER_LINES)
    set_property(SOURCE
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/render/draw.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/render/textures.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/render/surfaces.cpp"
        "${CMAKE_SOURCE_DIR}/src/renut_engine/gpu/guest/command_buffers.cpp"
        TARGET_DIRECTORY banjo_renut_gpu APPEND PROPERTY COMPILE_OPTIONS "-g1")
endif()
if(REXGLUE_PLATFORM_SWITCH AND NOT REXGLUE_SWITCH_NVK)
    target_compile_definitions(banjo_renut_gpu PRIVATE BANJO_SWITCH_NO_VULKAN=1)
endif()
target_link_libraries(renut PRIVATE banjo_renut_gpu)
target_compile_definitions(renut PRIVATE BANJO_RENUT_RENDERER=1)
option(RENUT_HOOK_BISECT "Renut's hooks can be switched off one by one by key (a porting diagnostic)" OFF)
if(RENUT_HOOK_BISECT)
    target_compile_definitions(banjo_renut_gpu PRIVATE RENUT_HOOK_BISECT)
    target_compile_definitions(renut PRIVATE RENUT_HOOK_BISECT)
endif()
set(RENUT_SUBMIT_RUN_DRAWS 6 CACHE STRING "Staged draws in one submit run: 6 or 14")
set_property(CACHE RENUT_SUBMIT_RUN_DRAWS PROPERTY STRINGS 6 14)
if(NOT RENUT_SUBMIT_RUN_DRAWS STREQUAL "6")
    target_compile_definitions(banjo_renut_gpu PRIVATE RENUT_SUBMIT_RUN_DRAWS=${RENUT_SUBMIT_RUN_DRAWS})
endif()
option(KATAMARI_RENUT_HOOKS "Register Renut's hooks at Beautiful Katamari's functions" ON)
if(KATAMARI_RENUT_HOOKS)
    target_compile_definitions(banjo_renut_gpu PRIVATE KATAMARI_RENUT_HOOKS=1)
    target_compile_definitions(renut PRIVATE KATAMARI_RENUT_HOOKS=1)
endif()
