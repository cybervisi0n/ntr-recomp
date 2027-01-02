#include "ntr_runtime.h"
#include <string.h>
#include <nitro/types.h>
#include <nitro/hw/X86/mmap_global.h>
#include <nitro/hw/X86/mmap_main.h>
#include <nitro/hw/X86/mmap_shared.h>
#include <nitro/hw/X86/mmap_vram.h>
#include <nitro/hw/X86/ioreg_G2.h>
#include <nitro/hw/X86/ioreg_G2S.h>
#include <nitro/hw/X86/ioreg_G3.h>
#include <nitro/hw/X86/ioreg_G3X.h>
#include <nitro/hw/X86/ioreg_GX.h>
#include <nitro/hw/X86/ioreg_GXS.h>
#include <nitro/hw/X86/ioreg_MI.h>
#include <nitro/hw/X86/ioreg_OS.h>
#include <nitro/hw/X86/ioreg_PAD.h>
#include <nitro/os/common/interrupt.h>
#include <nitro/gx/g3imm.h>
#include <nitro/spi/ARM9/tp.h>
#include <simulator/drawmsg.h>
#include <simulator/sim.h>
#include <simulator/sim_g3_c_bridge.h>

static uint8_t *map_memory(uint32_t address, size_t size)
{
    /* The native adapter starts the application directly, without running
       the DS firmware's Slot-2 detection. */
    static uint16_t post_flag;
    static const struct MemoryRegion {
        uint32_t base, size;
        volatile void *host;
    } registers[] = {
#define REGION(base, object) {base, sizeof(object), &(object)}
#define REGISTER(name, object) REGION(0x04000000u + REG_##name##_OFFSET, object)
#define DISPLAY_PAIR(name) REGISTER(name, s_reg_G2_##name), REGISTER(DB_##name, s_reg_G2S_DB_##name)
#define G3_TABLE(name, index) REGISTER(name##_##index, s_reg_G3X_##name##_##index)
        /* The dispatcher polls both enables while an IRQ is pending. */
        REGISTER(IME, s_reg_OS_IME),
        REGISTER(IE, s_reg_OS_IE),
        REGISTER(DISPCNT, s_reg_GX_DISPCNT),
        REGISTER(DISPCAPCNT, s_reg_GX_DISPCAPCNT),
        REGISTER(DISP_MMEM_FIFO, s_reg_GX_DISP_MMEM_FIFO),
        REGISTER(DISPSTAT, s_reg_GX_DISPSTAT),
        REGISTER(VCOUNT, s_reg_GX_VCOUNT),
        REGISTER(DB_DISPCNT, s_reg_GXS_DB_DISPCNT),
        DISPLAY_PAIR(BG0CNT),
        DISPLAY_PAIR(BG1CNT),
        DISPLAY_PAIR(BG2CNT),
        DISPLAY_PAIR(BG3CNT),
        DISPLAY_PAIR(BG0OFS),
        DISPLAY_PAIR(BG1OFS),
        DISPLAY_PAIR(BG2OFS),
        DISPLAY_PAIR(BG3OFS),
        DISPLAY_PAIR(BG2PA),
        DISPLAY_PAIR(BG2PB),
        DISPLAY_PAIR(BG2PC),
        DISPLAY_PAIR(BG2PD),
        DISPLAY_PAIR(BG2X),
        DISPLAY_PAIR(BG2Y),
        DISPLAY_PAIR(BG3PA),
        DISPLAY_PAIR(BG3PB),
        DISPLAY_PAIR(BG3PC),
        DISPLAY_PAIR(BG3PD),
        DISPLAY_PAIR(BG3X),
        DISPLAY_PAIR(BG3Y),
        DISPLAY_PAIR(WIN0H),
        DISPLAY_PAIR(WIN1H),
        DISPLAY_PAIR(WIN0V),
        DISPLAY_PAIR(WIN1V),
        DISPLAY_PAIR(WININ),
        DISPLAY_PAIR(WINOUT),
        DISPLAY_PAIR(MOSAIC),
        DISPLAY_PAIR(BLDCNT),
        DISPLAY_PAIR(BLDALPHA),
        DISPLAY_PAIR(BLDY),
        REGISTER(MASTER_BRIGHT, s_reg_GX_MASTER_BRIGHT),
        REGISTER(DB_MASTER_BRIGHT, s_reg_GXS_DB_MASTER_BRIGHT),
        REGISTER(POWCNT, s_reg_GX_POWCNT),
        REGISTER(VRAMCNT_A, s_reg_GX_VRAMCNT_A),
        REGISTER(VRAMCNT_B, s_reg_GX_VRAMCNT_B),
        REGISTER(VRAMCNT_C, s_reg_GX_VRAMCNT_C),
        REGISTER(VRAMCNT_D, s_reg_GX_VRAMCNT_D),
        REGISTER(VRAMCNT_E, s_reg_GX_VRAMCNT_E),
        REGISTER(VRAMCNT_F, s_reg_GX_VRAMCNT_F),
        REGISTER(VRAMCNT_G, s_reg_GX_VRAMCNT_G),
        REGISTER(VRAMCNT_WRAM, s_reg_GX_VRAMCNT_WRAM),
        REGISTER(VRAMCNT_H, s_reg_GX_VRAMCNT_H),
        REGISTER(VRAMCNT_I, s_reg_GX_VRAMCNT_I),
        REGISTER(DISP3DCNT, s_reg_G3X_DISP3DCNT),
        G3_TABLE(EDGE_COLOR, 0), G3_TABLE(EDGE_COLOR, 1),
        G3_TABLE(EDGE_COLOR, 2), G3_TABLE(EDGE_COLOR, 3),
        REGISTER(ALPHA_TEST_REF, s_reg_G3X_ALPHA_TEST_REF),
        REGISTER(CLEAR_COLOR, s_reg_G3X_CLEAR_COLOR),
        REGISTER(CLEAR_DEPTH, s_reg_G3X_CLEAR_DEPTH),
        REGISTER(CLRIMAGE_OFFSET, s_reg_G3X_CLRIMAGE_OFFSET),
        REGISTER(FOG_COLOR, s_reg_G3X_FOG_COLOR),
        REGISTER(FOG_OFFSET, s_reg_G3X_FOG_OFFSET),
        G3_TABLE(FOG_TABLE, 0), G3_TABLE(FOG_TABLE, 1), G3_TABLE(FOG_TABLE, 2), G3_TABLE(FOG_TABLE, 3),
        G3_TABLE(FOG_TABLE, 4), G3_TABLE(FOG_TABLE, 5), G3_TABLE(FOG_TABLE, 6), G3_TABLE(FOG_TABLE, 7),
        G3_TABLE(TOON_TABLE, 0), G3_TABLE(TOON_TABLE, 1), G3_TABLE(TOON_TABLE, 2), G3_TABLE(TOON_TABLE, 3),
        G3_TABLE(TOON_TABLE, 4), G3_TABLE(TOON_TABLE, 5), G3_TABLE(TOON_TABLE, 6), G3_TABLE(TOON_TABLE, 7),
        G3_TABLE(TOON_TABLE, 8), G3_TABLE(TOON_TABLE, 9), G3_TABLE(TOON_TABLE, 10), G3_TABLE(TOON_TABLE, 11),
        G3_TABLE(TOON_TABLE, 12), G3_TABLE(TOON_TABLE, 13), G3_TABLE(TOON_TABLE, 14), G3_TABLE(TOON_TABLE, 15),
        REGISTER(GXSTAT, s_reg_G3X_GXSTAT),
        G3_TABLE(CLIPMTX_RESULT, 0), G3_TABLE(CLIPMTX_RESULT, 1), G3_TABLE(CLIPMTX_RESULT, 2),
        G3_TABLE(CLIPMTX_RESULT, 3), G3_TABLE(CLIPMTX_RESULT, 4), G3_TABLE(CLIPMTX_RESULT, 5),
        G3_TABLE(CLIPMTX_RESULT, 6), G3_TABLE(CLIPMTX_RESULT, 7), G3_TABLE(CLIPMTX_RESULT, 8),
        G3_TABLE(CLIPMTX_RESULT, 9), G3_TABLE(CLIPMTX_RESULT, 10), G3_TABLE(CLIPMTX_RESULT, 11),
        G3_TABLE(CLIPMTX_RESULT, 12), G3_TABLE(CLIPMTX_RESULT, 13), G3_TABLE(CLIPMTX_RESULT, 14),
        G3_TABLE(CLIPMTX_RESULT, 15),
        G3_TABLE(VECMTX_RESULT, 0), G3_TABLE(VECMTX_RESULT, 1), G3_TABLE(VECMTX_RESULT, 2),
        G3_TABLE(VECMTX_RESULT, 3), G3_TABLE(VECMTX_RESULT, 4), G3_TABLE(VECMTX_RESULT, 5),
        G3_TABLE(VECMTX_RESULT, 6), G3_TABLE(VECMTX_RESULT, 7), G3_TABLE(VECMTX_RESULT, 8),
        REGISTER(DISP_1DOT_DEPTH, s_reg_G3X_DISP_1DOT_DEPTH),
        REGISTER(EXMEMCNT, s_reg_MI_EXMEMCNT),
        REGISTER(IF, s_reg_OS_IF),
        REGISTER(KEYINPUT, s_reg_PAD_KEYINPUT),
        REGISTER(KEYCNT, s_reg_PAD_KEYCNT),
        REGION(0x04000300u, post_flag),
        REGISTER(SWAP_BUFFERS, s_reg_G3_SWAP_BUFFERS),
    };
    static const struct MemoryRegion video[] = {
        REGION(0x05000000u, s_HW_BG_PLTT),
        REGION(0x05000200u, s_HW_OBJ_PLTT),
        REGION(0x05000400u, s_HW_DB_BG_PLTT),
        REGION(0x05000600u, s_HW_DB_OBJ_PLTT),
        REGION(0x06000000u, s_HW_BG_VRAM),
        REGION(0x06200000u, s_HW_DB_BG_VRAM),
        REGION(0x06400000u, s_HW_OBJ_VRAM),
        REGION(0x06600000u, s_HW_DB_OBJ_VRAM),
        REGION(0x06800000u, s_HW_LCDC_VRAM),
        REGION(0x07000000u, s_HW_OAM),
        REGION(0x07000400u, s_HW_DB_OAM),
#undef REGISTER
#undef DISPLAY_PAIR
#undef G3_TABLE
#undef REGION
    };
    if (address >= 0x027ff000u && address < 0x02800000u && size <= 0x02800000u - address)
        return (uint8_t *)HW_MAIN_MEM_SHARED + (address - 0x027ff000u);
    if (address >= 0x06000000u && address < 0x06800000u) {
        const size_t view_sizes[] = {sizeof(s_HW_BG_VRAM), sizeof(s_HW_DB_BG_VRAM),
                                     sizeof(s_HW_OBJ_VRAM), sizeof(s_HW_DB_OBJ_VRAM)};
        const uint32_t window = address & 0xffe00000u;
        address = window + (address - window) % view_sizes[(window - 0x06000000u) >> 21];
    }
    /* Palette, VRAM and OAM transfers never touch the register table. */
    const struct MemoryRegion *regions = address >= 0x05000000u ? video : registers;
    const size_t count = (address >= 0x05000000u ? sizeof(video) : sizeof(registers)) / sizeof(*regions);
    for (size_t i = 0; i < count; ++i) {
        if (address < regions[i].base)
            continue;
        uint32_t offset = address - regions[i].base;
        if (offset < regions[i].size && size <= regions[i].size - offset)
            return (uint8_t *)regions[i].host + offset;
    }
    return NULL;
}

