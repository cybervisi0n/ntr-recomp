#include "ntr_runtime.h"

#include <stdbool.h>

static bool transfer(NtrState *s, uint32_t word, unsigned rn, unsigned rd, uint32_t offset,
                     unsigned width, bool sign)
{
    const bool pre = word & (1u << 24);
    const bool writeback = !pre || (word & (1u << 21));
    const bool load = word & (1u << 20);
    if ((writeback && (rn == 15 || (load && rn == rd))) || (!pre && (word & (1u << 21))))
        return false;
    const uint32_t base = s->r[rn];
    const uint32_t adjusted = word & (1u << 23) ? base + offset : base - offset;
    const uint32_t addr = pre ? adjusted : base;
    if (load) {
        const uint32_t value = ntr_load(s, addr, width, sign);
        if (rd == 15)
            ntr_jump(s, value, -1);
        else
            s->r[rd] = value;
    } else {
        ntr_store(s, addr, width, s->r[rd] + (rd == 15 ? 4u : 0u));
    }
    if (writeback)
        s->r[rn] = adjusted;
    return true;
}

static bool alu(NtrState *s, uint32_t word, unsigned rn, unsigned rd, unsigned rm)
{
    const unsigned op = (word >> 21) & 15;
    const bool flags = word & (1u << 20);
    const bool compare = op >= 8 && op <= 11;
    if (compare && !flags)
        return false;
    uint32_t left = s->r[rn], right;
    if (word & (1u << 25)) {
        const unsigned shift = ((word >> 8) & 15) * 2;
        const uint32_t value = word & 255u;
        right = shift ? (value >> shift) | (value << (32 - shift)) : value;
        if (flags)
            s->shifter_carry = shift ? right >> 31 : s->c;
    } else {
        const bool by_reg = word & 0x10;
        const unsigned rs = (word >> 8) & 15;
        if (by_reg && ((word & 0x80) || rs == 15))
            return false;
        const unsigned amount = by_reg ? s->r[rs] & 255u : (word >> 7) & 31;
        const uint32_t value = s->r[rm] + (by_reg && rm == 15 ? 4u : 0u);
        if (by_reg && rn == 15)
            left += 4;
        right = ntr_shift(s, value, (word >> 5) & 3, amount, by_reg, flags);
    }
    ntr_alu(s, op, rd, left, right, flags, 0);
    return true;
}

static uint32_t branch_offset(uint32_t word)
{
    return (((word & 0xffffffu) ^ 0x800000u) - 0x800000u) * 4u;
}

