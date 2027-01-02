#include "recomp.hpp"

#include <array>
#include <format>
#include <utility>

namespace ntr {
namespace {
int sign(unsigned value, unsigned width)
{
    const int bit = 1 << (width - 1);
    return (int(value) ^ bit) - bit;
}
std::string reg(unsigned index) { return std::format("s->r[{}]", index); }
std::string literal(uint32_t value) { return address(value) + "u"; }
std::string jump(std::string_view value, int mode = -1)
{
    return std::format("ntr_jump(s, {}, {});", value, mode);
}
Instruction branch(unsigned size, uint32_t target, unsigned cond = 14,
                   std::optional<uint32_t> link = {})
{
    Instruction inst{size, {}, target, link.has_value() || cond != 14, cond};
    if (link)
        inst.code.push_back("s->r[14] = " + literal(*link) + ";");
    return inst;
}
std::string alu(unsigned op, unsigned dst, std::string_view left, std::string_view right,
                bool flags, bool thumb = false)
{
    if (!flags && dst != 15) {
        const auto expression = [&]() -> std::string {
            switch (op) {
            case 0: return std::format("({}) & ({})", left, right);
            case 1: return std::format("({}) ^ ({})", left, right);
            case 2: return std::format("({}) - ({})", left, right);
            case 3: return std::format("({}) - ({})", right, left);
            case 4: return std::format("({}) + ({})", left, right);
            case 5: return std::format("({}) + ({}) + s->c", left, right);
            case 6: return std::format("({}) - ({}) - (1u - s->c)", left, right);
            case 7: return std::format("({}) - ({}) - (1u - s->c)", right, left);
            case 12: return std::format("({}) | ({})", left, right);
            case 13: return std::string(right);
            case 14: return std::format("({}) & ~({})", left, right);
            case 15: return std::format("~({})", right);
            default: return {};
            }
        }();
        if (!expression.empty())
            return reg(dst) + " = " + expression + ";";
    }
    return std::format("ntr_alu(s, {}, {}, {}, {}, {}, {});", op, dst, left, right,
                       unsigned(flags), unsigned(thumb));
}
std::string transfer(bool load, unsigned width, bool signed_load, unsigned rd,
                     std::string_view addr, bool thumb = false)
{
    if (load) {
        const auto value = std::format("ntr_load(s, {}, {}, {})", addr, width, unsigned(signed_load));
        return rd == 15 ? jump(value, thumb ? 1 : -1) : reg(rd) + " = " + value + ";";
    }
    return std::format("ntr_store(s, {}, {}, {});", addr, width,
                       rd == 15 ? "s->r[15] + 4u" : reg(rd));
}

std::optional<Instruction> arm_memory(uint32_t word, unsigned rn, unsigned rd, bool load,
                                     unsigned width, bool signed_load, std::string_view offset)
{
    const unsigned cond = word >> 28;
    const bool pre = word & (1u << 24);
    const bool update = !pre || (word & (1u << 21));
    if (update && (rn == 15 || (load && rn == rd)))
        return {};
    if (!pre && (word & (1u << 21)))  // Unprivileged transfer
        return {};
    const auto direction = word & (1u << 23) ? '+' : '-';
    Instruction inst{4, {std::format("uint32_t adjusted = {} {} {};", reg(rn), direction, offset),
                         transfer(load, width, signed_load, rd, pre ? "adjusted" : reg(rn))},
                     {}, !load || rd != 15 || cond != 14, cond, load && rd == 15};
    if (update)
        inst.code.push_back(reg(rn) + " = adjusted;");
    return inst;
}
}

std::optional<Instruction> lift_arm(uint32_t pc, uint32_t word)
{
    const unsigned cond = word >> 28;
    if ((word & 0xfe000000) == 0xfa000000) {
        const auto target = pc + 8 + sign(word & 0xffffff, 24) * 4 + ((word >> 23) & 2);
        return branch(4, target | 1, 14, pc + 4);
    }
    if (cond == 15)
        return {};
    const auto ins = [&](std::vector<std::string> code, bool indirect = false, bool link = false) {
        return Instruction{4, std::move(code), {}, !indirect || link || cond != 14, cond, indirect};
    };
    const unsigned rd = (word >> 12) & 15, rn = (word >> 16) & 15, rm = word & 15;
    if ((word & 0x0fbf0fff) == 0x010f0000) {
        if (rd == 15)
            return {};
        return ins({std::format("{} = ntr_mrs(s, {});", reg(rd), (word >> 22) & 1)});
    }
    if ((word & 0x0fb0fff0) == 0x0120f000 || (word & 0x0fb0f000) == 0x0320f000) {
        const bool immediate = word & (1u << 25);
        if (!immediate && rm == 15)
            return {};
        const unsigned shift = ((word >> 8) & 15) * 2;
        const uint32_t value = word & 255;
        const auto operand = immediate
            ? literal(shift ? (value >> shift) | (value << (32 - shift)) : value) : reg(rm);
        return ins({std::format("ntr_msr(s, {}, {}, {});", operand, rn, (word >> 22) & 1)});
    }
    if ((word & 0x0f000000u) == 0x0f000000u) {
        const unsigned service = (word >> 16) & 255u;
        const unsigned number = service ? service : word & 255u;
        if (number == 3 || number == 4 || number == 5 || number == 6 ||
            number == 0x0b || number == 0x0c || number == 0x14)
            return ins({std::format("ntr_bios_svc(s, {});", number)});
    }
    if ((word & 0x0fff0fff) == 0x0e070f90)
        return ins({"ntr_halt(s);"});
    const auto cp15_operation = word & 0x0fff0fffu;
    const auto cp15_register = word & 0x0fef0fffu;
    if (rd != 15 && (cp15_register == 0x0e010f10u ||
                     (cp15_register & ~0x20u) == 0x0e020f10u ||
                     cp15_register == 0x0e030f10u ||
                     (word & 0x0fef0f9fu) == 0x0e050f10u ||
                     (word & 0x0fef0ff8u) == 0x0e060f10u ||
                     (cp15_register & ~0x20u) == 0x0e090f11u ||
                     cp15_operation == 0x0e070f15u || cp15_operation == 0x0e070f16u ||
                     cp15_operation == 0x0e070f35u ||
                     cp15_operation == 0x0e070f17u || cp15_operation == 0x0e070f9au ||
                     cp15_operation == 0x0e070f3eu || cp15_operation == 0x0e070f1eu))
        return ins({std::format("if (!ntr_cp15_transfer(s, {})) "
                                "ntr_fault(s, \"unsupported CP15 transfer\", {});",
                                literal(word), literal(word))});
    const auto exchange = word & 0x0ffffff0;
    if (exchange == 0x012fff10 || exchange == 0x012fff30) {
        if (rm == 15)
            return {};
        if (word & 0x20)
            return ins({"uint32_t target = " + reg(rm) + ";",
                        "s->r[14] = " + literal(pc + 4) + ";", jump("target")}, true, true);
        return ins({jump(reg(rm))}, true);
    }
    if ((word & 0x0e000000) == 0x0a000000) {
        const auto target = pc + 8 + sign(word & 0xffffff, 24) * 4;
        return branch(4, target, cond, (word & (1u << 24)) ? std::optional(pc + 4) : std::nullopt);
    }
    if ((word & 0x0fff0ff0) == 0x016f0f10) {
        if (rd == 15 || rm == 15)
            return {};
        return ins({std::format("{} = ntr_clz({});", reg(rd), reg(rm))});
    }
    if ((word & 0x0ff00090) == 0x01000080) { // SMLAxy
        const unsigned rs = (word >> 8) & 15;
        if (rn == 15 || rm == 15 || rs == 15 || rd == 15)
            return {};
        return ins({std::format("{} = ntr_smla_halfwords(s, {}, {}, {}, {});",
                                reg(rn), reg(rm), reg(rs), (word >> 5) & 3, reg(rd))});
    }
    if ((word & 0x0ff0f090) == 0x01600080) { // SMULxy
        const unsigned rs = (word >> 8) & 15;
        if (rn == 15 || rm == 15 || rs == 15)
            return {};
        return ins({std::format("{} = ntr_smul_halfwords({}, {}, {});",
                                reg(rn), reg(rm), reg(rs), (word >> 5) & 3)});
    }
    if ((word & 0x0f8000f0) == 0x00800090) {
        const unsigned rs = (word >> 8) & 15;
        if (rd == 15 || rn == 15 || rs == 15 || rm == 15 || rd == rn)
            return {};
        return ins({std::format("ntr_mull(s, {}, {}, {}, {}, {});", rd, rn,
                                reg(rm), reg(rs), (word >> 20) & 7)});
    }
    if ((word & 0x0fc000f0) == 0x00000090) {
        const unsigned rs = (word >> 8) & 15;
        if (rn == 15 || rs == 15 || rm == 15 || ((word & (1u << 21)) && rd == 15))
            return {};
        const auto acc = word & (1u << 21) ? reg(rd) : "0u";
        return ins({std::format("ntr_mul(s, {}, {}, {}, {}, {});", rn,
                                reg(rm), reg(rs), acc, (word >> 20) & 1)});
    }
    if ((word & 0x0fb00ff0) == 0x01000090) {
        if (rd == 15 || rn == 15 || rm == 15)
            return {};
        const unsigned width = word & (1u << 22) ? 1 : 4;
        return ins({"uint32_t addr = " + reg(rn) + ";",
                    std::format("uint32_t value = ntr_load(s, addr, {}, 0);", width),
                    std::format("ntr_store(s, addr, {}, {});", width, reg(rm)),
                    reg(rd) + " = value;"});
    }
    if ((word & 0x0e000000) == 0x08000000) {
        const unsigned flags = (word >> 20) & 31, mask = word & 0xffff;
        const bool user_load = (flags & 5) == 5 && !(mask & 0x8000);
        if (!mask || rn == 15 || (!user_load && (flags & 2) && (mask & (1u << rn))))
            return {};
        return ins({std::format("ntr_multiple(s, {}, 0x{:04x}u, {});", rn, mask, flags)},
                   (flags & 1) && (mask & 0x8000));
    }
    if ((word & 0x0c000000) == 0x04000000) {
        const bool load = word & (1u << 20);
        const unsigned width = word & (1u << 22) ? 1 : 4;
        std::string offset = std::format("{}u", word & 0xfff);
        if (word & (1u << 25)) {
            if ((word & 0x10) || rm == 15)
                return {};
            offset = reg(rm);
            if (word & 0xfe0)
                offset = std::format("ntr_shift(s, {}, {}, {}, 0, 0)", reg(rm),
                                     (word >> 5) & 3, (word >> 7) & 31);
        }
        if (rd == 15 && width != 4)
            return {};
        return arm_memory(word, rn, rd, load, width, false, offset);
    }
    if ((word & 0x0e000090) == 0x00000090) {
        const bool load = word & (1u << 20);
        const unsigned kind = (word >> 5) & 3;
        if (!kind || (!load && kind != 1) || rd == 15)
            return {};
        std::string offset;
        if (word & (1u << 22))
            offset = std::format("{}u", ((word >> 4) & 0xf0) | rm);
        else {
            if ((word & 0xf00) || rm == 15)
                return {};
            offset = reg(rm);
        }
        return arm_memory(word, rn, rd, load, kind == 2 ? 1 : 2, kind != 1, offset);
    }
    if ((word & 0x0c000000) == 0) {
        const unsigned op = (word >> 21) & 15;
        const bool flags = word & (1u << 20);
        const bool compare = op >= 8 && op <= 11;
        if (compare && !flags)
            return {};
        std::string left = reg(rn), operand, carry;
        if (word & (1u << 25)) {
            uint32_t value = word & 255;
            const unsigned shift = ((word >> 8) & 15) * 2;
            if (shift)
                value = (value >> shift) | (value << (32 - shift));
            operand = literal(value);
            if (flags)
                carry = "s->shifter_carry = " + (shift ? std::to_string(value >> 31) : "s->c") + ";";
        } else if (!(word & 0xff0)) {
            // LSL #0 leaves both the operand and carry unchanged.
            operand = reg(rm);
            if (flags)
                carry = "s->shifter_carry = s->c;";
        } else {
            const bool by_reg = word & 0x10;
            const unsigned rs = (word >> 8) & 15;
            if (by_reg && ((word & 0x80) || rs == 15))
                return {};
            const auto amount = by_reg ? std::format("({} & 255u)", reg(rs))
                                       : std::to_string((word >> 7) & 31);
            const auto source = by_reg && rm == 15 ? reg(rm) + " + 4u" : reg(rm);
            if (by_reg && rn == 15)
                left += " + 4u";
            operand = "operand";
            carry = std::format("uint32_t operand = ntr_shift(s, {}, {}, {}, {}, {});",
                                source, (word >> 5) & 3, amount, unsigned(by_reg), unsigned(flags));
        }
        std::vector<std::string> code;
        if (!carry.empty())
            code.push_back(std::move(carry));
        code.push_back(alu(op, rd, left, operand, flags));
        return ins(std::move(code), rd == 15 && !compare);
    }
    return {};
}

std::optional<Instruction> lift_thumb(uint32_t pc, unsigned half, std::optional<unsigned> following)
{
    const auto ins = [](std::vector<std::string> code, bool indirect = false, bool link = false) {
        return Instruction{2, std::move(code), {}, !indirect || link, 14, indirect};
    };
    const unsigned rd = half & 7, rs = (half >> 3) & 7, rn = (half >> 6) & 7, imm8 = half & 255;
    if ((half >> 8) == 0xdf && (imm8 == 3 || imm8 == 4 || imm8 == 5 || imm8 == 6 ||
                               imm8 == 0x0b || imm8 == 0x0c || imm8 == 0x14))
        return ins({std::format("ntr_bios_svc(s, {});", imm8)});
    const auto flags = [&](unsigned op, unsigned dst, std::string_view left, std::string_view right) {
        return ins({"s->shifter_carry = s->c;", alu(op, dst, left, right, true, true)});
    };
    if ((half & 0xf800) == 0xf000) {
        if (!following)
            return {};
        const unsigned high = *following & 0xf800;
        if (high != 0xf800 && high != 0xe800)
            return {};
        auto target = pc + 4 + sign(half & 0x7ff, 11) * 4096 + (*following & 0x7ff) * 2;
        target = high == 0xf800 ? target | 1 : target & ~3u;
        return branch(4, target, 14, (pc + 4) | 1);
    }
    if ((half & 0xf000) == 0xd000) {
        const unsigned cond = (half >> 8) & 15;
        if (cond >= 14)
            return {};
        return branch(2, (pc + 4 + sign(imm8, 8) * 2) | 1, cond);
    }
    if ((half & 0xf800) == 0xe000)
        return branch(2, (pc + 4 + sign(half & 0x7ff, 11) * 2) | 1);
    if ((half & 0xf800) == 0x1800)
        return flags(half & 0x200 ? 2 : 4, rd, reg(rs),
                     half & 0x400 ? std::format("{}u", rn) : reg(rn));
    if ((half & 0xe000) == 0)
        return ins({std::format("uint32_t value = ntr_shift(s, {}, {}, {}, 0, 1);",
                                reg(rs), (half >> 11) & 3, (half >> 6) & 31),
                    alu(13, rd, "0u", "value", true, true)});
    if ((half & 0xe000) == 0x2000) {
        constexpr std::array ops{13u, 10u, 4u, 2u};
        const unsigned dst = (half >> 8) & 7;
        return flags(ops[(half >> 11) & 3], dst, reg(dst), std::format("{}u", imm8));
    }
    if ((half & 0xfc00) == 0x4000) {
        const unsigned kind = (half >> 6) & 15;
        if (kind == 2 || kind == 3 || kind == 4 || kind == 7) {
            const unsigned shift = kind == 7 ? 3 : kind - 2;
            return ins({std::format("uint32_t value = ntr_shift(s, {}, {}, {} & 255u, 1, 1);",
                                    reg(rd), shift, reg(rs)),
                        alu(13, rd, "0u", "value", true, true)});
        }
        if (kind == 13)
            return ins({std::format("ntr_mul(s, {}, {}, {}, 0u, 1);", rd, reg(rd), reg(rs))});
        if (kind == 9)
            return flags(2, rd, "0u", reg(rs));
        constexpr std::array ops{0u, 1u, 0u, 0u, 0u, 5u, 6u, 0u, 8u, 0u, 10u, 11u, 12u, 0u, 14u, 15u};
        return flags(ops[kind], rd, reg(rd), reg(rs));
    }
    if ((half & 0xfc00) == 0x4400) {
        const unsigned dst = rd | ((half >> 4) & 8), src = (half >> 3) & 15, kind = (half >> 8) & 3;
        if (kind == 3) {
            if (rd || src == 15)
                return {};
            if (half & 128)
                return ins({"uint32_t target = " + reg(src) + ";",
                            "s->r[14] = " + literal((pc + 2) | 1) + ";", jump("target")}, true, true);
            return ins({jump(reg(src))}, true);
        }
        constexpr std::array ops{4u, 10u, 13u};
        return ins({alu(ops[kind], dst, reg(dst), reg(src), kind == 1, true)}, dst == 15 && kind != 1);
    }
    if ((half & 0xf800) == 0x4800)
        return ins({transfer(true, 4, false, (half >> 8) & 7,
                             literal(((pc + 4) & ~3u) + imm8 * 4), true)});
    if ((half & 0xf000) == 0x5000) {
        constexpr std::array widths{4u, 2u, 1u, 1u, 4u, 2u, 1u, 2u};
        const unsigned kind = (half >> 9) & 7;
        return ins({transfer(kind >= 3, widths[kind], kind == 3 || kind == 7, rd,
                             reg(rs) + " + " + reg(rn), true)});
    }
    if ((half & 0xe000) == 0x6000 || (half & 0xf000) == 0x8000) {
        const unsigned width = (half & 0xf000) == 0x8000 ? 2 : (half & 0x1000 ? 1 : 4);
        return ins({transfer(half & 0x800, width, false, rd,
                             std::format("{} + {}u", reg(rs), ((half >> 6) & 31) * width), true)});
    }
    if ((half & 0xf000) == 0x9000)
        return ins({transfer(half & 0x800, 4, false, (half >> 8) & 7,
                             std::format("s->r[13] + {}u", imm8 * 4), true)});
    if ((half & 0xf000) == 0xa000)
        return ins({std::format("{} = {} + {}u;", reg((half >> 8) & 7),
                                half & 0x800 ? reg(13) : literal((pc + 4) & ~3u), imm8 * 4)});
    if ((half & 0xff00) == 0xb000)
        return ins({std::format("s->r[13] {}= {}u;", half & 128 ? '-' : '+', (half & 127) * 4)});
    if ((half & 0xf600) == 0xb400) {
        const bool pop = half & 0x800;
        const unsigned mask = imm8 | ((half & 0x100) ? 1u << (pop ? 15 : 14) : 0);
        if (!mask)
            return {};
        return ins({std::format("ntr_multiple(s, 13, 0x{:04x}u, {});", mask, pop ? 11 : 18)},
                   pop && (mask & 0x8000));
    }
    if ((half & 0xf000) == 0xc000) {
        const bool load = half & 0x800;
        const unsigned base = (half >> 8) & 7;
        if (!imm8 || (!load && (imm8 & (1u << base)) && (imm8 & ((1u << base) - 1))))
            return {};
        const bool writeback = !(load && (imm8 & (1u << base)));
        return ins({std::format("ntr_multiple(s, {}, 0x{:04x}u, {});", base, imm8,
                                8 + 2 * writeback + load)});
    }
    return {};
}
}
