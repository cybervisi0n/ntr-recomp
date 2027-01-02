#include "recomp.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <openssl/sha.h>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>

namespace ntr {
const std::map<std::string, Api>& sdk_apis()
{
    static const auto apis = [] {
        std::map<std::string, Api> table;
        const auto add = [&](const char* header, Api::Result result,
                             std::vector<std::string_view> args, std::initializer_list<const char*> names) {
            for (const char* name : names)
                table.emplace(name, Api{header, result, args});
        };
        add("nitro/fx/fx_cp.h", Api::word, {"fx32", "fx32"}, {"FX_Div"});
        add("nitro/fx/fx_cp.h", Api::word, {"fx32"}, {"FX_Sqrt", "FX_Inv", "FX_InvSqrt"});
        add("nitro/fx/fx_trig.h", Api::word, {"fx32"}, {"FX_AtanIdx", "FX_AsinIdx", "FX_AcosIdx"});
        add("nitro/fx/fx_trig.h", Api::word, {"fx32", "fx32"}, {"FX_Atan2", "FX_Atan2Idx"});
        add("nitro/fx/fx_mtx33.h", Api::none,
            {"object:VecFx32", "object:MtxFx33", "object:VecFx32"}, {"MTX_MultVec33"});
        add("nitro/fx/fx_mtx43.h", Api::none, {"object:MtxFx43"}, {"MTX_Identity43_"});
        add("nitro/fx/fx_mtx43.h", Api::none,
            {"object:MtxFx43", "object:MtxFx43", "object:MtxFx43"}, {"MTX_Concat43"});
        add("nitro/fx/fx_mtx43.h", Api::none,
            {"object:VecFx32", "object:MtxFx43", "object:VecFx32"}, {"MTX_MultVec43"});
        add("nitro/fx/fx_vec.h", Api::none, {"object:VecFx32", "object:VecFx32"}, {"VEC_Normalize"});
        add("nitro/fx/fx_vec.h", Api::none,
            {"object:VecFx32", "object:VecFx32", "object:VecFx32"}, {"VEC_CrossProduct"});
        add("nitro/fx/fx_vec.h", Api::word, {"object:VecFx32", "object:VecFx32"}, {"VEC_DotProduct"});
        add("nitro/fx/fx_vec.h", Api::word, {"object:VecFx32"}, {"VEC_Mag"});
        add("nitro/os/common/tick.h", Api::wide, {}, {"OS_GetTick"});
        add("nitro/os/common/tick.h", Api::word, {}, {"OS_GetTickLo", "OS_IsTickAvailable"});
        add("nitro/os/common/tick.h", Api::none, {}, {"OS_InitTick"});
        add("nitro/os/common/init.h", Api::none, {}, {"OS_Init"});
        add("nitro/os/common/emulator.h", Api::word, {}, {"OS_GetConsoleType"});
        add("nitro/os/common/interrupt.h", Api::word, {"OSIrqMask"},
            {"OS_SetIrqMask", "OS_EnableIrqMask", "OS_DisableIrqMask", "OS_ResetRequestIrqMask"});
        add(nullptr, Api::none, {"BOOL", "OSIrqMask"}, {"OS_WaitIrq"});
        add("nitro/os/common/interrupt.h", Api::none, {}, {"OS_InitIrqTable"});
        add(nullptr, Api::word, {},
            {"OS_EnableInterrupts", "OS_DisableInterrupts", "OS_EnableInterrupts_IrqAndFiq",
             "OS_DisableInterrupts_IrqAndFiq", "OS_GetCpsrIrq", "OS_GetProcMode"});
        add(nullptr, Api::word, {"OSIntrMode"},
            {"OS_RestoreInterrupts", "OS_RestoreInterrupts_IrqAndFiq"});
        add("nitro/os/common/system.h", Api::none, {}, {"OS_WaitVBlankIntr"});
        add("nitro/rtc/ARM9/api.h", Api::none, {}, {"RTC_Init"});
        add("nitro/rtc/ARM9/api.h", Api::word, {"object:RTCDate"}, {"RTC_GetDate"});
        add("nitro/rtc/ARM9/api.h", Api::word, {"object:RTCDate", "object:RTCTime"}, {"RTC_GetDateTime"});
        add("nitro/spi/ARM9/tp.h", Api::none, {}, {"TP_Init"});
        add("nitro/spi/ARM9/tp.h", Api::word, {"object:TPCalibrateParam"}, {"TP_GetUserInfo"});
        add("nitro/spi/ARM9/tp.h", Api::none, {"nullable_object:TPCalibrateParam"}, {"TP_SetCalibrateParam"});
        add("nitro/spi/ARM9/tp.h", Api::none,
            {"object:TPData", "object:TPData"}, {"TP_GetCalibratedPoint"});
        add("nitro/spi/ARM9/tp.h", Api::none, {"u16", "u16", "TPData[]", "u16"},
            {"TP_RequestAutoSamplingStartAsync"});
        add("nitro/spi/ARM9/tp.h", Api::none, {}, {"TP_RequestAutoSamplingStopAsync"});
        add("nitro/spi/ARM9/tp.h", Api::none, {"TPRequestCommandFlag"}, {"TP_WaitBusy"});
        add("nitro/spi/ARM9/tp.h", Api::word, {"TPRequestCommandFlag"}, {"TP_CheckError"});
        add("nitro/spi/ARM9/tp.h", Api::none, {"object:TPData"},
            {"TP_GetLatestCalibratedPointInAuto"});
        add("nitro/os/common/ownerInfo.h", Api::none, {"object:OSOwnerInfo"}, {"OS_GetOwnerInfo"});
        add(nullptr, Api::none, {},
            {"DC_InvalidateAll", "DC_StoreAll", "DC_FlushAll", "DC_WaitWriteBufferEmpty",
             "IC_InvalidateAll", "DC_InvalidateRange", "DC_StoreRange", "DC_FlushRange",
             "IC_InvalidateRange"});
        add("nitro/gx/g3imm.h", Api::none, {"object:MtxFx44"}, {"G3_LoadMtx44"});
        add("nitro/gx/g3imm.h", Api::none, {"object:MtxFx43"}, {"G3_LoadMtx43", "G3_MultMtx43"});
        add("nitro/gx/g3imm.h", Api::none, {"fx32", "fx32", "fx32"}, {"G3_Translate", "G3_Scale"});
        add("nitro/gx/g3imm.h", Api::none, {"GXMtxMode"}, {"G3_MtxMode"});
        add("nitro/gx/g3imm.h", Api::none, {}, {"G3_Identity", "G3_PushMtx"});
        add("nitro/gx/g3imm.h", Api::none, {"int"}, {"G3_PopMtx", "G3_StoreMtx", "G3_RestoreMtx"});
        add("nitro/gx/gx.h", Api::word, {}, {"GX_GetVCount", "GX_IsVBlank", "GX_GetDispSelect"});
        add("nitro/gx/gx.h", Api::none, {}, {"GX_Init", "GX_DispOff", "GX_DispOn"});
        add("nitro/gx/gx.h", Api::none, {"GXDispMode", "GXBGMode", "GXBG0As"}, {"GX_SetGraphicsMode"});
        add("nitro/gx/gx.h", Api::none, {"GXBGMode"}, {"GXS_SetGraphicsMode"});
        add("nitro/gx/g3x.h", Api::none, {}, {"G3X_Init", "G3X_ResetMtxStack", "G3X_InitMtxStack"});
        add("nitro/gx/gx_vramcnt.h", Api::none, {"GXVRamBG"}, {"GX_SetBankForBG"});
        add("nitro/gx/gx_vramcnt.h", Api::none, {"GXVRamOBJ"}, {"GX_SetBankForOBJ"});
        add("nitro/gx/gx_vramcnt.h", Api::none, {"GXVRamSubBG"}, {"GX_SetBankForSubBG"});
        add("nitro/gx/gx_vramcnt.h", Api::none, {"GXVRamSubOBJ"}, {"GX_SetBankForSubOBJ"});
        add("nitro/gx/gx_vramcnt.h", Api::none, {"GXVRamTex"}, {"GX_SetBankForTex"});
        add("nitro/gx/gx_vramcnt.h", Api::none, {"GXVRamTexPltt"}, {"GX_SetBankForTexPltt"});
        add("nitro/gx/gx_vramcnt.h", Api::none, {"int"}, {"GX_SetBankForLCDC"});
        add("nitro/pad/common/pad.h", Api::word, {}, {"PAD_Read"});
        add("nitro/mi/init.h", Api::none, {}, {"MI_Init"});
        add("nitro/fs.h", Api::none, {"u32"}, {"FS_Init"});
        add("nitro/fs.h", Api::word, {}, {"FS_IsAvailable"});
        add("nitro/fs.h", Api::word, {"nullable_ptr:1", "u32"}, {"FS_TryLoadTable"});
        add("nitro/card.h", Api::none, {}, {"CARD_Init"});
        add("nitro/card/rom.h", Api::none, {"u16"}, {"CARD_LockRom", "CARD_UnlockRom"});
        add(nullptr, Api::none, {}, {"CARD_ReadRom", "CARD_ReadRomAsync", "CARDi_ReadRom",
            "CARD_WaitRomAsync", "CARD_TryWaitRomAsync"});
        add(nullptr, Api::none, {}, {"FS_LoadOverlay", "FS_UnloadOverlay", "FS_LoadOverlayInfo",
            "FS_LoadOverlayImage", "FS_StartOverlay", "FS_UnloadOverlayImage"});
        add(nullptr, Api::none, {}, {"FS_InitFile", "FS_OpenFile", "FS_CloseFile", "FS_ReadFile",
            "FS_ReadFileAsync", "FS_SeekFile", "FS_WaitAsync", "FS_CancelFile", "FS_GetLength",
            "FS_GetPosition"});
        add(nullptr, Api::none, {"ptr:2", "ptr:2", "u32"},
            {"MI_CpuCopy8", "MIi_CpuCopy16", "MIi_CpuCopy32", "MIi_CpuCopyFast"});
        add(nullptr, Api::none, {"ptr:2", "u32", "u32"}, {"MIi_CpuSend32"});
        add(nullptr, Api::none, {"ptr:2", "u8", "u32"}, {"MI_CpuFill8"});
        add(nullptr, Api::none, {"u32", "ptr:2", "u32"},
            {"MI_SendGXCommand", "MI_SendGXCommandFast"});
        add(nullptr, Api::none, {"u32", "ptr:2", "u32", "MIDmaCallback", "void *"},
            {"MI_SendGXCommandAsync", "MI_SendGXCommandAsyncFast"});
        add(nullptr, Api::none, {"u16", "ptr:2", "u32"}, {"MIi_CpuClear16"});
        add(nullptr, Api::none, {"u32", "ptr:2", "u32"},
            {"MIi_CpuClear32", "MIi_CpuClearFast"});
        return table;
    }();
    return apis;
}

std::vector<std::string> adapter(const std::string& symbol)
{
    const auto& api = sdk_apis().at(symbol);
    if (symbol == "TP_RequestAutoSamplingStartAsync")
        return {"u16 count = (u16)s->r[3];",
                "TPData *samples = (TPData *)ntr_ptr(s, s->r[2], sizeof(*samples) * count);",
                "TP_RequestAutoSamplingStartAsync((u16)s->r[0], (u16)s->r[1], samples, count);"};
    if (symbol == "TP_GetLatestCalibratedPointInAuto") {
        // libntr's port calibration needs separate buffers to preserve host coordinates.
        return {"TPData *point = (TPData *)ntr_ptr(s, s->r[0], sizeof(*point));",
                "TPData raw = {0};",
                "TP_GetLatestRawPointInAuto(&raw);",
                "TP_GetCalibratedPoint(point, &raw);"};
    }
    if (symbol.starts_with("MI_SendGXCommand")) {
        std::vector<std::string> code{"ntr_send32(s, s->r[1], 0x04000400u, s->r[2]);"};
        // The host FIFO drains synchronously. Tail-call the completion routine
        // with the original LR so it returns directly to the SDK caller.
        if (symbol.starts_with("MI_SendGXCommandAsync"))
            code.insert(code.end(), {"if (s->r[3]) {",
                "    s->r[0] = ntr_load(s, s->r[13], 4, 0);",
                "    ntr_jump(s, s->r[3], -1);",
                "    s->pc = s->next;",
                "    return;",
                "}"});
        return code;
    }
    if (symbol == "OS_GetProcMode")
        return {"s->r[0] = ntr_mrs(s, 0) & 0x1fu;"};
    if (symbol == "OS_GetCpsrIrq")
        return {"s->r[0] = ntr_mrs(s, 0) & 0x80u;"};
    if (symbol == "OS_WaitIrq")
        return {"ntr_wait_irq(s, s->r[0], s->r[1]);"};
    if (symbol == "OS_ResetRequestIrqMask")
        return {"if (s->irq_vector) {",
                "    uint32_t requested = s->r[0];",
                "    s->r[0] = ntr_load(s, 0x04000214u, 4, 0);",
                "    ntr_store(s, 0x04000214u, 4, requested);",
                "} else {",
                "    s->r[0] = (uint32_t)OS_ResetRequestIrqMask((OSIrqMask)s->r[0]);",
                "}"};
    const std::string mask = symbol.ends_with("_IrqAndFiq") ? "0xc0u" : "0x80u";
    if (symbol.starts_with("OS_EnableInterrupts"))
        return {"s->r[0] = ntr_irq_control(s, " + mask + ", 0);"};
    if (symbol.starts_with("OS_DisableInterrupts"))
        return {"s->r[0] = ntr_irq_control(s, " + mask + ", " + mask + ");"};
    if (symbol.starts_with("OS_RestoreInterrupts"))
        return {"s->r[0] = ntr_irq_control(s, " + mask + ", s->r[0]);"};
    // Guest memory accesses are coherent with the host. In particular, cache
    // range operations do not dereference the specified guest address.
    if (symbol.starts_with("DC_") || symbol.starts_with("IC_"))
        return {"(void)s;"};
    if (!api.header) {
        static const std::map<std::string, std::string> operations{
            {"MIi_CpuSend32", "ntr_send32(s, s->r[0], s->r[1], s->r[2]);"},
            {"MI_CpuCopy8", "ntr_mem_copy(s, s->r[0], s->r[1], s->r[2], 1);"},
            {"MI_CpuFill8", "ntr_mem_fill(s, s->r[1], s->r[0], s->r[2], 1);"},
            {"MIi_CpuCopy16", "ntr_mem_copy(s, s->r[0], s->r[1], s->r[2], 2);"},
            {"MIi_CpuCopy32", "ntr_mem_copy(s, s->r[0], s->r[1], s->r[2], 4);"},
            {"MIi_CpuCopyFast", "ntr_mem_copy(s, s->r[0], s->r[1], s->r[2], 4);"},
            {"MIi_CpuClear16", "ntr_mem_fill(s, s->r[0], s->r[1], s->r[2], 2);"},
            {"MIi_CpuClear32", "ntr_mem_fill(s, s->r[0], s->r[1], s->r[2], 4);"},
            {"MIi_CpuClearFast", "ntr_mem_fill(s, s->r[0], s->r[1], s->r[2], 4);"},
            {"CARD_ReadRom", "ntr_card_read(s, s->r[1], s->r[2], s->r[3]);"},
            {"CARD_ReadRomAsync", "ntr_card_read_async(s, s->r[1], s->r[2], s->r[3]);"},
            {"CARDi_ReadRom", "ntr_card_read_internal(s);"},
            {"CARD_WaitRomAsync", "(void)s;"},
            {"CARD_TryWaitRomAsync", "s->r[0] = 1;"},
            {"FS_LoadOverlay", "s->r[0] = ntr_overlay_load(s, s->r[0], s->r[1]);"},
            {"FS_UnloadOverlay", "s->r[0] = ntr_overlay_unload(s, s->r[0], s->r[1]);"},
            {"FS_LoadOverlayInfo", "s->r[0] = ntr_overlay_info(s, s->r[0], s->r[1], s->r[2]);"},
            {"FS_LoadOverlayImage", "s->r[0] = ntr_overlay_image(s, s->r[0]);"},
            {"FS_StartOverlay", "ntr_overlay_start(s, s->r[0]);"},
            {"FS_UnloadOverlayImage", "s->r[0] = ntr_overlay_unload_image(s, s->r[0]);"},
            {"FS_InitFile", "ntr_fs_init_file(s, s->r[0]);"},
            {"FS_OpenFile", "s->r[0] = ntr_fs_open(s, s->r[0], s->r[1]);"},
            {"FS_CloseFile", "s->r[0] = ntr_fs_close(s, s->r[0]);"},
            {"FS_ReadFile", "s->r[0] = (uint32_t)ntr_fs_read(s, s->r[0], s->r[1], (int32_t)s->r[2], 0);"},
            {"FS_ReadFileAsync", "s->r[0] = (uint32_t)ntr_fs_read(s, s->r[0], s->r[1], (int32_t)s->r[2], 1);"},
            {"FS_SeekFile", "s->r[0] = ntr_fs_seek(s, s->r[0], (int32_t)s->r[1], s->r[2]);"},
            {"FS_WaitAsync", "s->r[0] = ntr_fs_wait(s, s->r[0]);"},
            {"FS_CancelFile", "ntr_fs_cancel(s, s->r[0]);"},
            {"FS_GetLength", "s->r[0] = ntr_fs_length(s, s->r[0]);"},
            {"FS_GetPosition", "s->r[0] = ntr_fs_position(s, s->r[0]);"},
        };
        return {operations.at(symbol)};
    }
    std::string call = symbol + "(";
    for (size_t i = 0; i < api.arguments.size(); ++i) {
        if (i)
            call += ", ";
        auto kind = api.arguments[i];
        if (kind.starts_with("ptr:"))
            call += std::format("ntr_ptr(s, s->r[{}], s->r[{}])", i, kind.substr(4));
        else if (kind.starts_with("nullable_ptr:"))
            call += std::format("(s->r[{0}] ? ntr_ptr(s, s->r[{0}], s->r[{1}]) : NULL)",
                                i, kind.substr(13));
        else if (kind.starts_with("object:"))
            call += std::format("({0} *)ntr_ptr(s, s->r[{1}], sizeof({0}))", kind.substr(7), i);
        else if (kind.starts_with("nullable_object:"))
            call += std::format("(s->r[{1}] ? ({0} *)ntr_ptr(s, s->r[{1}], sizeof({0})) : NULL)",
                                kind.substr(16), i);
        else
            call += std::format("({})s->r[{}]", kind, i);
    }
    call += ");";
    if (api.result == Api::wide)
        return {"uint64_t result = " + call, "s->r[0] = (uint32_t)result;",
                "s->r[1] = (uint32_t)(result >> 32);"};
    return {api.result == Api::word ? "s->r[0] = (uint32_t)" + call : call};
}

static int hex_byte(std::string_view text)
{
    int byte = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), byte, 16);
    if (text.size() != 2 || error != std::errc{} || end != text.data() + text.size() || byte < 0)
        throw std::runtime_error("expected a two-digit hex byte");
    return byte;
}

