#pragma once

#include <string>

#include "renut_engine/gpu/backend/video.h"

namespace renut::gpu::detail {

bool BuildSwapChainTargets(VideoState &s);

void DrainSlot(VideoState &s, uint32_t slot);

void WaitAllSubmitted(VideoState &s);

void SubmitAndAdvance(VideoState &s, plume::RenderCommandSemaphore *wait,
                      plume::RenderCommandSemaphore *signal);

void FinishRecordingLocked(VideoState &s);

void SubmitAndWaitLocked(VideoState &s);

void WaitSlotLocked(VideoState &s, uint32_t slot);
bool SubmitWasStaged(uint32_t slot);
void WaitStagedKicksLocked();

void LatencyTrimLocked(VideoState &s);
std::string LatencyTrimReport();

void CompleteMemExportsLocked(uint32_t slot);
void CompletePresentCheckLocked(VideoState &s, uint32_t slot);

void ReleaseCacheCopiesLocked(uint32_t slot);

std::unique_ptr<plume::RenderDescriptorSet> CreateStreamConvertSet(VideoState &s);
std::unique_ptr<plume::RenderDescriptorSet> CreateFetchCopySet(VideoState &s);
std::unique_ptr<plume::RenderDescriptorSet> CreateTargetReadbackSet(VideoState &s);
void BeginListTiming(VideoState &s);
void EndListTiming(VideoState &s, bool last_in_frame);

}
