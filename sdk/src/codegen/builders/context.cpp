/**
 * @file        rexcodegen/builders/context.cpp
 * @brief       PPC context instruction code generation
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "builder_context.h"
#include "helpers.h"

#include <algorithm>
#include <cstdlib>

#include <rex/codegen/binary_view.h>
#include <rex/logging.h>

#include "../codegen_logging.h"
#include "../ppc/disasm.h"
#include <rex/system/export_resolver.h>

#include <dis-asm.h>
#include <ppc.h>

namespace rex::codegen {

static constexpr uint32_t kEieioEncoding = 0xAC06007C;

const RecompilerConfig& BuilderContext::config() const {
  return emitCtx.config;
}

bool BuilderContext::exact_fp() const {
  const auto& c = config();
  return c.exactFp || (!c.exactFpFunctions.empty() && c.exactFpFunctions.count(fn.base()) != 0);
}
bool BuilderContext::exact_fp_log() const {
  return config().exactFpLog && !exact_fp();
}
bool BuilderContext::fp_origin_log() const {
  return config().fpOriginLog;
}

const FunctionGraph& BuilderContext::graph() const {
  return emitCtx.graph;
}

bool BuilderContext::localizeNonVolatiles() const {
  return config().nonVolatileRegistersAsLocalVariables && !fn.sharesRegisters() && !keepsNonVolatilesInCtx();
}

bool BuilderContext::helperCoversKeptRegister(const std::string& name) const {
  const auto& cfg = config();
  if (!cfg.nonVolatileKeepR && !cfg.nonVolatileKeepF && !cfg.nonVolatileKeepV[0] && !cfg.nonVolatileKeepV[1])
    return false;
  size_t us = name.rfind('_');
  if (us == std::string::npos)
    return false;
  unsigned n = static_cast<unsigned>(std::strtoul(name.c_str() + us + 1, nullptr, 10));
  char kind = name.find("gprlr") != std::string::npos ? 'r' : name.find("fpr") != std::string::npos ? 'f' : 'v';
  unsigned last = (kind == 'v' && n >= 64) ? 127 : 31;
  for (unsigned i = n; i <= last; ++i)
    if (cfg.nonVolatileKept(kind, i))
      return true;
  return false;
}

bool BuilderContext::keepsNonVolatilesInCtx() const {
  const auto& name = fn.name();
  return name.rfind("__save", 0) == 0 || name.rfind("__rest", 0) == 0 ||
         config().nonVolatileLocalExcluded(fn.base());
}

bool BuilderContext::localizeNonArguments() const {
  return config().nonArgumentRegistersAsLocalVariables && !fn.sharesRegisters() && !keepsNonArgumentsInCtx(fn);
}

bool BuilderContext::keepsNonArgumentsInCtx(const FunctionNode& function) const {
  const auto& name = function.name();
  return config().nonArgumentKeep.count(function.base()) != 0 || name.rfind("__save", 0) == 0 ||
         name.rfind("__rest", 0) == 0;
}

std::string BuilderContext::r(size_t index) {
  if ((localizeNonArguments() && (index == 0 || index == 2 || index == 11 || index == 12)) ||
      (localizeNonVolatiles() && index >= 14 && !config().nonVolatileKept('r', index))) {
    locals.r[index] = true;
    return fmt::format("r{}", index);
  }
  return fmt::format("ctx.r{}", index);
}

std::string BuilderContext::f(size_t index) {
  if ((localizeNonArguments() && index == 0) ||
      (localizeNonVolatiles() && index >= 14 && !config().nonVolatileKept('f', index))) {
    locals.f[index] = true;
    return fmt::format("f{}", index);
  }
  return fmt::format("ctx.f{}", index);
}

std::string BuilderContext::v(size_t index) {
  if ((localizeNonArguments() && (index >= 32 && index <= 63)) ||
      (localizeNonVolatiles() && ((index >= 14 && index <= 31) || (index >= 64 && index <= 127)) &&
       !config().nonVolatileKept('v', index))) {
    locals.v[index] = true;
    return fmt::format("v{}", index);
  }
  return fmt::format("ctx.v{}", index);
}

std::string BuilderContext::cr(size_t index) {
  if (config().crRegistersAsLocalVariables && !fn.sharesRegisters()) {
    locals.cr[index] = true;
    return fmt::format("cr{}", index);
  }
  return fmt::format("ctx.cr{}", index);
}

const char* BuilderContext::ctr() {
  if (config().ctrAsLocalVariable && !fn.sharesRegisters()) {
    locals.ctr = true;
    return "ctr";
  }
  return "ctx.ctr";
}

const char* BuilderContext::xer() {
  if (config().xerAsLocalVariable && !fn.sharesRegisters()) {
    locals.xer = true;
    return "xer";
  }
  return "ctx.xer";
}

const char* BuilderContext::reserved() {
  if (config().reservedRegisterAsLocalVariable) {
    locals.reserved = true;
    return "reserved";
  }
  return "ctx.reserved";
}

const char* BuilderContext::temp() {
  locals.temp = true;
  return "temp";
}

std::string BuilderContext::f_bits(size_t index) {
  locals.f_bits[index] = true;
  return fmt::format("fb{}", index);
}

const char* BuilderContext::v_temp() {
  locals.v_temp = true;
  return "vTemp";
}

const char* BuilderContext::env() {
  locals.env = true;
  return "env";
}

const char* BuilderContext::ea() {
  locals.ea = true;
  return "ea";
}

bool BuilderContext::mmio_check_d_form() {
  if (base + 4 < fn.end() && *(data + 1) == kEieioEncoding)
    return true;
  return locals.is_mmio_base(insn.operands[2]);
}

bool BuilderContext::mmio_check_x_form() {
  if (base + 4 < fn.end() && *(data + 1) == kEieioEncoding)
    return true;
  return locals.is_mmio_base(insn.operands[1]) || locals.is_mmio_base(insn.operands[2]);
}

const CallTarget* BuilderContext::findCallTarget(uint32_t site) const {
  for (const auto& edge : fn.calls()) {
    if (edge.site == site) {
      return &edge.target;
    }
  }

  for (const auto& edge : fn.tailCalls()) {
    if (edge.site == site) {
      return &edge.target;
    }
  }

  return nullptr;
}

void BuilderContext::emit_function_call(uint32_t address) {
  const auto& cfg = config();

  if (address == cfg.longJmpAddress) {
    println("\tppc_longjmp({}.u32, {}.s32);", r(3), r(4));
    return;
  }

  if (address == cfg.setJmpAddress) {
    println("\t{} = ctx;", env());
    println("\t{}", kSetjmpSaveLocalsMarker);
    println("\t{}.s64 = ppc_setjmp({}.u32);", temp(), r(3));
    println("\tif ({}.s64 != 0) {{ ctx = {}; {} }}", temp(), env(), kSetjmpRestoreLocalsMarker);
    println("\t{} = {};", r(3), temp());
    return;
  }

  if (const auto* target = findCallTarget(base)) {
    if (target->isFunction()) {
      auto* targetFn = target->asFunction();
      const auto& name = targetFn->name();

      if (cfg.nonVolatileRegistersAsLocalVariables && !keepsNonVolatilesInCtx() &&
          (name.find("__rest") == 0 || name.find("__save") == 0) && !helperCoversKeptRegister(name)) {
        return;
      }

      if (targetFn->sharesRegisters() && localizesAnything()) {
        emitCtx.reference(name);
        bool isTail = false;
        for (const auto& edge : fn.tailCalls())
          if (edge.site == base)
            isTail = true;
        emit_call_sharing_registers(fmt::format("{}(ctx, base);", name), !isTail, "\t");
        return;
      }

      if (keepsNonArgumentsInCtx(*targetFn) && localizeNonArguments()) {
        emitCtx.reference(name);
        bool isTail = false;
        for (const auto& edge : fn.tailCalls())
          if (edge.site == base)
            isTail = true;
        emit_call_handing_non_arguments(fmt::format("{}(ctx, base);", name), !isTail, "\t");
        return;
      }

      emitCtx.reference(name);
      println("\t{}(ctx, base);", name);
      return;
    }

    if (target->isImport()) {
      const auto& importTarget = std::get<CallTarget::ToImport>(target->value);
      std::string func_name;

      auto at_pos = importTarget.name.find('@');
      if (at_pos != std::string::npos && emitCtx.resolver) {
        auto lib_name = importTarget.name.substr(0, at_pos);
        auto ordinal_str = importTarget.name.substr(at_pos + 1);
        uint16_t ordinal = static_cast<uint16_t>(std::stoul(ordinal_str));

        auto* exp = emitCtx.resolver->GetExportByOrdinal(lib_name + ".xex", ordinal);
        if (!exp)
          exp = emitCtx.resolver->GetExportByOrdinal(lib_name, ordinal);

        if (exp) {
          func_name = "__imp__" + std::string(exp->name);
        }
      }

      if (func_name.empty()) {
        func_name = "__imp__" + importTarget.name;
        std::replace(func_name.begin(), func_name.end(), '@', '_');
        std::replace(func_name.begin(), func_name.end(), '.', '_');
      }

      emitCtx.reference(func_name);
      println("\t{}(ctx, base);", func_name);
      return;
    }

    REXCODEGEN_ERROR("Unresolved function 0x{:08X} from 0x{:08X}", address, base);
    println("\t// FATAL: unresolved function 0x{:08X}", address);
    println("\tREX_FATAL(\"Unresolved call from 0x{:08X} to 0x{:08X}\");", base, address);
    return;
  }

  REXCODEGEN_ERROR("Unresolved function 0x{:08X} from 0x{:08X} (no CallTarget in FunctionNode)",
                   address, base);
  println("\t// FATAL: unresolved function 0x{:08X} (no CallTarget in FunctionNode)", address);
  println("\tREX_FATAL(\"Unresolved call from 0x{:08X} to 0x{:08X}\");", base, address);
}

bool BuilderContext::localizesAnything() const {
  if (fn.sharesRegisters())
    return false;
  const auto& cfg = config();
  return cfg.nonVolatileRegistersAsLocalVariables || cfg.nonArgumentRegistersAsLocalVariables ||
         cfg.crRegistersAsLocalVariables || cfg.ctrAsLocalVariable || cfg.xerAsLocalVariable;
}

void BuilderContext::emit_call_sharing_registers(const std::string& call, bool copyBack,
                                                 const char* indent) {
  if (!localizesAnything()) {
    println("{}{}", indent, call);
    return;
  }
  std::vector<std::string> regs;
  for (size_t i = 0; i < 32; ++i)
    if (locals.r[i])
      regs.push_back(r(i));
  for (size_t i = 0; i < 32; ++i)
    if (locals.f[i])
      regs.push_back(f(i));
  for (size_t i = 0; i < 128; ++i)
    if (locals.v[i])
      regs.push_back(v(i));
  for (size_t i = 0; i < 8; ++i)
    if (locals.cr[i])
      regs.push_back(cr(i));
  if (locals.ctr)
    regs.push_back(ctr());
  if (locals.xer)
    regs.push_back(xer());
  if (regs.empty()) {
    println("{}{}", indent, call);
    return;
  }

  println("{}{{", indent);
  for (const auto& reg : regs)
    println("{}\tconst auto s_{} = ctx.{}; ctx.{} = {};", indent, reg, reg, reg, reg);
  println("{}\t{}", indent, call);
  for (const auto& reg : regs) {
    const bool back = copyBack && (reg[0] == 'r' || reg[0] == 'f' || reg[0] == 'v');
    if (back)
      println("{}\t{} = ctx.{};", indent, reg, reg);
    println("{}\tctx.{} = s_{};", indent, reg, reg);
  }
  println("{}}}", indent);
}

void BuilderContext::emit_call_handing_non_arguments(const std::string& call, bool copyBack,
                                                     const char* indent) {
  std::vector<std::string> regs;
  if (localizeNonArguments()) {
    for (size_t i : {size_t(0), size_t(2), size_t(11), size_t(12)})
      if (locals.r[i])
        regs.push_back(r(i));
    if (locals.f[0])
      regs.push_back(f(0));
    for (size_t i = 32; i < 64; ++i)
      if (locals.v[i])
        regs.push_back(v(i));
  }
  if (regs.empty()) {
    println("{}{}", indent, call);
    return;
  }
  println("{}{{", indent);
  for (const auto& reg : regs)
    println("{}\tconst auto s_{} = ctx.{}; ctx.{} = {};", indent, reg, reg, reg, reg);
  println("{}\t{}", indent, call);
  for (const auto& reg : regs) {
    if (copyBack)
      println("{}\t{} = ctx.{};", indent, reg, reg);
    println("{}\tctx.{} = s_{};", indent, reg, reg);
  }
  println("{}}}", indent);
}

void BuilderContext::emit_conditional_branch(bool not_, std::string_view cond) {
  uint32_t target = insn.operands[1];

  auto kind = graph().classifyTarget(target, base, false, &fn);

  switch (kind) {
    case TargetKind::InternalLabel:
      println("\tif ({}{}.{}) goto loc_{:08X};", not_ ? "!" : "", cr(insn.operands[0]), cond,
              target);
      break;

    case TargetKind::Function:
    case TargetKind::Import:
      if (const auto* callTarget = findCallTarget(base)) {
        if (callTarget->isFunction()) {
          auto* targetFn = callTarget->asFunction();
          emitCtx.reference(targetFn->name());
          println("\tif ({}{}.{}) {{", not_ ? "!" : "", cr(insn.operands[0]), cond);
          if (targetFn->sharesRegisters())
            emit_call_sharing_registers(fmt::format("{}(ctx, base);", targetFn->name()), false,
                                        "\t\t");
          else if (keepsNonArgumentsInCtx(*targetFn) && localizeNonArguments())
            emit_call_handing_non_arguments(fmt::format("{}(ctx, base);", targetFn->name()), false, "\t\t");
          else
            println("\t\t{}(ctx, base);", targetFn->name());
          println("\t\treturn;");
          println("\t}}");
        } else if (callTarget->isImport()) {
          const auto& importTarget = std::get<CallTarget::ToImport>(callTarget->value);
          std::string func_name = "__imp__" + importTarget.name;
          std::replace(func_name.begin(), func_name.end(), '@', '_');
          std::replace(func_name.begin(), func_name.end(), '.', '_');
          emitCtx.reference(func_name);
          println("\tif ({}{}.{}) {{", not_ ? "!" : "", cr(insn.operands[0]), cond);
          println("\t\t{}(ctx, base);", func_name);
          println("\t\treturn;");
          println("\t}}");
        }
      } else {
        REXCODEGEN_ERROR("Unresolved conditional branch to 0x{:08X} from 0x{:08X} (no CallTarget)",
                         target, base);
        println("\tif ({}{}.{}) REX_FATAL(\"Unresolved branch from 0x{:08X} to 0x{:08X}\");",
                not_ ? "!" : "", cr(insn.operands[0]), cond, base, target);
      }
      break;

    case TargetKind::Unknown:
      REXCODEGEN_ERROR("Unresolved conditional branch to 0x{:08X} from 0x{:08X}", target, base);
      println("\t// ERROR: conditional branch to unknown address 0x{:08X}", target);
      println("\tif ({}{}.{}) REX_FATAL(\"Unresolved branch from 0x{:08X} to 0x{:08X}\");",
              not_ ? "!" : "", cr(insn.operands[0]), cond, base, target);
      break;
  }
}

void BuilderContext::emit_set_flush_mode(bool enable) {
  auto newState = enable ? CSRState::VMX : CSRState::FPU;
  if (csrState != newState) {
    auto prefix = enable ? "enable" : "disable";
    auto suffix = csrState != CSRState::Unknown ? "Unconditional" : "";
    println("\tctx.fpscr.{}FlushMode{}();", prefix, suffix);

    csrState = newState;
  }
}

void BuilderContext::emit_flush_mode_for_move() {
  if (!config().fpMovesModeless) {
    emit_set_flush_mode(false);
  }
}

bool BuilderContext::single_conversion_any_mode() {
  if (config().fpMovesModeless) {
    if (config().fpModeLookahead) {
      if (conversion_prefers_any_mode()) {
        return true;
      }
    } else if (csrState == CSRState::VMX) {
      return true;
    }
  }
  emit_set_flush_mode(false);
  return false;
}

namespace {
bool IsSingleLoad(const ppc_insn& insn) {
  return insn.opcode != nullptr && (insn.opcode->id == PPC_INST_LFS || insn.opcode->id == PPC_INST_LFSX);
}
bool IsSingleStore(const ppc_insn& insn) {
  return insn.opcode != nullptr && (insn.opcode->id == PPC_INST_STFS || insn.opcode->id == PPC_INST_STFSX);
}
}

namespace {
constexpr uint32_t kFloatCopyReach = 64;

bool IsPlainIntegerInstruction(const ppc_insn& insn) {
  if (insn.opcode == nullptr || insn.opcode->name == nullptr) {
    return false;
  }
  const std::string_view name = insn.opcode->name;
  for (const std::string_view prefix : {"f", "lf", "stf", "mff", "mtf", "v", "lv", "stv", "mfv", "mtv", "b", "sc",
                                         "tw", "td"}) {
    if (name.substr(0, prefix.size()) == prefix) {
      return false;
    }
  }
  return true;
}

bool StartsWith(std::string_view name, std::string_view prefix) {
  return name.substr(0, prefix.size()) == prefix;
}

uint32_t FloatCopyLoadOf(const BuilderContext& ctx, uint32_t store, const uint32_t* storeData,
                         FloatCopySign* sign = nullptr) {
  if (!ctx.config().fpCopyPairs || ctx.labels == nullptr) {
    return 0;
  }
  const bool forwarding = ctx.config().fpCopyForwarding;
  FloatCopySign ops;
  ppc_insn self;
  rex::codegen::ppc::Disassemble(storeData, 4, store, self);
  const auto& hooks = ctx.config().midAsmHooks;
  if (!IsSingleStore(self) || hooks.find(store) != hooks.end() ||
      ctx.labels->find(store) != ctx.labels->end()) {
    return 0;
  }
  uint32_t start = 0xFFFFFFFFu;
  for (const auto& block : ctx.fn.blocks()) {
    if (store >= block.base && store < block.end()) {
      start = block.base;
      break;
    }
  }
  uint32_t address = store - 4;
  const uint32_t* p = storeData - 1;
  for (uint32_t n = 0; address >= start && address < store && n < kFloatCopyReach; ++n, --p, address -= 4) {
    if (hooks.find(address) != hooks.end()) {
      return 0;
    }
    ppc_insn previous;
    rex::codegen::ppc::Disassemble(p, 4, address, previous);
    if (IsSingleLoad(previous)) {
      if (previous.operands[0] == self.operands[0]) {
        if (sign) {
          *sign = ops;
        }
        return address;
      }
    } else if (forwarding) {
      if (previous.opcode == nullptr || previous.opcode->name == nullptr) {
        return 0;
      }
      const std::string_view name = previous.opcode->name;
      if (StartsWith(name, "b") || StartsWith(name, "sc") || StartsWith(name, "tw") || StartsWith(name, "td")) {
        return 0;
      }
      const bool fpr_write =
          (StartsWith(name, "f") && !StartsWith(name, "fcmp")) || StartsWith(name, "lf") || StartsWith(name, "mffs");
      if (fpr_write && previous.operands[0] == self.operands[0]) {
        uint32_t keep, flip;
        if (StartsWith(name, "fneg")) {
          keep = 0xFFFFFFFFu, flip = 0x80000000u;
        } else if (StartsWith(name, "fabs")) {
          keep = 0x7FFFFFFFu, flip = 0;
        } else if (StartsWith(name, "fnabs")) {
          keep = 0x7FFFFFFFu, flip = 0x80000000u;
        } else {
          return 0;
        }
        if (previous.operands[1] != self.operands[0]) {
          return 0;
        }
        ops = FloatCopySign{keep & ops.keep, (flip & ops.keep) ^ ops.flip};
      }
    } else if (!IsSingleStore(previous) && !IsPlainIntegerInstruction(previous)) {
      return 0;
    }
    if (ctx.labels->find(address) != ctx.labels->end()) {
      return 0;
    }
  }
  return 0;
}

bool FeedsCopyStore(const BuilderContext& ctx, uint32_t load, const uint32_t* loadData) {
  uint32_t end = 0;
  for (const auto& block : ctx.fn.blocks()) {
    if (load >= block.base && load < block.end()) {
      end = block.end();
      break;
    }
  }
  const uint32_t* p = loadData + 1;
  for (uint32_t address = load + 4, n = 0; address < end && n < kFloatCopyReach; address += 4, ++p, ++n) {
    ppc_insn next;
    rex::codegen::ppc::Disassemble(p, 4, address, next);
    if (IsSingleStore(next) && FloatCopyLoadOf(ctx, address, p) == load) {
      return true;
    }
  }
  return false;
}
}

bool BuilderContext::float_copy_pair_load() const {
  if (!config().fpCopyPairs || !IsSingleLoad(insn) || has_mid_asm_hook()) {
    return false;
  }
  return float_copy_pair_pays() || (config().fpCopyForwarding && FeedsCopyStore(*this, base, data));
}

bool BuilderContext::float_copy_pair_store(FloatCopySign* sign) const {
  return config().fpCopyPairs && (float_copy_pair_pays() || config().fpCopyForwarding) &&
         FloatCopyLoadOf(*this, base, data, sign) != 0;
}

void BuilderContext::emit_flush_mode_for_modeless() {
  if (!config().fpComparesModeless) {
    emit_set_flush_mode(false);
  }
}

namespace {
enum class FloatKind { kOther, kBranch, kVmx, kFpuOnly, kSingleArithmetic };

FloatKind ClassifyFloat(const ppc_insn& insn) {
  if (insn.opcode == nullptr) {
    return FloatKind::kOther;
  }
  switch (insn.opcode->id) {
    case PPC_INST_VCFPSXWS128:
    case PPC_INST_VCFPUXWS128:
    case PPC_INST_VCFSX:
    case PPC_INST_VCFUX:
    case PPC_INST_VCSXWFP128:
    case PPC_INST_VCTSXS:
    case PPC_INST_VCTUXS:
    case PPC_INST_VCUXWFP128:
    case PPC_INST_VRFIN:
    case PPC_INST_VRFIN128:
    case PPC_INST_VRFIZ:
    case PPC_INST_VRFIZ128:
      return FloatKind::kOther;
    case PPC_INST_VCMPEQFP:
    case PPC_INST_VCMPEQFP128:
      return insn.operands[1] == insn.operands[2] ? FloatKind::kOther : FloatKind::kVmx;
    case PPC_INST_VADDFP:
    case PPC_INST_VADDFP128:
    case PPC_INST_VCMPBFP:
    case PPC_INST_VCMPBFP128:
    case PPC_INST_VCMPGEFP:
    case PPC_INST_VCMPGEFP128:
    case PPC_INST_VCMPGTFP:
    case PPC_INST_VCMPGTFP128:
    case PPC_INST_VEXPTEFP:
    case PPC_INST_VEXPTEFP128:
    case PPC_INST_VLOGEFP:
    case PPC_INST_VLOGEFP128:
    case PPC_INST_VMADDCFP128:
    case PPC_INST_VMADDFP:
    case PPC_INST_VMADDFP128:
    case PPC_INST_VMAXFP:
    case PPC_INST_VMAXFP128:
    case PPC_INST_VMINFP:
    case PPC_INST_VMINFP128:
    case PPC_INST_VMSUM3FP128:
    case PPC_INST_VMSUM4FP128:
    case PPC_INST_VMULFP128:
    case PPC_INST_VNMSUBFP:
    case PPC_INST_VNMSUBFP128:
    case PPC_INST_VPKD3D128:
    case PPC_INST_VREFP:
    case PPC_INST_VREFP128:
    case PPC_INST_VRFIM:
    case PPC_INST_VRFIM128:
    case PPC_INST_VRFIP:
    case PPC_INST_VRFIP128:
    case PPC_INST_VRSQRTEFP:
    case PPC_INST_VRSQRTEFP128:
    case PPC_INST_VSUBFP:
    case PPC_INST_VSUBFP128:
      return FloatKind::kVmx;
    case PPC_INST_FADD:
    case PPC_INST_FCTID:
    case PPC_INST_FCTIW:
    case PPC_INST_FDIV:
    case PPC_INST_FMADD:
    case PPC_INST_FMADDS:
    case PPC_INST_FMSUB:
    case PPC_INST_FMSUBS:
    case PPC_INST_FMUL:
    case PPC_INST_FNMADD:
    case PPC_INST_FNMADDS:
    case PPC_INST_FNMSUB:
    case PPC_INST_FNMSUBS:
    case PPC_INST_FRES:
    case PPC_INST_FRSQRTE:
    case PPC_INST_FSQRT:
    case PPC_INST_FSQRTS:
    case PPC_INST_FSUB:
      return FloatKind::kFpuOnly;
    case PPC_INST_FADDS:
    case PPC_INST_FSUBS:
    case PPC_INST_FMULS:
    case PPC_INST_FDIVS:
      return FloatKind::kSingleArithmetic;
    default:
      break;
  }
  return insn.opcode->name != nullptr && insn.opcode->name[0] == 'b' ? FloatKind::kBranch : FloatKind::kOther;
}
}

BuilderContext::FloatDemand BuilderContext::next_float_demand() const {
  uint32_t end = 0;
  for (const auto& block : fn.blocks()) {
    if (base >= block.base && base < block.end()) {
      end = block.end();
      break;
    }
  }
  uint32_t run = ClassifyFloat(insn) == FloatKind::kSingleArithmetic ? 1 : 0;
  const uint32_t* p = data + 1;
  uint32_t address = base + 4;
  for (uint32_t n = 0; address < end && n < 24; ++n, ++p, address += 4) {
    ppc_insn next;
    rex::codegen::ppc::Disassemble(p, 4, address, next);
    switch (ClassifyFloat(next)) {
      case FloatKind::kVmx:
        return FloatDemand::kVmx;
      case FloatKind::kFpuOnly:
        return FloatDemand::kFpu;
      case FloatKind::kSingleArithmetic:
        if (++run > 2) {
          return FloatDemand::kFpu;
        }
        break;
      case FloatKind::kBranch:
        return FloatDemand::kNone;
      case FloatKind::kOther:
        break;
    }
  }
  return FloatDemand::kNone;
}

namespace {
struct FloatProfile {
  uint32_t base = 0xFFFFFFFFu;
  uint32_t vmx = 0;
  uint32_t fpu = 0;
  uint32_t convertible = 0;
  uint32_t copies = 0;
  uint32_t copy_stores = 0;
};

bool IsConvertible(const ppc_insn& insn) {
  if (insn.opcode == nullptr) {
    return false;
  }
  switch (insn.opcode->id) {
    case PPC_INST_LFS:
    case PPC_INST_LFSU:
    case PPC_INST_LFSUX:
    case PPC_INST_LFSX:
    case PPC_INST_STFS:
    case PPC_INST_STFSU:
    case PPC_INST_STFSUX:
    case PPC_INST_STFSX:
    case PPC_INST_FRSP:
    case PPC_INST_FCMPU:
    case PPC_INST_FCMPO:
      return true;
    default:
      return false;
  }
}

const FloatProfile& ProfileOf(const BuilderContext& ctx) {
  static thread_local FloatProfile profile;
  if (profile.base == ctx.fn.base()) {
    return profile;
  }
  profile = FloatProfile{};
  profile.base = ctx.fn.base();
  for (const auto& block : ctx.fn.blocks()) {
    const auto* p = reinterpret_cast<const uint32_t*>(ctx.emitCtx.binary.translate(block.base));
    if (p == nullptr) {
      continue;
    }
    for (uint32_t address = block.base; address < block.end(); address += 4, ++p) {
      ppc_insn other;
      rex::codegen::ppc::Disassemble(p, 4, address, other);
      switch (ClassifyFloat(other)) {
        case FloatKind::kVmx:
          ++profile.vmx;
          break;
        case FloatKind::kFpuOnly:
        case FloatKind::kSingleArithmetic:
          ++profile.fpu;
          break;
        default:
          if (IsConvertible(other)) {
            ++profile.convertible;
            if (IsSingleLoad(other)) {
              if (ctx.config().midAsmHooks.find(address) == ctx.config().midAsmHooks.end()) {
                ++profile.copies;
              }
            } else if (FloatCopyLoadOf(ctx, address, p) != 0) {
              ++profile.copies;
              ++profile.copy_stores;
            }
          }
          break;
      }
    }
  }
  return profile;
}
}

bool BuilderContext::function_has_vmx_float() const {
  return ProfileOf(*this).vmx != 0;
}

bool BuilderContext::function_is_copy_only() const {
  const FloatProfile& profile = ProfileOf(*this);
  return profile.fpu == 0 && profile.copy_stores != 0 && profile.convertible == profile.copies;
}

bool BuilderContext::float_copy_pair_pays() const {
  return csrState == CSRState::VMX ||
         (config().fpCopyOnlyFunctions && csrState == CSRState::Unknown && function_is_copy_only());
}

bool BuilderContext::function_is_mode_free() const {
  const FloatProfile& profile = ProfileOf(*this);
  return profile.fpu == 0 && profile.convertible <= 8;
}

bool BuilderContext::conversion_prefers_any_mode() const {
  if (csrState == CSRState::FPU) {
    return false;
  }
  switch (next_float_demand()) {
    case FloatDemand::kVmx:
      return true;
    case FloatDemand::kFpu:
      return false;
    case FloatDemand::kNone:
      break;
  }
  if (csrState == CSRState::VMX) {
    return true;
  }
  return config().fpModeLookaheadPastBranch && (function_has_vmx_float() || function_is_mode_free());
}

bool BuilderContext::compare_any_mode() {
  if (config().fpComparesModeless) {
    if (config().fpModeLookahead) {
      if (conversion_prefers_any_mode()) {
        return true;
      }
    } else if (csrState == CSRState::VMX) {
      return true;
    }
  }
  emit_set_flush_mode(false);
  return false;
}

bool BuilderContext::arithmetic_any_mode() {
  if (config().fpModeLookahead && csrState != CSRState::FPU) {
    const FloatDemand next = next_float_demand();
    if (next == FloatDemand::kVmx || (next == FloatDemand::kNone && csrState == CSRState::VMX)) {
      return true;
    }
  }
  emit_set_flush_mode(false);
  return false;
}

bool BuilderContext::has_mid_asm_hook() const {
  return config().midAsmHooks.find(base) != config().midAsmHooks.end();
}

void BuilderContext::emit_mid_asm_hook() {
  auto midAsmHook = config().midAsmHooks.find(base);
  if (midAsmHook == config().midAsmHooks.end()) {
    return;
  }

  bool returnsBool = midAsmHook->second.returnOnFalse || midAsmHook->second.returnOnTrue ||
                     midAsmHook->second.jumpAddressOnFalse != 0 ||
                     midAsmHook->second.jumpAddressOnTrue != 0;

  print("\t");
  if (returnsBool)
    print("if (");

  print("{}(", midAsmHook->second.name);
  for (auto& reg : midAsmHook->second.registers) {
    if (out.back() != '(')
      out += ", ";

    switch (reg[0]) {
      case 'c':
        if (reg == "ctr")
          out += ctr();
        else
          out += cr(std::atoi(reg.c_str() + 2));
        break;
      case 'x':
        out += xer();
        break;
      case 'r':
        if (reg == "reserved")
          out += reserved();
        else
          out += r(std::atoi(reg.c_str() + 1));
        break;
      case 'f':
        if (reg == "fpscr")
          out += "ctx.fpscr";
        else
          out += f(std::atoi(reg.c_str() + 1));
        break;
      case 'v':
        out += v(std::atoi(reg.c_str() + 1));
        break;
    }
  }

  if (returnsBool) {
    println(")) {{");

    if (midAsmHook->second.returnOnTrue)
      println("\t\treturn;");
    else if (midAsmHook->second.jumpAddressOnTrue != 0)
      println("\t\tgoto loc_{:X};", midAsmHook->second.jumpAddressOnTrue);

    println("\t}}");

    println("\telse {{");

    if (midAsmHook->second.returnOnFalse)
      println("\t\treturn;");
    else if (midAsmHook->second.jumpAddressOnFalse != 0)
      println("\t\tgoto loc_{:X};", midAsmHook->second.jumpAddressOnFalse);

    println("\t}}");
  } else {
    println(");");

    if (midAsmHook->second.ret)
      println("\treturn;");
    else if (midAsmHook->second.jumpAddress != 0)
      println("\tgoto loc_{:X};", midAsmHook->second.jumpAddress);
  }

  static const bool keep_csr = [] {
    const char *v = std::getenv("REXGLUE_CODEGEN_MIDASM_KEEP_CSR");
    return v && v[0] == '1';
  }();
  if (!keep_csr)
    csrState = CSRState::Unknown;
}

void BuilderContext::emit_vec_fp_binary(const char* simd_op) {
  println(
      "\tsimde_mm_store_ps({}.f32, simde_mm_{}_ps(simde_mm_load_ps({}.f32), "
      "simde_mm_load_ps({}.f32)));",
      v(insn.operands[0]), simd_op, v(insn.operands[1]), v(insn.operands[2]));
}

void BuilderContext::emit_vec_fp_unary_expr(std::string_view simd_expr) {
  auto vD = v(insn.operands[0]);
  auto vA = v(insn.operands[1]);

  std::string expr(simd_expr);
  size_t pos;
  while ((pos = expr.find("{vA}")) != std::string::npos) {
    expr.replace(pos, 4, vA);
  }

  println("\tsimde_mm_store_ps({}.f32, {});", vD, expr);
}

void BuilderContext::emit_vec_int_binary(const char* simd_op, const char* element_type) {
  println(
      "\tsimde_mm_store_si128((simde__m128i*){}.{}, "
      "simde_mm_{}(simde_mm_load_si128((simde__m128i*){}.{}), "
      "simde_mm_load_si128((simde__m128i*){}.{})));",
      v(insn.operands[0]), element_type, simd_op, v(insn.operands[1]), element_type,
      v(insn.operands[2]), element_type);
}

void BuilderContext::emit_vec_int_binary_swapped(const char* simd_op, const char* element_type) {
  println(
      "\tsimde_mm_store_si128((simde__m128i*){}.{}, "
      "simde_mm_{}(simde_mm_load_si128((simde__m128i*){}.{}), "
      "simde_mm_load_si128((simde__m128i*){}.{})));",
      v(insn.operands[0]), element_type, simd_op, v(insn.operands[2]), element_type,
      v(insn.operands[1]), element_type);
}

void BuilderContext::emit_vec_var_shift(const char* shift_dir, const char* element_type,
                                        uint32_t mask_value) {
  auto vD = v(insn.operands[0]);
  auto vA = v(insn.operands[1]);
  auto vB = v(insn.operands[2]);
  println("\t{{");
  println("\t\tsimde__m128i a = simde_mm_load_si128((simde__m128i*){}.u8);", vA);
  println("\t\tsimde__m128i b = simde_mm_load_si128((simde__m128i*){}.u8);", vB);
  println("\t\tsimde__m128i shift = simde_mm_and_si128(b, simde_mm_set1_{}(0x{:X}));", element_type,
          mask_value);
  println(
      "\t\tsimde_mm_store_si128((simde__m128i*){}.u8, "
      "rex::ppc::simde_mm_{}_{}"
      "(a, shift));",
      vD, shift_dir, element_type);
  println("\t}}");
}

std::string BuilderContext::d_form_args(std::string& macro, bool mmio) {
  const uint32_t rA = insn.operands[2];
  const int32_t disp = static_cast<int32_t>(insn.operands[1]);
  const bool split = config().dformDispSplit && !mmio && rA != 0 &&
                     (macro.rfind("REX_LOAD_U", 0) == 0 || macro.rfind("REX_STORE_U", 0) == 0);
  if (split) {
    macro.insert(macro.find('_', 4) + 1, "D_");
    return fmt::format("{}.u32, {}", r(rA), disp);
  }
  if (rA != 0)
    return fmt::format("{}.u32 + {}", r(rA), disp);
  return fmt::format("{}", disp);
}

void BuilderContext::emit_load_d_form(const char* load_macro, const char* dest_type,
                                      bool check_mmio) {
  std::string macro = load_macro;
  const bool mmio = check_mmio && mmio_check_d_form();
  if (mmio) {
    if (strncmp(load_macro, "REX_LOAD_", 9) == 0)
      macro = std::string("REX_MM_LOAD_") + (load_macro + 9);
  }
  const std::string args = d_form_args(macro, mmio);
  println("\t{}.{} = {}({});", r(insn.operands[0]), dest_type, macro, args);
}

void BuilderContext::emit_load_x_form(const char* load_macro, const char* dest_type,
                                      bool check_mmio) {
  const char* macro = load_macro;
  static char mm_macro[64];
  if (check_mmio && mmio_check_x_form()) {
    if (strncmp(load_macro, "REX_LOAD_", 9) == 0) {
      snprintf(mm_macro, sizeof(mm_macro), "REX_MM_LOAD_%s", load_macro + 9);
      macro = mm_macro;
    }
  }

  print("\t{}.{} = {}(", r(insn.operands[0]), dest_type, macro);
  if (insn.operands[1] != 0)
    print("{}.u32 + ", r(insn.operands[1]));
  println("{}.u32);", r(insn.operands[2]));
}

void BuilderContext::emit_store_d_form(const char* store_macro, const char* src_type,
                                       bool check_mmio) {
  std::string macro = store_macro;
  const bool mmio = check_mmio && mmio_check_d_form();
  if (mmio) {
    if (strncmp(store_macro, "REX_STORE_", 10) == 0)
      macro = std::string("REX_MM_STORE_") + (store_macro + 10);
  }
  const std::string args = d_form_args(macro, mmio);
  println("\t{}({}, {}.{});", macro, args, r(insn.operands[0]), src_type);
}

void BuilderContext::emit_store_x_form(const char* store_macro, const char* src_type,
                                       bool check_mmio) {
  const char* macro = store_macro;
  static char mm_macro[64];
  if (check_mmio && mmio_check_x_form()) {
    if (strncmp(store_macro, "REX_STORE_", 10) == 0) {
      snprintf(mm_macro, sizeof(mm_macro), "REX_MM_STORE_%s", store_macro + 10);
      macro = mm_macro;
    }
  }

  print("\t{}(", macro);
  if (insn.operands[1] != 0)
    print("{}.u32 + ", r(insn.operands[1]));
  println("{}.u32, {}.{});", r(insn.operands[2]), r(insn.operands[0]), src_type);
}

}
