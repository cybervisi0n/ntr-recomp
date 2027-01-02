#define _POSIX_C_SOURCE 200809L
#include "ntr_runtime.h"

#ifdef SDK_PORT
#include <nitro/card.h>
#endif

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

_Noreturn void ntr_fault(NtrState *s, const char *reason, uint32_t detail)
{
    fprintf(stderr, "ntr-recomp: %s (0x%08" PRIx32 ") at %s 0x%08" PRIx32 "\n",
            reason, detail, s->pc & 1 ? "Thumb" : "ARM", s->pc & ~UINT32_C(1));
    exit(EXIT_FAILURE);
}

static uint8_t *mapped_pointer(NtrState *s, uint32_t addr, size_t size)
{
    /* NitroSDK versions use both mirrors of the shared system-work page. */
    if (addr >= 0x02fff000u && addr < 0x03000000u)
        addr -= 0x00800000u;
    for (size_t i = 0; i < s->region_count; ++i) {
        const NtrRegion *region = &s->regions[i];
        if (addr >= region->base && addr - region->base < region->size &&
            size <= region->size - (addr - region->base))
            return region->data + (addr - region->base);
    }
    if (addr >= NTR_RAM_BASE && addr <= NTR_RAM_END && size <= NTR_RAM_END - addr)
        return s->ram + (addr - NTR_RAM_BASE);
    return s->map_memory ? s->map_memory(addr, size) : NULL;
}

uint8_t *ntr_ptr(NtrState *s, uint32_t addr, size_t size)
{
    uint8_t *mapped = mapped_pointer(s, addr, size);
    if (mapped)
        return mapped;
    ntr_fault(s, "unmapped guest address", addr);
}

unsigned ntr_condition(const NtrState *s, unsigned cond)
{
    switch (cond) {
    case 0: return s->z;
    case 1: return !s->z;
    case 2: return s->c;
    case 3: return !s->c;
    case 4: return s->n;
    case 5: return !s->n;
    case 6: return s->v;
    case 7: return !s->v;
    case 8: return s->c && !s->z;
    case 9: return !s->c || s->z;
    case 10: return s->n == s->v;
    case 11: return s->n != s->v;
    case 12: return !s->z && s->n == s->v;
    case 13: return s->z || s->n != s->v;
    case 14: return 1;
    default: return 0;
    }
}

void ntr_jump(NtrState *s, uint32_t target, int mode)
{
    unsigned thumb = mode < 0 ? target & 1u : (unsigned)mode;
    s->next = thumb ? target | 1u : target & ~UINT32_C(3);
}

enum { MODE_USER = 0x10, MODE_FIQ = 0x11, MODE_SYSTEM = 0x1f };
enum {
    IRQ_MASTER_ENABLE = 0x04000208, IRQ_ENABLE = 0x04000210, IRQ_FLAGS = 0x04000214,
    VRAM_CONTROL_BASE = 0x04000240, VRAM_CONTROL_END = 0x0400024a,
    DISPLAY_STATUS = 0x04000004, VBLANK_STATUS_IRQ = 1 << 3, IRQ_VBLANK = 1,
    IRQ_PXI_RECV = 1 << 18,
    IRQ_CARD_COMPLETE = 1 << 19, IRQ_GX_FIFO = 1 << 21, GX_STATUS = 0x04000600,
    CARD_REG_BASE = 0x040001a0, CARD_DATA = 0x04100010,
    CARD_CONTROL = 4, CARD_COMMAND = 8, CARD_READY = 1 << 23,
    /* A fallback for guests polling IRQ state, since a host VBlank can block
       for a full rendered frame. Allow useful guest work before that wait. */
    POLLED_VBLANK_DISPATCHES = 256 * 1024
};
#define IRQ_RETURN UINT32_C(0xffff0010)
enum { DMA_BASE = 0x040000b0, DMA_CHANNEL_SIZE = 12, DMA_CHANNEL_COUNT = 4 };
enum { TIMER_BASE = 0x04000100, TIMER_SIZE = 4, TIMER_COUNT = 4 };
enum {
    PXI_SYNC = 0x04000180, PXI_FIFO_CONTROL = 0x04000184, PXI_FIFO_SEND = 0x04000188,
    PXI_FIFO_RECV = 0x04100000, PXI_NVRAM_TAG = 4, PXI_RTC_TAG = 5,
    PXI_TOUCH_TAG = 6, PXI_SOUND_TAG = 7, PXI_POWER_TAG = 8,
    PXI_MIC_TAG = 9, PXI_WM_TAG = 10, PXI_CARD_BACKUP_TAG = 11, PXI_WVR_TAG = 15, PXI_FLAG = 1 << 5,
    PXI_PACKET_START = 0x02000000, PXI_PACKET_END = 0x01000000,
    TOUCH_AUTO_ON = 1, TOUCH_AUTO_OFF = 2, TOUCH_AUTO_SAMPLE = 16, TOUCH_MAX_FREQUENCY = 16,
    SND_COMMAND_SIZE = 24, SND_COMMAND_COUNT = 256
};
static void run_dma(NtrState *s, unsigned channel, unsigned timing);
static void update_timers(NtrState *s);

static unsigned register_bank(NtrState *s, unsigned mode)
{
    switch (mode) {
    case MODE_USER: case MODE_SYSTEM: return 0;
    case MODE_FIQ: return 1;
    case 0x12: return 2; /* IRQ */
    case 0x13: return 3; /* Supervisor */
    case 0x17: return 4; /* Abort */
    case 0x1b: return 5; /* Undefined */
    default: ntr_fault(s, "invalid ARM processor mode", mode);
    }
}

uint32_t ntr_mrs(NtrState *s, unsigned saved)
{
    if (saved) {
        const unsigned bank = register_bank(s, s->cpsr_control & 31);
        if (!bank)
            ntr_fault(s, "SPSR is unavailable in this mode", s->pc);
        return s->spsr[bank];
    }
    return (s->n << 31) | (s->z << 30) | (s->c << 29) | (s->v << 28) |
           (s->cpsr_control & ~UINT32_C(0x20)) | ((s->pc & 1) << 5);
}

void ntr_msr(NtrState *s, uint32_t value, unsigned fields, unsigned saved)
{
    const unsigned mode = s->cpsr_control & 31;
    const unsigned bank = register_bank(s, mode);
    if (saved) {
        if (!bank)
            ntr_fault(s, "SPSR is unavailable in this mode", s->pc);
        uint32_t mask = 0;
        for (unsigned i = 0; i < 4; ++i)
            if (fields & (1u << i))
                mask |= UINT32_C(255) << (8 * i);
        s->spsr[bank] = (s->spsr[bank] & ~mask) | (value & mask);
        return;
    }
    if (fields & 8) {
        s->n = value >> 31;
        s->z = (value >> 30) & 1;
        s->c = (value >> 29) & 1;
        s->v = (value >> 28) & 1;
        s->cpsr_control = (s->cpsr_control & ~UINT32_C(0x08000000)) | (value & 0x08000000u);
    }
    if (!(fields & 1) || mode == MODE_USER)
        return;
    const unsigned new_mode = value & 31;
    const unsigned new_bank = register_bank(s, new_mode);
    if ((mode == MODE_FIQ) != (new_mode == MODE_FIQ)) {
        for (unsigned i = 0; i < 5; ++i) {
            const uint32_t previous = s->r[8 + i];
            s->r[8 + i] = s->fiq_high[i];
            s->fiq_high[i] = previous;
        }
    }
    if (bank != new_bank) {
        s->banked_sp[bank] = s->r[13];
        s->banked_lr[bank] = s->r[14];
        s->r[13] = s->banked_sp[new_bank];
        s->r[14] = s->banked_lr[new_bank];
    }
    s->cpsr_control = (s->cpsr_control & ~UINT32_C(0xdf)) | (value & 0xdf);
}

static void exception_return(NtrState *s, uint32_t target)
{
    const uint32_t saved = ntr_mrs(s, 1);
    ntr_msr(s, saved, 15, 0);
    ntr_jump(s, target, (saved >> 5) & 1);
}

uint32_t ntr_irq_control(NtrState *s, unsigned mask, unsigned value)
{
    const uint32_t previous = s->cpsr_control & mask;
    s->cpsr_control = (s->cpsr_control & ~mask) | (value & mask);
    return previous;
}

void ntr_wait_irq(NtrState *s, unsigned clear, uint32_t mask)
{
    if (!s->wait_interrupt)
        ntr_fault(s, "no host interrupt handler", mask);
    s->wait_interrupt(clear, mask);
    if (mask & IRQ_VBLANK) {
        s->irq_poll = 0;
        if (s->dma)
            for (unsigned i = 0; i < DMA_CHANNEL_COUNT; ++i)
                run_dma(s, i, 1);
        if (s->irq_vector)
            s->irq_pending |= IRQ_VBLANK;
        /* All samples in this frame use the stylus position captured by the host. */
        if (s->pxi) {
            // Complete at most one offline scan per frame. The menu starts
            // another scan from the callback, so synchronous replies spin.
            if (s->pxi->wm_scan && !s->pxi->wm_reply) {
                s->pxi->wm_reply = s->pxi->wm_scan;
                s->pxi->wm_scan = 0;
            }
            s->pxi->touch_samples_pending = s->pxi->touch_frequency;
            if (s->pxi->sound_work && s->pxi->sound_commands)
                s->pxi->sound_commands(s, 0);
        }
    }
}

