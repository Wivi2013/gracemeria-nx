#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include <rex/ui/immediate_drawer.h>
#include <rex/ui/presenter.h>

namespace plume {
struct RenderCommandList;
struct RenderFramebuffer;
struct RenderPipeline;
struct RenderShader;
struct RenderTexture;
struct RenderTextureView;
}

namespace renut::gpu {

struct OverlayTextureData {
  OverlayTextureData(uint32_t width, uint32_t height, uint32_t sampler_slot, const uint8_t *rgba);
  ~OverlayTextureData();

  uint32_t width;
  uint32_t height;
  uint32_t sampler_slot;
  std::vector<uint8_t> rgba;
  std::unique_ptr<plume::RenderTexture> texture;
  std::unique_ptr<plume::RenderTextureView> view;
  uint32_t slot;
  bool failed = false;
};

class OverlayTexture final : public rex::ui::ImmediateTexture {
public:
  explicit OverlayTexture(std::shared_ptr<OverlayTextureData> data);

  const std::shared_ptr<OverlayTextureData> &data() const { return data_; }

private:
  std::shared_ptr<OverlayTextureData> data_;
};

class OverlayDrawer final : public rex::ui::ImmediateDrawer {
public:
  OverlayDrawer();
  ~OverlayDrawer() override;

  std::unique_ptr<rex::ui::ImmediateTexture> CreateTexture(uint32_t width, uint32_t height,
                                                           rex::ui::ImmediateTextureFilter filter,
                                                           bool is_repeated,
                                                           const uint8_t *data) override;
  void Begin(rex::ui::UIDrawContext &ctx, float coord_width, float coord_height) override;
  void BeginDrawBatch(const rex::ui::ImmediateDrawBatch &batch) override;
  void Draw(const rex::ui::ImmediateDraw &draw) override;
  void EndDrawBatch() override;
  void End() override;

  static void DrawLatestLocked(plume::RenderCommandList *cmd, plume::RenderFramebuffer *framebuffer,
                               uint32_t width, uint32_t height);

  static uint64_t FramesRecorded();
  static bool HasLatest();
  static void ClearLatest();

  struct Frame;

private:
  std::unique_ptr<Frame> recording_;
};

}
