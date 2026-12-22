#include <rex/ppc.h>

#include "renut_engine/mnk_controls.h"

void renutMnk_PadConnectMask() {}
void renutMnk_PadPollResult(PPCRegister&, PPCRegister&, PPCRegister&) {}
void renutMnk_ApplyPadState(PPCRegister&, PPCRegister&) {}

namespace renut::mnk {

void AttachWindow(rex::ui::Window*) {}
void DetachWindow() {}
bool Active() { return false; }
void SetOverlayOpen(bool) {}
void BeginCapture() {}
void CancelCapture() {}
bool IsCapturing() { return false; }
bool TakeCaptured(std::string&) { return false; }

const BindInfo* BindList(std::size_t& out_count) {
  out_count = 0;
  return nullptr;
}

}