void ntr_halt(NtrState *s)
{
    const uint32_t enabled = ntr_load(s, IRQ_ENABLE, 4, 0);
    if (s->timers && s->timers->enabled)
        update_timers(s);
    if (enabled & ntr_load(s, IRQ_FLAGS, 4, 0))
        return;
    if (!s->irq_vector || (enabled & IRQ_VBLANK)) {
        ntr_wait_irq(s, 0, s->irq_vector ? IRQ_VBLANK : enabled);
    } else {
        /* Other ARM9 interrupt sources run in the guest runtime. Yield
           briefly so the guest dispatcher can deliver their pending IRQs. */
        const bool timed = s->timers && s->timers->enabled && (enabled & 0x78u);
        const struct timespec delay = {.tv_nsec = timed ? 100000 : 1000000};
        nanosleep(&delay, NULL);
        if (timed)
            update_timers(s);
    }
}

unsigned ntr_cp15_transfer(NtrState *s, uint32_t word)
{
    if ((word & 0x0fe00f10u) != 0x0e000f10u)
        return 0;
    const unsigned rd = (word >> 12) & 15;
    const unsigned address = word & 0x000f00efu;
    const bool read = word & (1u << 20);
    if (rd == 15)
        return 0;
    /* Host memory is coherent, so these cache maintenance operations require
       no synchronization with an emulated cache. */
    if (!read && (address == 0x70005 || address == 0x70006 || address == 0x70025 ||
                  address == 0x70007 || address == 0x7008a ||
                  address == 0x7002e || address == 0x7000e))
        return 1;
    if (!s->cp15)
        return 0;
    uint32_t *reg;
    if (address == 0x10000)
        reg = &s->cp15->control;
    else if ((address & ~0x20u) == 0x20000)
        reg = &s->cp15->cacheability[(address >> 5) & 1];
    else if (address == 0x30000)
        reg = &s->cp15->write_buffer;
    else if ((address & ~0x60u) == 0x50000)
        reg = &s->cp15->permissions[(address >> 5) & 3];
    else if ((address & ~7u) == 0x60000)
        reg = &s->cp15->protection_regions[address & 7];
    else if ((address & ~0x20u) == 0x90001)
        reg = &s->cp15->tcm_regions[(address >> 5) & 1];
    else
        return 0;
    if (read)
        s->r[rd] = *reg;
    else
        *reg = s->r[rd];
    return 1;
}

unsigned ntr_bios_svc(NtrState *s, unsigned service)
{
    switch (service) {
    case 0x03: /* WaitByLoop */
        return 1;
    case 0x04: /* IntrWait */
        ntr_wait_irq(s, s->r[0], s->r[1]);
        return 1;
    case 0x05: /* VBlankIntrWait */
        ntr_wait_irq(s, 1, 1);
        return 1;
    case 0x06: /* Halt */
        ntr_halt(s);
        return 1;
    case 0x0b: /* CpuSet */
    case 0x0c: { /* CpuFastSet */
        const uint32_t control = s->r[2];
        const unsigned width = service == 0x0c || (control & (1u << 26)) ? 4 : 2;
        const uint32_t units = control & 0x1fffff;
        const uint32_t size = (service == 0x0c ? (units + 7) & ~7u : units) * width;
        const uint32_t src = s->r[0] & ~(width - 1u);
        const uint32_t dest = s->r[1] & ~(width - 1u);
        if (size && (control & (1u << 24)))
            ntr_mem_fill(s, ntr_load(s, src, width, 0), dest, size, width);
        else
            ntr_mem_copy(s, src, dest, size, width);
        return 1;
    }
    case 0x14: { /* UncompressRL8 */
        uint32_t src = s->r[0];
        uint32_t dest = s->r[1];
        const uint32_t header = ntr_load(s, src, 4, 0);
        if ((header & 255u) != 0x30u)
            ntr_fault(s, "invalid run-length compression header", src);
        uint32_t remaining = header >> 8;
        src += 4;
        while (remaining) {
            const unsigned control = ntr_load(s, src++, 1, 0);
            const bool repeat = control & 128u;
            unsigned count = (control & 127u) + (repeat ? 3 : 1);
            if (count > remaining)
                ntr_fault(s, "run exceeds the decompressed size", src - 1);
            remaining -= count;
            if (repeat) {
                const uint32_t value = ntr_load(s, src++, 1, 0);
                for (; count; --count)
                    ntr_store(s, dest++, 1, value);
            } else {
                for (; count; --count)
                    ntr_store(s, dest++, 1, ntr_load(s, src++, 1, 0));
            }
        }
        return 1;
    }
    default:
        return 0;
    }
}

static uint32_t ror(uint32_t value, unsigned count)
{
    return count ? (value >> count) | (value << (32 - count)) : value;
}

uint32_t ntr_shift(NtrState *s, uint32_t value, unsigned kind, unsigned count,
                   unsigned by_register, unsigned update)
{
    unsigned carry = s->c;
    uint32_t result = value;

    if (!count && !by_register && kind == 3) {
        carry = value & 1u;
        result = (s->c << 31) | (value >> 1);
    } else {
        if (!count && !by_register && (kind == 1 || kind == 2))
            count = 32;
        if (count) {
            switch (kind) {
            case 0:  /* LSL */
                carry = count <= 32 ? (value >> (32 - count)) & 1u : 0;
                result = count < 32 ? value << count : 0;
                break;
            case 1:  /* LSR */
                carry = count <= 32 ? (value >> (count - 1)) & 1u : 0;
                result = count < 32 ? value >> count : 0;
                break;
            case 2: {  /* ASR */
                uint32_t sign = (value >> 31) ? UINT32_MAX : 0;
                carry = count < 32 ? (value >> (count - 1)) & 1u : value >> 31;
                result = count < 32 ? (value >> count) | (sign << (32 - count)) : sign;
                break;
            }
            case 3:  /* ROR */
                result = ror(value, count & 31);
                carry = result >> 31;
                break;
            }
        }
    }
    if (update)
        s->shifter_carry = carry;
    return result;
}

static uint32_t add(NtrState *s, uint32_t a, uint32_t b, unsigned carry, unsigned flags)
{
    uint64_t wide = (uint64_t)a + b + carry;
    uint32_t result = (uint32_t)wide;
    if (flags) {
        s->c = (unsigned)(wide >> 32);
        s->v = ((a ^ result) & (b ^ result)) >> 31;
    }
    return result;
}

static void nz(NtrState *s, uint32_t value)
{
    s->n = value >> 31;
    s->z = value == 0;
}

void ntr_alu(NtrState *s, unsigned op, unsigned rd, uint32_t a, uint32_t b,
             unsigned flags, unsigned thumb)
{
    uint32_t result = 0;
    switch (op) {
    case 0: case 8: result = a & b; break;
    case 1: case 9: result = a ^ b; break;
    case 2: case 10: result = add(s, a, ~b, 1, flags); break;
    case 3: result = add(s, b, ~a, 1, flags); break;
    case 4: case 11: result = add(s, a, b, 0, flags); break;
    case 5: result = add(s, a, b, s->c, flags); break;
    case 6: result = add(s, a, ~b, s->c, flags); break;
    case 7: result = add(s, b, ~a, s->c, flags); break;
    case 12: result = a | b; break;
    case 13: result = b; break;
    case 14: result = a & ~b; break;
    case 15: result = ~b; break;
    }
    if (flags) {
        nz(s, result);
        if (op <= 1 || op == 8 || op == 9 || op >= 12)
            s->c = s->shifter_carry;
    }
    if (op >= 8 && op <= 11)
        return;
    if (rd == 15) {
        if (flags && !thumb)
            exception_return(s, result);
        else
            ntr_jump(s, result, (int)thumb);
    } else
        s->r[rd] = result;
}

void ntr_mul(NtrState *s, unsigned rd, uint32_t a, uint32_t b, uint32_t acc,
             unsigned flags)
{
    s->r[rd] = a * b + acc;
    if (flags)
        nz(s, s->r[rd]);
}

uint32_t ntr_smul_halfwords(uint32_t a, uint32_t b, unsigned halves)
{
    const uint32_t left = (a >> (16 * (halves & 1))) & 0xffffu;
    const uint32_t right = (b >> (16 * ((halves >> 1) & 1))) & 0xffffu;
    const int32_t signed_left = (int32_t)(left ^ 0x8000u) - 0x8000;
    const int32_t signed_right = (int32_t)(right ^ 0x8000u) - 0x8000;
    return (uint32_t)(signed_left * signed_right);
}

uint32_t ntr_smla_halfwords(NtrState *s, uint32_t a, uint32_t b, unsigned halves, uint32_t acc)
{
    const uint32_t product = ntr_smul_halfwords(a, b, halves);
    const uint32_t result = product + acc;
    /* Signed overflow sets the sticky Q flag without changing NZCV. */
    if ((product ^ result) & (acc ^ result) & 0x80000000u)
        s->cpsr_control |= 0x08000000u;
    return result;
}

static int64_t signed_word(uint32_t value)
{
    return value & UINT32_C(0x80000000) ? (int64_t)value - INT64_C(0x100000000) : value;
}

void ntr_mull(NtrState *s, unsigned lo, unsigned hi, uint32_t a, uint32_t b,
              unsigned flags)
{
    uint64_t result = flags & 4 ? (uint64_t)(signed_word(a) * signed_word(b)) : (uint64_t)a * b;
    if (flags & 2)
        result += ((uint64_t)s->r[hi] << 32) | s->r[lo];
    s->r[hi] = (uint32_t)(result >> 32);
    s->r[lo] = (uint32_t)result;
    if (flags & 1) {
        s->n = (unsigned)(result >> 63);
        s->z = result == 0;
    }
}

unsigned ntr_clz(uint32_t value)
{
    unsigned result = 32;
    while (value) {
        --result;
        value >>= 1;
    }
    return result;
}

enum {
    MATH_BASE = 0x04000280,
    DIV_CONTROL = 0x00, DIV_NUMERATOR = 0x10, DIV_DENOMINATOR = 0x18,
    DIV_QUOTIENT = 0x20, DIV_REMAINDER = 0x28,
    SQRT_CONTROL = 0x30, SQRT_RESULT = 0x34, SQRT_OPERAND = 0x38
};