static void sample_extended_keys(void)
{
    /* The native simulator's system work and the guest's shared RAM are separate. */
    const uint16_t keys = *(const volatile uint16_t *)HW_BUTTON_XY_BUF;
    uint8_t *sample = map_memory(0x027fffa8u, 2);
    sample[0] = (uint8_t)keys;
    sample[1] = (uint8_t)(keys >> 8);
}

static void init_firmware_settings(void)
{
    /* The host supplies LCD coordinates as raw samples. Give the guest SDK
       two calibration points whose raw and display coordinates agree. */
    static const uint8_t points[] = {
        32, 0, 32, 0, 32, 32,
        224, 0, 160, 0, 224, 160,
    };
    memcpy(map_memory(0x027ffcd8u, sizeof(points)), points, sizeof(points));

    /* Guest OS_GetMacAddress reads six bytes after the firmware user settings. */
    const uint8_t *mac = SIM_GetConfigPtr()->macAddr;
    memcpy(map_memory(0x027ffcf4u, 6), mac, 6);
}

#ifdef NTR_WRAP_GRAPHICS
/* DS 4x4 compression uses the same two-bit texel footprint as PLTT4.
   Its block descriptors are in texture slot 1, not in the texel stream. */
static uint32_t texture_param;
extern void __real__ZN3SIM2G34Util10DecodeTex4EPhPtS2_jjh(uint8_t *, uint16_t *, uint8_t *,
                                                          unsigned, unsigned, uint8_t);

