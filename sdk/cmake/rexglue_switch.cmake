include_guard(GLOBAL)
set(_REXGLUE_SWITCH_CMAKE_DIR "${CMAKE_CURRENT_LIST_DIR}" CACHE INTERNAL "rexglue switch cmake dir")
option(REXGLUE_NACP_SCRIPT "nacptool through rexglue_nacp.cmake, no shell (a title with an &)" ON)
option(DMC_NACP_UTF8 "The NRO's title, author and version in UTF-8 (patch_nacp_utf8.py after nacptool)" ON)

set(REXGLUE_SWITCH_NVK_SDK "" CACHE PATH
    "portlibs/switch directory of the Mesa Horizon SDK (static NVK driver)")
option(REXGLUE_SWITCH_NVK "Link the static NVK Vulkan driver into Switch builds" OFF)
if(REXGLUE_SWITCH_NVK AND NOT EXISTS "${REXGLUE_SWITCH_NVK_SDK}/lib/libvulkan.a")
    message(FATAL_ERROR
        "REXGLUE_SWITCH_NVK_SDK must point at <mesa-...-horizon-sdk>/opt/devkitpro/portlibs/switch "
        "(no lib/libvulkan.a under '${REXGLUE_SWITCH_NVK_SDK}')")
endif()

if(NOT REXGLUE_SWITCH_NVK AND NOT TARGET rex::nvk)
    add_library(rexglue_switch_nvk INTERFACE)
    add_library(rex::nvk ALIAS rexglue_switch_nvk)
    target_link_directories(rexglue_switch_nvk INTERFACE
        "${DEVKITPRO}/portlibs/switch/lib"
        "${DEVKITPRO}/libnx/lib")
    if(EXISTS "${DEVKITPRO}/portlibs/switch/lib/libzstd.a")
        target_link_libraries(rexglue_switch_nvk INTERFACE zstd)
    endif()
    target_link_libraries(rexglue_switch_nvk INTERFACE z nx stdc++ m)
    target_link_options(rexglue_switch_nvk INTERFACE -pthread)
endif()
if(NOT TARGET rex::nvk)
    add_library(rexglue_switch_nvk INTERFACE)
    add_library(rex::nvk ALIAS rexglue_switch_nvk)
    target_link_directories(rexglue_switch_nvk INTERFACE
        "${REXGLUE_SWITCH_NVK_SDK}/lib"
        "${DEVKITPRO}/portlibs/switch/lib"
        "${DEVKITPRO}/libnx/lib")
    target_link_libraries(rexglue_switch_nvk INTERFACE
        "${REXGLUE_SWITCH_NVK_SDK}/lib/libvulkan.a" expat zstd z nx
        "${REXGLUE_SWITCH_NVK_SDK}/lib/libvulkan.a" expat zstd z nx
        stdc++ m)
    target_link_options(rexglue_switch_nvk INTERFACE -pthread)
endif()