static uint64_t read_little(const volatile uint8_t *bytes, unsigned width)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < width; ++i)
        value |= (uint64_t)bytes[i] << (i * 8);
    return value;
}

static void write_little(volatile uint8_t *bytes, unsigned width, uint64_t value)
{
    for (unsigned i = 0; i < width; ++i)
        bytes[i] = (uint8_t)(value >> (i * 8));
}

/* Return the number of opaque entries in a DS compressed 4x4 block.
   Modes 1 and 3 interpolate RGB555 components independently. */
unsigned ntr_texture_block_palette(unsigned mode, const uint16_t *palette, uint16_t colors[4])
{
    const unsigned count = mode < 2 ? 3 : 4;
    if (!(mode & 1)) {
        memcpy(colors, palette, count * sizeof(*colors));
        return count;
    }
    colors[0] = palette[0];
    colors[1] = palette[1];
    for (unsigned i = 2; i < count; ++i) {
        const unsigned weight = mode == 1 ? 4 : (i == 2 ? 5 : 3);
        colors[i] = 0;
        for (unsigned shift = 0; shift < 15; shift += 5) {
            const unsigned a = (palette[0] >> shift) & 31;
            const unsigned b = (palette[1] >> shift) & 31;
            colors[i] |= ((a * weight + b * (8 - weight)) >> 3) << shift;
        }
    }
    return count;
}

/* The host uses one palette for all main-engine 8bpp text backgrounds.
   Combine their extended palettes only when every used index has one color. */
unsigned ntr_text_bg_palette(uint32_t display, const uint16_t control[4], const uint8_t *vram,
                             const uint8_t *bank, uint16_t colors[256])
{
    const unsigned mode = display & 7;
    if (!(display & (1u << 30)) || mode >= 6)
        return 0;
    static const unsigned text_layers[] = {4, 3, 2, 3, 2, 2};
    const unsigned map_base = ((display >> 27) & 7) << 16;
    const unsigned char_base = ((display >> 24) & 7) << 16;
    const unsigned vram_mask = 0x7ffff;
    bool used[256] = {false};
    memcpy(colors, bank, 512);
    for (unsigned bg = 0; bg < text_layers[mode]; ++bg) {
        const unsigned cnt = control[bg];
        if (!(display & (0x100u << bg)) || !(cnt & 0x80) || (bg == 0 && (display & 8)))
            continue;
        const unsigned slot = bg < 2 && (cnt & 0x2000) ? bg + 2 : bg;
        const unsigned map = map_base + ((cnt >> 8) & 31) * 2048;
        const unsigned chars = char_base + ((cnt >> 2) & 15) * 16384;
        /* A screen block is 32 by 32 tiles. Repeated or flipped tiles use
           the same colors, so scan each tile/palette pair only once. */
        const unsigned blocks = (cnt & 0x4000 ? 2 : 1) * (cnt & 0x8000 ? 2 : 1);
        uint16_t seen[1024] = {0};
        for (unsigned i = 0; i < blocks * 1024; ++i) {
            const unsigned entry = (unsigned)read_little(vram + ((map + i * 2) & vram_mask), 2);
            const unsigned tile = entry & 1023, pal = entry >> 12;
            if (seen[tile] & (1u << pal))
                continue;
            seen[tile] |= 1u << pal;
            const uint8_t *pixels = vram + ((chars + tile * 64) & vram_mask);
            const uint8_t *palette = bank + slot * 8192 + pal * 512;
            for (unsigned p = 0; p < 64; ++p) {
                const unsigned index = pixels[p];
                if (!index)
                    continue;
                const uint16_t color = (uint16_t)read_little(palette + index * 2, 2);
                if (used[index] && colors[index] != color)
                    return 0;
                used[index] = true;
                colors[index] = color;
            }
        }
    }
    return memcmp(colors, bank, 512) != 0;
}

static void update_timers(NtrState *s)
{
    NtrTimers *timers = s->timers;
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
        return;
    const uint64_t frequency = 33513982;
    const uint64_t cycles = (uint64_t)now.tv_sec * frequency + now.tv_nsec * frequency / 1000000000;
    const uint64_t elapsed = cycles - timers->cycles;
    timers->cycles = cycles;
    uint64_t overflows = 0;
    for (unsigned i = 0; i < TIMER_COUNT; ++i) {
        NtrTimer *timer = &timers->channels[i];
        const unsigned prescalers[] = {1, 64, 256, 1024};
        const unsigned divisor = prescalers[timer->control & 3];
        uint64_t ticks = overflows;
        if (i == 0 || !(timer->control & 4)) {
            ticks = (elapsed + timer->fraction) / divisor;
            timer->fraction = (elapsed + timer->fraction) % divisor;
        }
        overflows = 0;
        if (!(timer->control & 0x80))
            continue;
        const uint64_t remaining = 0x10000u - timer->count;
        if (ticks < remaining) {
            timer->count += ticks;
            continue;
        }
        const unsigned period = 0x10000u - timer->reload;
        ticks -= remaining;
        overflows = 1 + ticks / period;
        timer->count = timer->reload + ticks % period;
        if (timer->control & 0x40)
            s->irq_pending |= 1u << (3 + i);
    }
}

static void timer_store(NtrState *s, unsigned offset, unsigned width, uint32_t value)
{
    update_timers(s);
    const unsigned channel = offset / TIMER_SIZE;
    NtrTimer *timer = &s->timers->channels[channel];
    if (offset % TIMER_SIZE < 2) {
        timer->reload = (uint16_t)value;
        if (width == 2)
            return;
        value >>= 16;
    }
    const unsigned previous = timer->control;
    timer->control = value & 0xc7;
    if (!(previous & 0x80) && (value & 0x80)) {
        timer->count = timer->reload;
        timer->fraction = 0;
    }
    const unsigned bit = 1u << channel;
    s->timers->enabled = (s->timers->enabled & ~bit) | ((value & 0x80) ? bit : 0);
}

/* Stream contiguous RAM directly to the host FIFO. A mapped region
   can shadow part of RAM, so keep split transfers on the scalar path. */
void ntr_send32(NtrState *s, uint32_t source, uint32_t dest, uint32_t size)
{
    const uint32_t units = size / 4;
    bool direct = dest >= 0x04000400u && dest < 0x04000440u && !(dest & 3) &&
                  s->write_io && source >= NTR_RAM_BASE && source < NTR_RAM_END &&
                  !(source & 3) && units <= (NTR_RAM_END - source) / 4;
    for (size_t j = 0; direct && j < s->region_count; ++j) {
        const NtrRegion *region = &s->regions[j];
        if (region->base < source + units * 4 && region->base + region->size > source)
            direct = false;
    }
    for (uint32_t i = 0; i < units; ++i, source += 4) {
        if (direct) {
            const uint8_t *p = s->ram + (source - NTR_RAM_BASE);
            const uint32_t value = (uint32_t)read_little(p, 4);
            if (!s->write_io(dest, 4, value))
                write_little(ntr_ptr(s, dest, 4), 4, value);
        } else {
            ntr_store(s, dest, 4, ntr_load(s, source, 4, 0));
        }
    }
}

#define DMA_ENABLE UINT32_C(0x80000000)

static void run_dma(NtrState *s, unsigned channel, unsigned timing)
{
    uint8_t *regs = s->dma->registers + channel * DMA_CHANNEL_SIZE;
    uint32_t control = (uint32_t)read_little(regs + 8, 4);
    if (!(control & DMA_ENABLE) || ((control >> 27) & 7) != timing)
        return;
    const unsigned width = control & (1u << 26) ? 4 : 2;
    const unsigned src_mode = (control >> 23) & 3, dst_mode = (control >> 21) & 3;
    const bool repeat = timing && (control & (1u << 25));
    uint32_t source = (uint32_t)read_little(regs, 4) & (0x0fffffffu & ~(width - 1u));
    uint32_t dest = (uint32_t)read_little(regs + 4, 4) & (0x0fffffffu & ~(width - 1u));
    const uint32_t count = control & 0x1fffffu;
    const int step[] = {(int)width, -(int)width, 0, (int)width};
    if (!repeat)
        write_little(regs + 8, 4, control & ~DMA_ENABLE);
    const uint32_t units = count ? count : 0x200000u;
    uint32_t i = 0;
    if (source >= NTR_RAM_BASE && width == 4 && src_mode == 0 && dst_mode == 2 &&
        dest >= 0x04000400u && dest < 0x04000440u) {
        ntr_send32(s, source, dest, units * 4);
        source += units * 4;
        i = units;
    }
    for (; i < units; ++i) {
        /* ARM9 DMA cannot write to the low-address TCM window. The SDK
           stops channel 0 by issuing a one-word transfer to address zero. */
        if (dest >= NTR_RAM_BASE) {
            /* DMA cannot read ARM9 TCM either. Approximate the undriven
               bus with zero without relaxing CPU address checks. */
            uint32_t value = source < NTR_RAM_BASE ? 0 : ntr_load(s, source, width, 0);
            ntr_store(s, dest, width, value);
        }
        source += step[src_mode];
        dest += step[dst_mode];
    }
    if (repeat) {
        write_little(regs, 4, source);
        if (dst_mode != 3)
            write_little(regs + 4, 4, dest);
    }
    if (s->irq_vector && (control & (1u << 30)))
        s->irq_pending |= 1u << (8 + channel);
}