void __wrap__ZN3SIM2G34Util10DecodeTex4EPhPtS2_jjh(uint8_t *tex, uint16_t *palette, uint8_t *out,
                                                    unsigned width, unsigned height, uint8_t color0)
{
    if (((texture_param >> 26) & 7) != GX_TEXFMT_COMP4x4) {
        __real__ZN3SIM2G34Util10DecodeTex4EPhPtS2_jjh(tex, palette, out, width, height, color0);
        return;
    }
    const unsigned offset = (texture_param & 0xffff) * 8;
    const uintptr_t descriptors = (uintptr_t)tex - offset + 0x20000 +
                                  ((offset & 0x40000) >> 2) + ((offset & 0x1ffff) >> 1);
    if (descriptors < HW_LCDC_VRAM || descriptors + width * height / 8 > HW_LCDC_VRAM_END) {
        memset(out, 0, width * height * 4);
        return;
    }
    const uint16_t *info = (const uint16_t *)descriptors;
    for (unsigned y = 0; y < height; y += 4) {
        for (unsigned x = 0; x < width; x += 4) {
            const unsigned block = *info++, mode = block >> 14;
            const uintptr_t base = (uintptr_t)palette + (block & 0x3fff) * 4;
            uint8_t colors[4][4] = {0};
            if (base >= HW_LCDC_VRAM && base + 8 <= HW_LCDC_VRAM_END) {
                uint16_t rgb[4];
                unsigned count = ntr_texture_block_palette(mode, (const uint16_t *)base, rgb);
                for (unsigned i = 0; i < count; ++i) {
                    SIM_u16ToRGB(rgb[i], &colors[i][0], &colors[i][1], &colors[i][2]);
                    colors[i][3] = 255;
                }
            }
            for (unsigned row = 0; row < 4; ++row) {
                unsigned indices = *tex++;
                for (unsigned col = 0; col < 4; ++col, indices >>= 2)
                    memcpy(out + ((y + row) * width + x + col) * 4, colors[indices & 3], 4);
            }
        }
    }
}