static std::array<uint8_t, SHA256_DIGEST_LENGTH> digest(std::span<const uint8_t> data)
{
    std::array<uint8_t, SHA256_DIGEST_LENGTH> result;
    if (!SHA256(data.data(), data.size(), result.data()))
        throw std::runtime_error("could not fingerprint SDK code");
    return result;
}

Catalog read_catalog(std::string_view text)
{
    const auto document = json::parse(text);
    const auto& object = document.as_object();
    if (object.at("version") != 1)
        throw std::runtime_error("expected SDK catalog version 1");

    Catalog catalog;
    for (const auto& value : object.at("signatures").as_array()) {
        const auto& row = value.as_object();
        const std::string name(row.at("symbol").as_string());
        const auto& mode = row.at("mode").as_string();
        if (!sdk_apis().contains(name) || (mode != "arm" && mode != "thumb"))
            throw std::runtime_error("invalid SDK symbol or instruction mode: " + name);

        Signature sig{name, mode == "thumb", {}, 0, {}, {}};
        const size_t alignment = sig.thumb ? 2 : 4;
        if (const auto* hash = row.if_contains("sha256")) {
            const auto size = row.at("size").as_int64();
            const auto& hex = hash->as_string();
            if (size < 8 || size > ram_end - ram_base || size % alignment || hex.size() != 64)
                throw std::runtime_error("invalid SDK fingerprint for " + name);
            sig.size = static_cast<uint32_t>(size);
            for (size_t i = 0; i < hex.size(); i += 2)
                sig.digest.push_back(uint8_t(hex_byte(std::string_view(hex).substr(i, 2))));
            if (const auto* metadata = row.if_contains("normalization")) {
                const auto& norm = metadata->as_object();
                const auto anchor_offset = norm.at("anchor_offset").as_int64();
                const auto anchor_hex = std::string_view(norm.at("anchor").as_string());
                if (size < 24 || size > 4096 || anchor_offset < 0 || anchor_offset > size - 4 ||
                    anchor_hex.size() != 8)
                    throw std::runtime_error("invalid normalized SDK fingerprint for " + name);
                Signature::Normalization normalization{uint32_t(anchor_offset), {}, {}};
                for (size_t i = 0; i < anchor_hex.size(); i += 2)
                    normalization.anchor.push_back(uint8_t(hex_byte(anchor_hex.substr(i, 2))));
                for (const auto& value : norm.at("ignored").as_array()) {
                    const auto offset = value.as_int64();
                    if (offset < 0 || offset >= size ||
                        (offset >= anchor_offset && offset < anchor_offset + 4) ||
                        (!normalization.ignored.empty() && offset <= normalization.ignored.back()))
                        throw std::runtime_error("invalid normalized byte offset for " + name);
                    normalization.ignored.push_back(uint32_t(offset));
                }
                if (sig.size - normalization.ignored.size() < 24)
                    throw std::runtime_error("normalized SDK fingerprint has fewer than 24 fixed bytes: " + name);
                sig.normalization = std::move(normalization);
            }
        } else {
            std::istringstream tokens(std::string(row.at("pattern").as_string()));
            for (std::string token; tokens >> token;)
                sig.pattern.push_back(token == "??" ? -1 : hex_byte(token));
            if (sig.pattern.size() % alignment ||
                std::count_if(sig.pattern.begin(), sig.pattern.end(), [](int b) { return b >= 0; }) < 8)
                throw std::runtime_error("expected an aligned signature with eight fixed bytes for " + name);
            sig.size = static_cast<uint32_t>(sig.pattern.size());
        }
        catalog.push_back(std::move(sig));
    }
    return catalog;
}

