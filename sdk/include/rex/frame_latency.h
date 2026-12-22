#pragma once

#include <cstdint>
#include <string>

namespace rex::latency {

void NoteInputRead();
void NoteGuestSwap();
void NotePresented(uint64_t swap);
void NoteGpuDone(uint64_t swap);
uint64_t SwapCount();
uint64_t InputTimeOf(uint64_t swap);
std::string Report();

using FrameReadDelayFunction = uint32_t (*)();
void SetFrameReadDelayFunction(FrameReadDelayFunction fn);
void BeforeInputRead();

}