/* libntr retains the extended palette slot in OBJLine, but its compositor
   masks the pixel to eight bits before looking up a standard color. Resolve
   the full index for OBJ pixels only, leaving windows and backgrounds alone. */
extern uint32_t OBJLine[2][256];
extern uint8_t oam0Tex[], oam1Tex[], oam2Tex[], oam3Tex[];
extern uint8_t oam0sTex[], oam1sTex[], oam2sTex[], oam3sTex[];
extern void __real__Z15G2SIM_PlotPixelPhhhhjji(uint8_t *, uint8_t, uint8_t, uint8_t,
                                             unsigned, unsigned, int);

void __wrap__Z15G2SIM_PlotPixelPhhhhjji(uint8_t *buf, uint8_t r, uint8_t g, uint8_t b,
                                       unsigned x, unsigned y, int sub)
{
    const uint8_t *bank = NULL;
    if (buf == oam0Tex || buf == oam1Tex || buf == oam2Tex || buf == oam3Tex) {
        if ((s_reg_GX_VRAMCNT_F & 0x87) == 0x85)
            bank = (const uint8_t *)HW_LCDC_VRAM_F;
        else if ((s_reg_GX_VRAMCNT_G & 0x87) == 0x85)
            bank = (const uint8_t *)HW_LCDC_VRAM_G;
    } else if ((buf == oam0sTex || buf == oam1sTex || buf == oam2sTex || buf == oam3sTex) &&
               (s_reg_GX_VRAMCNT_I & 0x83) == 0x83) {
        bank = (const uint8_t *)HW_LCDC_VRAM_I;
    }
    if (bank && x < 256) {
        const uint32_t pixel = OBJLine[sub != 0][x];
        if (!(pixel & 0x40001000u)) {
            const uint8_t *color = bank + 2 * (pixel & 0xfff);
            SIM_u16ToRGB(color[0] | (color[1] << 8), &r, &g, &b);
        }
    }
    __real__Z15G2SIM_PlotPixelPhhhhjji(buf, r, g, b, x, y, sub);
}
#endif

