#include "recomp.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <fstream>
#include <set>
#include <stdexcept>

namespace ntr {
constexpr std::array<uint8_t, 8> module_marker{0x21, 0x06, 0xc0, 0xde, 0xde, 0xc0, 0x06, 0x21};
std::span<const uint8_t> slice(std::span<const uint8_t> data, size_t offset, size_t size)
{
    if (offset > data.size() || size > data.size() - offset)
        throw std::runtime_error("binary data extends outside its file");
    return data.subspan(offset, size);
}

uint16_t u16(std::span<const uint8_t> data, size_t offset)
{
    auto bytes = slice(data, offset, 2);
    return uint16_t(bytes[0] | (uint16_t(bytes[1]) << 8));
}

uint32_t u32(std::span<const uint8_t> data, size_t offset)
{
    auto bytes = slice(data, offset, 4);
    return uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8) |
           (uint32_t(bytes[2]) << 16) | (uint32_t(bytes[3]) << 24);
}

std::string address(uint32_t pc) { return std::format("0x{:08x}", pc); }

static void read_exact(std::istream& stream, std::span<uint8_t> dest, const fs::path& path)
{
    if (!stream.read(reinterpret_cast<char*>(dest.data()), std::streamsize(dest.size())))
        throw std::runtime_error("could not read " + path.string());
}

Bytes read_file(const fs::path& path, size_t limit)
{
    const auto size = fs::file_size(path);
    if (size > limit)
        throw std::runtime_error("file is too large: " + path.string());
    std::ifstream stream(path, std::ios::binary);
    Bytes bytes(static_cast<size_t>(size));
    read_exact(stream, bytes, path);
    return bytes;
}

std::string read_text(const fs::path& path)
{
    auto bytes = read_file(path, 32 * 1024 * 1024);
    return {bytes.begin(), bytes.end()};
}

void write_file(const fs::path& path, std::string_view text)
{
    std::ofstream stream(path, std::ios::binary);
    stream.write(text.data(), std::streamsize(text.size()));
    stream.close();
    if (!stream)
        throw std::runtime_error("could not write " + path.string());
}

static Bytes expand_backward(Bytes image, size_t end, size_t limit)
{
    if (end < 8 || end > image.size() || image.size() > limit)
        throw std::runtime_error("invalid compressed ARM9 region");
    const auto packed = u32(image, end - 8);
    const size_t header = packed >> 24;
    const size_t compressed = packed & 0xffffff;
    const size_t growth = u32(image, end - 4);
    if (header < 8 || header >= compressed || compressed > end || !growth)
        throw std::runtime_error("invalid ARM9 compression footer");
    if (growth > limit - image.size())
        throw std::runtime_error("expanded ARM9 image exceeds main RAM");

    const size_t start = end - compressed;
    size_t cursor = end - header;
    size_t dest = end + growth;
    Bytes output(image.begin(), image.begin() + end);
    output.resize(dest);
    const auto take = [&] {
        if (cursor <= start)
            throw std::runtime_error("truncated ARM9 compression stream");
        return image[--cursor];
    };
    while (dest > start) {
        const auto flags = take();
        for (unsigned bit = 128; bit && dest > start; bit >>= 1) {
            if (flags & bit) {
                const unsigned first = take();
                const unsigned second = take();
                const size_t count = (first >> 4) + 3;
                const size_t distance = (((first & 15) << 8) | second) + 3;
                if (count > dest - start || distance > output.size() - dest)
                    throw std::runtime_error("invalid ARM9 compression back-reference");
                for (size_t i = 0; i < count; ++i) {
                    --dest;
                    output[dest] = output[dest + distance];
                }
            } else {
                output[--dest] = take();
            }
        }
    }
    output.insert(output.end(), image.begin() + end, image.end());
    return output;
}

static std::optional<size_t> module_magic(std::span<const uint8_t> image, bool require_unique = true)
{
    std::optional<size_t> parameters;
    for (size_t pos = 24; pos < 0x10000 && pos + module_marker.size() <= image.size(); pos += 4) {
        if (!std::equal(module_marker.begin(), module_marker.end(), image.begin() + pos))
            continue;
        if (parameters) {
            if (require_unique)
                throw std::runtime_error("multiple ARM9 module parameter candidates; use --arm9-image");
            return std::nullopt;
        }
        parameters = pos;
    }
    return parameters;
}

static Bytes expand_arm9(Bytes image, uint32_t base)
{
    const auto parameters = module_magic(image);
    if (!parameters)
        return image;
    const auto end_address = u32(image, *parameters - 8);
    if (!end_address)
        return image;
    if (end_address < base || end_address - base < *parameters + module_marker.size())
        throw std::runtime_error("invalid compressed ARM9 end address");
    return expand_backward(std::move(image), end_address - base, ram_end - base);
}

std::optional<uint32_t> arm9_sdk_version(const Rom& rom)
{
    const auto magic = module_magic(rom.image, false);
    if (!magic || *magic < 28)
        return std::nullopt;
    const auto version = u32(rom.image, *magic - 4);
    return version ? std::optional{version} : std::nullopt;
}

