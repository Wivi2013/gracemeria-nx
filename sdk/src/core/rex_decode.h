#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <switch.h>

typedef enum {
    REX_ACC_LOAD,
    REX_ACC_STORE,
} RexAccessKind;

typedef struct {
    RexAccessKind kind;
    uint8_t  bytes;
    uint8_t  rt;
    uint8_t  rt2;
    uint8_t  rn;
    bool     is_simd;
    bool     sign_extend;
    bool     extend_to_64;
    int64_t  writeback;
    uint64_t address;
} RexAccess;

static inline uint64_t RexGprRead(const ThreadExceptionDump* ctx, unsigned r) {
    if (r < 29) return ctx->cpu_gprs[r].x;
    if (r == 29) return ctx->fp.x;
    if (r == 30) return ctx->lr.x;
    return 0;
}

static inline uint64_t RexGprReadSp(const ThreadExceptionDump* ctx, unsigned r) {
    return r == 31 ? ctx->sp.x : RexGprRead(ctx, r);
}

static inline void RexGprWrite(ThreadExceptionDump* ctx, unsigned r, uint64_t v) {
    if (r < 29) ctx->cpu_gprs[r].x = v;
    else if (r == 29) ctx->fp.x = v;
    else if (r == 30) ctx->lr.x = v;
}

static inline void RexGprWriteSp(ThreadExceptionDump* ctx, unsigned r, uint64_t v) {
    if (r == 31) ctx->sp.x = v;
    else RexGprWrite(ctx, r, v);
}

static inline int64_t RexSignExtend(uint64_t v, unsigned bits) {
    const uint64_t m = 1ull << (bits - 1);
    return (int64_t)((v ^ m) - m);
}

static inline uint64_t RexExtendIndex(uint64_t rm, unsigned option, unsigned shift) {
    uint64_t v;
    switch (option) {
        case 2: v = (uint32_t)rm; break;
        case 6: v = (uint64_t)(int64_t)(int32_t)(uint32_t)rm; break;
        case 3:
        case 7:
        default: v = rm; break;
    }
    return v << shift;
}

static inline bool RexDecodeAccess(const ThreadExceptionDump* ctx, uint32_t insn,
                                   RexAccess* out) {
    out->rt2 = 0xFF;
    out->writeback = 0;
    out->sign_extend = false;
    out->extend_to_64 = false;
    out->is_simd = false;

    const unsigned rt = insn & 0x1F;
    const unsigned rn = (insn >> 5) & 0x1F;
    out->rt = (uint8_t)rt;
    out->rn = (uint8_t)rn;

    const uint64_t base = RexGprReadSp(ctx, rn);

    if ((insn & 0x3A000000u) == 0x28000000u) {
        const unsigned opc = (insn >> 30) & 0x3;
        const unsigned v   = (insn >> 26) & 0x1;
        const unsigned idx = (insn >> 23) & 0x3;
        const unsigned L   = (insn >> 22) & 0x1;
        const unsigned rt2 = (insn >> 10) & 0x1F;
        const int64_t imm7 = RexSignExtend((insn >> 15) & 0x7F, 7);

        if (idx == 0) return false;

        unsigned bytes;
        if (v) {
            if (opc > 2) return false;
            bytes = 4u << opc;
        } else {
            if (opc == 0) bytes = 4;
            else if (opc == 2) bytes = 8;
            else if (opc == 1 && L) { bytes = 4; out->sign_extend = true; out->extend_to_64 = true; }
            else return false;
        }

        const int64_t offset = imm7 * (int64_t)bytes;
        out->kind    = L ? REX_ACC_LOAD : REX_ACC_STORE;
        out->bytes   = (uint8_t)bytes;
        out->rt2     = (uint8_t)rt2;
        out->is_simd = v != 0;
        out->address = base + (idx == 1 ? 0 : offset);
        out->writeback = (idx == 1 || idx == 3) ? offset : 0;
        return true;
    }

    if ((insn & 0x3A000000u) == 0x38000000u) {
        const unsigned size = (insn >> 30) & 0x3;
        const unsigned v    = (insn >> 26) & 0x1;
        const unsigned opc  = (insn >> 22) & 0x3;

        unsigned bytes;
        if (v) {
            const unsigned sz = size | ((opc & 2) << 1);
            if (sz > 4) return false;
            bytes = 1u << sz;
        } else {
            bytes = 1u << size;
        }

        bool is_load;
        if (v) {
            is_load = (opc & 1) != 0;
        } else {
            switch (opc) {
                case 0: is_load = false; break;
                case 1: is_load = true;  break;
                case 2:
                case 3:
                    if (size == 3) return false;
                    is_load = true;
                    out->sign_extend = true;
                    out->extend_to_64 = (opc == 2);
                    break;
                default: return false;
            }
        }

        out->kind    = is_load ? REX_ACC_LOAD : REX_ACC_STORE;
        out->bytes   = (uint8_t)bytes;
        out->is_simd = v != 0;

        if ((insn & 0x01000000u) != 0) {
            const uint64_t imm12 = (insn >> 10) & 0xFFF;
            unsigned shift = size;
            if (v && (opc & 2)) shift = 4;
            out->address = base + (imm12 << shift);
            return true;
        }

        const unsigned mode = (insn >> 10) & 0x3;
        if (mode == 2) {
            const unsigned rm     = (insn >> 16) & 0x1F;
            const unsigned option = (insn >> 13) & 0x7;
            const unsigned S      = (insn >> 12) & 0x1;
            unsigned shift = 0;
            if (S) {
                shift = size;
                if (v && (opc & 2)) shift = 4;
            }
            out->address = base + RexExtendIndex(RexGprRead(ctx, rm), option, shift);
            return true;
        }

        const int64_t imm9 = RexSignExtend((insn >> 12) & 0x1FF, 9);
        if (mode == 0) {
            out->address = base + imm9;
            return true;
        }
        if (mode == 1) {
            out->address = base;
            out->writeback = imm9;
            return true;
        }
        if (mode == 3) {
            out->address = base + imm9;
            out->writeback = imm9;
            return true;
        }
        return false;
    }

    return false;
}

