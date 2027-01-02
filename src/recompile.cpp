#include "recomp.hpp"
#include "assets.hpp"

#include <algorithm>
#include <format>
#include <fstream>
#include <random>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>

namespace ntr {
namespace {
constexpr std::pair<const char*, std::string_view> runtime_files[] = {
    {"ntr_runtime.h", assets::runtime_h},
    {"ntr_runtime.c", assets::runtime_c},
    {"ntr_arm.c", assets::arm_c},
    {"ntr_fs.c", assets::fs_c},
    {"ntr_sound.c", assets::sound_c},
    {"ntr_main.c", assets::main_c},
    {"ntr_geometry.cpp", assets::geometry_cpp},
};

constexpr unsigned page_bits = 10;

struct Plan {
    std::map<uint32_t, Instruction> translated;
    json::array hooks, issues;
    size_t lifted = 0;
};

void add_thumb_switch_targets(const Rom& rom, uint32_t pc, std::vector<uint32_t>& pending)
{
    const size_t offset = (pc & ~1u) - rom.base;
    // CodeWarrior emits a bounds check followed by a signed halfword table
    // relative to the ADD PC instruction's architectural PC.
    if (offset < 14 || u16(rom.image, offset) != 0x4487 ||
        u16(rom.image, offset - 2) != 0x1400 ||
        u16(rom.image, offset - 4) != 0x0400 ||
        u16(rom.image, offset - 6) != 0x88c0 ||
        u16(rom.image, offset - 8) != 0x4478 ||
        u16(rom.image, offset - 10) != 0x1800 ||
        (u16(rom.image, offset - 12) & 0xff00) != 0xd800 ||
        (u16(rom.image, offset - 14) & 0xff00) != 0x2800)
        return;
    const size_t count = (u16(rom.image, offset - 14) & 255) + 1;
    const size_t table = offset + 2;
    if (table + count * 2 > rom.image.size())
        return;
    for (size_t i = 0; i < count; ++i) {
        const auto relative = int16_t(u16(rom.image, table + i * 2));
        const int64_t target = int64_t(offset) + 4 + relative;
        if (target < int64_t(table + count * 2) || target % 2 ||
            uint64_t(target) + 2 > rom.image.size())
            return;
    }
    for (size_t i = 0; i < count; ++i) {
        const auto relative = int16_t(u16(rom.image, table + i * 2));
        pending.push_back((pc + 4 + relative) | 1u);
    }
}

bool valid_pc(const Rom& rom, uint32_t pc)
{
    const uint32_t addr = pc & ~1u;
    const unsigned size = pc & 1 ? 2 : 4;
    return addr % size == 0 && addr >= rom.base &&
           uint64_t(addr - rom.base) + size <= rom.image.size();
}

using ModuleRoots = std::map<std::string, std::vector<uint32_t>>;

void read_call_roots(const fs::path& path, const Rom& source, ModuleRoots& roots)
{
    if (!fs::is_regular_file(path))
        return;
    static const std::regex call(
        R"(^from:(0x[\da-fA-F]+)\s+kind:(arm_call|arm_call_thumb|thumb_call|thumb_call_arm)\s+to:(0x[\da-fA-F]+)\s+module:(main|itcm|overlays?\([\d,]+\))\s*$)");
    std::istringstream stream(read_text(path));
    for (std::string line; std::getline(stream, line);) {
        std::smatch m;
        if (!std::regex_match(line, m, call))
            continue;
        const auto from = std::stoull(m[1].str(), nullptr, 16);
        const auto to = std::stoull(m[3].str(), nullptr, 16);
        if (from > UINT32_MAX || to > UINT32_MAX)
            continue;
        const auto kind = m[2].str();
        const bool from_thumb = kind.starts_with("thumb"), to_thumb = kind.ends_with("thumb") ||
                                                                   kind == "thumb_call";
        if (!valid_pc(source, uint32_t(from) | unsigned(from_thumb)))
            continue;
        const auto offset = size_t(from - source.base);
        if (offset + 4 > source.image.size())
            continue;
        const auto inst = from_thumb ? lift_thumb(uint32_t(from), u16(source.image, offset),
                                                u16(source.image, offset + 2))
                                     : lift_arm(uint32_t(from), u32(source.image, offset));
        const uint32_t target = uint32_t(to) | unsigned(to_thumb);
        if (!inst || inst->target != target)
            continue;
        const auto module = m[4].str();
        if (module == "main" || module == "itcm") {
            roots[module].push_back(target);
        } else {
            const auto start = module.find('(') + 1;
            std::istringstream ids(module.substr(start, module.size() - start - 1));
            for (std::string id; std::getline(ids, id, ',');)
                roots[std::format("ov{:03}", std::stoul(id))].push_back(target);
        }
    }
}

void add_call_roots(Options& options, const Rom& rom, const ModuleRoots& roots, const std::string& name)
{
    if (const auto found = roots.find(name); found != roots.end())
        for (uint32_t target : found->second)
            if (valid_pc(rom, target))
                options.roots.push_back(target);
}

Plan discover(const Rom& rom, const Hooks& hooks, const Options& options,
              const Rom& main, const std::vector<Overlay>& overlays, const Arm9Layout& layout)
{
    Plan plan;
    std::vector<uint32_t> pending;
    for (const auto& [pc, _] : hooks)
        pending.push_back(pc);
    for (const auto& symbol : options.symbols)
        pending.push_back(symbol.pc);
    pending.insert(pending.end(), options.roots.begin(), options.roots.end());

    std::set<uint32_t> visited;
    while (!pending.empty()) {
        const auto pc = pending.back();
        pending.pop_back();
        if (!visited.insert(pc).second)
            continue;
        const bool thumb = pc & 1;
        const unsigned size = thumb ? 2 : 4;
        const uint32_t addr = pc & ~1u;
        std::optional<Instruction> inst;
        std::string issue;
        if (!valid_pc(rom, pc)) {
            if (!valid_pc(main, pc) && !std::ranges::any_of(overlays, [&](const Overlay& overlay) {
                    return valid_pc(overlay.code, pc);
                }) && !std::ranges::any_of(layout.autoloads, [&](const Autoload& region) {
                    return region.executable && valid_pc(region.code, pc);
                }))
                plan.issues.push_back(json::object{{"pc", address(pc)},
                    {"reason", "target is outside the ARM9 modules or misaligned"}});
            continue;
        } else if (const auto it = hooks.find(pc); it != hooks.end()) {
            auto code = adapter(it->second);
            code.emplace_back("ntr_jump(s, s->r[14], -1);");
            inst = Instruction{size, std::move(code), {}, false, 14, true};
            plan.hooks.push_back(json::object{{"pc", address(pc)}, {"symbol", it->second}});
        } else {
            const auto offset = addr - rom.base;
            const uint32_t word = thumb ? u16(rom.image, offset) : u32(rom.image, offset);
            if (thumb) {
                const auto next = size_t(offset) + 4 <= rom.image.size()
                    ? std::optional<unsigned>(u16(rom.image, offset + 2)) : std::nullopt;
                inst = lift_thumb(addr, word, next);
                if (word == 0x4487)
                    add_thumb_switch_targets(rom, pc, pending);
            } else {
                inst = lift_arm(addr, word);
            }
            if (!inst) {
                const unsigned cond = !thumb && word >> 28 != 15 ? word >> 28 : 14;
                issue = std::format("unsupported instruction 0x{:0{}x}", word, size * 2);
                inst = Instruction{size, {std::format("ntr_fault(s, \"unsupported instruction\", 0x{:x}u);", word)},
                                   {}, cond != 14, cond};
            } else
                ++plan.lifted;
        }
        if (!issue.empty())
            plan.issues.push_back(json::object{{"pc", address(pc)}, {"reason", issue}});
        if (inst->target)
            pending.push_back(*inst->target);
        if (inst->falls_through)
            pending.push_back(pc + inst->size);
        plan.translated.emplace(pc, std::move(*inst));
    }
    std::ranges::sort(plan.hooks, {}, [](const auto& hook) {
        return hook.as_object().at("pc").as_string();
    });
    return plan;
}

void emit_image(std::ostream& out, std::span<const uint8_t> bytes, std::string_view name)
{
    constexpr std::string_view hex = "0123456789abcdef";
    out << "#include <stdint.h>\n\nconst uint8_t " << name << "[] = {\n";
    for (size_t i = 0; i < bytes.size(); ++i) {
        const auto b = bytes[i];
        if (i % 16 == 0)
            out << "    ";
        out << "0x" << hex[b >> 4] << hex[b & 15] << ',';
        out << ((i % 16 == 15 || i + 1 == bytes.size()) ? '\n' : ' ');
    }
    out << "};\n";
}

void emit_source(std::ostream& out, const Rom& rom, const Hooks& hooks, const Plan& plan,
                 const Options& options, std::string_view step, size_t bss = 0)
{
    std::set<std::string_view> headers;
    for (const auto& [_, name] : hooks)
        if (const auto* header = sdk_apis().at(name).header)
            headers.insert(header);
    out << "#include \"ntr_runtime.h\"\n#include <stdlib.h>\n#include <string.h>\n";
    for (auto header : headers)
        out << "#include <" << header << ">\n";

    std::map<uint32_t, std::string_view> names;
    for (const auto& symbol : options.symbols)
        names.try_emplace(symbol.pc, symbol.name);
    for (const auto& [pc, name] : hooks)
        names[pc] = name;
    // An executable autoload can receive more code in its zero-filled tail at runtime.
    const auto fallback = std::format("ntr_untranslated(s, {}u, {}u); return;\n    }}\n}}\n",
                                      address(rom.base), rom.image.size() + bss);

    const auto same_page = [&](uint32_t pc, uint32_t target) {
        return pc >> page_bits == target >> page_bits && plan.translated.contains(target);
    };
    const auto has_continuation = [](const Instruction& inst) {
        return inst.condition != 14 || (!inst.indirect && !inst.target && inst.falls_through);
    };
    std::set<uint32_t> labels;
    for (const auto& [pc, inst] : plan.translated) {
        if (inst.target && same_page(pc, *inst.target))
            labels.insert(*inst.target);
        if (has_continuation(inst) && same_page(pc, pc + inst.size))
            labels.insert(pc + inst.size);
    }
    const auto emit_edge = [&](uint32_t pc, uint32_t target, std::string_view indent) {
        if (same_page(pc, target))
            out << std::format("{}goto pc_{:08x};\n", indent, target);
        else
            out << std::format("{}s->pc = {}u;\n{}return;\n", indent, address(target), indent);
    };
    std::set<uint32_t> pages;
    for (const auto& [pc, inst] : plan.translated) {
        const auto page = pc >> page_bits;
        if (pages.insert(page).second) {
            if (pages.size() > 1)
                out << "    default: " << fallback;
            out << std::format("\nstatic void page_{:x}(NtrState *s)\n{{\n    switch (s->pc) {{\n", page);
        }
        if (const auto name = names.find(pc); name != names.end())
            out << "    /* " << name->second << " */\n";
        out << std::format("    case {}u:\n", address(pc));
        if (labels.contains(pc))
            out << std::format("    pc_{:08x}:\n", pc);
        out << std::format("    {{\n        s->pc = {}u;\n        s->r[15] = {}u;\n",
                           address(pc), address((pc & ~1u) + (pc & 1 ? 4 : 8)));
        if (!hooks.contains(pc)) {
            const auto offset = (pc & ~1u) - rom.base;
            if (pc & 1) {
                const uint32_t expected = inst.size == 4 ? u32(rom.image, offset) : u16(rom.image, offset);
                out << std::format("        ntr_thumb_guard(s, {}u, {});\n", address(expected), inst.size);
            } else {
                out << std::format("        if (ntr_arm_guard(s, {}u)) return;\n",
                                   address(u32(rom.image, offset)));
            }
        }
        const std::string_view indent = inst.condition == 14 ? "        " : "            ";
        if (inst.condition != 14)
            out << std::format("        if (ntr_condition(s, {})) {{\n", inst.condition);
        for (const auto& line : inst.code)
            out << indent << line << '\n';
        if (inst.target)
            emit_edge(pc, *inst.target, indent);
        if (inst.indirect)
            out << indent << "s->pc = s->next;\n" << indent << "return;\n";
        if (inst.condition != 14)
            out << "        }\n";
        if (has_continuation(inst))
            emit_edge(pc, pc + inst.size, "        ");
        out << "    }\n";
    }
    if (!pages.empty())
        out << "    default: " << fallback;
    out << std::format("\nvoid {}(NtrState *s)\n{{\n    switch (s->pc >> {}) {{\n", step, page_bits);
    for (auto page : pages)
        out << std::format("    case 0x{:x}u: page_{:x}(s); return;\n", page, page);
    out << "    default: " << fallback;
}

void emit_entry(std::ostream& out, const Rom& rom, const std::vector<Overlay>& overlays,
                const Arm9Layout& layout, uint32_t entry, const Options& options,
                std::optional<uint32_t> arena_init)
{
    out << std::format("\nextern const uint8_t ntr_arm9_image[{}];\n", rom.image.size());
    out << "extern const uint8_t ntr_rom_header[0x160];\n";
    for (const auto& overlay : overlays) {
        out << std::format("extern const uint8_t overlay_{}_image[];\n", overlay.id);
        out << std::format("void overlay_{}_step(NtrState *s);\n", overlay.id);
    }
    for (const auto& region : layout.autoloads) {
        if (!region.code.image.empty())
            out << std::format("extern const uint8_t autoload_{:08x}_image[{}];\n",
                               region.code.base, region.code.image.size());
        if (region.executable)
            out << std::format("void autoload_{:08x}_step(NtrState *s);\n", region.code.base);
    }
    if (!overlays.empty()) {
        out << "\nstatic const NtrOverlay overlays[] = {\n";
        for (const auto& o : overlays)
            out << std::format("    {{{}u, {}u, {}u, {}u, {}u, {}u, {}u, {}u, {}u, {}u, "
                               "overlay_{}_image, overlay_{}_step}},\n",
                               o.id, address(o.code.base), o.code.image.size(), o.bss,
                               address(o.init_begin), address(o.init_end), o.file_id, o.flags,
                               o.file_begin, o.file_end, o.id, o.id);
        out << "};\n";
    }
    out << std::format("\nstatic uint32_t run(uint8_t *ram, NtrMapMemory map_memory,"
                       " NtrWaitInterrupt wait_interrupt, NtrWriteIo write_io, NtrSoundCommands sound_commands, const char *rom_path)\n{{\n"
                       "    NtrCartridge cartridge = {{ .path = rom_path }};\n"
                       "    NtrFiles files = {{0}};\n"
                       "    NtrMath math = {{0}};\n"
                       "    NtrDma dma = {{0}};\n"
                       "    NtrCp15 cp15 = {{0}};\n"
                       "    NtrTimers timers = {{0}};\n"
                       "    NtrPxi pxi = {{ .peer_sync = 8, .power_registers = {{0x0c}},\n"
                       "                    .sound_shared_work_command = {}, .sound_commands = sound_commands }};\n"
                       "    NtrState state = {{ .ram = ram, .map_memory = map_memory, .files = &files,\n"
                       "                       .cartridge = &cartridge, .math = &math, .dma = &dma,\n"
                       "                       .cp15 = &cp15, .timers = &timers,\n"
                       "                       .wait_interrupt = wait_interrupt, .write_io = write_io,\n"
                       "                       .pc = {}u, .cpsr_control = 0x1f, .main_step = arm9_step }};\n"
                       "    state.r[13] = {}u;\n    state.r[14] = NTR_RETURN;\n",
                       options.sound_shared_work_command, address(entry), address(options.stack));
    if (options.legacy_card_backup)
        out << "    NtrCardBackup card_backup = {0};\n";
    if (!overlays.empty())
        out << "    uint8_t active[sizeof(overlays) / sizeof(overlays[0])] = {0};\n"
               "    state.overlays = overlays;\n    state.overlay_state = active;\n"
               "    state.overlay_count = sizeof(active);\n";
    const bool itcm_overlays = std::ranges::any_of(overlays, [](const Overlay& overlay) {
        return overlay.code.base < ram_base;
    });
    if (itcm_overlays)
        out << "    uint8_t itcm[0x8000] = {0};\n";
    std::set<uint32_t> dtcm_windows;
    for (const auto& region : layout.autoloads) {
        if (region.code.base >= ram_base && region.code.base < ram_end) {
            // Native services (including sound) access these bytes directly through ram.
            out << std::format("    uint8_t *mem_{0:08x} = ram + (0x{0:08x}u - NTR_RAM_BASE);\n",
                               region.code.base);
            if (region.bss)
                out << std::format("    memset(mem_{:08x} + {}, 0, {});\n",
                                   region.code.base, region.code.image.size(), region.bss);
        } else if (itcm_overlays && region.executable) {
            out << std::format("    uint8_t *mem_{:08x} = itcm + {};\n", region.code.base,
                               region.code.base - 0x01ff8000u);
        } else if (region.dtcm_base) {
            if (dtcm_windows.insert(region.dtcm_base).second)
                out << std::format("    uint8_t mem_{:08x}[{}] = {{0}};\n", region.dtcm_base, dtcm_size);
        } else {
            out << std::format("    uint8_t mem_{:08x}[{}] = {{0}};\n", region.code.base,
                               region.code.image.size() + region.bss);
        }
    }
    if (dtcm_windows.size() == 1) {
        const auto top = *dtcm_windows.begin() + dtcm_size;
        out << std::format("    state.banked_sp[2] = {}u;\n    state.banked_sp[3] = {}u;\n",
                           address(top - 0x80), address(top - 0x40));
        if (layout.irq_entry) {
            out << std::format("    state.irq_vector = {}u;\n", address(top - 4));
        }
    }
    if (arena_init)
        out << "    uint8_t arena_info[0x4c] = {0};\n";
    if (!layout.autoloads.empty() || arena_init || itcm_overlays) {
        out << "    const NtrRegion regions[] = {\n";
        if (arena_init)
            out << "        {0x027ffda0u, sizeof(arena_info), arena_info, NULL},\n";
        for (const auto window : dtcm_windows)
            out << std::format("        {{{0}u, sizeof(mem_{1:08x}), mem_{1:08x}, NULL}},\n",
                               address(window), window);
        for (const auto& region : layout.autoloads) {
            if (region.dtcm_base)
                continue;
            const auto step = region.executable
                ? std::format("autoload_{:08x}_step", region.code.base) : "NULL";
            out << std::format("        {{{}u, {}, mem_{:08x}, {}}},\n",
                               address(region.code.base), region.code.image.size() + region.bss,
                               region.code.base, step);
        }
        if (itcm_overlays)
            out << "        {0x01ff8000u, sizeof(itcm), itcm, NULL},\n";
        out << "    };\n    state.regions = regions;\n"
               "    state.region_count = sizeof(regions) / sizeof(regions[0]);\n";
        for (const auto& region : layout.autoloads) {
            const auto base = region.dtcm_base ? region.dtcm_base : region.code.base;
            if (!region.code.image.empty())
                out << std::format("    memcpy(mem_{0:08x} + {1}, autoload_{2:08x}_image, "
                                   "sizeof(autoload_{2:08x}_image));\n",
                                   base, region.code.base - base, region.code.base);
        }
    }
    out << std::format("    memcpy(ram + ({}u - NTR_RAM_BASE), ntr_arm9_image, sizeof(ntr_arm9_image));\n",
                       address(rom.base));
    if (layout.bss_end != layout.bss_begin)
        out << std::format("    memset(ram + ({}u - NTR_RAM_BASE), 0, {}u);\n",
                           address(layout.bss_begin), layout.bss_end - layout.bss_begin);
    out << "    if (map_memory) {\n"
           "        uint8_t *header = map_memory(0x027ffe00u, sizeof(ntr_rom_header));\n"
           "        if (header)\n"
           "            memcpy(header, ntr_rom_header, sizeof(ntr_rom_header));\n"
           "        if (wait_interrupt && map_memory(0x027fff8cu, 4)) {\n"
           "            state.pxi = &pxi;\n"
           "            ntr_store(&state, 0x027fff8cu, 4, "
        << (options.offline_wireless ? "0xb7e0u" : options.wireless_vram ? "0xb3e0u" : "0x33e0u") << ");\n";
    if (options.legacy_card_backup)
        out << "            ntr_init_legacy_card(&state, &card_backup);\n";
    if (options.cartridge_chip_id)
        out << std::format("            cartridge.chip_id = {}u;\n"
                           "            ntr_store(&state, 0x027ffc00u, 4, cartridge.chip_id);\n"
                           "            ntr_store(&state, 0x027ff800u, 4, cartridge.chip_id);\n"
                           "            ntr_store(&state, 0x027ffc40u, 2, 1u);\n",
                           address(options.cartridge_chip_id));
    out << "        }\n"
           "    }\n";
    if (dtcm_windows.size() == 1 && layout.irq_entry)
        out << std::format("    ntr_store(&state, state.irq_vector, 4, {}u);\n", address(*layout.irq_entry));
    const auto initialize = [&](uint32_t pc) {
        out << std::format("    {{\n        NtrState init = state;\n        init.pc = {}u;\n"
                           "        ntr_execute(&init);\n    }}\n", address(pc));
    };
    if (arena_init)
        initialize(*arena_init);
    for (auto pc : options.startup_calls)
        initialize(pc);
    out << "    ntr_execute(&state);\n    if (files.finish)\n        files.finish(&files);\n"
           "    if (cartridge.stream)\n        fclose(cartridge.stream);\n"
           "    return state.r[0];\n}\n";
    out << "\nuint32_t ntr_run_mapped_rom(uint8_t *ram, NtrMapMemory map_memory, const char *rom_path)\n{\n"
           "    return run(ram, map_memory, NULL, NULL, NULL, rom_path);\n}\n";
    out << "\nuint32_t ntr_run_host_io_sound(uint8_t *ram, NtrMapMemory map_memory,"
           " NtrWaitInterrupt wait_interrupt, NtrWriteIo write_io, NtrSoundCommands sound_commands)\n{\n"
           "    const char *rom = getenv(\"NTR_ROM\");\n"
           "    return run(ram, map_memory, wait_interrupt, write_io, sound_commands, rom ? rom : \"";
    for (unsigned char byte : options.rom_path.string())
        out << std::format("\\{:03o}", byte);
    out << "\");\n}\n";
    out << "\nuint32_t ntr_run_host_io(uint8_t *ram, NtrMapMemory map_memory,"
           " NtrWaitInterrupt wait_interrupt, NtrWriteIo write_io)\n{\n"
           "    return ntr_run_host_io_sound(ram, map_memory, wait_interrupt, write_io, NULL);\n}\n";
    out << "\nuint32_t ntr_run_host(uint8_t *ram, NtrMapMemory map_memory,"
           " NtrWaitInterrupt wait_interrupt)\n{\n"
           "    return ntr_run_host_io(ram, map_memory, wait_interrupt, NULL);\n}\n";
    out << "\nuint32_t ntr_run_mapped(uint8_t *ram, NtrMapMemory map_memory)\n{\n"
           "    return ntr_run_host(ram, map_memory, NULL);\n}\n";
    out << "\nuint32_t ntr_run(uint8_t *ram)\n{\n    return ntr_run_mapped(ram, NULL);\n}\n";
}

bool path_taken(const fs::path& path)
{
    return fs::symlink_status(path).type() != fs::file_type::not_found;
}

void add_local_libntr(const fs::path& checkout, const fs::path& destination)
{
    const auto source = fs::canonical(checkout);
#ifdef _WIN32
    // A regular Windows account may lack the privilege to create symlinks.
    std::error_code error;
    fs::create_directory_symlink(source, destination, error);
    if (!error)
        return;

    const auto relative = fs::relative(destination.parent_path(), source);
    if (!relative.empty() && *relative.begin() != "..")
        throw std::runtime_error("choose an output directory outside the libntr checkout");

    // Copy the SDK sources only. A checkout can contain its own MSYS2 home.
    fs::create_directory(destination);
    for (const auto name : {"meson.build", "meson.options", "LICENSE", "components", "gen",
                            "include", "libraries", "specfiles", "subprojects", "tools"}) {
        if (fs::exists(source / name))
            fs::copy(source / name, destination / name,
                     fs::copy_options::recursive | fs::copy_options::skip_symlinks);
    }
#else
    fs::create_directory_symlink(source, destination);
#endif
}

class Stage {
public:
    explicit Stage(const fs::path& parent)
    {
        std::random_device random;
        for (int attempt = 0; attempt < 16; ++attempt) {
            directory = parent / std::format(".ntr-recomp-{:08x}", random());
            if (fs::create_directory(directory))
                return;
        }
        throw std::runtime_error("could not create a staging directory");
    }
    Stage(const Stage&) = delete;
    Stage& operator=(const Stage&) = delete;
    ~Stage()
    {
        if (!directory.empty()) {
            std::error_code unused;
            fs::remove_all(directory, unused);
        }
    }
    const fs::path& path() const { return directory; }
    void publish(const fs::path& destination)
    {
        if (path_taken(destination))
            throw std::runtime_error("output appeared during generation: " + destination.string());
        fs::rename(directory, destination);
        directory.clear();
    }
private:
    fs::path directory;
};
}

size_t update_runtime(const fs::path& directory)
{
    for (const auto name : {"recompiled.c", "arm9_image.c", "report.json", "meson.build"}) {
        if (!fs::is_regular_file(fs::symlink_status(directory / name)))
            throw std::runtime_error("not a generated ntr-recomp project: " + directory.string());
    }

    // Stage all changes before replacing any source. Renaming also avoids
    // writing through hard links to files elsewhere in the project.
    Stage stage(directory);
    std::vector<fs::path> changed;
    for (const auto& [name, contents] : runtime_files) {
        const auto target = directory / name;
        const auto status = fs::symlink_status(target);
        if (fs::exists(status)) {
            if (!fs::is_regular_file(status))
                throw std::runtime_error("expected a regular runtime file: " + target.string());
            if (fs::file_size(target) == contents.size() && read_text(target) == contents)
                continue;
        }
        write_file(stage.path() / name, contents);
        changed.emplace_back(name);
    }
    for (const auto& name : changed)
        fs::rename(stage.path() / name, directory / name);
    return changed.size();
}

static void check_strict(const Plan& plan, std::string_view module, bool strict)
{
    if (strict && !plan.issues.empty()) {
        const auto& first = plan.issues.front().as_object();
        throw std::runtime_error(std::format("{}: {} static translation issues; {}: {}",
                                 module, plan.issues.size(), std::string_view(first.at("pc").as_string()),
                                 std::string_view(first.at("reason").as_string())));
    }
}

void generate(const Rom& rom, const Hooks& hooks, const std::vector<Overlay>& overlays,
              const Arm9Layout& layout, const Catalog& catalog, const Options& options,
              json::object& report, const std::function<void(std::string_view)>& progress)
{
    const uint32_t entry = options.entry.value_or(rom.entry);
    if (!valid_pc(rom, entry))
        throw std::runtime_error("entry is outside the ARM9 image or misaligned: " + address(entry));
    for (auto pc : options.roots)
        if (!valid_pc(rom, pc))
            throw std::runtime_error("root is outside the ARM9 image or misaligned: " + address(pc));
    if (options.stack % 8 || options.stack <= rom.base + rom.image.size() ||
        options.stack <= layout.bss_end || options.stack > ram_end)
        throw std::runtime_error("stack must be eight-byte aligned and above the ARM9 image in main RAM");
    if (path_taken(options.destination))
        throw std::runtime_error("output already exists: " + options.destination.string());
    if (!options.libntr.empty() && !fs::is_regular_file(options.libntr / "meson.build"))
        throw std::runtime_error("--libntr must point to a libntr source checkout");
    if (!options.overlay_symbols.empty() && !fs::is_directory(options.overlay_symbols))
        throw std::runtime_error("--overlay-symbols must point to an overlay symbol directory");
    for (const auto& o : overlays)
        if (o.code.base + o.code.image.size() + o.bss >= options.stack)
            throw std::runtime_error("stack must be above ARM9 overlay " + std::to_string(o.id));

    progress("Lifting ARM9");
    ModuleRoots call_roots;
    if (!options.symbols_path.empty()) {
        const auto directory = options.symbols_path.parent_path();
        read_call_roots(directory / "relocs.txt", rom, call_roots);
        for (const auto& region : layout.autoloads)
            if (region.executable && region.code.base < ram_base)
                read_call_roots(directory / "itcm/relocs.txt", region.code, call_roots);
    }
    if (!options.overlay_symbols.empty())
        for (const auto& overlay : overlays)
            read_call_roots(options.overlay_symbols / std::format("ov{:03}", overlay.id) / "relocs.txt",
                            overlay.code, call_roots);
    auto main_options = options;
    main_options.roots.push_back(entry);
    main_options.roots.insert(main_options.roots.end(), options.startup_calls.begin(),
                              options.startup_calls.end());
    add_call_roots(main_options, rom, call_roots, "main");
    auto arena_init = options.arena_init;
    if (std::ranges::any_of(hooks, [](const auto& hook) { return hook.second == "OS_Init"; })) {
        const auto arena = std::ranges::find(options.symbols, "OS_InitArena", &FunctionSymbol::name);
        if (arena != options.symbols.end())
            arena_init = arena->pc;
    }
    auto plan = discover(rom, hooks, main_options, rom, overlays, layout);
    check_strict(plan, "main ARM9", options.strict);

    progress("Writing ARM9 source");
    Stage stage(options.destination.parent_path());
    std::ofstream source(stage.path() / "recompiled.c");
    emit_source(source, rom, hooks, plan, options, "arm9_step");
    emit_entry(source, rom, overlays, layout, entry, options, arena_init);
    source.close();
    if (!source)
        throw std::runtime_error("could not write recompiled.c");
    progress("Writing ARM9 image");
    std::ofstream image(stage.path() / "arm9_image.c");
    emit_image(image, rom.image, "ntr_arm9_image");
    write_file(stage.path() / "header.bin",
               {reinterpret_cast<const char*>(rom.header.data()), rom.header.size()});
    emit_image(image, std::span(rom.header).first(0x160), "ntr_rom_header");
    image.close();
    if (!image)
        throw std::runtime_error("could not write arm9_image.c");
    json::array overlay_reports;
    const auto overlay_dir = stage.path() / "overlays";
    fs::create_directory(overlay_dir);
    std::string overlay_sources = "overlay_sources = files(\n";
    for (const auto& overlay : overlays) {
        const auto module = std::format("ov{:03}", overlay.id);
        progress(std::format("Recompiling overlay {}", overlay.id));
        const auto prefix = std::format("overlay_{}", overlay.id);
        Options overlay_options;
        add_call_roots(overlay_options, overlay.code, call_roots, module);
        if (!options.overlay_symbols.empty()) {
            const auto map = options.overlay_symbols / module / "symbols.txt";
            if (fs::is_regular_file(map))
                overlay_options.symbols = read_function_symbols(overlay.code, map);
        }
        for (uint32_t addr = overlay.init_begin; addr < overlay.init_end; addr += 4) {
            const auto target = u32(overlay.code.image, addr - overlay.code.base);
            if (target)
                overlay_options.roots.push_back(target);
        }
        auto overlay_catalog = catalog;
        for (auto& signature : symbol_catalog(overlay.code, overlay_options.symbols))
            overlay_catalog.push_back(std::move(signature));
        json::array matches;
        const auto overlay_hooks = scan(overlay.code, overlay_catalog, matches);
        auto overlay_plan = discover(overlay.code, overlay_hooks, overlay_options, rom, overlays, layout);
        check_strict(overlay_plan, module, options.strict);
        const auto code_name = module + ".c", data_name = module + "_image.c";
        std::ofstream code(overlay_dir / code_name), data(overlay_dir / data_name);
        emit_source(code, overlay.code, overlay_hooks, overlay_plan, overlay_options, prefix + "_step");
        emit_image(data, overlay.code.image, prefix + "_image");
        code.close();
        data.close();
        if (!code || !data)
            throw std::runtime_error("could not write " + module);
        overlay_sources += std::format("    '{}', '{}',\n", code_name, data_name);
        overlay_reports.push_back(json::object{
            {"id", overlay.id}, {"ram_address", address(overlay.code.base)},
            {"image_size", overlay.code.image.size()}, {"bss_size", overlay.bss},
            {"mapped_functions", overlay_options.symbols.size()},
            {"lifted_instructions", overlay_plan.lifted}, {"hooks", std::move(overlay_plan.hooks)},
            {"translation_issues", std::move(overlay_plan.issues)},
        });
    }
    json::array autoload_reports;
    for (const auto& region : layout.autoloads) {
        const auto prefix = std::format("autoload_{:08x}", region.code.base);
        progress(std::format("Processing autoload at {}", address(region.code.base)));
        if (!region.code.image.empty()) {
            const auto filename = prefix + "_image.c";
            std::ofstream data(overlay_dir / filename);
            emit_image(data, region.code.image, prefix + "_image");
            data.close();
            if (!data)
                throw std::runtime_error("could not write " + filename);
            overlay_sources += std::format("    '{}',\n", filename);
        }
        json::object row{{"ram_address", address(region.code.base)},
                         {"image_size", region.code.image.size()}, {"bss_size", region.bss}};
        if (region.executable) {
            Options autoload_options;
            autoload_options.roots.push_back(region.code.entry);
            if (layout.irq_entry && valid_pc(region.code, *layout.irq_entry))
                autoload_options.roots.push_back(*layout.irq_entry);
            if (region.code.base < ram_base)
                add_call_roots(autoload_options, region.code, call_roots, "itcm");
            auto autoload_catalog = catalog;
            if (region.code.base < ram_base && !options.symbols_path.empty()) {
                const auto map = options.symbols_path.parent_path() / "itcm" / "symbols.txt";
                if (fs::is_regular_file(map)) {
                    autoload_options.symbols = read_function_symbols(region.code, map);
                    for (auto& signature : symbol_catalog(region.code, autoload_options.symbols))
                        autoload_catalog.push_back(std::move(signature));
                }
            }
            json::array matches;
            auto region_hooks = scan(region.code, autoload_catalog, matches);
            if (options.nsmb_autoload_hooks && region.code.base == 0x02043380u) {
                // Keep cartridge locks, file positions and VRAM banking in guest state.
                std::erase_if(region_hooks, [](const auto& hook) {
                    const auto& name = hook.second;
                    return name.starts_with("CARD_") || name.starts_with("FS_") ||
                           name.starts_with("GX_") || name.starts_with("GXS_") || name.starts_with("G3X_");
                });
                region_hooks.emplace(0x0206ab9cu, "FS_LoadOverlay");
                region_hooks.emplace(0x0206ab48u, "FS_UnloadOverlay");
            }
            auto region_plan = discover(region.code, region_hooks, autoload_options, rom, overlays, layout);
            check_strict(region_plan, prefix, options.strict);
            const auto filename = prefix + ".c";
            std::ofstream code(overlay_dir / filename);
            emit_source(code, region.code, region_hooks, region_plan, autoload_options, prefix + "_step", region.bss);
            code.close();
            if (!code)
                throw std::runtime_error("could not write " + filename);
            overlay_sources += std::format("    '{}',\n", filename);
            row["lifted_instructions"] = region_plan.lifted;
            row["hooks"] = std::move(region_plan.hooks);
            row["translation_issues"] = std::move(region_plan.issues);
        }
        autoload_reports.push_back(std::move(row));
    }
    progress("Writing project");
    write_file(overlay_dir / "meson.build", overlay_sources + ")\n");
    for (const auto& [name, contents] : runtime_files)
        write_file(stage.path() / name, contents);
    write_file(stage.path() / "meson.build", assets::meson);
    write_file(stage.path() / "meson.options", assets::meson_options);
    fs::create_directories(stage.path() / "subprojects");
    write_file(stage.path() / "subprojects/libntr.wrap", assets::libntr_wrap);
    fs::create_directories(stage.path() / "subprojects/packagefiles");
    if (!options.libntr.empty())
        add_local_libntr(options.libntr, stage.path() / "subprojects/libntr");

    json::array roots;
    for (auto pc : options.roots)
        roots.push_back(json::value_from(address(pc)));
    report["entry"] = address(entry);
    report["stack"] = address(options.stack);
    report["additional_roots"] = std::move(roots);
    report["translated_entries"] = plan.translated.size();
    report["lifted_instructions"] = plan.lifted;
    report["mapped_functions"] = options.symbols.size();
    report["hooks"] = std::move(plan.hooks);
    report["translation_issues"] = std::move(plan.issues);
    report["overlays"] = std::move(overlay_reports);
    report["autoloads"] = std::move(autoload_reports);
    write_file(stage.path() / "report.json", json::serialize(report) + "\n");
    stage.publish(options.destination);
}
}