static bool execute(NtrState *s, uint32_t word)
{
    const uint32_t pc = s->pc;
    const unsigned cond = word >> 28;
    if ((word & 0xfe000000u) == 0xfa000000u) {
        s->r[14] = pc + 4;
        ntr_jump(s, pc + 8 + branch_offset(word) + ((word >> 23) & 2), 1);
        return true;
    }
    if (cond == 15)
        return false;
    if (cond != 14 && !ntr_condition(s, cond))
        return true;

    const unsigned rd = (word >> 12) & 15, rn = (word >> 16) & 15, rm = word & 15;
    if ((word & 0x0fbf0fff) == 0x010f0000) {
        if (rd == 15)
            return false;
        s->r[rd] = ntr_mrs(s, (word >> 22) & 1);
        return true;
    }
    if ((word & 0x0fb0fff0) == 0x0120f000 || (word & 0x0fb0f000) == 0x0320f000) {
        const bool immediate = word & (1u << 25);
        if (!immediate && rm == 15)
            return false;
        const unsigned shift = ((word >> 8) & 15) * 2;
        const uint32_t value = word & 255;
        const uint32_t operand = immediate
            ? (shift ? (value >> shift) | (value << (32 - shift)) : value) : s->r[rm];
        ntr_msr(s, operand, rn, (word >> 22) & 1);
        return true;
    }
    if ((word & 0x0f000000u) == 0x0f000000u) {
        const unsigned service = (word >> 16) & 255u;
        return ntr_bios_svc(s, service ? service : word & 255u);
    }
    if ((word & 0x0fff0fff) == 0x0e070f90) {
        ntr_halt(s);
        return true;
    }
    if ((word & 0x0fe00f10u) == 0x0e000f10u)
        return ntr_cp15_transfer(s, word);
    const uint32_t exchange = word & 0x0ffffff0;
    if (exchange == 0x012fff10 || exchange == 0x012fff30) {
        if (rm == 15)
            return false;
        const uint32_t target = s->r[rm];
        if (word & 0x20)
            s->r[14] = pc + 4;
        ntr_jump(s, target, -1);
        return true;
    }
    if ((word & 0x0e000000) == 0x0a000000) {
        if (word & (1u << 24))
            s->r[14] = pc + 4;
        ntr_jump(s, pc + 8 + branch_offset(word), 0);
        return true;
    }
    if ((word & 0x0fff0ff0) == 0x016f0f10) {
        if (rd == 15 || rm == 15)
            return false;
        s->r[rd] = ntr_clz(s->r[rm]);
        return true;
    }
    if ((word & 0x0ff00090) == 0x01000080) { /* SMLAxy */
        const unsigned rs = (word >> 8) & 15;
        if (rn == 15 || rm == 15 || rs == 15 || rd == 15)
            return false;
        s->r[rn] = ntr_smla_halfwords(s, s->r[rm], s->r[rs], (word >> 5) & 3, s->r[rd]);
        return true;
    }
    if ((word & 0x0ff0f090) == 0x01600080) { /* SMULxy */
        const unsigned rs = (word >> 8) & 15;
        if (rn == 15 || rm == 15 || rs == 15)
            return false;
        s->r[rn] = ntr_smul_halfwords(s->r[rm], s->r[rs], (word >> 5) & 3);
        return true;
    }
    if ((word & 0x0f8000f0) == 0x00800090) {
        const unsigned rs = (word >> 8) & 15;
        if (rd == 15 || rn == 15 || rs == 15 || rm == 15 || rd == rn)
            return false;
        ntr_mull(s, rd, rn, s->r[rm], s->r[rs], (word >> 20) & 7);
        return true;
    }
    if ((word & 0x0fc000f0) == 0x00000090) {
        const unsigned rs = (word >> 8) & 15;
        const bool accumulate = word & (1u << 21);
        if (rn == 15 || rs == 15 || rm == 15 || (accumulate && rd == 15))
            return false;
        ntr_mul(s, rn, s->r[rm], s->r[rs], accumulate ? s->r[rd] : 0, (word >> 20) & 1);
        return true;
    }
    if ((word & 0x0fb00ff0) == 0x01000090) {
        if (rd == 15 || rn == 15 || rm == 15)
            return false;
        const unsigned width = word & (1u << 22) ? 1 : 4;
        const uint32_t addr = s->r[rn];
        const uint32_t value = ntr_load(s, addr, width, 0);
        ntr_store(s, addr, width, s->r[rm]);
        s->r[rd] = value;
        return true;
    }
    if ((word & 0x0e000000) == 0x08000000) {
        const unsigned flags = (word >> 20) & 31, mask = word & 0xffff;
        const bool user_load = (flags & 5) == 5 && !(mask & 0x8000);
        if (!mask || rn == 15 || (!user_load && (flags & 2) && (mask & (1u << rn))))
            return false;
        ntr_multiple(s, rn, mask, flags);
        return true;
    }
    if ((word & 0x0c000000) == 0x04000000) {
        const unsigned width = word & (1u << 22) ? 1 : 4;
        uint32_t offset = word & 0xfff;
        if (word & (1u << 25)) {
            if ((word & 0x10) || rm == 15)
                return false;
            offset = ntr_shift(s, s->r[rm], (word >> 5) & 3, (word >> 7) & 31, 0, 0);
        }
        return (rd != 15 || width == 4) && transfer(s, word, rn, rd, offset, width, false);
    }
    if ((word & 0x0e000090) == 0x00000090) {
        const unsigned kind = (word >> 5) & 3;
        const bool load = word & (1u << 20);
        if (!kind || (!load && kind != 1) || rd == 15)
            return false;
        uint32_t offset;
        if (word & (1u << 22)) {
            offset = ((word >> 4) & 0xf0) | rm;
        } else {
            if ((word & 0xf00) || rm == 15)
                return false;
            offset = s->r[rm];
        }
        return transfer(s, word, rn, rd, offset, kind == 2 ? 1 : 2, kind != 1);
    }
    if ((word & 0x0c000000) == 0)
        return alu(s, word, rn, rd, rm);
    return false;
}