static Signature exact(std::string name, bool thumb, std::span<const uint8_t> body)
{
    return {std::move(name), thumb, {body.begin(), body.end()}, uint32_t(body.size()), {}, {}};
}

struct ElfRelocation {
    uint32_t offset;
    unsigned type;
};

static bool mask_relocations(Signature& sig, uint32_t start,
                             std::span<const ElfRelocation> relocations)
{
    for (const auto& [offset, type] : relocations) {
        if (type == 0 || uint64_t(offset) + 4 <= start || offset >= uint64_t(start) + sig.size)
            continue;
        if (offset < start || uint64_t(offset) + 4 > uint64_t(start) + sig.size)
            return false;
        unsigned width;
        switch (type) {
        case 1:  // R_ARM_PC24
        case 28: // R_ARM_CALL
        case 29: // R_ARM_JUMP24
            width = 3;
            break;
        case 2:  // R_ARM_ABS32
        case 3:  // R_ARM_REL32
        case 10: // R_ARM_THM_CALL
        case 30: // R_ARM_THM_JUMP24
            width = 4;
            break;
        default:
            return false;
        }
        std::fill_n(sig.pattern.begin() + (offset - start), width, -1);
    }
    return std::ranges::count_if(sig.pattern, [](int byte) { return byte >= 0; }) >= 8;
}