static inline void RexEmulateAccess(ThreadExceptionDump* ctx, const RexAccess* acc,
                                    void* shadow) {
    uint8_t* p = (uint8_t*)shadow;

    if (acc->kind == REX_ACC_LOAD) {
        if (acc->is_simd) {
            uint8_t* dst = (uint8_t*)&ctx->fpu_gprs[acc->rt];
            memset(dst, 0, 16);
            memcpy(dst, p, acc->bytes);
            if (acc->rt2 != 0xFF) {
                uint8_t* d2 = (uint8_t*)&ctx->fpu_gprs[acc->rt2];
                memset(d2, 0, 16);
                memcpy(d2, p + acc->bytes, acc->bytes);
            }
        } else {
            uint64_t v = 0;
            memcpy(&v, p, acc->bytes);
            if (acc->sign_extend) {
                v = (uint64_t)RexSignExtend(v, acc->bytes * 8);
                if (!acc->extend_to_64) v = (uint32_t)v;
            } else if (acc->bytes < 8) {
                v &= (acc->bytes == 4) ? 0xFFFFFFFFull : ((1ull << (acc->bytes * 8)) - 1);
            }
            RexGprWrite(ctx, acc->rt, v);

            if (acc->rt2 != 0xFF) {
                uint64_t v2 = 0;
                memcpy(&v2, p + acc->bytes, acc->bytes);
                if (acc->sign_extend) v2 = (uint64_t)RexSignExtend(v2, acc->bytes * 8);
                else if (acc->bytes == 4) v2 &= 0xFFFFFFFFull;
                RexGprWrite(ctx, acc->rt2, v2);
            }
        }
    } else {
        if (acc->is_simd) {
            memcpy(p, &ctx->fpu_gprs[acc->rt], acc->bytes);
            if (acc->rt2 != 0xFF)
                memcpy(p + acc->bytes, &ctx->fpu_gprs[acc->rt2], acc->bytes);
        } else {
            const uint64_t v = RexGprRead(ctx, acc->rt);
            memcpy(p, &v, acc->bytes);
            if (acc->rt2 != 0xFF) {
                const uint64_t v2 = RexGprRead(ctx, acc->rt2);
                memcpy(p + acc->bytes, &v2, acc->bytes);
            }
        }
    }

    if (acc->writeback)
        RexGprWriteSp(ctx, acc->rn, RexGprReadSp(ctx, acc->rn) + acc->writeback);
}
