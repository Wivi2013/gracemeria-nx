#pragma once
#ifndef BANJO_SWITCH_DEFAULT

#if defined(__SWITCH__)
#define BANJO_SWITCH_DEFAULT(on_switch, elsewhere) (on_switch)
#else
#define BANJO_SWITCH_DEFAULT(on_switch, elsewhere) (elsewhere)
#endif
#endif