Catalog elf_catalog(const fs::path& path)
{
    const auto file = read_file(path, 256 * 1024 * 1024);
    constexpr std::array<uint8_t, 7> elf32{0x7f, 'E', 'L', 'F', 1, 1, 1};
    const auto header = slice(file, 0, 52);
    const auto section_count = u16(header, 48);
    const auto type = u16(header, 16);
    const bool relocatable = type == 1;
    if (!std::equal(elf32.begin(), elf32.end(), header.begin()) || (!relocatable && type != 2) ||
        u16(header, 18) != 40 || u16(header, 46) != 40 || !section_count)
        throw std::runtime_error("expected a little-endian ELF32 ARM executable or object: " + path.string());
    const auto sections = slice(file, u32(header, 32), size_t(section_count) * 40);
    const auto section = [&](size_t index) { return slice(sections, index * 40, 40); };
    const auto data = [&](auto section_header) {
        return slice(file, u32(section_header, 16), u32(section_header, 20));
    };
    const auto executable = [](auto body) { return u32(body, 4) == 1 && (u32(body, 8) & 4); };

    std::vector<std::vector<ElfRelocation>> relocations(section_count);
    if (relocatable) {
        for (size_t i = 0; i < section_count; ++i) {
            const auto table = section(i);
            const auto kind = u32(table, 4);
            if (kind != 4 && kind != 9) // SHT_RELA and SHT_REL
                continue;
            const auto target = u32(table, 28);
            if (target >= section_count)
                throw std::runtime_error("invalid ELF relocation target: " + path.string());
            if (!executable(section(target)))
                continue;
            const unsigned stride = kind == 4 ? 12 : 8;
            if (u32(table, 36) != stride || u32(table, 20) % stride)
                throw std::runtime_error("invalid ELF relocation table: " + path.string());
            const auto entries = data(table);
            for (size_t offset = 0; offset < entries.size(); offset += stride)
                relocations[target].push_back({u32(entries, offset), u32(entries, offset + 4) & 0xff});
        }
    }

    Catalog catalog;
    for (size_t i = 0; i < section_count; ++i) {
        const auto table = section(i);
        if (u32(table, 4) != 2)
            continue;
        if (u32(table, 36) != 16 || u32(table, 20) % 16 || u32(table, 24) >= section_count)
            throw std::runtime_error("invalid ELF symbol table: " + path.string());
        const auto symbols = data(table);
        const auto strings = data(section(u32(table, 24)));
        const auto symbol_name = [&](auto symbol) {
            const auto name_offset = u32(symbol, 0);
            if (name_offset >= strings.size())
                throw std::runtime_error("invalid ELF symbol name");
            const auto name_begin = strings.begin() + name_offset;
            const auto name_end = std::find(name_begin, strings.end(), 0);
            if (name_end == strings.end())
                throw std::runtime_error("unterminated ELF symbol name");
            return std::string_view(reinterpret_cast<const char*>(strings.data() + name_offset),
                                    size_t(name_end - name_begin));
        };
        // Older CodeWarrior objects use mapping symbols without setting Thumb function bit 0.
        std::map<uint16_t, std::map<uint32_t, char>> mappings;
        for (size_t offset = 0; offset < symbols.size(); offset += 16) {
            const auto symbol = slice(symbols, offset, 16);
            const auto index = u16(symbol, 14);
            if (index == 0 || index >= section_count || !executable(section(index)))
                continue;
            const auto name = symbol_name(symbol);
            if (name.size() >= 2 && name[0] == '$' && (name.size() == 2 || name[2] == '.') &&
                (name[1] == 'a' || name[1] == 't' || name[1] == 'd'))
                mappings[index][u32(symbol, 4) & ~1u] = name[1];
        }
        for (size_t offset = 0; offset < symbols.size(); offset += 16) {
            const auto symbol = slice(symbols, offset, 16);
            const auto index = u16(symbol, 14);
            const auto length = u32(symbol, 8);
            const auto kind = symbol[12] & 15;
            if ((kind != 2 && kind != 13) || index == 0 || index >= section_count || length < 8)
                continue;
            std::string name(symbol_name(symbol));
            if (!sdk_apis().contains(name))
                continue;
            const auto pc = u32(symbol, 4);
            bool thumb = (pc & 1) || kind == 13;
            if (const auto map = mappings.find(index); map != mappings.end()) {
                const auto mode = map->second.upper_bound(pc & ~1u);
                if (mode != map->second.begin()) {
                    const char value = std::prev(mode)->second;
                    if (value == 'd')
                        continue;
                    thumb |= value == 't';
                }
            }
            const auto body = section(index);
            const auto base = relocatable ? 0 : u32(body, 12);
            const auto alignment = thumb ? 2 : 4;
            if (length % alignment || (pc & ~1u) % alignment || !executable(body) ||
                (pc & ~1u) < base || u32(body, 20) == 0)
                continue;
            const auto start = (pc & ~1u) - base;
            auto signature = exact(std::move(name), thumb, slice(data(body), start, length));
            if (!relocatable || mask_relocations(signature, start, relocations[index]))
                catalog.push_back(std::move(signature));
        }
    }
    return catalog;
}