std::optional<uint32_t> arm9_application_entry(const Rom& rom)
{
    if (!arm9_sdk_version(rom) || (rom.entry & 3) || rom.entry < rom.base)
        return std::nullopt;
    const size_t start = rom.entry - rom.base;
    const auto size = rom.image.size();
    const auto load_literal = [&](size_t offset, unsigned reg) -> std::optional<uint32_t> {
        const auto instruction = u32(rom.image, offset);
        if ((instruction & 0xff7ff000u) != (0xe51f0000u | (reg << 12)))
            return std::nullopt;
        const auto displacement = instruction & 0xfff;
        const auto position = int64_t(offset) + 8 +
                              (instruction & (1u << 23) ? int64_t(displacement) : -int64_t(displacement));
        if (position < 0 || position % 4 || uint64_t(position) + 4 > size)
            return std::nullopt;
        return u32(rom.image, size_t(position));
    };

    // NitroSDK's ARM startup tail loads NitroMain and the reset-vector return address.
    // DTCM startup can align the system stack before entering NitroMain.
    constexpr std::array<uint32_t, 4> align_stack{0xe31d0004u, 0x1a000000u,
                                                 0xea000000u, 0xe24dd004u};
    std::optional<uint32_t> found;
    for (size_t pos = start; pos < start + 0x400 && pos + 12 <= size; pos += 4) {
        size_t jump = pos + 8;
        if (jump + 20 <= size &&
            u32(rom.image, jump) == align_stack[0] &&
            u32(rom.image, jump + 4) == align_stack[1] &&
            u32(rom.image, jump + 8) == align_stack[2] &&
            u32(rom.image, jump + 12) == align_stack[3])
            jump += 16;
        const auto branch = u32(rom.image, jump);
        if ((branch & 0xfffffff0u) != 0xe12fff10u || (branch & 15) >= 13 ||
            load_literal(pos + 4, 14) != 0xffff0000u)
            continue;
        const auto target = load_literal(pos, branch & 15);
        if (!target)
            continue;
        const uint32_t addr = *target & ~1u;
        const unsigned alignment = *target & 1 ? 2 : 4;
        if (addr % alignment || addr < rom.base || uint64_t(addr - rom.base) + alignment > size ||
            addr == rom.entry)
            continue;
        if (found && found != target)
            return std::nullopt;
        found = target;
    }
    return found;
}

Arm9Layout read_layout(Rom& rom)
{
    const auto magic = module_magic(rom.image);
    if (!magic || *magic < 28)
        return {};
    auto image = std::span<const uint8_t>(rom.image);
    const size_t p = *magic - 28;
    const auto first = u32(image, p), last = u32(image, p + 4), start = u32(image, p + 8);
    if (first == last && !start)
        return {};
    if (start < rom.base || first < start || last < first || (last - first) % 12 ||
        last - rom.base > image.size())
        return {};
    Arm9Layout layout{u32(image, p + 12), u32(image, p + 16), {}, {}};
    if (layout.bss_begin < rom.base || layout.bss_end < layout.bss_begin || layout.bss_end > ram_end)
        throw std::runtime_error("invalid ARM9 static BSS addresses");

    auto data = start;
    for (auto entry = first; entry < last; entry += 12) {
        const auto record = image.subspan(entry - rom.base, 12);
        const auto base = u32(record, 0), size = u32(record, 4), bss = u32(record, 8);
        const auto end = uint64_t(base) + size + bss;
        const bool itcm = base >= 0x01ff8000 && end <= ram_base;
        const bool ram = base >= ram_base && end <= ram_end;
        const auto window = base & ~(dtcm_size - 1);
        const bool dtcm = (window == 0x027c0000 || window == 0x027e0000) &&
                          end <= window + dtcm_size;
        if ((!itcm && !ram && !dtcm) || (!size && !bss) || size > first - data)
            throw std::runtime_error("unsupported ARM9 autoload region at " + address(base));
        const auto bytes = image.subspan(data - rom.base, size);
        layout.autoloads.push_back({bss, itcm, {rom.game_code, base, base, 0,
                                               Bytes(bytes.begin(), bytes.end())}, dtcm ? window : 0});
        data += size;
    }
    if (rom.entry >= rom.base && !(rom.entry & 3)) {
        const size_t entry = rom.entry - rom.base;
        // The startup code installs the ITCM IRQ handler from a PC-relative literal.
        for (size_t pos = entry; pos < entry + 0x400 && pos + 8 <= image.size(); pos += 4) {
            const auto load = u32(image, pos);
            if ((load & 0xfffff000u) != 0xe59f0000u || u32(image, pos + 4) != 0xe5810000u)
                continue;
            const auto literal = pos + 8 + (load & 0xfff);
            if (literal + 4 > image.size())
                continue;
            const auto handler = u32(image, literal);
            const bool executable = !(handler & 3) &&
                std::ranges::any_of(layout.autoloads, [&](const Autoload& region) {
                    return region.executable && handler >= region.code.base &&
                           uint64_t(handler - region.code.base) + 4 <= region.code.image.size();
                });
            if (!executable)
                continue;
            if (layout.irq_entry && layout.irq_entry != handler) {
                layout.irq_entry.reset();
                break;
            }
            layout.irq_entry = handler;
        }
    }
    if (!layout.autoloads.empty())
        rom.image.resize(start - rom.base);
    // Some linkers put the SDK after the TCM payloads in the file, but
    // directly after the static image in RAM. Keep those contiguous records
    // in main RAM so hooks, branches and data all use their loaded addresses.
    if (layout.bss_begin == start && layout.bss_end == start) {
        std::erase_if(layout.autoloads, [&](const Autoload& region) {
            const auto& bytes = region.code.image;
            if (region.code.base != layout.bss_end ||
                (layout.bss_begin != layout.bss_end && !bytes.empty()))
                return false;
            rom.image.insert(rom.image.end(), bytes.begin(), bytes.end());
            layout.bss_begin += uint32_t(bytes.size());
            layout.bss_end += uint32_t(bytes.size()) + region.bss;
            return true;
        });
    }
    return layout;
}

