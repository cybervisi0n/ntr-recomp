#pragma once

#include <boost/json.hpp>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ntr {
namespace fs = std::filesystem;
namespace json = boost::json;
using Bytes = std::vector<uint8_t>;
inline constexpr uint32_t ram_base = 0x02000000;
inline constexpr uint32_t ram_end = 0x02400000;
inline constexpr uint32_t dtcm_size = 0x4000;

std::span<const uint8_t> slice(std::span<const uint8_t> data, size_t offset, size_t size);
uint16_t u16(std::span<const uint8_t> data, size_t offset);
uint32_t u32(std::span<const uint8_t> data, size_t offset);
std::string address(uint32_t pc);
Bytes read_file(const fs::path& path, size_t limit);
std::string read_text(const fs::path& path);
void write_file(const fs::path& path, std::string_view text);

struct Rom {
    std::string game_code;
    uint32_t base, entry, overlay_count;
    Bytes image;
    Bytes header = {};
};
Rom read_rom(const fs::path& path, const fs::path& prepared = {});
std::optional<uint32_t> arm9_sdk_version(const Rom& rom);
std::optional<uint32_t> arm9_application_entry(const Rom& rom);
struct Overlay {
    uint32_t id, bss, init_begin, init_end, file_id, flags, file_begin, file_end;
    Rom code;
};
std::vector<Overlay> read_overlays(const fs::path& path, const Rom& main);
struct Autoload {
    uint32_t bss;
    bool executable;
    Rom code;
    uint32_t dtcm_base = 0;
};
struct Arm9Layout {
    uint32_t bss_begin = 0, bss_end = 0;
    std::vector<Autoload> autoloads;
    std::optional<uint32_t> irq_entry;
};
Arm9Layout read_layout(Rom& rom);

struct Api {
    const char* header;
    enum Result { none, word, wide } result;
    std::vector<std::string_view> arguments;
};
const std::map<std::string, Api>& sdk_apis();
std::vector<std::string> adapter(const std::string& symbol);

struct Signature {
    std::string symbol;
    bool thumb;
    std::vector<int> pattern;
    uint32_t size = 0;
    Bytes digest;
    struct Normalization {
        uint32_t anchor_offset;
        Bytes anchor;
        std::vector<uint32_t> ignored;
    };
    std::optional<Normalization> normalization;
};
using Catalog = std::vector<Signature>;
using Hooks = std::map<uint32_t, std::string>;
Catalog read_catalog(std::string_view text);
Catalog elf_catalog(const fs::path& path);
struct FunctionSymbol {
    std::string name;
    uint32_t pc, size;
};
std::vector<FunctionSymbol> read_function_symbols(const Rom& rom, const fs::path& path);
Catalog symbol_catalog(const Rom& rom, const std::vector<FunctionSymbol>& symbols);
Catalog map_catalog(const Rom& rom, const fs::path& symbols);
std::string serialize_catalog(const Catalog& catalog, bool mask, bool fingerprint);
Hooks scan(const Rom& rom, const Catalog& catalog, json::array& results);

struct Instruction {
    uint32_t size;
    std::vector<std::string> code;
    std::optional<uint32_t> target;
    bool falls_through = true;
    unsigned condition = 14;
    bool indirect = false;
};
std::optional<Instruction> lift_arm(uint32_t pc, uint32_t word);
std::optional<Instruction> lift_thumb(uint32_t pc, unsigned half,
                                      std::optional<unsigned> following);

struct Options {
    fs::path destination, libntr, overlay_symbols, symbols_path, rom_path;
    std::optional<uint32_t> entry, arena_init;
    uint32_t stack = ram_end;
    std::vector<uint32_t> roots;
    std::vector<uint32_t> startup_calls;
    std::vector<FunctionSymbol> symbols;
    bool strict = false;
    bool legacy_card_backup = false;
    bool wireless_vram = false;
    bool offline_wireless = false;
    bool nsmb_autoload_hooks = false;
    uint32_t cartridge_chip_id = 0;
    unsigned sound_shared_work_command = 26;
};
size_t update_runtime(const fs::path& directory);
void generate(const Rom& rom, const Hooks& hooks, const std::vector<Overlay>& overlays,
              const Arm9Layout& layout, const Catalog& catalog, const Options& options,
              json::object& report, const std::function<void(std::string_view)>& progress);
}
