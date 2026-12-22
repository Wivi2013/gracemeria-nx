#pragma once

#define REX_GUEST_TU 1
#include "renut_pch.h"

#include "cpu/banjo_hot_guest.h"
#include "cpu/hot/banjo_hand_natives.h"
#if __has_include("hot/banjo_hot_options.h")
#include "hot/banjo_hot_options.h"
#endif
#include "cpu/banjo_hot_card_runs.h"