if(NOT TARGET rexglue_switch_startup)
    add_library(rexglue_switch_startup OBJECT
        "${CMAKE_CURRENT_LIST_DIR}/../src/ui/runtime_switch.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/../src/ui/switch_elf_stubs.c"
        "${CMAKE_CURRENT_LIST_DIR}/../src/ui/switch_crash_hooks.c"
        "${CMAKE_CURRENT_LIST_DIR}/../src/ui/switch_code_blocks.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/../src/ui/switch_perf.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/../src/ui/switch_saltynx.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/../src/ui/switch_sysclk.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/../src/ui/switch_apm.cpp")
    if(NOT REXGLUE_SWITCH_NVK)
        target_sources(rexglue_switch_startup PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../src/ui/switch_vulkan_stubs.c")
    endif()
    target_link_options(rexglue_switch_startup INTERFACE
        "LINKER:--wrap=threadCreate,--wrap=threadClose"
        "LINKER:--wrap=nvFenceWait,--wrap=nvGpuChannelKickoff,--wrap=nvMapCreate"
        "LINKER:--wrap=nvAddressSpaceAllocFixed,--wrap=nvioctlNvhostAsGpu_MapBufferEx"
        "LINKER:--wrap=armDCacheClean,--wrap=nwindowQueueBuffer,--wrap=bqDequeueBuffer"
        "LINKER:--wrap=nwindowDequeueBuffer"
        "LINKER:--wrap=svcSleepThread,--wrap=svcSetThreadCoreMask"
        "LINKER:--wrap=diagAbortWithResult")
endif()

function(rexglue_switch_configure_target target_name)
    cmake_parse_arguments(ARG "" "" "GPU_PLUGINS" ${ARGN})

    target_sources(${target_name} PRIVATE
        ${REXGLUE_SHARE_DIR}/windowed_app_main_switch.cpp
        ${REXGLUE_SHARE_DIR}/rex_app.cpp)
    target_link_libraries(${target_name} PRIVATE rexglue_switch_startup)

    target_compile_definitions(${target_name} PRIVATE
        REXGLUE_BUILD_CONFIG="$<CONFIG>")
    target_compile_features(${target_name} PRIVATE cxx_std_23)

    set(_whole "$<TARGET_FILE:rexruntime>")
    set(_libs rexruntime)
    foreach(_plugin IN LISTS ARG_GPU_PLUGINS)
        if(NOT TARGET rexgpu-${_plugin})
            message(FATAL_ERROR
                "rexglue_switch_configure_target: unknown GPU plugin '${_plugin}' "
                "(no target rexgpu-${_plugin})")
        endif()
        list(APPEND _whole "$<TARGET_FILE:rexgpu-${_plugin}>")
        list(APPEND _libs rexgpu-${_plugin})
    endforeach()
    string(JOIN "," _whole_csv ${_whole})
    target_link_options(${target_name} PRIVATE
        "LINKER:--whole-archive,${_whole_csv},--no-whole-archive")
    set_property(TARGET ${target_name} APPEND PROPERTY LINK_DEPENDS ${_whole})
    target_link_libraries(${target_name} PRIVATE ${_libs} rex::nvk)

    target_include_directories(${target_name} PRIVATE
        $<TARGET_PROPERTY:imgui,INTERFACE_INCLUDE_DIRECTORIES>)
endfunction()

option(REXGLUE_SWITCH_LINK_MODULES "A game's other guest modules are linked into the NRO (ld -r, local symbols, registered by name)" OFF)
if(REXGLUE_SWITCH_LINK_MODULES)
    set(REXGLUE_MODULE_LIBRARY_TYPE STATIC CACHE STRING "Library type of a game's other guest modules (the Switch: STATIC, linked into the NRO)")
endif()
function(rexglue_switch_link_module target_name)
    if(NOT REXGLUE_SWITCH_LINK_MODULES)
        return()
    endif()
    cmake_parse_arguments(ARG "" "HOST" "" ${ARGN})
    if(NOT ARG_HOST)
        message(FATAL_ERROR "rexglue_switch_link_module: ${target_name} needs HOST (the title target)")
    endif()
    find_program(REXGLUE_SWITCH_LD aarch64-none-elf-ld HINTS "${DEVKITPRO}/devkitA64/bin" NO_DEFAULT_PATH REQUIRED)
    find_program(REXGLUE_SWITCH_OBJCOPY aarch64-none-elf-objcopy HINTS "${DEVKITPRO}/devkitA64/bin" NO_DEFAULT_PATH
                 REQUIRED)
    string(MAKE_C_IDENTIFIER "${target_name}" _id)
    set(_dir "${CMAKE_CURRENT_BINARY_DIR}/rexglue_modules")
    set(_merged "${_dir}/${target_name}.merged.o")
    set(_object "${_dir}/${target_name}.o")
    set(_register "${_dir}/${target_name}_register.cpp")
    file(MAKE_DIRECTORY "${_dir}")
    add_custom_command(OUTPUT "${_object}"
        COMMAND "${REXGLUE_SWITCH_LD}" -r --force-group-allocation
            --whole-archive "$<TARGET_FILE:${target_name}>" --no-whole-archive -o "${_merged}"
        COMMAND "${REXGLUE_SWITCH_OBJCOPY}" --localize-hidden
            --redefine-sym "ReXModule_Register=ReXModule_Register_${_id}"
            --redefine-sym "ReXModule_GetImageInfo=ReXModule_GetImageInfo_${_id}"
            "${_merged}" "${_object}"
        DEPENDS ${target_name}
        COMMENT "Linking guest module ${target_name} into the NRO"
        VERBATIM)
    file(CONFIGURE OUTPUT "${_register}" @ONLY CONTENT [=[
// Generated by rexglue_switch_link_module (sdk/cmake/rexglue_switch.cmake): guest module @target_name@, linked into the
// NRO. Its two entry points were renamed by objcopy; only their addresses are taken here.
extern "C" void ReXModule_Register_@_id@();
extern "C" void ReXModule_GetImageInfo_@_id@();
extern "C" void RexSwitchRegisterStaticModule(const char* name, void* register_fn, void* image_info_fn);
namespace {
const bool kRegistered = (RexSwitchRegisterStaticModule("@target_name@",
                                                        reinterpret_cast<void*>(&ReXModule_Register_@_id@),
                                                        reinterpret_cast<void*>(&ReXModule_GetImageInfo_@_id@)),
                          true);
}  // namespace
]=])
    set_source_files_properties("${_object}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
    cmake_language(EVAL CODE
        "cmake_language(DEFER CALL target_sources ${ARG_HOST} PRIVATE \"${_object}\" \"${_register}\")")
endfunction()

function(rexglue_switch_add_nro target_name)
    cmake_parse_arguments(ARG "" "NAME;AUTHOR;VERSION;ICON;OUTPUT_DIR;OUTPUT_NAME" "" ${ARGN})
    if(NOT ARG_OUTPUT_NAME)
        set(ARG_OUTPUT_NAME "${target_name}")
    endif()
    if(NOT ARG_NAME)
        set(ARG_NAME "${target_name}")
    endif()
    if(NOT ARG_AUTHOR)
        set(ARG_AUTHOR "ReXGlue")
    endif()
    if(NOT ARG_VERSION)
        set(ARG_VERSION "${PROJECT_VERSION}")
        if(NOT ARG_VERSION)
            set(ARG_VERSION "1.0.0")
        endif()
    endif()
    if(NOT ARG_ICON)
        set(ARG_ICON "${DEVKITPRO}/libnx/default_icon.jpg")
    endif()

    find_program(REXGLUE_NACPTOOL nacptool HINTS "${DEVKITPRO}/tools/bin" NO_DEFAULT_PATH REQUIRED)
    find_program(REXGLUE_ELF2NRO elf2nro HINTS "${DEVKITPRO}/tools/bin" NO_DEFAULT_PATH REQUIRED)

    set_property(TARGET ${target_name} APPEND PROPERTY LINK_DEPENDS "${ARG_ICON}")
    if(ARG_OUTPUT_DIR)
        set(_dir "${ARG_OUTPUT_DIR}")
        set(_nro_byproduct BYPRODUCTS "${_dir}/${ARG_OUTPUT_NAME}.nro")
    else()
        set(_dir "$<TARGET_FILE_DIR:${target_name}>")
        set(_nro_byproduct)
    endif()
    set(_nacp_patch_cmd)
    if(DMC_NACP_UTF8)
        set(_nacp_meta "${CMAKE_CURRENT_BINARY_DIR}/${target_name}_nacp_meta.txt")
        file(WRITE "${_nacp_meta}" "${ARG_NAME}\n${ARG_AUTHOR}\n${ARG_VERSION}\n")
        set(_nacp_py "${Python3_EXECUTABLE}")
        if(NOT _nacp_py)
            find_package(Python3 COMPONENTS Interpreter QUIET)
            set(_nacp_py "${Python3_EXECUTABLE}")
        endif()
        if(_nacp_py)
            set(_nacp_patch_cmd COMMAND "${_nacp_py}" -I "${_REXGLUE_SWITCH_CMAKE_DIR}/patch_nacp_utf8.py"
                "${_dir}/${target_name}.nacp" "${_nacp_meta}")
        else()
            message(STATUS "rexglue: no Python found: ${target_name}.nacp keeps nacptool's bytes (DMC_NACP_UTF8)")
        endif()
    endif()
    if(REXGLUE_NACP_SCRIPT)
        string(REPLACE "&" "__AMP__" _nacp_name "${ARG_NAME}")
        set(_nacp_create_cmd COMMAND "${CMAKE_COMMAND}" "-DNACPTOOL=${REXGLUE_NACPTOOL}" "-DNAME=${_nacp_name}"
            "-DAUTHOR=${ARG_AUTHOR}" "-DVERSION=${ARG_VERSION}" "-DOUT=${_dir}/${target_name}.nacp"
            -P "${_REXGLUE_SWITCH_CMAKE_DIR}/rexglue_nacp.cmake")
    else()
        set(_nacp_create_cmd COMMAND "${REXGLUE_NACPTOOL}" --create "${ARG_NAME}" "${ARG_AUTHOR}" "${ARG_VERSION}"
            "${_dir}/${target_name}.nacp")
    endif()
    add_custom_command(TARGET ${target_name} POST_BUILD
        ${_nro_byproduct}
        ${_nacp_create_cmd}
        ${_nacp_patch_cmd}
        COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:${target_name}>"
            "${_dir}/${target_name}.stripped.elf"
        COMMAND "${CMAKE_STRIP}" --strip-all "${_dir}/${target_name}.stripped.elf"
        COMMAND "${REXGLUE_ELF2NRO}" "${_dir}/${target_name}.stripped.elf"
            "${_dir}/${ARG_OUTPUT_NAME}.nro" "--nacp=${_dir}/${target_name}.nacp" "--icon=${ARG_ICON}"
        COMMENT "Packaging ${ARG_OUTPUT_NAME}.nro"
        VERBATIM)
endfunction()