static const uint8_t *single_extended_obj_palette(uint32_t display, const uint8_t *oam,
                                                  size_t size, const uint8_t *bank)
{
    if (!bank || (display & 0x80001000u) != 0x80001000u)
        return NULL;
    static const unsigned heights[3][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}};
    int slot = -1;
    for (size_t i = 0; i < size; i += 8) {
        const unsigned attr0 = oam[i] | ((unsigned)oam[i + 1] << 8);
        const unsigned attr1 = oam[i + 2] | ((unsigned)oam[i + 3] << 8);
        const unsigned shape = attr0 >> 14;
        if ((attr0 & 0x300) == 0x200 || shape >= 3)
            continue;
        const unsigned height = heights[shape][attr1 >> 14] << ((attr0 & 0x300) == 0x300);
        const unsigned y = attr0 & 255;
        if (y >= GX_LCD_SIZE_Y && y + height <= 256)
            continue;
        const unsigned mode = (attr0 >> 10) & 3;
        if (mode >= 2)
            continue; /* Window and direct-color sprites do not use a palette. */
        const int sprite_slot = oam[i + 5] >> 4;
        if (!(attr0 & 0x2000) || (slot >= 0 && slot != sprite_slot))
            return NULL;
        slot = sprite_slot;
    }
    return slot < 0 ? NULL : bank + slot * 512;
}

static void wait_interrupt(unsigned clear, uint32_t mask)
{
    const unsigned bank_mode = 0x87;
    const unsigned extended_palette = 0x84;
    if ((s_reg_GX_VRAMCNT_E & bank_mode) == extended_palette) {
        s_SIM_GXBgExtPltt = GX_VRAM_BGEXTPLTT_0123_E;
    } else {
        unsigned banks = 0;
        if ((s_reg_GX_VRAMCNT_F & bank_mode) == extended_palette)
            banks |= GX_VRAM_F;
        if ((s_reg_GX_VRAMCNT_G & bank_mode) == extended_palette)
            banks |= GX_VRAM_G;
        s_SIM_GXBgExtPltt = (GXVRamBGExtPltt)banks;
    }
    s_SIM_GXSubBgExtPltt = (s_reg_GX_VRAMCNT_H & bank_mode) == 0x82
        ? GX_VRAM_SUB_BGEXTPLTT_0123_H : GX_VRAM_SUB_BGEXTPLTT_NONE;

    /* libntr's OBJ compositor looks up a single 256-color palette per
       engine. Present the extended palette when the visible sprites all
       use the same slot, then restore the guest's standard palette. */
    const uint8_t *main_bank = (s_reg_GX_VRAMCNT_F & bank_mode) == 0x85
        ? (const uint8_t *)HW_LCDC_VRAM_F : (s_reg_GX_VRAMCNT_G & bank_mode) == 0x85
        ? (const uint8_t *)HW_LCDC_VRAM_G : NULL;
    const uint8_t *sub_bank = (s_reg_GX_VRAMCNT_I & 0x83) == 0x83
        ? (const uint8_t *)HW_LCDC_VRAM_I : NULL;
    const uint8_t *main_palette = single_extended_obj_palette(s_reg_GX_DISPCNT,
        s_HW_OAM, sizeof(s_HW_OAM), main_bank);
    const uint8_t *sub_palette = single_extended_obj_palette(s_reg_GXS_DB_DISPCNT,
        s_HW_DB_OAM, sizeof(s_HW_DB_OAM), sub_bank);
    uint8_t main_saved[sizeof(s_HW_OBJ_PLTT)], sub_saved[sizeof(s_HW_DB_OBJ_PLTT)];
    if (main_palette) {
        memcpy(main_saved, s_HW_OBJ_PLTT, sizeof(main_saved));
        memcpy(s_HW_OBJ_PLTT, main_palette, sizeof(main_saved));
    }
    if (sub_palette) {
        memcpy(sub_saved, s_HW_DB_OBJ_PLTT, sizeof(sub_saved));
        memcpy(s_HW_DB_OBJ_PLTT, sub_palette, sizeof(sub_saved));
    }
    /* Bank E holds all four extended BG slots contiguously. Keep the guest's
       palette intact outside the frame presented to libntr. */
    const uint16_t control[] = {s_reg_G2_BG0CNT, s_reg_G2_BG1CNT, s_reg_G2_BG2CNT, s_reg_G2_BG3CNT};
    uint16_t bg_saved[256], colors[256];
    uint8_t *bank_e = (uint8_t *)HW_LCDC_VRAM_E;
    const unsigned use_bg = s_SIM_GXBgExtPltt == GX_VRAM_BGEXTPLTT_0123_E &&
        ntr_text_bg_palette(s_reg_GX_DISPCNT, control, s_HW_BG_VRAM, bank_e, colors);
    if (use_bg) {
        memcpy(bg_saved, bank_e, sizeof(bg_saved));
        memcpy(bank_e, colors, sizeof(colors));
    }
    /* libntr indexes affine extended palettes by absolute BG number even
       when bank G only contains slots 2 and 3. Present a full slot range
       for those layers without changing the guest's bank mapping. */
    uint8_t saved_slots[0x4000];
    const int bank_g = s_SIM_GXBgExtPltt == GX_VRAM_BGEXTPLTT_23_G &&
                       (s_reg_GX_DISPCNT & (1u << 30)) && (s_reg_GX_DISPCNT & 7) >= 3;
    if (bank_g) {
        memcpy(saved_slots, bank_e + 0x4000, sizeof(saved_slots));
        memcpy(bank_e + 0x4000, (const void *)HW_LCDC_VRAM_G, sizeof(saved_slots));
        s_SIM_GXBgExtPltt = GX_VRAM_BGEXTPLTT_0123_E;
    }
    OS_WaitIrq(clear != 0, mask);
    if (bank_g) {
        memcpy(bank_e + 0x4000, saved_slots, sizeof(saved_slots));
        s_SIM_GXBgExtPltt = GX_VRAM_BGEXTPLTT_23_G;
    }
    if (use_bg)
        memcpy(bank_e, bg_saved, sizeof(bg_saved));
    if (main_palette)
        memcpy(s_HW_OBJ_PLTT, main_saved, sizeof(main_saved));
    if (sub_palette)
        memcpy(s_HW_DB_OBJ_PLTT, sub_saved, sizeof(sub_saved));
    if (mask & OS_IE_V_BLANK) {
        sample_extended_keys();
        /* The libntr port returns display coordinates through its raw TP API. */
        TPData touch = {0};
        if (TP_WaitRawResult(&touch))
            touch = (TPData){.validity = TP_VALIDITY_INVALID_XY};
        if (touch.touch == TP_TOUCH_OFF) {
            touch.x = 0;
            touch.y = 0;
        }
        const unsigned x = touch.x < GX_LCD_SIZE_X ? touch.x : GX_LCD_SIZE_X - 1;
        const unsigned y = touch.y < GX_LCD_SIZE_Y ? touch.y : GX_LCD_SIZE_Y - 1;
        uint8_t *sample = map_memory(0x027fffaau, 4);
        const uint32_t raw = x | (y << 12) |
            ((touch.touch & 1u) << 24) | ((touch.validity & 3u) << 25);
        for (unsigned i = 0; i < 4; ++i)
            sample[i] = (uint8_t)(raw >> (8 * i));
    }
}