static void step(NtrState *s, uint32_t word)
{
    s->next = s->pc + 4;
    s->r[15] = s->pc + 8;
    if (!execute(s, word))
        ntr_fault(s, "unsupported live ARM instruction", s->pc);
    s->pc = s->next;
}

static void thumb_transfer(NtrState *s, bool load, unsigned rd, uint32_t addr,
                           unsigned width, bool sign)
{
    if (load)
        s->r[rd] = ntr_load(s, addr, width, sign);
    else
        ntr_store(s, addr, width, s->r[rd]);
}

static bool thumb_execute(NtrState *s, unsigned half, uint32_t end)
{
    const uint32_t pc = s->pc & ~1u;
    const unsigned rd = half & 7, rs = (half >> 3) & 7, rn = (half >> 6) & 7;
    const unsigned imm8 = half & 255, dst = (half >> 8) & 7;
    s->shifter_carry = s->c;
    if ((half >> 8) == 0xdf)
        return ntr_bios_svc(s, imm8);
    if ((half & 0xf800) == 0xf000 && end - pc >= 4) {
        const unsigned next = ntr_load(s, pc + 2, 2, 0);
        const unsigned kind = next & 0xf800;
        if (kind != 0xf800 && kind != 0xe800)
            return false;
        const uint32_t high = ((half & 0x7ffu) ^ 0x400u) - 0x400u;
        const uint32_t target = pc + 4 + high * 4096u + (next & 0x7ffu) * 2u;
        s->r[14] = (pc + 4) | 1u;
        ntr_jump(s, target, kind == 0xf800);
    } else if ((half & 0xf000) == 0xd000) {
        const unsigned cond = (half >> 8) & 15;
        if (cond >= 14)
            return false;
        if (ntr_condition(s, cond))
            ntr_jump(s, pc + 4 + ((imm8 ^ 0x80u) - 0x80u) * 2u, 1);
    } else if ((half & 0xf800) == 0xe000) {
        const uint32_t displacement = ((half & 0x7ffu) ^ 0x400u) - 0x400u;
        ntr_jump(s, pc + 4 + displacement * 2u, 1);
    } else if ((half & 0xf800) == 0x1800) {
        ntr_alu(s, half & 0x200 ? 2 : 4, rd, s->r[rs],
                half & 0x400 ? rn : s->r[rn], 1, 1);
    } else if ((half & 0xe000) == 0) {
        const uint32_t result = ntr_shift(s, s->r[rs], (half >> 11) & 3, (half >> 6) & 31, 0, 1);
        ntr_alu(s, 13, rd, 0, result, 1, 1);
    } else if ((half & 0xe000) == 0x2000) {
        static const unsigned ops[] = {13, 10, 4, 2};
        ntr_alu(s, ops[(half >> 11) & 3], dst, s->r[dst], imm8, 1, 1);
    } else if ((half & 0xfc00) == 0x4000) {
        static const unsigned ops[] = {0, 1, 0, 0, 0, 5, 6, 0, 8, 2, 10, 11, 12, 0, 14, 15};
        const unsigned kind = (half >> 6) & 15;
        if (kind == 2 || kind == 3 || kind == 4 || kind == 7) {
            const uint32_t result = ntr_shift(s, s->r[rd], kind == 7 ? 3 : kind - 2,
                                              s->r[rs] & 255u, 1, 1);
            ntr_alu(s, 13, rd, 0, result, 1, 1);
        } else if (kind == 13) {
            ntr_mul(s, rd, s->r[rd], s->r[rs], 0, 1);
        } else {
            ntr_alu(s, ops[kind], rd, kind == 9 ? 0 : s->r[rd], s->r[rs], 1, 1);
        }
    } else if ((half & 0xfc00) == 0x4400) {
        static const unsigned ops[] = {4, 10, 13};
        const unsigned target_reg = rd | ((half >> 4) & 8);
        const unsigned src = (half >> 3) & 15, kind = (half >> 8) & 3;
        if (kind == 3) {
            if (rd || src == 15)
                return false;
            const uint32_t target = s->r[src];
            if (half & 128)
                s->r[14] = (pc + 2) | 1u;
            ntr_jump(s, target, -1);
        } else {
            ntr_alu(s, ops[kind], target_reg, s->r[target_reg], s->r[src], kind == 1, 1);
        }
    } else if ((half & 0xf800) == 0x4800) {
        s->r[dst] = ntr_load(s, ((pc + 4) & ~3u) + imm8 * 4, 4, 0);
    } else if ((half & 0xf000) == 0x5000) {
        static const unsigned widths[] = {4, 2, 1, 1, 4, 2, 1, 2};
        const unsigned kind = (half >> 9) & 7;
        thumb_transfer(s, kind >= 3, rd, s->r[rs] + s->r[rn], widths[kind], kind == 3 || kind == 7);
    } else if ((half & 0xe000) == 0x6000 || (half & 0xf000) == 0x8000) {
        const unsigned width = (half & 0xf000) == 0x8000 ? 2 : (half & 0x1000 ? 1 : 4);
        thumb_transfer(s, half & 0x800, rd, s->r[rs] + ((half >> 6) & 31u) * width, width, false);
    } else if ((half & 0xf000) == 0x9000) {
        thumb_transfer(s, half & 0x800, dst, s->r[13] + imm8 * 4, 4, false);
    } else if ((half & 0xf000) == 0xa000) {
        s->r[dst] = (half & 0x800 ? s->r[13] : (pc + 4) & ~3u) + imm8 * 4;
    } else if ((half & 0xff00) == 0xb000) {
        const unsigned amount = (half & 127) * 4;
        s->r[13] += half & 128 ? -amount : amount;
    } else if ((half & 0xf600) == 0xb400) {
        const bool pop = half & 0x800;
        const unsigned mask = imm8 | (half & 0x100 ? 1u << (pop ? 15 : 14) : 0);
        if (!mask)
            return false;
        ntr_multiple(s, 13, mask, pop ? 11 : 18);
    } else if ((half & 0xf000) == 0xc000) {
        const bool load = half & 0x800;
        const unsigned reg_mask = 1u << dst;
        if (!imm8 || (!load && (imm8 & reg_mask) && (imm8 & (reg_mask - 1))))
            return false;
        const bool writeback = !(load && (imm8 & reg_mask));
        ntr_multiple(s, dst, imm8, 8 + 2 * writeback + load);
    } else {
        return false;
    }
    return true;
}

