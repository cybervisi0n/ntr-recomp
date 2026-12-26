#include "recomp.hpp"
#include "assets.hpp"

#include <charconv>
#include <iostream>
#include <stdexcept>

namespace {
using namespace ntr;

void usage()
{
    std::cout <<
        "Usage:\n"
        "  ntr-recomp ROM.nds --output DIR [OPTIONS]\n"
        "  ntr-recomp recompile ROM.nds --output DIR [OPTIONS]\n"
        "  ntr-recomp scan ROM.nds [--catalog FILE] [--reference ELF]\n"
        "  ntr-recomp signatures --elf ELF | --rom ROM.nds --symbols MAP\n"
        "                        --output FILE [--fingerprint | --mask-arm-branches]\n"
        "  ntr-recomp sdk\n\n"
        "Scan and recompile options:\n"
        "  --catalog FILE      Load a version 1 SDK signature catalog (repeatable)\n"
        "  --reference ELF     Read signatures from an ARM ELF executable or object (repeatable)\n"
        "  --arm9-image FILE   Read a prepared ARM9 image at the ROM load address\n\n"
        "Recompile options:\n"
        "  --entry ADDRESS     Select the guest entry point (bit 0 selects Thumb)\n"
        "  --root ADDRESS      Add a known indirect branch target (repeatable)\n"
        "  --symbols MAP       Lift functions and scan SDK signatures from a matching ROM symbol map\n"
        "  --overlay-symbols DIR  Read overlay maps from ov<ID>/symbols.txt (e.g. ov000)\n"
        "  --stack ADDRESS     Set an eight-byte aligned guest stack pointer\n"
        "  --libntr DIR        Use a local libntr checkout in the generated project\n"
        "  --strict            Reject any static translation issue\n";
}

uint32_t number(std::string_view text)
{
    const int base = text.starts_with("0x") || text.starts_with("0X") ? 16 : 10;
    const auto digits = base == 16 ? text.substr(2) : text;
    uint32_t value = 0;
    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value, base);
    if (error != std::errc{} || end != digits.data() + digits.size())
        throw std::runtime_error("invalid address: " + std::string(text));
    return value;
}

void append(Catalog& catalog, Catalog more)
{
    catalog.insert(catalog.end(), std::make_move_iterator(more.begin()),
                   std::make_move_iterator(more.end()));
}

void build_catalog(int argc, char** argv)
{
    Catalog catalog;
    std::vector<fs::path> elf;
    fs::path rom, symbols, prepared, output;
    bool mask = false, fingerprint = false;
    for (int i = 2; i < argc; ++i) {
        const std::string_view flag = argv[i];
        const auto argument = [&]() {
            if (++i == argc)
                throw std::runtime_error("missing value for " + std::string(flag));
            return argv[i];
        };
        if (flag == "--elf")
            elf.emplace_back(argument());
        else if (flag == "--rom")
            rom = argument();
        else if (flag == "--symbols")
            symbols = argument();
        else if (flag == "--arm9-image")
            prepared = argument();
        else if (flag == "--output" || flag == "-o")
            output = argument();
        else if (flag == "--fingerprint")
            fingerprint = true;
        else if (flag == "--mask-arm-branches")
            mask = true;
        else
            throw std::runtime_error("unknown signatures option: " + std::string(flag));
    }
    if (output.empty() || (mask && fingerprint))
        throw std::runtime_error("signatures requires --output and accepts one catalog format");
    if (!elf.empty() && rom.empty() && symbols.empty() && prepared.empty()) {
        for (const auto& file : elf)
            append(catalog, elf_catalog(file));
    } else if (elf.empty() && !rom.empty() && !symbols.empty()) {
        catalog = map_catalog(read_rom(rom, prepared), symbols);
    } else {
        throw std::runtime_error("provide --elf or --rom with --symbols");
    }
    if (catalog.empty())
        throw std::runtime_error("reference contains no usable functions with supported SDK names");
    if (fs::exists(output) || fs::is_symlink(output))
        throw std::runtime_error("output already exists: " + output.string());
    write_file(output, serialize_catalog(catalog, mask, fingerprint));
    std::cout << "Wrote SDK signatures to " << output.string() << '\n';
}

