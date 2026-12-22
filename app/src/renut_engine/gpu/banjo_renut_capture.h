#pragma once

#include <rex/ui/presenter.h>

namespace renut::gpu {

bool CaptureFrame(rex::ui::RawImage &out, int timeout_ms = 1000);

}
