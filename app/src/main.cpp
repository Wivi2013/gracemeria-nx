#include "generated/renut_init.h"

#include "renut_app.h"
#include "renut_engine/gpu/d3d/game_tables.h"

const uint32_t gracemeria_format_table_address = 0x82067F28;
const uint32_t gracemeria_full_viewport_address = 0x82067FA8;

REXCVAR_DEFINE_BOOL(switch_apm_on_thread, true, "Switch",
                    "The handheld GPU profile's request and check on a thread of its own, so the start does not wait "
                    "about 1.5 s for it (Gears-NX). false: on the start's own thread, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(ac6_switch_gpu_mhz, 460, "Switch",
                     "Handheld GPU MHz asked from the system (0 = touch nothing, 384, 460). 460.8 MHz is an official "
                     "Horizon profile, not an overclock")
    .allowed({"0", "384", "460"})
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(ac6_switch_cpu_mhz, 1224, "Switch",
                     "Handheld initial CPU target (0 = off, 1020 or 1224 MHz). A current profile or clock that is "
                     "equal or higher is kept. The override is released on exit")
    .allowed({"0", "1020", "1224"})
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(ac6_switch_clocks_reverse, false, "Switch",
                    "Clocks follow Reverse-NX when it differs from the hardware, asking the clock sysmodule (sys-clk, "
                    "Horizon OC)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_DEFINE_APP(renut, RenutApp::Create)
