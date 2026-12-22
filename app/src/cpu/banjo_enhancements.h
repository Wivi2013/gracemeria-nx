#pragma once

namespace banjo {

enum class EnhancementGroup { kCpu, kNonCpu };

bool EnhancementActive(EnhancementGroup group, bool own_key);

void ApplyMasterSwitches();

void LogEnhancements();

void CodegenChecksInit();
void LateFormsTell();
void CodegenChecksReport(int seconds);

void FormsSelfCheck();
void BlurMicrobench();

}