void ntr_begin_triangles(void);

static void geometry_command(unsigned op, const uint32_t *p, unsigned words)
{
    static unsigned matrix_mode = GX_MTXMODE_PROJECTION;
    SIM_G3_IRMsg_t command = {0};
    if (op == G3OP_MTX_MODE)
        matrix_mode = p[0] & 3;
    if (op == G3OP_MTX_STORE || op == G3OP_MTX_RESTORE) {
        // Only the position/vector stack has addressable slots.
        command.type = op == G3OP_MTX_STORE ? DRAW_CMD_G3_STOREMTX : DRAW_CMD_G3_RESTOREMTX;
        command.data.numU8 = matrix_mode == GX_MTXMODE_PROJECTION ||
                             matrix_mode == GX_MTXMODE_TEXTURE ? 0 : p[0] & 31;
        SIM_HandleG3Command(&command);
        return;
    }
    switch (op) {
#ifdef NTR_WRAP_GRAPHICS
    case G3OP_TEXIMAGE_PARAM:
        // Flush the previous draw with its original texture format still active.
        command.type = DRAW_CMD_G3_TEXIMAGEPARAM;
        command.data.numU32 = p[0];
        if (((p[0] >> 26) & 7) == GX_TEXFMT_COMP4x4)
            command.data.numU32 = (p[0] & ~(7u << 26)) | (GX_TEXFMT_PLTT4 << 26);
        SIM_HandleG3Command(&command);
        texture_param = p[0];
        return;
    case G3OP_TEXPLTT_BASE:
        command.type = DRAW_CMD_G3_TEXPLTTBASE;
        // PLTT4 addresses use 8-byte units. COMP4x4 uses 16-byte units.
        command.data.numU32 = p[0] << (((texture_param >> 26) & 7) == GX_TEXFMT_COMP4x4);
        break;
#endif
    /* Bypass libntr's generic 64-bit argument packing and second decode. */
    case G3OP_MTX_LOAD_4x4:
        command.type = DRAW_CMD_G3_LOADMTX44;
        memcpy(&command.data.mtx44, p, sizeof(command.data.mtx44));
        break;
    case G3OP_MTX_LOAD_4x3:
        command.type = DRAW_CMD_G3_LOADMTX43;
        memcpy(&command.data.mtx43, p, sizeof(command.data.mtx43));
        break;
    case G3OP_MTX_MULT_4x4:
        command.type = DRAW_CMD_G3_MTXMULT44;
        memcpy(&command.data.mtx44, p, sizeof(command.data.mtx44));
        break;
    case G3OP_MTX_MULT_4x3:
        command.type = DRAW_CMD_G3_MTXMULT43;
        memcpy(&command.data.mtx43, p, sizeof(command.data.mtx43));
        break;
    case G3OP_MTX_MULT_3x3:
        command.type = DRAW_CMD_G3_MTXMULT33;
        memcpy(&command.data.mtx33, p, sizeof(command.data.mtx33));
        break;
    case G3OP_MTX_SCALE:
        G3_Scale(p[0], p[1], p[2]);
        return;
    case G3OP_MTX_TRANS:
        G3_Translate(p[0], p[1], p[2]);
        return;
    case G3OP_COLOR:
        G3_Color((GXRgb)p[0]);
        return;
    case G3OP_NORMAL:
        command.type = DRAW_CMD_G3_NORMAL;
        command.data.numU32 = p[0];
        break;
    case G3OP_TEXCOORD:
        command.type = DRAW_CMD_G3_TEXCOORD;
        command.data.numU32 = p[0];
        break;
    case G3OP_VTX_10:
        command.type = DRAW_CMD_G3_VTX10;
        command.data.numU32 = p[0];
        break;
    case G3OP_POLYGON_ATTR:
        command.type = DRAW_CMD_G3_POLYGONATTR;
        command.data.numU32 = p[0];
        break;
    case G3OP_BEGIN:
        if (p[0] == GX_BEGIN_TRIANGLES || p[0] == GX_BEGIN_TRIANGLE_STRIP)
            ntr_begin_triangles();
        G3_Begin(p[0]);
        return;
    case G3OP_SWAP_BUFFERS:
        G3_SwapBuffers(p[0] & 1, (p[0] >> 1) & 1);
        return;
    case G3OP_VTX_16:
        G3_Vtx((int16_t)p[0], (int16_t)(p[0] >> 16), (int16_t)p[1]);
        return;
    case G3OP_VTX_XY:
        G3_VtxXY((int16_t)p[0], (int16_t)(p[0] >> 16));
        return;
    /* The simulator fills in the omitted coordinate from the last vertex.
       Its XZ and YZ commands expect unpacked xyz fields. */
    case G3OP_VTX_XZ:
        command.type = DRAW_CMD_G3_VTXXZ;
        command.data.xyz.x = (int16_t)p[0];
        command.data.xyz.z = (int16_t)(p[0] >> 16);
        break;
    case G3OP_VTX_YZ:
        command.type = DRAW_CMD_G3_VTXYZ;
        command.data.xyz.y = (int16_t)p[0];
        command.data.xyz.z = (int16_t)(p[0] >> 16);
        break;
    case G3OP_BOX_TEST:
        command.type = DRAW_CMD_G3_BOXTEST;
        command.data.boxtest = (boxtest_s_t){
            (int16_t)p[0], (int16_t)(p[0] >> 16), (int16_t)p[1],
            (int16_t)(p[1] >> 16), (int16_t)p[2], (int16_t)(p[2] >> 16)
        };
        break;
    default:
        command.type = words ? DRAW_CMD_G3_DIRECT1 : DRAW_CMD_G3_DIRECT0;
        command.data.numsU64[0] = op;
        for (unsigned i = 0; i < words; ++i)
            command.data.numsS64[i + 1] = (int32_t)p[i];
        break;
    }
    SIM_HandleG3Command(&command);
}