static void math_divide(uint8_t *regs)
{
    const unsigned mode = regs[DIV_CONTROL] & 3;
    const uint64_t dividend = read_little(regs + DIV_NUMERATOR, 8);
    const uint64_t divisor = read_little(regs + DIV_DENOMINATOR, 8);
    const int64_t numerator = mode ? (int64_t)dividend : (int32_t)dividend;
    const int64_t denominator = mode == 2 ? (int64_t)divisor : (int32_t)divisor;
    uint64_t quotient, remainder;
    if (!denominator) {
        quotient = numerator < 0 ? 1 : UINT64_MAX;
        if (!mode)
            quotient ^= UINT64_C(0xffffffff00000000);
        remainder = (uint64_t)numerator;
    } else if (numerator == INT64_MIN && denominator == -1) {
        quotient = (uint64_t)INT64_MIN;
        remainder = 0;
    } else {
        quotient = (uint64_t)(numerator / denominator);
        remainder = (uint64_t)(numerator % denominator);
    }
    write_little(regs + DIV_CONTROL, 2, mode | (divisor == 0 ? 0x4000u : 0u));
    write_little(regs + DIV_QUOTIENT, 8, quotient);
    write_little(regs + DIV_REMAINDER, 8, remainder);
}

static void math_sqrt(uint8_t *regs)
{
    const unsigned mode = regs[SQRT_CONTROL] & 1;
    const uint64_t operand = read_little(regs + SQRT_OPERAND, mode ? 8 : 4);
    uint64_t root = 0;
    for (uint64_t bit = UINT64_C(1) << 31; bit; bit >>= 1) {
        const uint64_t trial = root | bit;
        if (trial * trial <= operand)
            root = trial;
    }
    write_little(regs + SQRT_CONTROL, 2, mode);
    write_little(regs + SQRT_RESULT, 4, root);
}

static void math_store(uint8_t *regs, uint32_t offset, unsigned width, uint32_t value)
{
    if (offset < DIV_CONTROL + 2 ||
        (offset >= DIV_NUMERATOR && offset < DIV_QUOTIENT)) {
        write_little(regs + offset, width, value);
        math_divide(regs);
    } else if ((offset >= SQRT_CONTROL && offset < SQRT_CONTROL + 2) ||
               offset >= SQRT_OPERAND) {
        write_little(regs + offset, width, value);
        math_sqrt(regs);
    }
}

enum {
    PXI_ARM7_READY = 0x027fff8c, ARM9_LOCK_ID_FLAGS = 0x027fffb0,
    CARD_BACKUP_INIT = 0, CARD_BACKUP_ACK = 1, CARD_BACKUP_IDENTIFY = 2,
    CARD_BACKUP_READ = 6, CARD_BACKUP_WRITE = 7, CARD_BACKUP_PROGRAM = 8, CARD_BACKUP_VERIFY = 9,
    CARD_BACKUP_ERASE_PAGE = 10, CARD_BACKUP_ERASE_SECTOR = 11, CARD_BACKUP_ERASE_CHIP = 12,
    CARD_BACKUP_TYPE_EEPROM_4KBIT = 0x0901, CARD_BACKUP_TYPE_EEPROM_64KBIT = 0x0d01,
    CARD_BACKUP_TYPE_EEPROM_512KBIT = 0x1001, CARD_BACKUP_TYPE_FLASH_2MBIT = 0x1202,
    CARD_BACKUP_TYPE_FLASH_4MBIT = 0x1302,
    CARD_BACKUP_COMMAND_SIZE = 32,
    CARD_BACKUP_SUCCESS = 0, CARD_BACKUP_MISMATCH = 1,
    CARD_BACKUP_INVALID_PARAM = 2, CARD_BACKUP_UNSUPPORTED = 3, CARD_BACKUP_ERROR = 5
};

void ntr_init_legacy_card(NtrState *s, NtrCardBackup *backup)
{
    if (!mapped_pointer(s, ARM9_LOCK_ID_FLAGS, 8))
        return;
    /* The native OS_Init hook does not initialize the guest's ARM9 lock IDs. */
    ntr_store(s, ARM9_LOCK_ID_FLAGS, 4, UINT32_MAX);
    ntr_store(s, ARM9_LOCK_ID_FLAGS + 4, 4, 0xffff0000u);
    memset(backup->bytes, 0xff, sizeof(backup->bytes));
    s->pxi->card_backup = backup;
    uint32_t ready = ntr_load(s, PXI_ARM7_READY, 4, 0);
    ntr_store(s, PXI_ARM7_READY, 4, ready | (1u << PXI_NVRAM_TAG) | (1u << PXI_CARD_BACKUP_TAG));
}

#ifdef SDK_PORT
/* libntr's host CARD_WriteBackup requires an existing file. Its read
   helper would create a zero-filled file only as long as the first read. */
static bool prepare_backup(NtrCardBackup *backup)
{
    FILE *file = fopen(SAVE_BIN_FILE_PATH, "a+b");
    if (!file)
        return false;
    long length = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    /* A title may probe EEPROM after flash. Keep the larger file intact and
       enforce the selected device bounds in card_backup_transfer. */
    bool ok = length >= 0;
    if (ok && (unsigned long)length < backup->capacity) {
        size_t missing = backup->capacity - length;
        memset(backup->bytes, 0xff, missing);
        ok = fwrite(backup->bytes, 1, missing, file) == missing;
    }
    return fclose(file) == 0 && ok;
}

/* The port only backs Read and Write with files. Program and Verify
   would send another hardware FIFO request. Its inline helpers also
   assume fopen succeeds and ignore short writes, so check both here. */
static bool transfer_backup_file(uint32_t offset, uint8_t *data, uint32_t size, bool read)
{
    FILE *file = fopen(SAVE_BIN_FILE_PATH, read ? "rb" : "r+b");
    if (!file)
        return false;
    bool ok = fseek(file, 0, SEEK_END) == 0 && ftell(file) >= (long)(offset + size);
    if (ok && read) {
        ok = CARD_ReadBackup(offset, data, size);
    } else if (ok) {
        ok = CARD_WriteBackup(offset, data, size) && fseek(file, offset, SEEK_SET) == 0;
        uint8_t check[256];
        for (uint32_t pos = 0; ok && pos < size; pos += sizeof(check)) {
            size_t count = size - pos < sizeof(check) ? size - pos : sizeof(check);
            ok = fread(check, 1, count, file) == count && !memcmp(check, data + pos, count);
        }
    }
    return fclose(file) == 0 && ok;
}
#endif

static unsigned card_backup_transfer(NtrState *s, NtrCardBackup *backup, uint32_t request)
{
    const uint32_t command = backup->command;
    if (request == CARD_BACKUP_IDENTIFY) {
        const uint32_t type = ntr_load(s, command + 4, 4, 0);
        switch (type) {
        case CARD_BACKUP_TYPE_EEPROM_4KBIT: backup->capacity = 512; break;
        case CARD_BACKUP_TYPE_EEPROM_64KBIT: backup->capacity = 8192; break;
        case CARD_BACKUP_TYPE_EEPROM_512KBIT: backup->capacity = 65536; break;
        case CARD_BACKUP_TYPE_FLASH_2MBIT: backup->capacity = 0x40000; break;
        case CARD_BACKUP_TYPE_FLASH_4MBIT: backup->capacity = 0x80000; break;
        default: backup->capacity = 0; break;
        }
#ifdef SDK_PORT
        if (backup->capacity && !prepare_backup(backup)) {
            fprintf(stderr, "ntr-recomp: cannot initialize %s for %u-byte backup\n",
                    SAVE_BIN_FILE_PATH, backup->capacity);
            backup->capacity = 0;
            return CARD_BACKUP_ERROR;
        }
#endif
        return backup->capacity ? CARD_BACKUP_SUCCESS : CARD_BACKUP_UNSUPPORTED;
    }
    if (!backup->capacity || request < CARD_BACKUP_READ || request > CARD_BACKUP_ERASE_CHIP)
        return CARD_BACKUP_UNSUPPORTED;

    const uint32_t src = ntr_load(s, command + 12, 4, 0);
    const uint32_t dst = ntr_load(s, command + 16, 4, 0);
    const bool read = request == CARD_BACKUP_READ;
    const bool erase = request >= CARD_BACKUP_ERASE_PAGE;
    const bool chip = request == CARD_BACKUP_ERASE_CHIP;
    const uint32_t size = chip ? backup->capacity : ntr_load(s, command + 20, 4, 0);
    const uint32_t offset = chip ? 0 : (read ? src : dst);
    const uint32_t address = read ? dst : src;
    if (offset > backup->capacity || size > backup->capacity - offset)
        return CARD_BACKUP_INVALID_PARAM;
    if (erase) {
        if (backup->capacity != 0x40000 && backup->capacity != 0x80000)
            return CARD_BACKUP_UNSUPPORTED;
        const unsigned unit = request == CARD_BACKUP_ERASE_PAGE ? 256 : 65536;
        if (offset % unit || size % unit)
            return CARD_BACKUP_INVALID_PARAM;
    } else if (address < NTR_RAM_BASE || address > NTR_RAM_END || size > NTR_RAM_END - address) {
        return CARD_BACKUP_INVALID_PARAM;
    }

    uint8_t *storage = backup->bytes + offset;
    uint8_t *memory = erase ? NULL : ntr_ptr(s, address, size);
    const bool verify = request == CARD_BACKUP_VERIFY;
    if (erase)
        memset(storage, 0xff, size);
    else if (!read && !verify)
        memcpy(storage, memory, size);
#ifdef SDK_PORT
    if (!transfer_backup_file(offset, storage, size, read || verify))
        return CARD_BACKUP_ERROR;
#endif
    if (read)
        memcpy(memory, storage, size);
    else if (verify && memcmp(storage, memory, size))
        return CARD_BACKUP_MISMATCH;
    return CARD_BACKUP_SUCCESS;
}