std::vector<FunctionSymbol> read_function_symbols(const Rom& rom, const fs::path& path)
{
    static const std::regex pattern(
        R"(^(\w+)\s+kind:function\((arm|thumb),size=(0x[\da-fA-F]+)\)\s+addr:(0x[\da-fA-F]+)\b)");
    std::istringstream stream(read_text(path));
    std::vector<FunctionSymbol> symbols;
    for (std::string line; std::getline(stream, line);) {
        std::smatch match;
        if (!std::regex_search(line, match, pattern))
            continue;
        const bool thumb = match[2] == "thumb";
        const auto size = std::stoull(match[3].str(), nullptr, 16);
        const auto pc = std::stoull(match[4].str(), nullptr, 16) & ~uint64_t(1);
        const unsigned alignment = thumb ? 2 : 4;
        if (size >= alignment && size % alignment == 0 && pc % alignment == 0 && pc >= rom.base &&
            pc - rom.base <= rom.image.size() && size <= rom.image.size() - (pc - rom.base))
            symbols.push_back({match[1].str(), uint32_t(pc) | unsigned(thumb), uint32_t(size)});
    }
    return symbols;
}

Catalog symbol_catalog(const Rom& rom, const std::vector<FunctionSymbol>& symbols)
{
    Catalog catalog;
    for (const auto& [name, pc, size] : symbols)
        if (size >= 8 && sdk_apis().contains(name))
            catalog.push_back(exact(name, pc & 1, slice(rom.image, (pc & ~1u) - rom.base, size)));
    return catalog;
}

