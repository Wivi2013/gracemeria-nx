#include "renut_engine/gpu/banjo_renut_checks.h"

#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/render/draw.h"
#include "renut_engine/gpu/render/textures.h"
#include "renut_engine/gpu/backend/video.h"

namespace banjo::renut_gpu::checks {

void QueueKickFlush() {
  auto copies = ::renut::gpu::SasrtTakeKickCopies();
  ::renut::gpu::render_thread::Queue([copies = std::move(copies)]() mutable {
    if (copies)
      ::renut::gpu::SasrtSetKickCopies(std::move(copies));
    ::renut::gpu::FlushVertexFillsLocked();
    ::renut::gpu::SasrtSetKickCopies(nullptr);
    ::renut::gpu::FlushTextureFillsLocked();
    ::renut::gpu::Video::KickLocked();
  });
}

}