void process_rom(int argc, char** argv, int start, bool recompile)
{
    fs::path input, prepared, symbols;
    Catalog catalog;
    Options options;
    bool explicit_catalog = false;
    for (int i = start; i < argc; ++i) {
        const std::string_view flag = argv[i];
        const auto argument = [&]() {
            if (++i == argc)
                throw std::runtime_error("missing value for " + std::string(flag));
            return argv[i];
        };
        if (flag == "--catalog") {
            append(catalog, read_catalog(read_text(argument())));
            explicit_catalog = true;
        } else if (flag == "--reference") {
            append(catalog, elf_catalog(argument()));
            explicit_catalog = true;
        } else if (flag == "--arm9-image") {
            prepared = argument();
        } else if (recompile && (flag == "--output" || flag == "-o")) {
            options.destination = argument();
        } else if (recompile && flag == "--entry") {
            options.entry = number(argument());
        } else if (recompile && flag == "--root") {
            options.roots.push_back(number(argument()));
        } else if (recompile && flag == "--symbols") {
            symbols = argument();
        } else if (recompile && flag == "--overlay-symbols") {
            options.overlay_symbols = argument();
        } else if (recompile && flag == "--stack") {
            options.stack = number(argument());
        } else if (recompile && flag == "--libntr") {
            options.libntr = argument();
        } else if (recompile && flag == "--strict") {
            options.strict = true;
        } else if (!flag.starts_with('-') && input.empty()) {
            input = flag;
        } else {
            throw std::runtime_error("unexpected argument: " + std::string(flag));
        }
    }
    if (input.empty() || (recompile && options.destination.empty()))
        throw std::runtime_error(recompile ? "provide a ROM and --output directory" : "provide a ROM");
    auto rom = read_rom(input, prepared);
    const auto decompressed_size = rom.image.size();
    const auto sdk_version = arm9_sdk_version(rom);
    const auto application_entry = arm9_application_entry(rom);
    const bool sdk3_startup = rom.base == 0x02000000u && rom.entry == 0x02000800u &&
                              application_entry == 0x02003000u;
    const bool mario_kart_amce = sdk3_startup && rom.game_code == "AMCE" && sdk_version == 0x030028a0u;
    const bool nsmb_a2de = sdk3_startup && rom.game_code == "A2DE" && sdk_version == 0x03007532u;
    const bool yoshi_ayie = rom.game_code == "AYIE" && sdk_version == 0x02004f4fu &&
                           rom.base == 0x02000000u && rom.entry == 0x02000800u;
    const bool scribblenauts_bsle = rom.game_code == "BSLE" && sdk_version == 0x04027537u &&
                                   rom.entry == 0x02000800u && application_entry == 0x02000c68u;
    const bool super_scribblenauts_bh2e = rom.game_code == "BH2E" && sdk_version == 0x05047531u &&
                                         rom.entry == 0x02000800u && application_entry == 0x02000c78u;
    if (sdk_version && ((*sdk_version >> 16) == 0x0402 || (*sdk_version >> 24) == 5))
        options.sound_shared_work_command = 29;
    if (!options.entry)
        options.entry = application_entry;
    const auto layout = read_layout(rom);
    if (!explicit_catalog) {
        catalog = read_catalog(yoshi_ayie ? assets::yoshi_catalog : assets::catalog);
        append(catalog, read_catalog(assets::normalized_catalog));
        if (scribblenauts_bsle)
            append(catalog, read_catalog(assets::scribblenauts_catalog));
    }
    if (!symbols.empty()) {
        options.symbols_path = symbols;
        options.symbols = read_function_symbols(rom, symbols);
        if (options.symbols.empty())
            throw std::runtime_error("symbol map contains no functions inside the ARM9 image");
        append(catalog, symbol_catalog(rom, options.symbols));
    }
    if (catalog.empty())
        throw std::runtime_error("the supplied references contain no usable SDK signatures");

    json::array results;
    auto hooks = scan(rom, catalog, results);
    json::object report{{"game_code", rom.game_code}, {"arm9_ram_address", address(rom.base)},
                        {"arm9_image_size", decompressed_size}, {"header_entry", address(rom.entry)},
                        {"arm9_overlay_count", rom.overlay_count}, {"matches", std::move(results)}};
    if (sdk_version)
        report["arm9_sdk_version"] = address(*sdk_version);
    if (application_entry)
        report["arm9_application_entry"] = address(*application_entry);
    if (!recompile) {
        std::cout << json::serialize(report) << '\n';
        return;
    }
    if ((mario_kart_amce || nsmb_a2de) && options.entry == application_entry) {
        // NitroMain expects the SDK setup and static constructors from crt0.
        if (mario_kart_amce)
            options.startup_calls = {0x02000a5cu, 0x02133da8u, 0x02142540u};
        else
            options.startup_calls = {0x02000a5cu, 0x0207e528u, 0x02004c24u, 0x0207fca4u};
        options.cartridge_chip_id = 0x00001fc2u;
        options.sound_shared_work_command = 29;
        options.legacy_card_backup = true;
        if (!explicit_catalog) {
            // The remaining guest routines share the SDK's file, lock and VRAM
            // state. A partial set of host hooks would leave those records stale.
            std::erase_if(hooks, [](const auto& hook) {
                return hook.second == "CARD_Init" || hook.second == "CARD_LockRom" ||
                       hook.second == "CARD_UnlockRom" || hook.second == "FS_SeekFile" ||
                       hook.second.starts_with("GX_SetBankFor") || hook.second == "GX_SetGraphicsMode" ||
                       hook.second == "GX_DispOff";
            });
            hooks.try_emplace(mario_kart_amce ? 0x02005198u : 0x0206ab9cu, "FS_LoadOverlay");
            hooks.try_emplace(mario_kart_amce ? 0x02005144u : 0x0206ab48u, "FS_UnloadOverlay");
            // AMCE also starts overlays after a guest-managed asynchronous read.
            if (mario_kart_amce)
                hooks.try_emplace(0x02005314u, "FS_StartOverlay");
        }
    }
    if (yoshi_ayie && !explicit_catalog) {
        // The guest backup routines share their card state with these ROM entry points.
        std::erase_if(hooks, [](const auto& hook) {
            return hook.second == "CARD_Init" || hook.second == "CARD_LockRom" ||
                   hook.second == "CARD_UnlockRom";
        });
        options.legacy_card_backup = true;
        // The remaining touch routines use the guest PXI callback and TP state.
        const auto touch_init = hooks.find(0x02027d34u);
        if (touch_init != hooks.end() && touch_init->second == "TP_Init")
            hooks.erase(touch_init);
        const auto os_init = hooks.find(0x020cd1e8u);
        if (os_init != hooks.end() && os_init->second == "OS_Init") {
            options.arena_init = 0x020cd4acu; // OS_InitArena, the first call in the matched OS_Init.
            options.startup_calls.push_back(0x020cc75cu); // OS_InitThread initializes guest scheduler state.
            options.startup_calls.push_back(0x020290ecu); // PM_Init registers the guest power-manager callback.
        }
        // Entering NitroMain directly skips the static initializers in the ROM startup.
        if (application_entry && options.entry == application_entry)
            options.startup_calls.push_back(0x0200ffc8u);
    }
    if (scribblenauts_bsle && options.entry == application_entry) {
        // The generated startup handles autoloads and BSS. Run the remaining
        // crt0 calls for floating-point state, system setup, and constructors.
        options.startup_calls = {0x0204cf80u, 0x020163b0u, 0x0200adbcu};
        options.legacy_card_backup = true;
    }
    if (super_scribblenauts_bh2e && options.entry == application_entry) {
        // Configure CP15, initialize the SDK and heap, then run static constructors.
        options.startup_calls = {0x02000a78u, 0x020ded40u, 0x0216e330u};
        options.cartridge_chip_id = 0x00001fc2u; // Standard 32 MiB NTR cartridge.
        options.legacy_card_backup = true;
        if (!explicit_catalog)
            hooks.try_emplace(0x020fa150u, "FS_LoadOverlay");
    }
    const auto overlays = read_overlays(input, rom);
    options.rom_path = fs::absolute(input);
    generate(rom, hooks, overlays, layout, catalog, options, report);
    size_t native_hooks = 0, runtime_hooks = 0;
    uint64_t lifted = 0;
    size_t issues = 0;
    const auto count_module = [&](const json::object& module) {
        if (const auto* n = module.if_contains("lifted_instructions"))
            lifted += n->as_uint64();
        if (const auto* rows = module.if_contains("translation_issues"))
            issues += rows->as_array().size();
        if (const auto* rows = module.if_contains("hooks"))
            for (const auto& hook : rows->as_array()) {
                const std::string name(hook.as_object().at("symbol").as_string());
                if (sdk_apis().at(name).header)
                    ++native_hooks;
                else
                    ++runtime_hooks;
            }
    };
    count_module(report);
    for (const auto* key : {"overlays", "autoloads"})
        for (const auto& module : report.at(key).as_array())
            count_module(module.as_object());
    std::cout << "Generated " << options.destination.string() << " with "
              << lifted << " lifted instructions, " << native_hooks << " libntr hooks, "
              << runtime_hooks << " runtime hooks and " << issues << " static translation issues.\n";
    if (rom.overlay_count)
        std::cout << "The ROM has " << rom.overlay_count
                  << " ARM9 overlays. See report.json for per-overlay coverage.\n";
}
}

int main(int argc, char** argv)
{
    try {
        const std::string_view command = argc > 1 ? argv[1] : "--help";
        if (command == "--help" || command == "-h" ||
            (argc == 3 && std::string_view(argv[2]) == "--help")) {
            usage();
        } else if (command == "sdk" && argc == 2) {
            for (const auto& [name, _] : ntr::sdk_apis())
                std::cout << name << '\n';
        } else if (command == "signatures") {
            build_catalog(argc, argv);
        } else if (command == "scan" || command == "recompile") {
            process_rom(argc, argv, 2, command == "recompile");
        } else {
            process_rom(argc, argv, 1, true);
        }
    } catch (const std::exception& error) {
        std::cerr << "ntr-recomp: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