unsigned ntr_arm_guard(NtrState *s, uint32_t expected)
{
    const uint32_t actual = ntr_load(s, s->pc, 4, 0);
    if (actual == expected)
        return 0;
    step(s, actual);
    return 1;
}

void ntr_thumb_guard(NtrState *s, uint32_t expected, unsigned size)
{
    const uint32_t addr = s->pc & ~UINT32_C(1);
    uint32_t actual = ntr_load(s, addr, 2, 0);
    if (size == 4)
        actual |= ntr_load(s, addr + 2, 2, 0) << 16;
    if (actual != expected)
        ntr_fault(s, "modified Thumb instruction", s->pc);
}

void ntr_untranslated(NtrState *s, uint32_t base, uint32_t size)
{
    const uint32_t pc = s->pc & ~1u;
    if ((s->pc & 1) && pc >= base && (uint64_t)(pc - base) + 2 <= size) {
        const uint16_t instruction = (uint16_t)ntr_load(s, pc, 2, 0);
        s->r[15] = pc + 4;
        s->next = s->pc + 2;
        if (!thumb_execute(s, instruction, base + size))
            ntr_fault(s, "unsupported live Thumb instruction", instruction);
        s->pc = s->next;
        return;
    }
    if (!(s->pc & 3) && s->pc >= base && (uint64_t)(s->pc - base) + 4 <= size) {
        step(s, ntr_load(s, s->pc, 4, 0));
        return;
    }
    ntr_fault(s, "untranslated target", s->pc);
}