Rom read_rom(const fs::path& path, const fs::path& prepared)
{
    std::ifstream stream(path, std::ios::binary);
    std::array<uint8_t, 0x160> header;
    read_exact(stream, header, path);
    const auto offset = u32(header, 0x20);
    const auto base = u32(header, 0x28);
    const auto size = u32(header, 0x2c);
    const auto overlay_size = u32(header, 0x54);
    if (offset < header.size() || base < ram_base || base >= ram_end ||
        !size || size > ram_end - base || uint64_t(offset) + size > fs::file_size(path) ||
        overlay_size % 32)
        throw std::runtime_error("invalid ARM9 offset, address, or size");
    Rom rom{{header.begin() + 12, header.begin() + 16}, base, u32(header, 0x24),
            overlay_size / 32, {}, {header.begin(), header.end()}};
    if (prepared.empty()) {
        stream.seekg(offset);
        rom.image.resize(size);
        read_exact(stream, rom.image, path);
        rom.image = expand_arm9(std::move(rom.image), base);
    } else {
        rom.image = read_file(prepared, ram_end - base);
        if (rom.image.empty())
            throw std::runtime_error("prepared ARM9 image is empty");
    }
    return rom;
}

std::vector<Overlay> read_overlays(const fs::path& path, const Rom& main)
{
    if (!main.overlay_count)
        return {};
    std::ifstream stream(path, std::ios::binary);
    std::array<uint8_t, 0x160> header;
    read_exact(stream, header, path);
    const auto file_size = fs::file_size(path);
    const auto read_region = [&](uint32_t offset, uint32_t size) {
        if (uint64_t(offset) + size > file_size)
            throw std::runtime_error("ARM9 overlay data extends past the ROM");
        Bytes data(size);
        stream.seekg(offset);
        read_exact(stream, data, path);
        return data;
    };
    const auto ovt_size = u32(header, 0x54), fat_size = u32(header, 0x4c);
    if (ovt_size > 32 * 65536 || !fat_size || fat_size % 8 || fat_size > 8 * 65536)
        throw std::runtime_error("invalid ARM9 overlay table or FAT size");
    const auto ovt = read_region(u32(header, 0x50), ovt_size);
    const auto fat = read_region(u32(header, 0x48), fat_size);
    std::set<uint32_t> ids;
    std::vector<Overlay> overlays;
    for (size_t pos = 0; pos < ovt.size(); pos += 32) {
        const auto id = u32(ovt, pos), base = u32(ovt, pos + 4), size = u32(ovt, pos + 8);
        const auto bss = u32(ovt, pos + 12), first = u32(ovt, pos + 16), last = u32(ovt, pos + 20);
        const auto file = u32(ovt, pos + 24), flags = u32(ovt, pos + 28);
        if (!ids.insert(id).second || base < ram_base || base >= ram_end || base % 4 ||
            !size || uint64_t(base) + size + bss > ram_end || file >= fat.size() / 8 ||
            (first != last && (first < base || first > last || last > base + size ||
                               first % 4 || last % 4)))
            throw std::runtime_error("invalid ARM9 overlay " + std::to_string(id));
        const auto begin = u32(fat, file * 8), end = u32(fat, file * 8 + 4);
        const auto length = flags & 0x01000000u ? flags & 0xffffff : size;
        if (end < begin || end - begin < length || !length || length > size)
            throw std::runtime_error("invalid file for ARM9 overlay " + std::to_string(id));
        auto image = read_region(begin, length);
        if (flags & 0x01000000u)
            image = expand_backward(std::move(image), length, size);
        if (image.size() != size)
            throw std::runtime_error("expanded size does not match ARM9 overlay " + std::to_string(id));
        overlays.push_back({id, bss, first, last, file, flags, begin, end,
                            {main.game_code, base, 0, 0, std::move(image)}});
    }
    return overlays;
}
}
