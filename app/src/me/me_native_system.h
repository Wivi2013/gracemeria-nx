#pragma once

#include <memory>

#include <rex/system/interfaces/graphics.h>

#include "me/banjo_records.h"

namespace me::native {

bool Enabled();

std::unique_ptr<rex::system::IGraphicsSystem> CreateGraphicsSystem();

void NoteShaderObject(const uint8_t* base, uint32_t object, bool vertex);

bool HasEntry(uint32_t object);

void NoteDrawCall(const uint8_t* base, uint32_t type, uint32_t r5, uint32_t r6, uint32_t r7);

struct DrawDirect {
  uint32_t device = 0;
  uint32_t start = 0;
  uint32_t limit = 0;
  uint32_t soft_limit = 0;
  uint64_t submissions = 0;
  bool counted = false;
  uint32_t writer = 0;
  uint32_t slot = 0, epoch = 0;
  bool alone = false;
  bool recording = false;
  void* scope = nullptr;
  banjo::records::RecordOps ops;
};
inline constexpr uint32_t kRecordDepthSlot = 63;
DrawDirect BeginDrawDirect(const uint8_t* base, uint32_t device, uint32_t& depth, uint32_t writer = 0);
DrawDirect BeginWriterDirect(const uint8_t* base, uint32_t r3, uint32_t& depth, uint32_t writer = 0);
void EndDrawDirect(uint8_t* base, const DrawDirect& d, uint32_t& depth);
void NoteMainDevice(uint32_t device);
void NoteSegmentSwitch(const uint8_t* base, uint32_t device, uint32_t depth, uint32_t old_end);
bool KickBegin(const uint8_t* base, uint32_t device, uint32_t list, uint32_t count);
void KickEnd();
void RingWords(const uint8_t* base, uint32_t device, uint32_t words, uint32_t count);

void NotifyRingProgress();

void WaitRingProgress();

}