static unsigned write_io(uint32_t address, unsigned width, uint32_t value)
{
    static const uint8_t parameters[0x73] = {
        [0x10] = 1, [0x12] = 1, [0x13] = 1, [0x14] = 1,
        [0x16] = 16, [0x17] = 12, [0x18] = 16, [0x19] = 12, [0x1a] = 9,
        [0x1b] = 3, [0x1c] = 3, [0x20] = 1, [0x21] = 1, [0x22] = 1,
        [0x23] = 2, [0x24] = 1, [0x25] = 1, [0x26] = 1, [0x27] = 1,
        [0x28] = 1, [0x29] = 1, [0x2a] = 1, [0x2b] = 1,
        [0x30] = 1, [0x31] = 1, [0x32] = 1, [0x33] = 1, [0x34] = 32,
        [0x40] = 1, [0x50] = 1, [0x60] = 1, [0x70] = 3, [0x71] = 2, [0x72] = 1,
    };
    static uint32_t packed, packed_params[32], direct_params[32];
    static unsigned packed_left, packed_count, direct_op, direct_count;
    if (width == 1 && address >= 0x04000240u && address <= 0x04000246u) {
        *map_memory(address, 1) = (uint8_t)value;
        const unsigned mode = 0x87;
        const unsigned textures = ((s_reg_GX_VRAMCNT_A & mode) == 0x83 ? GX_VRAM_A : 0) |
                                  ((s_reg_GX_VRAMCNT_B & mode) == 0x83 ? GX_VRAM_B : 0) |
                                  ((s_reg_GX_VRAMCNT_C & mode) == 0x83 ? GX_VRAM_C : 0) |
                                  ((s_reg_GX_VRAMCNT_D & mode) == 0x83 ? GX_VRAM_D : 0);
        const unsigned palettes = ((s_reg_GX_VRAMCNT_E & mode) == 0x83 ? GX_VRAM_E : 0) |
                                  ((s_reg_GX_VRAMCNT_F & mode) == 0x83 ? GX_VRAM_F : 0) |
                                  ((s_reg_GX_VRAMCNT_G & mode) == 0x83 ? GX_VRAM_G : 0);
        SIM_G3_SetVramTex((GXVRamTex)textures);
        SIM_G3_SetVramTexPltt((GXVRamTexPltt)palettes);
        return 1;
    }
    if (width != 4)
        return 0;
    switch (address) {
    case 0x0400004cu: case 0x0400104cu: /* MOSAIC */
    case 0x04000054u: case 0x04001054u: /* BLDY */
    case 0x04000060u:                     /* DISP3DCNT */
        /* SDK DMA clears can include the reserved upper halfword. */
        *(volatile uint16_t *)map_memory(address, 2) = (uint16_t)value;
        return 1;
    case 0x04000058u: case 0x04001058u:
    case 0x0400005cu: case 0x0400105cu:
    case 0x0400006cu: case 0x0400106cu:
    case 0x04001004u: case 0x04001060u: case 0x04001064u: case 0x04001068u:
        return 1; /* Reserved display register slots. */
    }
    if (address >= 0x04000400u && address < 0x04000440u) {
        if (!packed_left) {
            packed = value;
            packed_left = 4;
        } else {
            packed_params[packed_count++] = value;
        }
        while (packed_left) {
            const unsigned op = packed & 255;
            const unsigned count = op < sizeof(parameters) ? parameters[op] : 0;
            if (packed_count < count)
                break;
            if (op)
                geometry_command(op, packed_params, count);
            packed_count = 0;
            packed >>= 8;
            --packed_left;
        }
        return 1;
    }
    if (address >= 0x04000440u && address <= 0x040005c8u) {
        const unsigned op = (address - 0x04000400u) / 4;
        if (op != direct_op) {
            direct_op = op;
            direct_count = 0;
        }
        direct_params[direct_count++] = value;
        if (direct_count >= parameters[op]) {
            geometry_command(op, direct_params, parameters[op]);
            direct_count = 0;
        }
        return 1;
    }
    return 0;
}

void ntr_sound_commands(NtrState *s, uint32_t commands);
void ntr_sound_finish(void);

void NitroMain(void)
{
    TP_Init();
    init_firmware_settings();
    sample_extended_keys();
    (void)ntr_run_host_io_sound((uint8_t *)HW_MAIN_MEM, map_memory, wait_interrupt,
                                write_io, ntr_sound_commands);
    ntr_sound_finish();
}