static void card_backup_request(NtrState *s, uint32_t data)
{
    NtrCardBackup *backup = s->pxi->card_backup;
    if (backup->awaiting_command_address) {
        backup->awaiting_command_address = 0;
        backup->command = 0;
        if ((data & 3) || data < NTR_RAM_BASE || data > NTR_RAM_END - CARD_BACKUP_COMMAND_SIZE)
            return;
        backup->command = data;
        ntr_store(s, data, 4, CARD_BACKUP_SUCCESS);
    } else if (data == CARD_BACKUP_INIT) {
        /* The next FIFO word supplies the guest address of the command block. */
        backup->awaiting_command_address = 1;
        backup->capacity = 0;
        return;
    } else if (backup->command) {
        const unsigned result = card_backup_transfer(s, backup, data);
        ntr_store(s, backup->command, 4, result);
    } else {
        return;
    }
    s->pxi->reply = (CARD_BACKUP_ACK << 6) | PXI_FLAG | PXI_CARD_BACKUP_TAG;
}

static unsigned rtc_bcd(unsigned value)
{
    return ((value / 10) << 4) | (value % 10);
}

static void pxi_rtc_request(NtrState *s, unsigned command)
{
    const uint32_t date_address = 0x027ffde8u;
    const uint32_t time_address = date_address + 4;
    unsigned result = 1; // Invalid command.
    if (command >= 0x10 && command <= 0x12) {
        time_t now = time(NULL);
        const struct tm *clock = localtime(&now);
        if (clock) {
            const uint32_t date = rtc_bcd(clock->tm_year % 100) |
                (rtc_bcd(clock->tm_mon + 1) << 8) | (rtc_bcd(clock->tm_mday) << 16) |
                ((unsigned)clock->tm_wday << 24);
            const uint32_t time_value = rtc_bcd(clock->tm_hour) |
                (clock->tm_hour >= 12 ? 0x40u : 0) |
                (rtc_bcd(clock->tm_min) << 8) | (rtc_bcd(clock->tm_sec) << 16);
            if (command != 0x12)
                ntr_store(s, date_address, 4, date);
            if (command != 0x11)
                ntr_store(s, time_address, 4, time_value);
            result = 0;
        } else {
            result = 4; // Fatal RTC error.
        }
    }
    s->pxi->reply = ((0x8000u | (command << 8) | result) << 6) | PXI_RTC_TAG;
}

/* Volatile firmware settings. The header points to user settings at
   0x3fe00 in units of eight bytes. Four Wi-Fi pages precede them. */
static unsigned nvram_transfer(NtrState *s)
{
    enum { WRITE_ENABLE = 0x20, WRITE_DISABLE, READ_STATUS, READ_DATA, FAST_READ, PAGE_WRITE };
    const uint16_t *p = s->pxi->nvram_packet;
    const unsigned command = p[0] >> 8;
    const uint32_t address = ((p[0] & 255u) << 16) | p[1];
    const uint32_t start = 0x40000 - sizeof(s->pxi->nvram_settings);
    if (command == WRITE_ENABLE || command == WRITE_DISABLE) {
        s->pxi->nvram_status = command == WRITE_ENABLE ? 2 : 0;
        return 0;
    }
    if (command == READ_STATUS) {
        const uint32_t dest = (address << 8) | (p[2] >> 8);
        if (dest < NTR_RAM_BASE || dest >= NTR_RAM_END)
            return 2;
        ntr_store(s, dest, 1, s->pxi->nvram_status);
        return 0;
    }
    const bool write = command == PAGE_WRITE;
    if (!write && command != READ_DATA && command != FAST_READ)
        return 1;
    const uint32_t size = write ? p[2] : ((uint32_t)p[2] << 16) | p[3];
    const uint32_t buf = write ? ((uint32_t)p[3] << 16) | p[4] : ((uint32_t)p[4] << 16) | p[5];
    if (buf < NTR_RAM_BASE || buf >= NTR_RAM_END || size > NTR_RAM_END - buf ||
        address >= 0x40000 || size > 0x40000 - address)
        return 2;
    uint8_t *memory = ntr_ptr(s, buf, size);
    if (write) {
        if (!s->pxi->nvram_status || address < start || size > 256 - (address & 255u))
            return 2;
        memcpy(s->pxi->nvram_settings + (address - start), memory, size);
        s->pxi->nvram_status = 0;
    } else if (address >= start) {
        memcpy(memory, s->pxi->nvram_settings + (address - start), size);
    } else {
        static const uint8_t header[0x40] = {[0x20] = 0xc0, [0x21] = 0x7f};
        if (address >= sizeof(header) || size > sizeof(header) - address)
            return 2;
        memcpy(memory, header + address, size);
    }
    return 0;
}

/* NitroSDK wireless manager messages point to shared request buffers.
   Support local menu discovery with no peers and no network traffic. */
static void offline_wireless_request(NtrState *s, uint32_t message)
{
    enum { INITIALIZE = 0, RESET = 1, END = 2, START_SCAN = 10, END_SCAN = 11 };
    enum { READY = 0, IDLE = 2, SCAN = 5, PARENT_NOT_FOUND = 4 };
    NtrPxi *pxi = s->pxi;
    const uint32_t buffer = message >> 6;
    if (buffer < NTR_RAM_BASE || buffer > NTR_RAM_END - 20 || (buffer & 3))
        return;
    const unsigned api = ntr_load(s, buffer, 2, 0);
    if (api == INITIALIZE) {
        const uint32_t status = ntr_load(s, buffer + 8, 4, 0);
        if (status < NTR_RAM_BASE || status > NTR_RAM_END - 2 || (status & 1))
            return;
        pxi->wm_status = status;
        ntr_store(s, 0x027ffcfau, 2, 0x7ff); // Channels 1 through 11.
    }
    unsigned result = 0;
    if (!pxi->wm_status) {
        result = 3; // Illegal state.
    } else if (api == START_SCAN) {
        const unsigned channel = ntr_load(s, buffer + 2, 2, 0);
        ntr_store(s, pxi->wm_status, 2, SCAN);
        ntr_store(s, buffer + 2, 2, 0);
        ntr_store(s, buffer + 4, 4, 0);
        ntr_store(s, buffer + 8, 2, PARENT_NOT_FOUND);
        ntr_store(s, buffer + 16, 2, channel);
        pxi->wm_scan = message;
        return;
    } else if (api == INITIALIZE || api == RESET || api == END_SCAN || api == END) {
        pxi->wm_scan = 0;
        ntr_store(s, pxi->wm_status, 2, api == END ? READY : IDLE);
        if (api == END)
            pxi->wm_status = 0;
    } else {
        result = 4; // Wireless disabled.
    }
    ntr_store(s, buffer + 2, 2, result);
    pxi->wm_reply = message;
}