Catalog map_catalog(const Rom& rom, const fs::path& path)
{
    return symbol_catalog(rom, read_function_symbols(rom, path));
}

std::string serialize_catalog(const Catalog& catalog, bool mask, bool fingerprint)
{
    json::array rows;
    std::set<std::string> seen;
    for (const auto& sig : catalog) {
        json::object row{{"symbol", sig.symbol}, {"mode", sig.thumb ? "thumb" : "arm"}};
        if (fingerprint) {
            if (std::ranges::find(sig.pattern, -1) != sig.pattern.end())
                throw std::runtime_error("cannot fingerprint a signature with masked relocations");
            const Bytes bytes(sig.pattern.begin(), sig.pattern.end());
            std::string hash;
            for (auto byte : digest(bytes))
                hash += std::format("{:02x}", byte);
            row["size"] = sig.size;
            row["sha256"] = hash;
        } else {
            auto pattern = sig.pattern;
            if (mask && !sig.thumb) {
                for (size_t i = 3; i < pattern.size(); i += 4)
                    if ((pattern[i] & 0x0e) == 0x0a)
                        std::fill_n(pattern.begin() + i - 3, 3, -1);
                if (std::count_if(pattern.begin(), pattern.end(), [](int b) { return b >= 0; }) < 8)
                    pattern = sig.pattern;
            }
            std::string text;
            for (int byte : pattern) {
                if (!text.empty())
                    text += ' ';
                text += byte < 0 ? "??" : std::format("{:02x}", byte);
            }
            row["pattern"] = text;
        }
        if (seen.insert(json::serialize(row)).second)
            rows.push_back(std::move(row));
    }
    return json::serialize(json::object{{"version", 1}, {"signatures", std::move(rows)}}) + "\n";
}

