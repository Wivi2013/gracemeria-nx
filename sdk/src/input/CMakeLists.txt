add_library(rexinput OBJECT
    input_system.cpp
    device_assignment.cpp
    state_merge.cpp
    mnk/mnk_input_driver.cpp
    nop/nop_input_driver.cpp
)
add_library(rex::input ALIAS rexinput)

rex_target_pch(rexinput
    <mutex>
    <rex/math.h>
    <rex/string.h>
    <rex/memory.h>
    <rex/filesystem.h>
    <rex/thread.h>
    <rex/thread/mutex.h>
    <rex/ppc/context.h>
    <rex/system/kernel_state.h>
    <rex/system/xthread.h>
    <rex/ui/window.h>
    <rex/ui/presenter.h>
)

target_include_directories(rexinput PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
if(REXGLUE_PLATFORM_SWITCH)
    set(CTB_CLIENT_DIR ${PROJECT_SOURCE_DIR}/thirdparty/ctb-client)
    target_sources(rexinput PRIVATE switch/switch_input_driver.cpp ${CTB_CLIENT_DIR}/mctrig.c)
    set_source_files_properties(${CTB_CLIENT_DIR}/mctrig.c PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
    target_include_directories(rexinput PRIVATE ${CTB_CLIENT_DIR})
elseif(WIN32)
    target_sources(rexinput PRIVATE sdl/sdl_input_driver.cpp xinput/xinput_input_driver.cpp)
else()
    target_sources(rexinput PRIVATE sdl/sdl_input_driver.cpp)
endif()

target_link_libraries(rexinput PUBLIC rexcore rexui)
if(NOT REXGLUE_PLATFORM_SWITCH)
    target_link_libraries(rexinput PUBLIC SDL3::SDL3)
endif()