static void pxi_send(NtrState *s, uint32_t message)
{
    if (!(s->pxi->fifo_control & 0x8000))
        return;
    const unsigned tag = message & 31;
    const uint32_t data = message >> 6;
    if (tag == PXI_RTC_TAG && !(message & PXI_FLAG)) {
        pxi_rtc_request(s, (data >> 8) & 127u);
        return;
    }
    if (message & PXI_FLAG) {
        if (tag == PXI_CARD_BACKUP_TAG && s->pxi->card_backup)
            card_backup_request(s, data);
        return;
    }
    if (tag == PXI_WM_TAG) {
        offline_wireless_request(s, message);
        return;
    }
    /* Acknowledge wireless VRAM startup and shutdown. The ARM9 manages
       the VRAM banks. No wireless hardware is attached on the host. */
    if (tag == PXI_WVR_TAG && (data == 0x10000 || data == 0x20000)) {
        s->pxi->reply = message;
        return;
    }
    if (tag == PXI_NVRAM_TAG) {
        const unsigned index = (data >> 16) & 15;
        if (data & PXI_PACKET_START)
            memset(s->pxi->nvram_packet, 0, sizeof(s->pxi->nvram_packet));
        if (index < 6)
            s->pxi->nvram_packet[index] = (uint16_t)data;
        if (data & PXI_PACKET_END) {
            const unsigned command = s->pxi->nvram_packet[0] >> 8;
            const unsigned result = nvram_transfer(s);
            s->pxi->reply = ((PXI_PACKET_END | 0x8000u | (command << 8) | result) << 6) | tag;
        }
        return;
    }
    if (tag == PXI_MIC_TAG) {
        const unsigned index = (data >> 16) & 15;
        if (data & PXI_PACKET_START)
            memset(s->pxi->mic_packet, 0, sizeof(s->pxi->mic_packet));
        if (index < sizeof(s->pxi->mic_packet) / sizeof(s->pxi->mic_packet[0]))
            s->pxi->mic_packet[index] = (uint16_t)data;
        if (data & PXI_PACKET_END) {
            const uint16_t *packet = s->pxi->mic_packet;
            const unsigned command = (packet[0] >> 8) & 127;
            unsigned result = 0;
            if (command == 0x41) {
                const uint32_t buffer = ((uint32_t)packet[1] << 16) | packet[2];
                const uint32_t size = ((uint32_t)packet[3] << 16) | packet[4];
                const unsigned width = (packet[0] & 1) ? 2 : 1;
                const uint32_t silence = (packet[0] & 2) ? 0 : width == 1 ? 0x80 : 0x8000;
                if (buffer < NTR_RAM_BASE || buffer >= NTR_RAM_END ||
                    size < width || size > NTR_RAM_END - buffer || (buffer | size) % width) {
                    result = 2;
                } else {
                    ntr_mem_fill(s, silence, buffer, size, width);
                    ntr_store(s, 0x027fff90u, 4, buffer + size - width);
                }
            } else if (command != 0x42 && command != 0x43) {
                result = 1;
            }
            s->pxi->reply = ((PXI_PACKET_END | 0x8000u | (command << 8) | result) << 6) | tag;
        }
        return;
    }
    if (tag == PXI_POWER_TAG) {
        if (data & PXI_PACKET_START) {
            s->pxi->power_command = (data >> 8) & 127;
            s->pxi->power_argument = data & 255;
        }
        if (data & PXI_PACKET_END) {
            unsigned command = s->pxi->power_command;
            const unsigned index = s->pxi->power_argument;
            unsigned result = 0;
            if (command == 0x64 && index < sizeof(s->pxi->power_registers)) {
                s->pxi->power_registers[index] = (uint8_t)data;
            } else if (command == 0x65 && index < sizeof(s->pxi->power_registers)) {
                command = 0x70 + index;
                result = s->pxi->power_registers[index];
            } else if (command == 0x63) {
                /* PM utility commands 4–9 switch the two panel backlights. */
                const unsigned utility = data & 0xffff;
                const uint8_t mask = utility < 6 ? 4 : utility < 8 ? 8 : 12;
                if (utility >= 4 && utility <= 9) {
                    if (utility & 1)
                        s->pxi->power_registers[0] &= (uint8_t)~mask;
                    else
                        s->pxi->power_registers[0] |= mask;
                }
            }
            s->pxi->reply = ((PXI_PACKET_END | 0x8000u | (command << 8) | result) << 6) | tag;
        }
        return;
    }
    if (tag == PXI_TOUCH_TAG) {
        if (data & PXI_PACKET_START)
            s->pxi->touch_request = data & 0xffffu;
        if (data & PXI_PACKET_END) {
            const unsigned command = (s->pxi->touch_request >> 8) & 127;
            unsigned result = 0;
            if (command == TOUCH_AUTO_ON) {
                const unsigned frequency = s->pxi->touch_request & 255u;
                if (frequency && frequency <= TOUCH_MAX_FREQUENCY)
                    s->pxi->touch_frequency = frequency;
                else
                    result = 2; /* Invalid PXI parameter. */
            } else if (command == TOUCH_AUTO_OFF) {
                s->pxi->touch_frequency = 0;
                s->pxi->touch_samples_pending = 0;
            }
            s->pxi->reply = ((PXI_PACKET_END | 0x8000u | (command << 8) | result) << 6) | tag;
        }
        return;
    }
    if (tag != PXI_SOUND_TAG)
        return;
    if (s->pxi->sound_commands) {
        s->pxi->sound_commands(s, data);
        return;
    }

    uint32_t command = data;
    if (!command)
        return;
    /* Keep command completion available to hosts without a sound backend. */
    for (unsigned i = 0; command && i < SND_COMMAND_COUNT; ++i) {
        if (command < NTR_RAM_BASE || command > NTR_RAM_END - SND_COMMAND_SIZE || (command & 3))
            return;
        if (ntr_load(s, command + 4, 4, 0) == s->pxi->sound_shared_work_command) {
            const uint32_t work = ntr_load(s, command + 8, 4, 0);
            if (work >= NTR_RAM_BASE && work <= NTR_RAM_END - 4 && !(work & 3))
                s->pxi->sound_work = work;
        }
        command = ntr_load(s, command, 4, 0);
    }
    const uint32_t work = s->pxi->sound_work;
    if (!command && work)
        ntr_store(s, work, 4, ntr_load(s, work, 4, 0) + 1);
}

static bool pxi_has_input(const NtrPxi *pxi)
{
    return pxi->alarm_reply || pxi->reply || pxi->wm_reply || pxi->touch_samples_pending;
}

static void cartridge_read(NtrState *s, uint32_t offset, uint8_t *dest, uint32_t size);

static void cartridge_begin(NtrState *s)
{
    NtrCartridge *cart = s->cartridge;
    uint8_t *control_reg = cart->registers + CARD_CONTROL;
    const uint32_t control = (uint32_t)read_little(control_reg, 4);
    const uint32_t busy = UINT32_C(1) << 31;
    const unsigned length = (control >> 24) & 7;
    cart->block_pos = 0;
    cart->block_size = 0;
    if (control & busy) {
        const uint8_t *cmd = cart->registers + CARD_COMMAND;
        switch (cmd[0]) {
        case 0xb7: { /* Read data from the cartridge. */
            uint32_t offset = (uint32_t)cmd[1] << 24 | (uint32_t)cmd[2] << 16 |
                              (uint32_t)cmd[3] << 8 | cmd[4];
            /* In data mode the first 32 KiB alias the 512-byte block at 0x8000. */
            if (offset < 0x8000)
                offset = 0x8000 + (offset & 0x1ff);
            cart->block_size = length == 7 ? 4 : length ? 0x100u << length : 0;
            if (cart->block_size)
                cartridge_read(s, offset, cart->block, cart->block_size);
            break;
        }
        case 0xb8: /* Read chip ID. */
            cart->block_size = 4;
            write_little(cart->block, 4, cart->chip_id);
            break;
        default:
            ntr_fault(s, "unsupported cartridge command", cmd[0]);
        }
    }
    write_little(control_reg, 4, cart->block_size ? control | busy | CARD_READY
                                                : control & ~(busy | CARD_READY));
    /* Each word becoming ready triggers another card DMA request. NitroSDK
       programs a repeating one-word transfer even for a 512-byte block. */
    while (s->dma && cart->block_pos < cart->block_size) {
        const uint32_t before = cart->block_pos;
        for (unsigned channel = 0; channel < DMA_CHANNEL_COUNT; ++channel)
            run_dma(s, channel, 5);
        if (cart->block_pos == before)
            break; /* No DMA consumer. Leave the data ready for CPU reads. */
    }
}

static uint32_t cartridge_data(NtrState *s)
{
    NtrCartridge *cart = s->cartridge;
    if (cart->block_pos >= cart->block_size)
        return 0;
    const uint32_t value = (uint32_t)read_little(cart->block + cart->block_pos, 4);
    cart->block_pos += 4;
    if (cart->block_pos == cart->block_size) {
        uint8_t *control_reg = cart->registers + CARD_CONTROL;
        const uint32_t control = (uint32_t)read_little(control_reg, 4);
        write_little(control_reg, 4, control & ~((UINT32_C(1) << 31) | CARD_READY));
        if (read_little(cart->registers, 2) & 0x4000)
            s->irq_pending |= IRQ_CARD_COMPLETE;
    }
    return value;
}

