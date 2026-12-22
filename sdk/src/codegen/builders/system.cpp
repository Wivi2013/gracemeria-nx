/**
 * @file        rexcodegen/builders/system.cpp
 * @brief       PPC system instruction code generation
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "builder_context.h"
#include "helpers.h"
#include "../codegen_flags.h"

namespace rex::codegen {

bool build_nop(BuilderContext& ctx) {
  (void)ctx;
  return true;
}

bool build_attn(BuilderContext& ctx) {
  (void)ctx;
  return true;
}

bool build_sync(BuilderContext& ctx) {
  ctx.println("\tstd::atomic_thread_fence(std::memory_order_seq_cst);");
  return true;
}

bool build_lwsync(BuilderContext& ctx) {
  ctx.println("\tstd::atomic_thread_fence(std::memory_order_acq_rel);");
  return true;
}

bool build_eieio(BuilderContext& ctx) {
  ctx.println("\tstd::atomic_thread_fence(std::memory_order_seq_cst);");
  return true;
}

bool build_db16cyc(BuilderContext& ctx) {
  if (ctx.config().spinHintYield)
    ctx.println("\trex_spin_hint();");
  return true;
}

bool build_cctpl(BuilderContext& ctx) {
  if (ctx.config().spinHintYield)
    ctx.println("\trex_spin_hint();");
  return true;
}

bool build_cctpm(BuilderContext& ctx) {
  (void)ctx;
  return true;
}

bool build_cctph(BuilderContext& ctx) {
  (void)ctx;
  return true;
}

bool build_tdi(BuilderContext& ctx) {
  uint32_t to = (ctx.insn.instruction >> 21) & 0x1F;
  uint32_t ra = (ctx.insn.instruction >> 16) & 0x1F;
  int64_t simm = static_cast<int16_t>(ctx.insn.instruction & 0xFFFF);
  emitTrap(ctx, to, fmt::format("{}.s64", ctx.r(ra)), fmt::format("{}.u64", ctx.r(ra)),
           fmt::format("{}ll", simm), fmt::format("{}ull", static_cast<uint64_t>(simm)));
  return true;
}

bool build_twi(BuilderContext& ctx) {
  uint32_t to = (ctx.insn.instruction >> 21) & 0x1F;
  uint32_t ra = (ctx.insn.instruction >> 16) & 0x1F;
  int32_t simm = static_cast<int16_t>(ctx.insn.instruction & 0xFFFF);

  if (to == 0x1F && ra == 0) {
    uint16_t trap_type = static_cast<uint16_t>(simm);
    ctx.println("\tppc_trap(ctx, base, {});", trap_type);
    return true;
  }

  emitTrap(ctx, to, fmt::format("{}.s32", ctx.r(ra)), fmt::format("{}.u32", ctx.r(ra)),
           fmt::format("{}", simm), fmt::format("{}u", static_cast<uint32_t>(simm)));
  return true;
}

bool build_td(BuilderContext& ctx) {
  uint32_t to = (ctx.insn.instruction >> 21) & 0x1F;
  uint32_t ra = (ctx.insn.instruction >> 16) & 0x1F;
  uint32_t rb = (ctx.insn.instruction >> 11) & 0x1F;
  emitTrap(ctx, to, fmt::format("{}.s64", ctx.r(ra)), fmt::format("{}.u64", ctx.r(ra)),
           fmt::format("{}.s64", ctx.r(rb)), fmt::format("{}.u64", ctx.r(rb)));
  return true;
}

bool build_tw(BuilderContext& ctx) {
  uint32_t to = (ctx.insn.instruction >> 21) & 0x1F;
  uint32_t ra = (ctx.insn.instruction >> 16) & 0x1F;
  uint32_t rb = (ctx.insn.instruction >> 11) & 0x1F;
  emitTrap(ctx, to, fmt::format("{}.s32", ctx.r(ra)), fmt::format("{}.u32", ctx.r(ra)),
           fmt::format("{}.s32", ctx.r(rb)), fmt::format("{}.u32", ctx.r(rb)));
  return true;
}

bool build_dcbf(BuilderContext& ctx) {
  (void)ctx;
  return true;
}

namespace {
void emit_prefetch(BuilderContext& ctx, int write) {
  if (!ctx.config().dcbtPrefetch) {
    return;
  }
  ctx.print("\tREX_PREFETCH(");
  if (ctx.insn.operands[1] != 0)
    ctx.print("{}.u32 + ", ctx.r(ctx.insn.operands[1]));
  ctx.println("{}.u32, {});", ctx.r(ctx.insn.operands[2]), write);
}
}

bool build_dcbt(BuilderContext& ctx) {
  emit_prefetch(ctx, 0);
  return true;
}

bool build_dcbtst(BuilderContext& ctx) {
  emit_prefetch(ctx, 1);
  return true;
}

bool build_dcbz(BuilderContext& ctx) {
  const bool whole = REXCVAR_GET(codegen_dcbz_whole_line);
  ctx.print("\t{} = (", ctx.ea());
  if (ctx.insn.operands[0] != 0)
    ctx.print("{}.u32 + ", ctx.r(ctx.insn.operands[0]));
  ctx.println("{}.u32) & ~{};", ctx.r(ctx.insn.operands[1]), whole ? 127 : 31);
  ctx.println("\tmemset((void*)REX_RAW_ADDR({}), 0, {});", ctx.ea(), whole ? 128 : 32);
  return true;
}

bool build_dcbzl(BuilderContext& ctx) {
  ctx.print("\t{} = (", ctx.ea());
  if (ctx.insn.operands[0] != 0)
    ctx.print("{}.u32 + ", ctx.r(ctx.insn.operands[0]));
  ctx.println("{}.u32) & ~127;", ctx.r(ctx.insn.operands[1]));
  ctx.println("\tmemset((void*)REX_RAW_ADDR({}), 0, 128);", ctx.ea());
  return true;
}

bool build_dcbst(BuilderContext& ctx) {
  (void)ctx;
  return true;
}

bool build_mr(BuilderContext& ctx) {
  ctx.println("\t{}.u64 = {}.u64;", ctx.r(ctx.insn.operands[0]), ctx.r(ctx.insn.operands[1]));
  emitRecordFormCompare(ctx);

  if (ctx.locals.is_mmio_base(ctx.insn.operands[1]))
    ctx.locals.set_mmio_base(ctx.insn.operands[0]);
  else
    ctx.locals.clear_mmio_base(ctx.insn.operands[0]);

  return true;
}

bool build_mcrf(BuilderContext& ctx) {
  ctx.println("\t{0} = {1};", ctx.cr(ctx.insn.operands[0]), ctx.cr(ctx.insn.operands[1]));
  return true;
}

bool build_mfxer(BuilderContext& ctx) {
  ctx.println("\t{}.u64 = ({}.so << 31) | ({}.ov << 30) | ({}.ca << 29);",
              ctx.r(ctx.insn.operands[0]), ctx.xer(), ctx.xer(), ctx.xer());
  return true;
}

bool build_mfctr(BuilderContext& ctx) {
  ctx.println("\t{}.u64 = {}.u64;", ctx.r(ctx.insn.operands[0]), ctx.ctr());
  return true;
}

bool build_mfcr(BuilderContext& ctx) {
  for (size_t i = 0; i < 32; i++) {
    constexpr std::string_view fields[] = {"lt", "gt", "eq", "so"};
    ctx.println("\t{}.u64 {}= {}.{} ? 0x{:X} : 0;", ctx.r(ctx.insn.operands[0]), i == 0 ? "" : "|",
                ctx.cr(i / 4), fields[i % 4], 1u << (31 - i));
  }
  return true;
}

bool build_mfocrf(BuilderContext& ctx) {
  uint32_t fxm = ctx.insn.operands[1];
  uint32_t crField = 0;
  for (uint32_t i = 0; i < 8; i++) {
    if (fxm & (0x80u >> i)) {
      crField = i;
      break;
    }
  }
  uint32_t baseShift = 28 - 4 * crField;
  ctx.println("\t{}.u64 = ({}.lt << {}) | ({}.gt << {}) | ({}.eq << {}) | ({}.so << {});",
              ctx.r(ctx.insn.operands[0]), ctx.cr(crField), baseShift + 3, ctx.cr(crField),
              baseShift + 2, ctx.cr(crField), baseShift + 1, ctx.cr(crField), baseShift);
  return true;
}

bool build_mflr(BuilderContext& ctx) {
  if (!ctx.config().skipLr)
    ctx.println("\t{}.u64 = ctx.lr;", ctx.r(ctx.insn.operands[0]));
  return true;
}

bool build_mfmsr(BuilderContext& ctx) {
  if (!ctx.config().skipMsr) {
    ctx.println("\tstd::atomic_thread_fence(std::memory_order_seq_cst);");
    ctx.println("\t{}.u64 = REX_CHECK_GLOBAL_LOCK();", ctx.r(ctx.insn.operands[0]));
  }
  return true;
}

bool build_mffs(BuilderContext& ctx) {
  if (ctx.config().fpscrMovesExact) {
    ctx.println("\t{}.u64 = 0xFFF8000000000000ull | ctx.fpscr.loadFromHost();", ctx.f(ctx.insn.operands[0]));
    return true;
  }
  ctx.println("\t{}.u64 = ctx.fpscr.loadFromHost();", ctx.f(ctx.insn.operands[0]));
  return true;
}

bool build_mftb(BuilderContext& ctx) {
  ctx.println("\t{}.u64 = REX_QUERY_TIMEBASE();", ctx.r(ctx.insn.operands[0]));
  return true;
}

bool build_mftbu(BuilderContext& ctx) {
  ctx.println("\t{}.u64 = REX_QUERY_TIMEBASE() >> 32;", ctx.r(ctx.insn.operands[0]));
  return true;
}

bool build_mtcr(BuilderContext& ctx) {
  for (size_t i = 0; i < 32; i++) {
    constexpr std::string_view fields[] = {"lt", "gt", "eq", "so"};
    ctx.println("\t{}.{} = ({}.u32 & 0x{:X}) != 0;", ctx.cr(i / 4), fields[i % 4],
                ctx.r(ctx.insn.operands[0]), 1u << (31 - i));
  }
  return true;
}

bool build_mtcrf(BuilderContext& ctx) {
  uint32_t fxm = ctx.insn.operands[0];
  constexpr std::string_view names[] = {"lt", "gt", "eq", "so"};
  for (uint32_t field = 0; field < 8; field++) {
    if (fxm & (0x80u >> field)) {
      uint32_t base_bit = 28 - 4 * field;
      for (int b = 0; b < 4; b++) {
        ctx.println("\t{}.{} = ({}.u32 & 0x{:X}) != 0;", ctx.cr(field), names[b],
                    ctx.r(ctx.insn.operands[1]), 1u << (base_bit + 3 - b));
      }
    }
  }
  return true;
}

bool build_mtctr(BuilderContext& ctx) {
  ctx.println("\t{}.u64 = {}.u64;", ctx.ctr(), ctx.r(ctx.insn.operands[0]));
  return true;
}

bool build_mtlr(BuilderContext& ctx) {
  if (!ctx.config().skipLr)
    ctx.println("\tctx.lr = {}.u64;", ctx.r(ctx.insn.operands[0]));
  return true;
}

bool build_mtmsrd(BuilderContext& ctx) {
  if (!ctx.config().skipMsr) {
    ctx.println("\tstd::atomic_thread_fence(std::memory_order_seq_cst);");
    ctx.println("\tctx.msr = ({}.u32 & 0x8020) | (ctx.msr & ~0x8020);",
                ctx.r(ctx.insn.operands[0]));
    uint32_t src_reg = ctx.insn.operands[0];
    if (src_reg == 13) {
      ctx.println("\tREX_ENTER_GLOBAL_LOCK();");
    } else {
      ctx.println("\tREX_LEAVE_GLOBAL_LOCK();");
    }
  }
  return true;
}

bool build_mtfsf(BuilderContext& ctx) {
  uint32_t fm = ctx.insn.operands[0];
  uint32_t mask = 0;
  for (int j = 0; j < 8; j++) {
    if (fm & (1 << (7 - j))) {
      mask |= ctx.config().fpscrMovesExact ? (0xFu << (4 * (7 - j))) : (0xFu << (4 * j));
    }
  }
  if (mask == 0xFFFFFFFF) {
    ctx.println("\tctx.fpscr.storeFromGuest({}.u32);", ctx.f(ctx.insn.operands[1]));
  } else {
    ctx.println(
        "\tctx.fpscr.storeFromGuest((ctx.fpscr.loadFromHost() & 0x{:08X}) | ({}.u32 & 0x{:08X}));",
        ~mask, ctx.f(ctx.insn.operands[1]), mask);
  }
  return true;
}

namespace extra_insn {

bool build_mtfsfi(BuilderContext& ctx) {
  const uint32_t field = ctx.insn.operands[0] & 7;
  const uint32_t shift = 28 - 4 * field;
  ctx.println("\tctx.fpscr.storeFromGuest((ctx.fpscr.loadFromHost() & 0x{:08X}) | 0x{:08X});", ~(0xFu << shift),
              (ctx.insn.operands[1] & 0xF) << shift);
  return true;
}

bool build_mtfsb0(BuilderContext& ctx) {
  ctx.println("\tctx.fpscr.storeFromGuest(ctx.fpscr.loadFromHost() & 0x{:08X});",
              ~(0x80000000u >> (ctx.insn.operands[0] & 31)));
  return true;
}

bool build_mtfsb1(BuilderContext& ctx) {
  ctx.println("\tctx.fpscr.storeFromGuest(ctx.fpscr.loadFromHost() | 0x{:08X});",
              0x80000000u >> (ctx.insn.operands[0] & 31));
  return true;
}

bool build_mcrfs(BuilderContext& ctx) {
  ctx.println("\t{}.set_raw((ctx.fpscr.loadFromHost() >> {}) & 0xF);", ctx.cr(ctx.insn.operands[0]),
              28 - 4 * (ctx.insn.operands[1] & 7));
  return true;
}

}

bool build_mtxer(BuilderContext& ctx) {
  ctx.println("\t{}.so = ({}.u64 & 0x80000000) != 0;", ctx.xer(), ctx.r(ctx.insn.operands[0]));
  ctx.println("\t{}.ov = ({}.u64 & 0x40000000) != 0;", ctx.xer(), ctx.r(ctx.insn.operands[0]));
  ctx.println("\t{}.ca = ({}.u64 & 0x20000000) != 0;", ctx.xer(), ctx.r(ctx.insn.operands[0]));
  return true;
}

bool build_clrldi(BuilderContext& ctx) {
  ctx.println("\t{}.u64 = {}.u64 & 0x{:X};", ctx.r(ctx.insn.operands[0]),
              ctx.r(ctx.insn.operands[1]), (1ull << (64 - ctx.insn.operands[2])) - 1);
  emitRecordFormCompare(ctx);
  return true;
}

}