static bool matches(std::span<const uint8_t> bytes, const Signature& sig)
{
    if (!sig.digest.empty()) {
        Bytes normalized;
        if (sig.normalization) {
            const auto& [anchor_offset, anchor, ignored] = *sig.normalization;
            if (!std::equal(anchor.begin(), anchor.end(), bytes.begin() + anchor_offset))
                return false;
            if (!ignored.empty()) {
                normalized.assign(bytes.begin(), bytes.end());
                for (auto offset : ignored)
                    normalized[offset] = 0;
                bytes = normalized;
            }
        }
        const auto actual = digest(bytes);
        return std::equal(actual.begin(), actual.end(), sig.digest.begin(), sig.digest.end());
    }
    return std::equal(bytes.begin(), bytes.end(), sig.pattern.begin(),
                      [](uint8_t byte, int expected) { return expected < 0 || byte == expected; });
}

Hooks scan(const Rom& rom, const Catalog& catalog, json::array& rows)
{
    std::map<std::string, std::set<uint32_t>> by_symbol;
    std::map<uint32_t, std::set<std::string>> by_address;
    const std::span<const uint8_t> image(rom.image);
    const auto find = [&](bool normalized) {
        // Keep the initial candidates reserved even when they are ambiguous.
        // A weaker match must never resolve or replace a stronger one.
        std::set<std::string> reserved_symbols;
        std::set<uint32_t> reserved_addresses;
        if (normalized) {
            for (const auto& [symbol, addresses] : by_symbol)
                if (!addresses.empty())
                    reserved_symbols.insert(symbol);
            for (const auto& [pc, _] : by_address)
                reserved_addresses.insert(pc);
        }
        for (const auto& sig : catalog) {
            if (sig.normalization.has_value() != normalized || reserved_symbols.contains(sig.symbol))
                continue;
            auto& addresses = by_symbol[sig.symbol];
            const uint32_t alignment = sig.thumb ? 2 : 4;
            if (sig.size > image.size())
                continue;
            for (size_t i = (alignment - rom.base % alignment) % alignment;
                 i <= image.size() - sig.size; i += alignment) {
                const auto pc = rom.base + uint32_t(i);
                if (!matches(image.subspan(i, sig.size), sig) || reserved_addresses.contains(pc))
                    continue;
                addresses.insert(pc | unsigned(sig.thumb));
                by_address[pc].insert(sig.symbol);
            }
        }
        return reserved_symbols;
    };
    find(false);
    const auto exact_symbols = find(true);
    Hooks hooks;
    for (const auto& [symbol, addresses] : by_symbol) {
        const char* status = addresses.empty() ? "missing" : "ambiguous";
        if (addresses.size() == 1 && by_address.at(*addresses.begin() & ~1u).size() == 1) {
            status = "matched";
            hooks[*addresses.begin()] = symbol;
        }
        json::array candidates;
        for (auto pc : addresses)
            candidates.push_back(json::value_from(address(pc)));
        json::object row{{"symbol", symbol}, {"status", status}, {"candidates", std::move(candidates)}};
        if (!addresses.empty() && !exact_symbols.contains(symbol))
            row["method"] = "normalized";
        rows.push_back(std::move(row));
    }
    return hooks;
}
}