uint32_t ntr_load(NtrState *s, uint32_t addr, unsigned width, unsigned signed_load)
{
    if (width == 2 && (addr & 1))
        ntr_fault(s, "unaligned halfword load", addr);
    const uint32_t aligned = width == 4 ? addr & ~UINT32_C(3) : addr;
    /* Instruction fetches and data loads in main RAM need no device checks.
       Keep mapped regions ahead of RAM, including any autoload windows. */
    if (aligned - NTR_RAM_BASE < NTR_RAM_SIZE) {
        const uint8_t *p = mapped_pointer(s, aligned, width);
        if (width == 1)
            return signed_load ? (uint32_t)(int8_t)p[0] : p[0];
        if (width == 2) {
            const uint16_t half = p[0] | (uint16_t)p[1] << 8;
            return signed_load ? (uint32_t)(int16_t)half : half;
        }
        const uint32_t word = (uint32_t)p[0] | (uint32_t)p[1] << 8 |
                              (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
        return ror(word, (addr & 3) * 8);
    }
    const uint32_t math_offset = aligned - MATH_BASE;
    const uint32_t dma_offset = aligned - DMA_BASE;
    const uint32_t timer_offset = aligned - TIMER_BASE;
    uint32_t value;
    const uint32_t card_offset = aligned - CARD_REG_BASE;
    if (s->cartridge && s->cartridge->chip_id && aligned == CARD_DATA && width == 4) {
        value = cartridge_data(s);
    } else if (s->cartridge && s->cartridge->chip_id &&
               card_offset <= sizeof(s->cartridge->registers) - width) {
        value = (uint32_t)read_little(s->cartridge->registers + card_offset, width);
    } else if (s->pxi && aligned == PXI_SYNC && width == 2) {
        value = s->pxi->sync | s->pxi->peer_sync;
    } else if (s->pxi && aligned == PXI_FIFO_CONTROL && width == 2) {
        value = s->pxi->fifo_control | 1u | (pxi_has_input(s->pxi) ? 0 : 0x0100);
    } else if (s->pxi && aligned == PXI_FIFO_RECV && width == 4) {
        value = s->pxi->reply;
        s->pxi->reply = 0;
        if (!value && s->pxi->wm_reply) {
            value = s->pxi->wm_reply;
            s->pxi->wm_reply = 0;
        }
        if (!value && s->pxi->alarm_reply) {
            value = s->pxi->alarm_reply;
            s->pxi->alarm_reply = 0;
        }
        if (!value && s->pxi->touch_samples_pending) {
            --s->pxi->touch_samples_pending;
            value = (TOUCH_AUTO_SAMPLE << 14) | PXI_TOUCH_TAG;
        }
    } else if (aligned == IRQ_MASTER_ENABLE && width == 4) {
        value = (uint32_t)read_little(ntr_ptr(s, aligned, 2), 2);
    } else if (width > 1 && aligned >= VRAM_CONTROL_BASE && aligned <= VRAM_CONTROL_END - width) {
        value = 0;
        for (unsigned i = 0; i < width; ++i)
            value |= ntr_load(s, aligned + i, 1, 0) << (i * 8);
    } else if (s->irq_vector && aligned - IRQ_FLAGS <= 4 - width) {
        const uint32_t mask = UINT32_MAX >> (32 - width * 8);
        value = (s->irq_pending >> ((aligned - IRQ_FLAGS) * 8)) & mask;
    } else if (s->dma && dma_offset <= sizeof(s->dma->registers) - width) {
        value = (uint32_t)read_little(s->dma->registers + dma_offset, width);
    } else if (s->timers && width >= 2 && timer_offset < TIMER_SIZE * TIMER_COUNT) {
        update_timers(s);
        const NtrTimer *timer = &s->timers->channels[timer_offset / TIMER_SIZE];
        if (width == 4)
            value = timer->count | ((uint32_t)timer->control << 16);
        else
            value = timer_offset % TIMER_SIZE == 0 ? timer->count : timer->control;
    } else if (s->math && math_offset <= sizeof(s->math->registers) - width) {
        value = (uint32_t)read_little(s->math->registers + math_offset, width);
    } else if (s->write_io && aligned >= 0x04000400u && aligned < 0x040005ccu) {
        /* The SDK reads back write-only geometry ports as a write barrier. */
        value = 0;
    } else if (s->wait_interrupt && (aligned & 0xfffff000u) == 0x04004000u) {
        /* DSi-only configuration registers read as zero on the DS. */
        value = 0;
    } else if (s->wait_interrupt && aligned >= 0x08000000u && aligned < 0x0a000000u) {
        /* This guest has no Slot-2 cartridge bus connected. */
        value = UINT32_MAX >> (32 - width * 8);
    } else {
        const volatile uint8_t *bytes = mapped_pointer(s, aligned, width);
        if (bytes)
            value = (uint32_t)read_little(bytes, width);
        else if (width == 4)
            value = ntr_load(s, aligned, 2, 0) | (ntr_load(s, aligned + 2, 2, 0) << 16);
        else
            ntr_fault(s, "unmapped guest address", aligned);
    }
    /* The host consumes geometry commands synchronously. The FIFO is
       always empty and below half capacity, including on halfword reads. */
    if (s->write_io && aligned + width == GX_STATUS + 4)
        value |= 6u << (width * 8 - 8);
    if (width == 4)
        return ror(value, (addr & 3) * 8);
    if (signed_load && value >> (width * 8 - 1))
        value |= UINT32_MAX << (width * 8);
    return value;
}

void ntr_store(NtrState *s, uint32_t addr, unsigned width, uint32_t value)
{
    if (width == 2 && (addr & 1))
        ntr_fault(s, "unaligned halfword store", addr);
    const uint32_t aligned = width == 4 ? addr & ~UINT32_C(3) : addr;
    if (aligned - NTR_RAM_BASE < NTR_RAM_SIZE) {
        write_little(mapped_pointer(s, aligned, width), width, value);
        return;
    }
    const uint32_t math_offset = aligned - MATH_BASE;
    const uint32_t dma_offset = aligned - DMA_BASE;
    const uint32_t timer_offset = aligned - TIMER_BASE;
    const uint32_t card_offset = aligned - CARD_REG_BASE;
    if (s->cartridge && s->cartridge->chip_id &&
        card_offset <= sizeof(s->cartridge->registers) - width) {
        write_little(s->cartridge->registers + card_offset, width, value);
        if (card_offset < CARD_COMMAND && card_offset + width == CARD_COMMAND)
            cartridge_begin(s);
    } else if (s->pxi && aligned == PXI_SYNC && width == 2) {
        s->pxi->sync = value & 0x4f00u;
        /* The ARM7 SDK advances its countdown after the ARM9 echoes each value. */
        if (s->pxi->peer_sync && ((value >> 8) & 15) == s->pxi->peer_sync)
            --s->pxi->peer_sync;
    } else if (s->pxi && aligned == PXI_FIFO_CONTROL && width == 2) {
        s->pxi->fifo_control = value & 0x8404u;
    } else if (s->pxi && aligned == PXI_FIFO_SEND && width == 4) {
        pxi_send(s, value);
    } else if (aligned == IRQ_MASTER_ENABLE && width == 4) {
        write_little(ntr_ptr(s, aligned, 2), 2, value);
    } else if (width > 1 && aligned >= VRAM_CONTROL_BASE && aligned <= VRAM_CONTROL_END - width) {
        for (unsigned i = 0; i < width; ++i)
            ntr_store(s, aligned + i, 1, value >> (i * 8));
    } else if (s->irq_vector && aligned - IRQ_FLAGS <= 4 - width) {
        const uint32_t mask = UINT32_MAX >> (32 - width * 8);
        s->irq_pending &= ~((value & mask) << ((aligned - IRQ_FLAGS) * 8));
    } else if (s->dma && dma_offset <= sizeof(s->dma->registers) - width) {
        write_little(s->dma->registers + dma_offset, width, value);
        const unsigned channel = dma_offset / DMA_CHANNEL_SIZE;
        if (channel < DMA_CHANNEL_COUNT && dma_offset % DMA_CHANNEL_SIZE + width == DMA_CHANNEL_SIZE) {
            run_dma(s, channel, 0);
            /* The host consumes geometry FIFO writes synchronously, so a
               FIFO-triggered DMA can transfer its entire buffer now. */
            run_dma(s, channel, 7);
        }
    } else if (s->timers && width >= 2 && timer_offset < TIMER_SIZE * TIMER_COUNT) {
        timer_store(s, timer_offset, width, value);
    } else if (s->math && math_offset <= sizeof(s->math->registers) - width) {
        math_store(s->math->registers, math_offset, width, value);
    } else if ((aligned >> 24) != 4 || !s->write_io || !s->write_io(aligned, width, value)) {
        volatile uint8_t *bytes = mapped_pointer(s, aligned, width);
        if (bytes) {
            write_little(bytes, width, value);
        } else if (width == 4 && mapped_pointer(s, aligned, 2) && mapped_pointer(s, aligned + 2, 2)) {
            ntr_store(s, aligned, 2, value);
            ntr_store(s, aligned + 2, 2, value >> 16);
        } else {
            ntr_fault(s, "unmapped guest address", aligned);
        }
    }
}

/* MI memory calls can span adjacent guest ranges with separate host backing. */
void ntr_mem_copy(NtrState *s, uint32_t source, uint32_t dest, uint32_t size, unsigned width)
{
    for (uint32_t i = 0; i < size / width; ++i) {
        const uint32_t offset = i * width;
        ntr_store(s, dest + offset, width, ntr_load(s, source + offset, width, 0));
    }
}

void ntr_mem_fill(NtrState *s, uint32_t value, uint32_t dest, uint32_t size, unsigned width)
{
    for (uint32_t i = 0; i < size / width; ++i)
        ntr_store(s, dest + i * width, width, value);
}

void ntr_multiple(NtrState *s, unsigned base, unsigned mask, unsigned flags)
{
    const unsigned exception = (flags & 5) == 5 && (mask & 0x8000);
    const unsigned user_regs = (flags & 4) && !exception;
    unsigned count = 0;
    for (unsigned bits = mask; bits; bits &= bits - 1)
        ++count;
    uint32_t original = s->r[base];
    uint32_t addr = original;
    if (addr & 3)
        ntr_fault(s, "unaligned block transfer", addr);
    if (flags & 8)  /* Increment */
        addr += (flags & 16) ? 4 : 0;
    else
        addr -= 4 * (count - ((flags & 16) ? 0 : 1));
    uint32_t pc = 0;
    const unsigned bank = user_regs ? register_bank(s, s->cpsr_control & 31) : 0;
    const bool banked_base = (bank && base >= 13) || (bank == 1 && base >= 8);
    for (unsigned i = 0; i < 16; ++i) {
        if (!(mask & (1u << i)))
            continue;
        uint32_t *reg = &s->r[i];
        if (bank && i == 13)
            reg = &s->banked_sp[0];
        else if (bank && i == 14)
            reg = &s->banked_lr[0];
        else if (bank == 1 && i >= 8 && i <= 12)
            reg = &s->fiq_high[i - 8];
        if (flags & 1)
            *(i == 15 ? &pc : reg) = ntr_load(s, addr, 4, 0);
        else
            ntr_store(s, addr, 4, *reg + (i == 15 ? 4u : 0u));
        addr += 4;
    }
    /* The NitroSDK IRQ restore includes its unbanked base in the user register load. */
    const bool restores_base = user_regs && (flags & 1) && (mask & (1u << base)) && !banked_base;
    if ((flags & 2) && !restores_base)
        s->r[base] = (flags & 8) ? original + 4 * count : original - 4 * count;
    if ((flags & 1) && (mask & 0x8000)) {
        if (exception)
            exception_return(s, pc);
        else
            ntr_jump(s, pc, -1);
    }
}

enum { OVERLAY_ABSENT, OVERLAY_LOADED, OVERLAY_STARTED };

uint64_t ntr_sound_ticks(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
        return 0;
    // NitroSDK OSTick uses the system clock divided by 64.
    const uint64_t hz = 33513982;
    return ((uint64_t)now.tv_sec * hz + now.tv_nsec * hz / 1000000000) / 64;
}

static void poll_sound_alarms(NtrPxi *pxi)
{
    const uint64_t now = ntr_sound_ticks();
    for (unsigned i = 0; i < 8; ++i) {
        if (!(pxi->active_alarms & (1u << i)) || now < pxi->alarms[i].deadline)
            continue;
        pxi->alarm_reply = ((pxi->alarms[i].id << 8 | i) << 6) | PXI_SOUND_TAG;
        if (pxi->alarms[i].period)
            pxi->alarms[i].deadline += pxi->alarms[i].period;
        else
            pxi->active_alarms &= ~(1u << i);
        break;
    }
}

static void poll_irq(NtrState *s)
{
    if (!s->irq_vector || !s->wait_interrupt)
        return;
    if ((++s->irq_poll & 1023u) == 0 && s->timers && s->timers->enabled)
        update_timers(s);
    if (s->irq_poll == POLLED_VBLANK_DISPATCHES) {
        s->irq_poll = 0;
        if ((ntr_load(s, IRQ_ENABLE, 4, 0) & IRQ_VBLANK) &&
            (ntr_load(s, DISPLAY_STATUS, 2, 0) & VBLANK_STATUS_IRQ))
            ntr_wait_irq(s, 0, IRQ_VBLANK);
    }
    if (!(s->irq_poll & 1023u) && s->pxi && s->pxi->active_alarms && !s->pxi->alarm_reply)
        poll_sound_alarms(s->pxi);
    if (s->pxi && pxi_has_input(s->pxi) && (s->pxi->fifo_control & 0x0400))
        s->irq_pending |= IRQ_PXI_RECV;
    if (s->write_io && !(s->irq_poll & 63u) && (ntr_load(s, IRQ_ENABLE, 4, 0) & IRQ_GX_FIFO)) {
        const unsigned mode = ntr_load(s, GX_STATUS, 4, 0) >> 30;
        if (mode == 1 || mode == 2)
            s->irq_pending |= IRQ_GX_FIFO;
    }
    if (!s->irq_pending || (s->cpsr_control & 0x80) ||
        !ntr_load(s, IRQ_MASTER_ENABLE, 4, 0) ||
        !(s->irq_pending & ntr_load(s, IRQ_ENABLE, 4, 0)))
        return;

    const uint32_t status = ntr_mrs(s, 0);
    const uint32_t next = (s->pc & ~UINT32_C(1)) + 4;
    const uint32_t handler = ntr_load(s, s->irq_vector, 4, 0);
    ntr_msr(s, (status & 0x40) | 0x92, 1, 0);
    ntr_msr(s, status, 15, 1);
    s->r[14] = next;
    ntr_multiple(s, 13, 0x500f, 18); /* BIOS IRQ prologue saves r0-r3, r12 and lr. */
    s->r[14] = IRQ_RETURN;
    ntr_jump(s, handler, -1);
    s->pc = s->next;
}

void ntr_execute(NtrState *s)
{
    /* Overlay addresses are fixed even when the guest loads new images. */
    uint32_t first_overlay = UINT32_MAX;
    for (size_t i = 0; i < s->overlay_count; ++i)
        if (s->overlays[i].base < first_overlay)
            first_overlay = s->overlays[i].base;

    while (s->pc != NTR_RETURN) {
        if (s->pc == IRQ_RETURN) {
            ntr_multiple(s, 13, 0x500f, 11);
            exception_return(s, s->r[14] - 4);
            s->pc = s->next;
            continue;
        }
        poll_irq(s);
        NtrStep step = s->main_step;
        uint32_t pc = s->pc & ~UINT32_C(1);
        /* Only a few overlays run at once. Search their compact state bytes
           so inactive descriptors stay out of the dispatch loop. */
        for (size_t i = 0; pc >= first_overlay && i < s->overlay_count; ++i) {
            const uint8_t *active = memchr(s->overlay_state + i, OVERLAY_STARTED,
                                           s->overlay_count - i);
            if (!active)
                break;
            i = (size_t)(active - s->overlay_state);
            const NtrOverlay *overlay = &s->overlays[i];
            if (pc >= overlay->base && pc - overlay->base < overlay->size) {
                step = overlay->step;
                break;
            }
        }
        if (step == s->main_step) {
            for (size_t i = 0; i < s->region_count; ++i) {
                const NtrRegion *region = &s->regions[i];
                if (region->step && pc >= region->base && pc - region->base < region->size) {
                    step = region->step;
                    break;
                }
            }
        }
        step(s);
    }
}

static void cartridge_read(NtrState *s, uint32_t offset, uint8_t *dest, uint32_t size)
{
    NtrCartridge *cart = s->cartridge;
    if (!cart || !cart->path || !*cart->path)
        ntr_fault(s, "cartridge path is unavailable", offset);
    if (!cart->stream) {
        cart->stream = fopen(cart->path, "rb");
        if (!cart->stream) {
            perror(cart->path);
            ntr_fault(s, "could not open cartridge image", offset);
        }
        if (fseek(cart->stream, 0, SEEK_END) != 0)
            ntr_fault(s, "could not seek in cartridge image", offset);
        const long end = ftell(cart->stream);
        if (end < 0)
            ntr_fault(s, "could not size cartridge image", offset);
        cart->size = (uint64_t)end;
    }
    if ((uint64_t)offset + size > cart->size)
        ntr_fault(s, "cartridge read extends past end of image", offset);
    if (fseek(cart->stream, (long)offset, SEEK_SET) != 0)
        ntr_fault(s, "could not seek in cartridge image", offset);
    if (fread(dest, 1, size, cart->stream) != size)
        ntr_fault(s, "short cartridge read", offset);
}

void ntr_card_read(NtrState *s, uint32_t offset, uint32_t dest, uint32_t size)
{
    if (size)
        cartridge_read(s, offset, ntr_ptr(s, dest, size), size);
}

void ntr_card_read_async(NtrState *s, uint32_t offset, uint32_t dest, uint32_t size)
{
    const uint32_t callback = ntr_load(s, s->r[13], 4, 0);
    const uint32_t argument = ntr_load(s, s->r[13] + 4u, 4, 0);
    ntr_card_read(s, offset, dest, size);
    if (callback) {
        NtrState call = *s;
        ntr_jump(&call, callback, -1);
        call.pc = call.next;
        call.r[0] = argument;
        call.r[14] = NTR_RETURN;
        ntr_execute(&call);
    }
}

void ntr_card_read_internal(NtrState *s)
{
    if (ntr_load(s, s->r[13] + 8u, 4, 0))
        ntr_card_read_async(s, s->r[1], s->r[2], s->r[3]);
    else
        ntr_card_read(s, s->r[1], s->r[2], s->r[3]);
}

static size_t overlay_index(const NtrState *s, uint32_t target, uint32_t id)
{
    if (target == 0) {
        for (size_t i = 0; i < s->overlay_count; ++i)
            if (s->overlays[i].id == id)
                return i;
    }
    return s->overlay_count;
}

static size_t overlay_from_info(NtrState *s, uint32_t info)
{
    uint32_t id = ntr_load(s, info, 4, 0);
    uint32_t target = ntr_load(s, info + 32, 4, 0);
    size_t index = overlay_index(s, target, id);
    if (index < s->overlay_count && ntr_load(s, info + 4, 4, 0) != s->overlays[index].base)
        ntr_fault(s, "relocated overlay", id);
    return index;
}

static void load_overlay(NtrState *s, size_t index)
{
    const NtrOverlay *overlay = &s->overlays[index];
    uint32_t end = overlay->base + overlay->size + overlay->bss;
    for (size_t i = 0; i < s->overlay_count; ++i) {
        const NtrOverlay *other = &s->overlays[i];
        if (other->base < end && overlay->base < other->base + other->size + other->bss)
            s->overlay_state[i] = OVERLAY_ABSENT;
    }
    uint8_t *dest = ntr_ptr(s, overlay->base, overlay->size + overlay->bss);
    memcpy(dest, overlay->image, overlay->size);
    memset(dest + overlay->size, 0, overlay->bss);
    s->overlay_state[index] = OVERLAY_LOADED;
}

static void start_overlay(NtrState *s, size_t index)
{
    const NtrOverlay *overlay = &s->overlays[index];
    if (s->overlay_state[index] != OVERLAY_LOADED)
        ntr_fault(s, "overlay image is not ready to start", overlay->id);
    s->overlay_state[index] = OVERLAY_STARTED;
    for (uint32_t addr = overlay->init_begin; addr < overlay->init_end; addr += 4) {
        uint32_t target = ntr_load(s, addr, 4, 0);
        if (target) {
            NtrState call = *s;
            call.pc = target;
            call.r[14] = NTR_RETURN;
            ntr_execute(&call);
        }
    }
}

uint32_t ntr_overlay_info(NtrState *s, uint32_t info, uint32_t target, uint32_t id)
{
    size_t index = overlay_index(s, target, id);
    if (index == s->overlay_count)
        return 0;
    const NtrOverlay *o = &s->overlays[index];
    uint32_t words[] = {o->id, o->base, o->size, o->bss, o->init_begin, o->init_end,
                        o->file_id, o->flags, target, o->file_begin, o->file_end - o->file_begin};
    ntr_ptr(s, info, sizeof(words));
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
        ntr_store(s, info + (uint32_t)i * 4, 4, words[i]);
    return 1;
}

uint32_t ntr_overlay_image(NtrState *s, uint32_t info)
{
    size_t index = overlay_from_info(s, info);
    if (index == s->overlay_count)
        return 0;
    load_overlay(s, index);
    return 1;
}

void ntr_overlay_start(NtrState *s, uint32_t info)
{
    size_t index = overlay_from_info(s, info);
    if (index == s->overlay_count)
        ntr_fault(s, "unknown overlay info", info);
    /* A guest-side asynchronous read bypasses ntr_overlay_image. Install
       the expanded image before dispatching its initializers. */
    if (s->overlay_state[index] == OVERLAY_ABSENT)
        load_overlay(s, index);
    start_overlay(s, index);
}

uint32_t ntr_overlay_unload_image(NtrState *s, uint32_t info)
{
    size_t index = overlay_from_info(s, info);
    if (index == s->overlay_count)
        return 0;
    s->overlay_state[index] = OVERLAY_ABSENT;
    return 1;
}

uint32_t ntr_overlay_load(NtrState *s, uint32_t target, uint32_t id)
{
    size_t index = overlay_index(s, target, id);
    if (index == s->overlay_count)
        return 0;
    load_overlay(s, index);
    start_overlay(s, index);
    return 1;
}

uint32_t ntr_overlay_unload(NtrState *s, uint32_t target, uint32_t id)
{
    size_t index = overlay_index(s, target, id);
    if (index == s->overlay_count)
        return 0;
    s->overlay_state[index] = OVERLAY_ABSENT;
    return 1;
}
