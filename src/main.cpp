#include "recomp.hpp"
#include "assets.hpp"

#include <cerrno>
#include <charconv>
#include <cstdio>
#include <format>
#include <iostream>
#include <stdexcept>
#include <system_error>

#ifdef _WIN32
#include <io.h>
#include <process.h>
#else
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {
using namespace ntr;

int run_meson(std::vector<fs::path> arguments)
{
#ifdef _WIN32
    // The Windows CRT joins argv into a single command line without quoting.
    std::vector<const wchar_t*> argv{L"meson"};
    for (auto& arg : arguments) {
        if (arg.native().find_first_of(L" \t") != std::wstring::npos)
            arg = L"\"" + arg.native() + L"\"";
        argv.push_back(arg.c_str());
    }
    argv.push_back(nullptr);
    const auto result = _wspawnvp(_P_WAIT, L"meson", argv.data());
    if (result == -1)
        throw std::system_error(errno, std::generic_category(), "could not start meson");
    return static_cast<int>(result);
#else
    char program[] = "meson";
    std::vector<char*> argv{program};
    for (const auto& arg : arguments)
        argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);
    pid_t pid;
    if (int error = posix_spawnp(&pid, program, nullptr, nullptr, argv.data(), environ))
        throw std::system_error(error, std::generic_category(), "could not start meson");
    int status;
    while (waitpid(pid, &status, 0) == -1) {
        if (errno != EINTR)
            throw std::system_error(errno, std::generic_category(), "waiting for meson");
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
#endif
}

int compile_project(const fs::path& directory)
{
    if (!fs::is_regular_file(directory / "meson.build"))
        throw std::runtime_error("missing meson.build in " + directory.string());
    const auto project = fs::canonical(directory);
    const auto build = project / "build";
    if (!fs::is_regular_file(build / "meson-private/coredata.dat")) {
        if (int error = run_meson({"setup", build, project}))
            return error;
    }
    return run_meson({"compile", "-C", build});
}

bool terminal_stderr()
{
#ifdef _WIN32
    return _isatty(_fileno(stderr));
#else
    return isatty(fileno(stderr));
#endif
}

void usage()
{
    std::cout <<
        "Usage:\n"
        "  ntr-recomp ROM.nds --output DIR [OPTIONS]\n"
        "  ntr-recomp compile DIR  (set up and compile DIR/build with Meson)\n"
        "  ntr-recomp update DIR  (refresh runtime sources, keeping build and saves)\n"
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
    const bool yoshi_ayie = rom.game_code == "AYIE" && sdk_version == 0x02004f4fu &&
                           rom.base == 0x02000000u && rom.entry == 0x02000800u;
    const bool scribblenauts_bsle = rom.game_code == "BSLE" && sdk_version == 0x04027537u &&
                                   rom.entry == 0x02000800u && application_entry == 0x02000c68u;
    const bool super_scribblenauts_bh2e = rom.game_code == "BH2E" && sdk_version == 0x05047531u &&
                                         rom.entry == 0x02000800u && application_entry == 0x02000c78u;
    const bool kirby_ykwe = rom.game_code == "YKWE" && sdk_version == 0x04027531u &&
                           rom.entry == 0x02000800u && application_entry == 0x02000bb8u;
    if (sdk_version && ((*sdk_version >> 16) == 0x0402 || (*sdk_version >> 24) == 5))
        options.sound_shared_work_command = 29;
    if (!options.entry)
        options.entry = application_entry;
    auto layout = recompile ? read_layout(rom) : Arm9Layout{};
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
    // Count the ARM9 scan, lift, source and image, each extra module, and project output.
    const size_t total = 5 + rom.overlay_count + layout.autoloads.size();
    const bool show_progress = recompile && terminal_stderr();
    size_t step = 0;
    const auto progress = [&](std::string_view label) {
        if (show_progress)
            std::cerr << std::format("[{}/{}] {}\n", ++step, total, label);
    };
    progress("Scanning ARM9");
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
    if (rom.game_code == "YQUE" && sdk_version == 0x04027531u && options.entry == 0x02000bccu) {
        options.startup_calls = {0x02000a78u, 0x020226b4u, 0x02000b60u, 0x02023e34u};
        options.cartridge_chip_id = 0x00007fc2u; // 128 MiB cartridge.
        options.legacy_card_backup = true;
        // The SDK places its arena immediately after the ITCM image.
        for (auto& region : layout.autoloads)
            if (region.code.base == 0x01ff8000u && region.code.image.size() == 0x680)
                region.bss = 0x8000 - 0x680;
        // Keep file positions and VRAM bank assignments in guest SDK state.
        if (!explicit_catalog) {
            std::erase_if(hooks, [](const auto& hook) {
                const auto& name = hook.second;
                return name.starts_with("FS_") || name.starts_with("GX_") ||
                       name.starts_with("GXS_") || name.starts_with("G3X_");
            });
            hooks.emplace(0x0200fa58u, "FS_StartOverlay");
            hooks.emplace(0x0200fc3cu, "FS_UnloadOverlayImage");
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
        // Guest GX_ResetBankFor* and texture uploads read the guest VRAM bank table.
        if (!explicit_catalog)
            std::erase_if(hooks, [](const auto& hook) {
                return hook.second.starts_with("GX_SetBankFor");
            });
        // The generated startup handles autoloads and BSS. Run the remaining
        // crt0 calls for floating-point state, system setup, and constructors.
        options.startup_calls = {0x0204cf80u, 0x020163b0u, 0x0200adbcu};
        options.legacy_card_backup = true;
    }
    if (rom.game_code == "IPKE" && application_entry == 0x02000ca5u && options.entry == application_entry) {
        // The Continue menu checks the ARM7 wireless VRAM service before fading in.
        options.offline_wireless = true;
        options.cartridge_chip_id = 0x00007fc2u; // 128 MiB HeartGold cartridge.
        options.legacy_card_backup = true;
        if (!explicit_catalog) {
            std::erase_if(hooks, [](const auto& hook) {
                return hook.second.starts_with("FS_") || hook.second.starts_with("GX_");
            });
            hooks.try_emplace(0x020d8b6cu, "FS_StartOverlay");
            hooks.try_emplace(0x020d8db4u, "FS_UnloadOverlay");
        }
    }
    if (rom.game_code == "CPUE" && sdk_version == 0x04027531u &&
        application_entry == 0x02000c89u && options.entry == application_entry) {
        options.cartridge_chip_id = 0x00007fc2u; // 128 MiB Platinum cartridge.
        options.legacy_card_backup = true;
        if (!explicit_catalog) {
            // Keep guest file handles and VRAM allocation tables consistent.
            std::erase_if(hooks, [](const auto& hook) {
                return hook.second.starts_with("FS_") || hook.second.starts_with("GX_");
            });
            // Both synchronous and asynchronous loads finish in FS_StartOverlay.
            hooks.try_emplace(0x020c8974u, "FS_StartOverlay");
            hooks.try_emplace(0x020c8bbcu, "FS_UnloadOverlay");
        }
    }
    if (rom.game_code == "TCSE" && sdk_version == 0x05057535u && rom.entry == 0x02000800u &&
        application_entry == 0x02000c74u && options.entry == application_entry) {
        options.startup_calls = {0x0207b518u, 0x02000cd4u, 0x0207cb08u};
        options.cartridge_chip_id = 0x00003fc2u; // 64 MiB cartridge.
        options.legacy_card_backup = true;
        if (!explicit_catalog) {
            hooks.try_emplace(0x02006890u, "CARDi_ReadRom");
            hooks.try_emplace(0x0200ce54u, "FS_LoadOverlay");
            hooks.try_emplace(0x0200cea8u, "FS_UnloadOverlay");
        }
    }
    if (super_scribblenauts_bh2e && options.entry == application_entry) {
        // Configure CP15, initialize the SDK and heap, then run static constructors.
        options.startup_calls = {0x02000a78u, 0x020ded40u, 0x0216e330u};
        options.cartridge_chip_id = 0x00001fc2u; // Standard 32 MiB NTR cartridge.
        options.legacy_card_backup = true;
        if (!explicit_catalog)
            hooks.try_emplace(0x020fa150u, "FS_LoadOverlay");
    }
    if (rom.game_code == "AMCE" && sdk_version == 0x030028a0u &&
        application_entry == 0x02003000u && options.entry == application_entry) {
        options.cartridge_chip_id = 0x00001fc2u;
        options.legacy_card_backup = true;
        options.sound_shared_work_command = 29;
        options.wireless_vram = true;
        // Guest NitroFS and backup operations share the same card lock and file state.
        // Guest texture uploads also depend on the SDK VRAM bank allocation table.
        if (!explicit_catalog) {
            std::erase_if(hooks, [](const auto& hook) {
                return hook.second == "CARD_LockRom" || hook.second == "CARD_UnlockRom" ||
                       hook.second == "FS_SeekFile" || hook.second.starts_with("GX_SetBankFor");
            });
            // AMCE streams overlay images asynchronously before FS_StartOverlay.
            hooks.try_emplace(0x02005314u, "FS_StartOverlay");
            hooks.try_emplace(0x02005144u, "FS_UnloadOverlay");
        }
    }
    if (rom.game_code == "ADAE" && rom.header[0x1e] == 5 && sdk_version == 0x03027531u &&
        application_entry == 0x02000c55u && options.entry == application_entry) {
        options.startup_calls = {0x020ec5ccu, 0x02000b64u, 0x020ec694u};
        options.cartridge_chip_id = 0x00003fc2u;
        options.sound_shared_work_command = 29;
        // Keep NitroFS, card locks and the VRAM allocation tables in guest memory.
        if (!explicit_catalog) {
            std::erase_if(hooks, [](const auto& hook) {
                return hook.second == "CARD_LockRom" || hook.second == "CARD_UnlockRom" ||
                       hook.second == "FS_SeekFile" || hook.second.starts_with("GX_") ||
                       hook.second.starts_with("GXS_") || hook.second.starts_with("G3X_");
            });
            hooks.try_emplace(0x020d2094u, "FS_LoadOverlay");
            // Both wrappers finish the image transfer and start it before returning.
            hooks.try_emplace(0x02006171u, "FS_LoadOverlay");
            hooks.try_emplace(0x020061a9u, "FS_LoadOverlay");
            hooks.try_emplace(0x020d2040u, "FS_UnloadOverlay");
        }
        options.legacy_card_backup = true;
    }
    if (rom.game_code == "A2DE" && sdk_version == 0x03007532u && rom.entry == 0x02000800u &&
        application_entry == 0x02003000u && options.entry == application_entry) {
        // This build puts SDK code in a main RAM autoload as well as ITCM.
        for (auto& region : layout.autoloads)
            if (region.code.base == 0x02043380u && region.code.image.size() == 0x42500u)
                region.executable = true;
        options.startup_calls = {0x0207e528u, 0x02004c24u, 0x0207fca4u};
        options.cartridge_chip_id = 0x00001fc2u;
        options.legacy_card_backup = true;
        options.sound_shared_work_command = 29;
        options.nsmb_autoload_hooks = !explicit_catalog;
    }
    if (kirby_ykwe && options.entry == application_entry) {
        // crt0 configures CP15 and runs the static constructors before NitroMain.
        options.startup_calls = {0x02000a78u, 0x020361e8u};
        options.cartridge_chip_id = 0x00007fc2u; // Standard 128 MiB NTR cartridge.
        options.legacy_card_backup = true;
        if (!explicit_catalog) {
            // Keep the guest's path and file-ID operations on the same NitroFS state.
            std::erase_if(hooks, [](const auto& hook) { return hook.second.starts_with("FS_"); });
            hooks.try_emplace(0x020241ecu, "FS_LoadOverlay");
            hooks.try_emplace(0x02024240u, "FS_UnloadOverlay");
        }
    }
    const auto overlays = read_overlays(input, rom);
    options.rom_path = fs::absolute(input);
    generate(rom, hooks, overlays, layout, catalog, options, report, progress);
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
        } else if (command == "compile") {
            if (argc != 3 || !*argv[2])
                throw std::runtime_error("usage: ntr-recomp compile DIR");
            return compile_project(argv[2]);
        } else if (command == "update") {
            if (argc != 3 || !*argv[2])
                throw std::runtime_error("usage: ntr-recomp update DIR");
            const auto count = ntr::update_runtime(argv[2]);
            std::cout << "Updated " << count << " runtime files in " << argv[2] << '\n';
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
