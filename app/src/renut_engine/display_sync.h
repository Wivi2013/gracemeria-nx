#pragma once

#include <cstdint>
#include <string>

namespace rex::graphics {
extern uint64_t (*g_display_refresh_wait)(uint64_t seen, uint64_t timeout_ns);
}

namespace banjo::display_sync {

uint64_t WaitRefresh(uint64_t seen, uint64_t timeout_ns);

void Start();

uint64_t NextRelease(uint64_t now, uint64_t previous, uint64_t frame_ns, bool *anchored);

void NoteRelease(uint64_t at, bool anchored);

void HoldPresentForCadence(uint64_t swap);
std::string CadenceReport();

void NotePresented(uint64_t swap);

bool QueueDrainOn();

bool FramePacingOn();
void WaitForFrameStart();

bool TakeHold();
uint32_t LateInputGuardUs();

std::string Report();

}
