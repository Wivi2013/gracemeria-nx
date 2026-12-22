#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <span>

#include <rex/graphics/format/ucode.h>

namespace me::native {

inline bool ProveStraightLinePixelNoKill(std::span<const uint32_t> host_code) {
  using namespace rex::graphics::ucode;
  if (host_code.empty() || host_code.size() > 128 || host_code.size() % 3) return false;
  uint32_t cf_pairs = uint32_t(host_code.size() / 3);
  uint32_t instruction_count = 0;
  bool ended = false;
  for (uint32_t index = 0; index < cf_pairs * 2; ++index) {
    ControlFlowInstruction pair[2];
    UnpackControlFlowInstructions(host_code.data() + (index / 2) * 3, pair);
    const auto& cf = pair[index & 1];
    if (ended) {
      if (cf.opcode() != ControlFlowOpcode::kNop) return false;
      continue;
    }
    switch (cf.opcode()) {
      case ControlFlowOpcode::kNop: break;
      case ControlFlowOpcode::kAlloc:
        if (cf.alloc.alloc_type() == AllocType::kMemory) return false;
        break;
      case ControlFlowOpcode::kExec:
      case ControlFlowOpcode::kExecEnd: {
        const auto& exec = cf.exec;
        cf_pairs = std::min(cf_pairs, exec.address());
        if (index / 2 >= cf_pairs || !exec.count() ||
            uint64_t(exec.address()) + exec.count() > host_code.size() / 3 ||
            (instruction_count += exec.count()) > 64) return false;
        for (uint32_t i = 0; i < exec.count(); ++i) {
          if ((exec.sequence() >> (2 * i)) & 1) return false;
          AluInstruction alu;
          std::memcpy(&alu, host_code.data() + 3 * (exec.address() + i), sizeof(alu));
          const uint32_t vector = uint32_t(alu.vector_opcode());
          const uint32_t scalar = uint32_t(alu.scalar_opcode());
          if (vector >= uint32_t(AluVectorOpcode::kKillEq) &&
              vector <= uint32_t(AluVectorOpcode::kKillNe)) return false;
          if (scalar >= uint32_t(AluScalarOpcode::kKillsEq) &&
              scalar <= uint32_t(AluScalarOpcode::kKillsOne)) return false;
          if (vector > uint32_t(AluVectorOpcode::kMaxA) ||
              scalar > uint32_t(AluScalarOpcode::kRetainPrev) || scalar == 41) return false;
          if (alu.is_export() && alu.vector_dest() >= 32 &&
              alu.vector_dest() != uint32_t(ExportRegister::kPSDepth)) return false;
        }
        ended = cf.opcode() == ControlFlowOpcode::kExecEnd;
        break;
      }
      default: return false;
    }
  }
  return ended;
}

inline bool ProvePixelNoKillAnywhere(std::span<const uint32_t> host_code) {
  using namespace rex::graphics::ucode;
  if (host_code.empty() || host_code.size() > 3 * 4096 || host_code.size() % 3) return false;
  uint32_t cf_pairs = uint32_t(host_code.size() / 3);
  bool any_exec = false;
  for (uint32_t index = 0; index < cf_pairs * 2; ++index) {
    ControlFlowInstruction pair[2];
    UnpackControlFlowInstructions(host_code.data() + (index / 2) * 3, pair);
    const auto& cf = pair[index & 1];
    if (cf.opcode() == ControlFlowOpcode::kAlloc && cf.alloc.alloc_type() == AllocType::kMemory) return false;
    if (!IsControlFlowOpcodeExec(cf.opcode())) continue;
    const auto& exec = cf.exec;
    cf_pairs = std::min(cf_pairs, exec.address());
    if (uint64_t(exec.address()) + exec.count() > host_code.size() / 3) return false;
    any_exec = true;
    for (uint32_t i = 0; i < exec.count(); ++i) {
      if ((exec.sequence() >> (2 * i)) & 1) continue;
      AluInstruction alu;
      std::memcpy(&alu, host_code.data() + 3 * (exec.address() + i), sizeof(alu));
      const uint32_t vector = uint32_t(alu.vector_opcode());
      const uint32_t scalar = uint32_t(alu.scalar_opcode());
      if (vector >= uint32_t(AluVectorOpcode::kKillEq) && vector <= uint32_t(AluVectorOpcode::kKillNe)) return false;
      if (scalar >= uint32_t(AluScalarOpcode::kKillsEq) && scalar <= uint32_t(AluScalarOpcode::kKillsOne)) return false;
      if (vector > uint32_t(AluVectorOpcode::kMaxA) || scalar > uint32_t(AluScalarOpcode::kRetainPrev) ||
          scalar == 41) return false;
    }
  }
  return any_exec;
}

inline bool ProvePixelColor0IsR0(std::span<const uint32_t> host_code) {
  using namespace rex::graphics::ucode;
  if (host_code.empty() || host_code.size() > 128 || host_code.size() % 3) return false;
  uint32_t cf_pairs = uint32_t(host_code.size() / 3);
  uint32_t alus = 0;
  bool ended = false, exported = false;
  for (uint32_t index = 0; index < cf_pairs * 2; ++index) {
    ControlFlowInstruction pair[2];
    UnpackControlFlowInstructions(host_code.data() + (index / 2) * 3, pair);
    const auto& cf = pair[index & 1];
    if (ended) {
      if (cf.opcode() != ControlFlowOpcode::kNop) return false;
      continue;
    }
    switch (cf.opcode()) {
      case ControlFlowOpcode::kNop: break;
      case ControlFlowOpcode::kAlloc:
        if (cf.alloc.alloc_type() == AllocType::kMemory) return false;
        break;
      case ControlFlowOpcode::kExec:
      case ControlFlowOpcode::kExecEnd: {
        const auto& exec = cf.exec;
        cf_pairs = std::min(cf_pairs, exec.address());
        if (index / 2 >= cf_pairs || !exec.count() ||
            uint64_t(exec.address()) + exec.count() > host_code.size() / 3) return false;
        for (uint32_t i = 0; i < exec.count(); ++i) {
          if ((exec.sequence() >> (2 * i)) & 1) return false;
          if (++alus > 1) return false;
          AluInstruction alu;
          std::memcpy(&alu, host_code.data() + 3 * (exec.address() + i), sizeof(alu));
          if (alu.is_predicated() || !alu.is_export() || alu.is_vector_dest_relative() ||
              alu.vector_dest() != uint32_t(ExportRegister::kPSColor0) ||
              alu.vector_opcode() != AluVectorOpcode::kMax || alu.vector_write_mask() != 0xF ||
              alu.scalar_write_mask() || alu.GetConstant0WriteMask() || alu.GetConstant1WriteMask())
            return false;
          for (size_t operand = 1; operand <= 2; ++operand) {
            const uint32_t reg = alu.src_reg(operand);
            if (!alu.src_is_temp(operand) || AluInstruction::src_temp_reg(reg) != 0 ||
                AluInstruction::is_src_temp_relative(reg) || AluInstruction::is_src_temp_value_absolute(reg) ||
                alu.src_negate(operand)) return false;
            for (uint32_t c = 0; c < 4; ++c)
              if (AluInstruction::GetSwizzledComponentIndex(alu.src_swizzle(operand), c) != c) return false;
          }
          exported = true;
        }
        ended = cf.opcode() == ControlFlowOpcode::kExecEnd;
        break;
      }
      default: return false;
    }
  }
  return ended && exported;
}

}
