import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

TOOL = os.environ["NTR_RECOMP"]
CC = sys.argv[1:] or ["cc"]
sys.argv[1:] = []
RAM_BASE = 0x02000000


def words(*values):
    return struct.pack(f"<{len(values)}I", *values)


def halves(*values):
    return struct.pack(f"<{len(values)}H", *values)


def make_rom(path, image, overlays=()):
    header = bytearray(0x200)
    header[0x0c:0x10] = b"TST0"
    struct.pack_into("<4I", header, 0x20, len(header), RAM_BASE, RAM_BASE, len(image))
    data = bytearray(header + image)
    if overlays:
        table, fat = bytearray(), bytearray()
        for file_id, (overlay_id, base, payload, bss, init) in enumerate(overlays):
            offset = len(data)
            data.extend(payload)
            table.extend(words(overlay_id, base, len(payload), bss, init, init + 4, file_id, 0))
            fat.extend(words(offset, len(data)))
        struct.pack_into("<4I", data, 0x48, len(data), len(fat), len(data) + len(fat), len(table))
        data.extend(fat + table)
    path.write_bytes(data)


def command(*args, check=True):
    return subprocess.run([TOOL, *map(str, args)], check=check, capture_output=True, text=True)


def make_catalog(path, *rows):
    path.write_text(json.dumps({"version": 1, "signatures": list(rows)}))


class RecompTest(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.directory = Path(temp.name)
        self.rom = self.directory / "sample.nds"
        self.catalog = self.directory / "sdk.json"

    @unittest.skipUnless(shutil.which("meson"), "Meson unavailable")
    def test_compile_project(self):
        project = self.directory / "sample & project"
        project.mkdir()
        build = project / "build"
        build.mkdir()
        save = build / "game.sav"
        save.write_bytes(b"saved")
        meson = project / "meson.build"
        meson.write_text("project('sample', 'c')\nexecutable('sample', 'main.c')\n")
        source = project / "main.c"
        source.write_text("int main(void) { return 0; }\n")
        command("compile", project)
        self.assertTrue((build / ("sample.exe" if os.name == "nt" else "sample")).is_file())
        source.write_text("#error compilation failed\n")
        self.assertNotEqual(command("compile", project, check=False).returncode, 0)
        source.write_text("int main(void) { return 1; }\n")
        command("compile", project)
        self.assertEqual(save.read_bytes(), b"saved")

    @unittest.skipUnless(shutil.which("meson"), "Meson unavailable")
    def test_compile_setup_failure(self):
        (self.directory / "meson.build").write_text("project('sample')\nerror('stop')\n")
        self.assertNotEqual(command("compile", self.directory, check=False).returncode, 0)

    def test_update_runtime(self):
        make_rom(self.rom, words(0xe12fff1e))
        project = self.directory / "existing project"
        command(self.rom, "-o", project)
        self.rom.unlink()
        (project / "build").mkdir()
        (project / "build/game.sav").write_bytes(b"save data")
        (project / "build/build.ninja").write_text("existing build")
        (project / "meson.options").write_text("# local settings")

        def snapshot():
            return {path: path.read_bytes() for path in project.rglob("*") if path.is_file()}

        original = snapshot()
        for path in project.glob("ntr_*"):
            path.write_text("old runtime")
        (project / "ntr_sound.c").unlink()
        command("update", project)
        self.assertEqual(snapshot(), original)
        self.assertIn("Updated 0 runtime files", command("update", project).stdout)

    def test_update_rejects_invalid_targets(self):
        self.assertNotEqual(command("update", self.directory, check=False).returncode, 0)
        make_rom(self.rom, words(0xe12fff1e))
        project = self.directory / "project"
        command(self.rom, "-o", project)
        header = project / "ntr_runtime.h"
        header.write_text("old header")
        invalid = project / "ntr_arm.c"
        invalid.unlink()
        invalid.mkdir()
        self.assertNotEqual(command("update", project, check=False).returncode, 0)
        self.assertEqual(header.read_text(), "old header")

    def test_extract_rom_header(self):
        make_rom(self.rom, words(0xe12fff1e))
        data = self.rom.read_bytes()
        for size in (0x200, 0x4000):
            header = bytearray(data[:0x200]).ljust(size, b"\xa5")
            struct.pack_into("<I", header, 0x20, size)
            self.rom.write_bytes(header + data[0x200:])
            output = self.directory / str(size)
            command(self.rom, "--output", output)
            self.assertEqual((output / "header.bin").read_bytes(), header)

    def run_native(self, output, hook_body, expected):
        header = self.directory / "nitro/fx/fx_trig.h"
        header.parent.mkdir(parents=True)
        header.write_text("#include <stdint.h>\ntypedef int32_t fx32;\nuint16_t FX_AcosIdx(fx32 x);\n")
        main = self.directory / "smoke.c"
        main.write_text(
            '#include "ntr_runtime.h"\n'
            'static uint8_t ram[NTR_RAM_SIZE];\n'
            f'uint16_t FX_AcosIdx(int32_t x) {{ {hook_body} }}\n'
            f'int main(void) {{ return ntr_run(ram) == {expected} ? 0 : 1; }}\n'
        )
        binary = self.directory / ("run.exe" if os.name == "nt" else "run")
        subprocess.run([*CC, "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-I", self.directory, "-I", output, main,
                        output / "recompiled.c", output / "arm9_image.c", output / "ntr_runtime.c",
                        output / "ntr_arm.c",
                        *sorted((output / "overlays").glob("*.c")),
                        "-o", binary], check=True)
        subprocess.run([binary], check=True, timeout=10)
        return binary

    def test_backwards_lz_expands_only_the_declared_region(self):
        prefix = bytearray(36)
        prefix[24:32] = bytes.fromhex("2106c0dede c00621")
        stream = bytes([0, 0xf0, ord("A"), ord("B"), ord("C"), 0x10])
        end = len(prefix) + len(stream) + 8
        struct.pack_into("<I", prefix, 16, RAM_BASE + end)
        footer = words((8 << 24) | (len(stream) + 8), 7)
        make_catalog(self.catalog, {"symbol": "FX_Div", "mode": "arm",
                                    "pattern": b"ABCABCAB".hex(" ")})
        make_rom(self.rom, prefix + stream + footer + b"tail")
        result = json.loads(command("scan", self.rom, "--catalog", self.catalog).stdout)
        self.assertEqual(result["arm9_image_size"], len(prefix) + 21 + 4)
        self.assertIn("0x02000024", result["matches"][0]["candidates"])
        make_rom(self.rom, prefix + bytes([255]) + stream[1:] + footer)
        result = command("scan", self.rom, "--catalog", self.catalog, check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("back-reference", result.stderr)

    def test_wildcard_alignment_and_conflicts(self):
        image = b"\0\0\0\0" + bytes.fromhex("0123456789abcdef00112233")
        make_rom(self.rom, image)
        sig = {"symbol": "FX_Div", "mode": "arm", "pattern": "01 ?? 45 67 89 ab cd ef 00 11 22 33"}
        make_catalog(self.catalog, sig, sig)
        report = json.loads(command("scan", self.rom, "--catalog", self.catalog).stdout)
        self.assertEqual(report["matches"], [
            {"symbol": "FX_Div", "status": "matched", "candidates": ["0x02000004"]},
        ])
        make_catalog(self.catalog, sig, dict(sig, symbol="FX_Atan2Idx"))
        report = json.loads(command("scan", self.rom, "--catalog", self.catalog).stdout)
        self.assertEqual({row["status"] for row in report["matches"]}, {"ambiguous"})
        make_rom(self.rom, b"\0" + image)
        report = json.loads(command("scan", self.rom, "--catalog", self.catalog).stdout)
        self.assertEqual({row["status"] for row in report["matches"]}, {"missing"})

    def test_detects_nitromain_after_conditional_stack_alignment(self):
        app_entry = RAM_BASE + 0x20
        startup = words(0xe59f1010, 0xe59fe010, 0xe31d0004, 0x124dd004,
                        0xe12fff11, 0, app_entry, 0xffff0000)
        sdk = bytes(24) + words(0x04027531, 0xdec00621, 0x2106c0de)
        make_rom(self.rom, startup + words(0xe12fff1e) + sdk)
        report = json.loads(command("scan", self.rom).stdout)
        self.assertEqual(report["arm9_application_entry"], f"0x{app_entry:08x}")

    def test_touch_auto_calibration_keeps_raw_coordinates(self):
        body = words(0xe3a00001, 0xe12fff1e)
        make_rom(self.rom, words(0xe24d0008, 0xeaffffff) + body)  # sub r0, sp, #8; b hook
        make_catalog(self.catalog, {"symbol": "TP_GetLatestCalibratedPointInAuto", "mode": "arm",
                                    "pattern": body.hex(" ")})
        output = self.directory / "out"
        command(self.rom, "--catalog", self.catalog, "--output", output, "--strict")

        header = self.directory / "nitro/spi/ARM9/tp.h"
        header.parent.mkdir(parents=True)
        header.write_text("""#include <stdint.h>
typedef struct { uint16_t x, y, touch, validity; } TPData;
void TP_GetLatestRawPointInAuto(TPData *point);
void TP_GetCalibratedPoint(TPData *point, const TPData *raw);
void TP_GetLatestCalibratedPointInAuto(TPData *point);
""")
        main = self.directory / "touch_calibration.c"
        main.write_text("""#include "ntr_runtime.h"
#include "nitro/spi/ARM9/tp.h"
static uint8_t ram[NTR_RAM_SIZE];
static const TPData *result;
void TP_GetLatestRawPointInAuto(TPData *point)
{
    *point = (TPData){128, 177, 1, 0};
}
void TP_GetCalibratedPoint(TPData *point, const TPData *raw)
{
    /* Like the libntr port, preserve each raw coordinate after writing it. */
    point->x = 0;
    point->x = raw->x;
    point->y = 0;
    point->y = raw->y;
    point->touch = raw->touch;
    point->validity = raw->validity;
    result = point;
}
void TP_GetLatestCalibratedPointInAuto(TPData *point)
{
    TP_GetLatestRawPointInAuto(point);
    TP_GetCalibratedPoint(point, point);
}
int main(void)
{
    ntr_run(ram);
    return !(result && result->x == 128 && result->y == 177 && result->touch == 1);
}
""")
        binary = self.directory / ("touch_calibration.exe" if os.name == "nt" else "touch_calibration")
        subprocess.run([*CC, "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-I", self.directory, "-I", output, main,
                        output / "recompiled.c", output / "arm9_image.c", output / "ntr_runtime.c",
                        output / "ntr_arm.c", "-o", binary], check=True)
        subprocess.run([binary], check=True, timeout=10)

    def test_normalized_fingerprint_respects_exact_matches_and_ambiguity(self):
        body = bytes(range(28))
        moved = body[:-4] + b"\xfe\xdc\xba\x98"
        normalized = {"symbol": "GX_Init", "mode": "arm", "size": len(body),
                      "sha256": hashlib.sha256(body[:-4] + bytes(4)).hexdigest(),
                      "normalization": {"anchor_offset": 0, "anchor": body[:4].hex(),
                                        "ignored": list(range(24, 28))}}
        exact = {"symbol": "GX_Init", "mode": "arm", "size": len(body),
                 "sha256": hashlib.sha256(body).hexdigest()}
        make_rom(self.rom, moved)
        make_catalog(self.catalog, normalized)
        result = json.loads(command("scan", self.rom, "--catalog", self.catalog).stdout)
        self.assertEqual(result["matches"][0],
                         {"symbol": "GX_Init", "status": "matched",
                          "candidates": ["0x02000000"], "method": "normalized"})

        make_rom(self.rom, body + moved)
        result = json.loads(command("scan", self.rom, "--catalog", self.catalog).stdout)
        self.assertEqual(result["matches"][0]["status"], "ambiguous")
        make_catalog(self.catalog, normalized, exact, dict(normalized, symbol="GX_DispOff"))
        result = json.loads(command("scan", self.rom, "--catalog", self.catalog).stdout)
        by_name = {row["symbol"]: row for row in result["matches"]}
        self.assertEqual(by_name["GX_Init"]["candidates"], ["0x02000000"])
        self.assertEqual(by_name["GX_DispOff"]["candidates"], ["0x0200001c"])

    def test_reference_map_fingerprint_matches_moved_function(self):
        body = words(0xe3a0004d, 0xe280000d, 0xe12fff1e)
        symbols = self.directory / "symbols.txt"
        symbols.write_text("FX_AcosIdx kind:function(arm,size=0xc) addr:0x02000004\n")
        make_rom(self.rom, words(0) + body)
        command("signatures", "--rom", self.rom, "--symbols", symbols, "--fingerprint",
                "-o", self.catalog)
        row = json.loads(self.catalog.read_text())["signatures"][0]
        self.assertEqual(row["size"], len(body))
        self.assertEqual(len(row["sha256"]), 64)
        make_rom(self.rom, words(0, 0) + body)
        report = json.loads(command("scan", self.rom, "--catalog", self.catalog).stdout)
        self.assertEqual(report["matches"][0]["candidates"], ["0x02000008"])

    @unittest.skipUnless(shutil.which("arm-none-eabi-as") and shutil.which("arm-none-eabi-ld"),
                         "ARM binutils unavailable")
    def test_reference_elf_recognizes_thumb_symbol(self):
        assembly = self.directory / "ref.s"
        obj = self.directory / "ref.o"
        elf = self.directory / "ref.elf"
        assembly.write_text(".syntax unified\n.thumb\n.global FX_AcosIdx\n.thumb_func\n"
                            "FX_AcosIdx:\nmovs r0,#77\nadds r0,#13\nnop\nbx lr\n"
                            ".size FX_AcosIdx, .-FX_AcosIdx\n")
        subprocess.run(["arm-none-eabi-as", "-mcpu=arm946e-s", "-o", obj, assembly], check=True)
        subprocess.run(["arm-none-eabi-ld", "-e", "FX_AcosIdx", "-o", elf, obj], check=True)
        make_rom(self.rom, words(0) + halves(0x204d, 0x300d, 0x46c0, 0x4770))
        result = json.loads(command("scan", self.rom, "--reference", elf).stdout)
        self.assertEqual(result["matches"][0]["candidates"], ["0x02000005"])

    @unittest.skipUnless(all(shutil.which("arm-none-eabi-" + tool) for tool in ("as", "ld", "objcopy")),
                         "ARM binutils unavailable")
    def test_reference_object_matches_linked_relocations(self):
        assembly = self.directory / "ref.s"
        obj = self.directory / "ref.o"
        elf = self.directory / "linked.elf"
        linked = self.directory / "linked.bin"
        assembly.write_text(".syntax unified\n.arm\n.global FX_Div\n.type FX_Div,%function\n"
                            "FX_Div:\npush {lr}\nbl external\nldr r1,1f\npop {pc}\n"
                            "1: .word external\n.size FX_Div, .-FX_Div\n")
        subprocess.run(["arm-none-eabi-as", "-mcpu=arm946e-s", "-o", obj, assembly], check=True)
        subprocess.run(["arm-none-eabi-ld", "-e", "FX_Div", "-Ttext", hex(RAM_BASE + 4),
                        "--defsym", "external=0x02012000", "-o", elf, obj],
                       check=True)
        subprocess.run(["arm-none-eabi-objcopy", "-O", "binary", "-j", ".text", elf, linked],
                       check=True)
        make_rom(self.rom, words(0) + linked.read_bytes())
        command("signatures", "--elf", obj, "-o", self.catalog)
        row = json.loads(self.catalog.read_text())["signatures"][0]
        self.assertEqual(row["pattern"].split()[4:8], ["??", "??", "??", "eb"])
        self.assertEqual(row["pattern"].split()[16:20], ["??"] * 4)
        for reference in [("--reference", obj), ("--catalog", self.catalog)]:
            result = json.loads(command("scan", self.rom, *reference).stdout)
            self.assertEqual(result["matches"][0]["candidates"], ["0x02000004"])

    @unittest.skipUnless(hasattr(os, "openpty"), "requires a pseudo-terminal")
    def test_recompile_terminal_progress(self):
        base = RAM_BASE + 0x1000
        overlay = (7, base, words(0xe12fff1e, base), 0, base + 4)
        for overlays in ([], [overlay]):
            with self.subTest(overlays=len(overlays)):
                make_rom(self.rom, words(0xe12fff1e), overlays)
                master, slave = os.openpty()
                self.addCleanup(os.close, master)
                self.addCleanup(os.close, slave)
                output = self.directory / f"native-{len(overlays)}"
                result = subprocess.run([TOOL, "recompile", self.rom, "-o", output],
                                        stderr=slave, stdout=subprocess.PIPE, check=True, timeout=10)
                os.set_blocking(master, False)
                progress = b""
                try:
                    while chunk := os.read(master, 4096):
                        progress += chunk
                except BlockingIOError:
                    pass
                steps = ["Scanning ARM9", "Lifting ARM9", "Writing ARM9 source", "Writing ARM9 image"]
                if overlays:
                    steps.append("Recompiling overlay 7")
                steps.append("Writing project")
                expected = [f"[{i}/{len(steps)}] {name}" for i, name in enumerate(steps, 1)]
                self.assertEqual(progress.decode().splitlines(), expected)
                self.assertTrue(progress.endswith(b"\n"))
                self.assertTrue(result.stdout.startswith(b"Generated "))

    def test_cli_emits_and_runs_interworking_native_project(self):
        # ARM pushes LR and calls Thumb. Thumb calls the SDK hook, then POP returns to ARM.
        arm = words(0xe92d4000, 0xe3a00a01, 0xfa000005, 0xe3500008,
                    0x13a000ff, 0xe8bd8000, 0, 0, 0)
        thumb = halves(0xb500, 0xf000, 0xf802, 0xbd00, 0x46c0, 0x204d, 0x300d, 0x46c0, 0x4770)
        output = self.directory / "native"
        make_rom(self.rom, arm + thumb)
        make_catalog(self.catalog, {"symbol": "FX_AcosIdx", "mode": "thumb",
                                    "pattern": thumb[-8:].hex(" ")})
        result = command(self.rom, "--catalog", self.catalog, "-o", output, "--strict")
        self.assertIn("1 libntr hooks", result.stdout)
        self.assertEqual(result.stderr, "")
        wrap = (output / "subprojects/libntr.wrap").read_text()
        self.assertIn("url = https://github.com/cybervisi0n/libntr.git", wrap)
        self.assertIn("dependency_names = NitroSDK", wrap)
        report = json.loads((output / "report.json").read_text())
        self.assertEqual(report["hooks"], [{"pc": "0x0200002f", "symbol": "FX_AcosIdx"}])
        self.assertFalse(report["translation_issues"])
        source = (output / "recompiled.c").read_text()
        self.assertIn("goto pc_02000025;", source)
        self.assertIn("FX_AcosIdx((fx32)s->r[0])", source)
        self.assertIn("s->r[0] = 0x00001000u;", source)
        self.assertNotIn("ntr_arm9_image[] = {", source)

        self.run_native(output, "return x == 4096 ? 8 : 0;", 8)

    @unittest.skipUnless(shutil.which("meson"), "Meson unavailable")
    def test_generated_project_passes_build_target_to_libntr(self):
        # Model libntr's yielding option without downloading the SDK.
        libntr = self.directory / "local libntr"
        libntr.mkdir()
        options = (Path(__file__).resolve().parents[1] / "meson.options").read_text()
        (libntr / "meson.options").write_text(options + "option('expected', type: 'string')\n")
        (libntr / "meson.build").write_text("""project('libntr', 'c')
assert(get_option('build_target') == get_option('expected'), 'Wrong libntr build target')
meson.override_dependency('NitroSDK', declare_dependency())
""")
        make_rom(self.rom, words(0xe12fff1e))
        output = self.directory / "native project"
        command(self.rom, "--libntr", libntr, "-o", output, "--strict")
        target = os.environ.get("NTR_BUILD_TARGET", "win64" if os.name == "nt" else "linux")
        setup = ["meson", "setup", "--wrap-mode=nodownload", self.directory / "build", output]
        subprocess.run([*setup, f"-Dlibntr:expected={target}"], check=True)
        override = "linux" if target == "win64" else "win64"
        subprocess.run([*setup, "--reconfigure", f"-Dbuild_target={override}",
                        f"-Dlibntr:expected={override}"], check=True)

    def test_symbol_map_lifts_indirect_target_and_finds_sdk_hook(self):
        # The branch target comes from guest RAM and lives on another dispatch page.
        entry = words(0xe59f0000, 0xe12fff10, RAM_BASE + 0x401)
        target = halves(0x204d, 0x300d, 0x4770)
        sdk = words(0xe3a0004d, 0xe280000d, 0xe12fff1e)
        make_rom(self.rom, entry.ljust(0x400, b"\0") + target + b"\0\0" + sdk)
        symbols = self.directory / "symbols.txt"
        symbols.write_text(
            "Target kind:function(thumb,size=0x6) addr:0x02000400\n"
            "FX_AcosIdx kind:function(arm,size=0xc) addr:0x02000408\n"
            "Ignored kind:function(arm,size=0xc) addr:0x02000414\n"
        )
        output = self.directory / "native"
        command(self.rom, "--symbols", symbols, "-o", output, "--strict")
        report = json.loads((output / "report.json").read_text())
        self.assertEqual(report["mapped_functions"], 2)
        self.assertEqual(report["lifted_instructions"], 5)
        self.assertEqual(report["hooks"], [{"pc": "0x02000408", "symbol": "FX_AcosIdx"}])

        self.run_native(output, "return x;", 90)

    def test_overlays_replace_code_at_same_address_and_run_initializers(self):
        def branch(source, target, link=True):
            return (0xeb000000 if link else 0xea000000) | (((target - source - 8) // 4) & 0xffffff)

        load = words(0xe3a07042, 0xe12fff1e)
        native = words(0xe3a0004d, 0xe280000d, 0xe12fff1e)
        make_catalog(self.catalog,
                     {"symbol": "FS_LoadOverlay", "mode": "arm", "pattern": load.hex(" ")},
                     {"symbol": "FX_AcosIdx", "mode": "arm", "pattern": native.hex(" ")})
        base = RAM_BASE + 0x400

        def overlay(value):
            bss = base + 0x34
            body = words(0xe59f1008, 0xe3a00000 | value, 0xe5810000, 0xe12fff1e, bss,
                         0xe59f0004, 0xe5900000, branch(base + 0x1c, base + 0x28, False),
                         bss, base) + native
            return body

        image = words(0xe92d4010, 0xe3a00000, 0xe3a01001,
                      branch(RAM_BASE + 12, RAM_BASE + 0x40),
                      branch(RAM_BASE + 16, base + 0x14),
                      0xe1a04000, 0xe3a00000, 0xe3a01002,
                      branch(RAM_BASE + 32, RAM_BASE + 0x40),
                      branch(RAM_BASE + 36, base + 0x14),
                      0xe0800004, 0xe8bd8010).ljust(0x40, b"\0") + load
        make_rom(self.rom, image,
                 [(overlay_id, base, overlay(value), 4, base + 0x24)
                  for overlay_id, value in [(1, 7), (2, 11)]])
        maps = self.directory / "maps"
        for overlay_id in [1, 2]:
            directory = maps / f"ov{overlay_id:03}"
            directory.mkdir(parents=True)
            (directory / "symbols.txt").write_text(
                "Init kind:function(arm,size=0x10) addr:0x02000400\n"
                "Entry kind:data(any) addr:0x02000414\n")
        main_map = self.directory / "symbols.txt"
        main_map.write_text("Main kind:function(arm,size=0x30) addr:0x02000000\n")
        (self.directory / "relocs.txt").write_text(
            "from:0x02000010 kind:arm_call to:0x02000414 module:overlays(1,2)\n")
        output = self.directory / "native"
        command(self.rom, "--catalog", self.catalog, "--symbols", main_map, "--overlay-symbols", maps,
                "-o", output, "--strict")
        report = json.loads((output / "report.json").read_text())
        self.assertEqual([o["id"] for o in report["overlays"]], [1, 2])
        for row in report["overlays"]:
            self.assertEqual(row["hooks"], [{"pc": "0x02000428", "symbol": "FX_AcosIdx"}])
        self.run_native(output, "return x * 2;", 36)

    def test_async_gx_tail_calls_thumb_completion(self):
        send = words(0xe3a07042, 0xe12fff1e)
        make_catalog(self.catalog, {"symbol": "MI_SendGXCommandAsync", "mode": "arm",
                                    "pattern": send.hex(" ")})
        # Stack argument 41, zero bytes, callback adds one and returns through LR.
        image = words(0xe3a00029, 0xe92d4001, 0xe3a02000, 0xe59f3004,
                      0xeb000002, 0xe8bd8002, RAM_BASE + 29, 0x47703001) + send
        make_rom(self.rom, image)
        output = self.directory / "native"
        command(self.rom, "--catalog", self.catalog, "-o", output, "--strict")
        self.run_native(output, "return x;", 42)

    def test_halt_and_geometry_fifo_delivery(self):
        make_rom(self.rom, words(0xef060000, 0xe12fff1e))
        output = self.directory / "native"
        command(self.rom, "-o", output, "--strict")
        harness = self.directory / "irq_fifo.c"
        harness.write_text(r"""
#include "ntr_runtime.h"
#include <assert.h>

static unsigned waits, writes;
static uint8_t enabled[4] = {1};
static uint8_t *map(uint32_t address, size_t size)
{
    assert(address == 0x04000210 && size == 4);
    return enabled;
}
static void wait_irq(unsigned clear, uint32_t mask)
{
    assert(!clear && mask == 1);
    ++waits;
}
static unsigned fifo(uint32_t address, unsigned width, uint32_t value)
{
    assert(address == 0x04000400 && width == 4);
    const unsigned expected[] = {11, 22, 33, 11, 42, 33, 0};
    assert(writes < 7 && value == expected[writes]);
    ++writes;
    return 1;
}
int main(void)
{
    uint8_t ram[12] = {11,0,0,0,22,0,0,0,33};
    uint8_t shadow[4] = {42};
    NtrRegion region = {.base = NTR_RAM_BASE + 4, .size = 4, .data = shadow};
    NtrDma dma = {0};
    NtrState s = {.ram = ram, .dma = &dma, .write_io = fifo, .regions = &region,
                  .map_memory = map, .irq_vector = 1, .wait_interrupt = wait_irq};
    assert(ntr_bios_svc(&s, 6) && waits == 1 && s.irq_pending == 1);
    ntr_halt(&s);
    assert(waits == 1);
    for (unsigned i = 0; i < 2; ++i) {
        s.region_count = i;
        s.irq_pending = 0;
        ntr_store(&s, 0x040000b0, 4, NTR_RAM_BASE);
        ntr_store(&s, 0x040000b4, 4, 0x04000400);
        ntr_store(&s, 0x040000b8, 4, 0xfc400003);
        assert(s.irq_pending == 0x100 && writes == 3 * (i + 1));
    }
    // NSMB programs DMA from a low address. Exercise both transfer paths.
    ntr_store(&s, 0x040000b0, 4, 0x20);
    ntr_store(&s, 0x040000b8, 4, 0xbc400001);
    assert(writes == 7);
    ntr_store(&s, 0x040000b4, 4, NTR_RAM_BASE);
    ntr_store(&s, 0x040000b8, 4, 0x85000001);
    assert(ntr_load(&s, NTR_RAM_BASE, 4, 0) == 0);
    assert(ntr_load(&s, 0x040000b8, 4, 0) == 0x05000001);
}
""")
        binary = self.directory / ("irq_fifo.exe" if os.name == "nt" else "irq_fifo")
        subprocess.run([*CC, "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-I", output, harness, output / "ntr_runtime.c", output / "ntr_arm.c",
                        "-o", binary], check=True)
        subprocess.run([binary], check=True, timeout=10)

    def test_geometry_fifo_dma_runs_when_enabled(self):
        # LDM the channel address, source, destination and control, then
        # program DMA0 with STM. Use a RAM word as the fixed FIFO sink.
        image = words(0xe28f000c, 0xe890000f, 0xe880000e, 0xe5920000, 0xe12fff1e,
                      0x040000b0, RAM_BASE + 36, RAM_BASE + 0x400, 0xbc400002,
                      11, 42)
        make_rom(self.rom, image)
        output = self.directory / "native"
        command(self.rom, "-o", output, "--strict")
        self.run_native(output, "return x;", 42)

    def test_overlay_started_after_guest_read_dispatches_thumb(self):
        base = RAM_BASE + 0x400
        start = words(0xe3a07042, 0xe12fff1e)
        make_catalog(self.catalog, {"symbol": "FS_StartOverlay", "mode": "arm",
                                    "pattern": start.hex(" ")})
        # Pass an ARM9 overlay descriptor directly to FS_StartOverlay, then BLX
        # into Thumb code without a preceding host FS_LoadOverlayImage call.
        info = words(3, base, 8, 0, base + 4, base + 8, 0, 0, 0, 0, 8)
        image = words(0xe92d4010, 0xe28f0018, 0xeb000003, 0xe59f3004,
                      0xe12fff33, 0xe8bd8010, base + 1) + start + info
        make_rom(self.rom, image, [(3, base, words(0x4770202a, 0), 0, base + 4)])
        output = self.directory / "native"
        command(self.rom, "--catalog", self.catalog, "-o", output, "--strict")
        self.run_native(output, "return x;", 42)

    def test_overlay_runs_from_itcm(self):
        base = 0x01ff8700
        load = words(0xe3a07042, 0xe12fff1e)
        make_catalog(self.catalog, {"symbol": "FS_LoadOverlay", "mode": "arm", "pattern": load.hex(" ")})
        # Load overlay 3, then call its entry point via BLX.
        image = words(0xe92d4010, 0xe3a00000, 0xe3a01003, 0xeb000003,
                      0xe59f3004, 0xe12fff33, 0xe8bd8010, base) + load
        make_rom(self.rom, image, [(3, base, words(0xe3a0002a, 0xe12fff1e, 0), 4, base + 8)])
        output = self.directory / "native"
        command(self.rom, "--catalog", self.catalog, "-o", output, "--strict")
        self.run_native(output, "return x;", 42)

    def test_main_ram_autoload_is_visible_to_native_hooks(self):
        hook = words(0xe3a0004d, 0xe12fff1e)
        make_catalog(self.catalog, {"symbol": "FX_AcosIdx", "mode": "arm", "pattern": hook.hex(" ")})
        start = RAM_BASE + 0x60
        first, last = start + 4, start + 16
        params = words(first, last, start, last, last, 0, 0x03007532, 0xdec00621, 0x2106c0de)
        image = (hook.ljust(0x20, b"\0") + params).ljust(0x60, b"\0")
        make_rom(self.rom, image + words(55, RAM_BASE + 0x1000, 4, 4))
        output = self.directory / "native"
        command(self.rom, "--catalog", self.catalog, "-o", output, "--strict")
        self.run_native(output, "(void)x; return ram[0x1000];", 55)

    def test_initializes_autoload_data_and_calls_itcm(self):
        itcm, dtcm = 0x01ff8000, 0x027c0000
        branch = 0xea000000 | (((itcm - RAM_BASE - 8) // 4) & 0xffffff)
        code = words(0xe59f0004, 0xe5900000, 0xe12fff1e, dtcm)
        start = RAM_BASE + 0x60
        first = start + len(code) + 4
        last = first + 36
        params = words(first, last, start, last, last + 4, 0, 0x02004f4f, 0xdec00621, 0x2106c0de)
        image = (words(branch).ljust(0x20, b"\0") + params).ljust(0x60, b"\0")
        image += code + words(55, itcm, len(code), 0, 0x02400000, 0, 0, dtcm, 4, 4)
        make_rom(self.rom, image)
        output = self.directory / "native"
        command(self.rom, "-o", output, "--strict")
        report = json.loads((output / "report.json").read_text())
        self.assertEqual(report["arm9_sdk_version"], "0x02004f4f")
        self.assertEqual(report["autoloads"][0]["lifted_instructions"], 3)
        self.run_native(output, "return x;", 55)

    def test_executes_arm_code_copied_to_itcm_bss(self):
        itcm = 0x01ff8000
        # Load two instructions from the literal pool, copy them past the
        # autoload image, and branch indirectly into the new code.
        code = words(0xe59f100c, 0xe59f200c, 0xe59f300c, 0xe881000c, 0xe12fff11,
                     itcm + 4, 0xe3a00037, 0xe12fff1e)
        start = RAM_BASE + 0x60
        first = start + 4
        last = first + 12
        params = words(first, last, start, last, last, 0, 0x02004f4f, 0xdec00621, 0x2106c0de)
        image = (code + params).ljust(0x60, b"\0") + words(0xe12fff1e, itcm, 4, 8)
        make_rom(self.rom, image)
        output = self.directory / "native"
        command(self.rom, "-o", output, "--strict")
        self.run_native(output, "return x;", 55)

    def test_card_hook_reads_raw_bytes_beyond_the_arm9_image(self):
        hook = words(0xe3a0004d, 0xe12fff1e)
        image = words(
            0xe92d4000, 0xe24dd010, 0xe3a00004, 0xe3a01d09,  # save LR, set the raw offset
            0xe59f201c, 0xe3a03004, 0xe3a00000, 0xe58d0008,  # address, length, synchronous flag
            0xeb000004, 0xe59f0008, 0xe5900000, 0xe28dd010,  # call and read the guest buffer
            0xe8bd8000, RAM_BASE + 0x1000,
        ) + hook
        make_rom(self.rom, image)
        self.assertEqual(self.rom.stat().st_size, 0x240)
        with self.rom.open("ab") as rom:
            rom.write(b"ABCD")
        make_catalog(self.catalog, {"symbol": "CARDi_ReadRom", "mode": "arm",
                                    "pattern": hook.hex(" ")})
        output = self.directory / "native"
        command(self.rom, "--catalog", self.catalog, "-o", output, "--strict")
        binary = self.run_native(output, "return x;", 0x44434241)

        truncated = self.directory / "truncated.nds"
        truncated.write_bytes(self.rom.read_bytes()[:-1])
        result = subprocess.run([binary], env={**os.environ, "NTR_ROM": str(truncated)},
                                capture_output=True, text=True, timeout=10)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("cartridge read extends past end of image", result.stderr)

    def test_card_data_command_mirrors_low_addresses_and_repeats_dma(self):
        make_rom(self.rom, words(0xe12fff1e))
        with self.rom.open("r+b") as rom:
            rom.seek(0x1004)
            rom.write(words(11))
            rom.seek(0x8000)
            rom.write(words(22, 33))
            rom.seek(0x81fc)
            rom.write(words(44, 55))
        output = self.directory / "native"
        command(self.rom, "-o", output, "--strict")
        harness = self.directory / "card.c"
        harness.write_text(r"""
#include "ntr_runtime.h"
#include <assert.h>

static uint32_t read_word(NtrState *s, uint32_t offset)
{
    ntr_store(s, 0x040001a8, 1, 0xb7);
    for (unsigned i = 0; i < 4; ++i)
        ntr_store(s, 0x040001a9 + i, 1, offset >> (24 - 8 * i));
    ntr_store(s, 0x040001a4, 4, 0x87000000u); /* Start a four-byte transfer. */
    return ntr_load(s, 0x04100010, 4, 0);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    uint8_t ram[512];
    NtrCartridge cart = {.path = argv[1], .chip_id = 1};
    NtrState s = {.ram = ram, .cartridge = &cart};
    assert(read_word(&s, 0) == 22);
    assert(read_word(&s, 0x1004) == 33);
    assert(read_word(&s, 0x7ffc) == 44);
    assert(read_word(&s, 0x8000) == 22);
    assert(read_word(&s, 0x8200) == 55);
    ntr_card_read(&s, 0x1004, NTR_RAM_BASE, 4);
    assert(ntr_load(&s, NTR_RAM_BASE, 4, 0) == 11);
    /* Repeat one fixed-source word per card request on DMA channel 1. */
    NtrDma dma = {0};
    s.dma = &dma;
    assert(read_word(&s, 0x8000) == 22);
    ntr_store(&s, 0x040000bc, 4, 0x04100010);
    ntr_store(&s, 0x040000c0, 4, NTR_RAM_BASE);
    ntr_store(&s, 0x040000c4, 4, 0xaf000001u);
    ntr_store(&s, 0x040001a0, 2, 0xc000);
    ntr_store(&s, 0x040001a4, 4, 0x81000000u);
    assert(ntr_load(&s, NTR_RAM_BASE, 4, 0) == 22);
    assert(ntr_load(&s, NTR_RAM_BASE + 4, 4, 0) == 33);
    assert(ntr_load(&s, NTR_RAM_BASE + 508, 4, 0) == 44);
    assert(!(ntr_load(&s, 0x040001a4, 4, 0) & 0x80800000u));
    assert(s.irq_pending & (1u << 19));
    fclose(cart.stream);
    return 0;
}
""")
        binary = self.directory / ("card.exe" if os.name == "nt" else "card")
        subprocess.run([*CC, "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-I", output, harness, output / "ntr_runtime.c", output / "ntr_arm.c",
                        "-o", binary], check=True)
        subprocess.run([binary, self.rom], check=True, timeout=10)

    def test_async_card_hook_calls_guest_callback_with_argument(self):
        hook = words(0xe3a0004d, 0xe12fff1e)
        callback = RAM_BASE + 0x44
        image = words(
            0xe92d4000, 0xe24dd010, 0xe59f002c, 0xe58d0000,  # save LR and pass callback
            0xe3a0007b, 0xe58d0004, 0xe3a00001, 0xe58d0008,  # callback arg and async flag
            0xe3a01f95, 0xe59f2014, 0xe3a03004, 0xeb000006,  # raw read from 0x254
            0xe5920004, 0xe28dd010, 0xe8bd8000, callback,   # return data written by callback
            RAM_BASE + 0x1000, 0xe5820004, 0xe12fff1e,
        ) + hook
        make_rom(self.rom, image)
        self.assertEqual(self.rom.stat().st_size, 0x254)
        with self.rom.open("ab") as rom:
            rom.write(b"ABCD")
        make_catalog(self.catalog, {"symbol": "CARDi_ReadRom", "mode": "arm",
                                    "pattern": hook.hex(" ")})
        output = self.directory / "native"
        command(self.rom, "--catalog", self.catalog, "--root", hex(callback),
                "-o", output, "--strict")
        self.run_native(output, "return x;", 123)

    def test_unshifted_arm_operands_preserve_carry_and_rotate_word_load(self):
        image = words(
            0xe28f1014, 0xe3a02001, 0xe7910002,  # ADR r1, data; MOV r2, #1; LDR r0, [r1, r2]
            0xe3520001, 0xe1b03002, 0xe0a00002,  # CMP r2, #1; MOVS r3, r2; ADC r0, r0, r2
            0xe12fff1e, 0x00002a00,
        )
        make_rom(self.rom, image)
        output = self.directory / "native"
        command(self.rom, "-o", output, "--strict")
        self.assertNotIn("ntr_shift(", (output / "recompiled.c").read_text())
        self.run_native(output, "return x;", 44)

    def test_modified_arm_instruction_branches_to_live_code(self):
        image = words(0xe59f0014, 0xe59f1014, 0xe5801000, 0xeaffffff,
                      0xe3a00001, 0xe12fff1e, 0, RAM_BASE + 0x10, 0xea000003,
                      0xe3a0004d, 0xe12fff1e)
        make_rom(self.rom, image)
        output = self.directory / "native"
        command(self.rom, "-o", output, "--strict")
        self.assertNotIn("case 0x02000024u:", (output / "recompiled.c").read_text())
        self.run_native(output, "return x;", 77)

    def test_user_register_restore_loads_the_shared_base_register(self):
        image = words(
            0xe1a0400e, 0xe3a00092, 0xe121f000,  # Save the return address and enter IRQ mode.
            0xe59f1008, 0xe9f10007, 0xe1a00001, 0xe12fff14,
            RAM_BASE + 0x20, 0, 11, 22, 33,
        )
        make_rom(self.rom, image)
        output = self.directory / "native"
        command(self.rom, "-o", output, "--strict")
        self.run_native(output, "return x;", 22)

    def test_signed_halfword_multiply_in_lifted_and_live_arm(self):
        image = words(
            0xe59f001c, 0xe59f101c, 0xe16201a0,  # SMULTB r2, r0, r1
            0xe28fc018, 0xe1a0300e, 0xe12fff3c,  # Indirect call to the live instruction.
            0xe0820000, 0xe280001d, 0xe12fff13,
            0xfffd1234, 0x80000004,
            0xe16001a0, 0xe12fff1e,  # SMULTB r0, r0, r1
        )
        make_rom(self.rom, image)
        output = self.directory / "native"
        command(self.rom, "-o", output, "--strict")
        self.assertNotIn("case 0x0200002cu:", (output / "recompiled.c").read_text())
        self.run_native(output, "return x;", 5)  # Both multiplies produce -12.

    def test_signed_halfword_accumulate_preserves_sticky_overflow(self):
        image = words(
            0xe3a0000c, 0xe3a04001, 0xe3e01102,  # r0 = 12, r4 = 1, r1 = INT32_MAX
            0xe1011084,  # SMLABB r1, r4, r0, r1 overflows and sets Q.
            0xe1a0300e, 0xe28fc014, 0xe12fff3c,  # Indirect call to live ARM code.
            0xe10f2000, 0xe1a02da2, 0xe2022001,  # Extract Q from CPSR.
            0xe0810302, 0xe12fff13,  # Return r1 + (Q << 6).
            0xe3e040ff, 0xe3a00005,  # r4 = -256, r0 = 5
            0xe10110a4, 0xe12fff1e,  # SMLATB adds -5 without clearing Q.
        )
        make_rom(self.rom, image)
        output = self.directory / "native"
        command(self.rom, "-o", output, "--strict")
        self.assertNotIn("case 0x02000038u:", (output / "recompiled.c").read_text())
        self.run_native(output, "return x;", 0x80000046)

    def test_computed_thumb_call_decompresses_run_length_data(self):
        image = words(
            0xe92d4000, 0xe59f0014, 0xe59f1014, 0xe59f2014,
            0xe12fff32, 0xe5d10003, 0xe8bd8000, 0,
            RAM_BASE + 52, RAM_BASE + 0x1000, (RAM_BASE + 44) | 1,
        ) + halves(0xb500, 0xdf14, 0xbd00, 0x46c0) + words(0x00000430) + bytes([0, 5, 0x80, 123])
        make_rom(self.rom, image)
        output = self.directory / "native"
        command(self.rom, "-o", output, "--strict")
        self.run_native(output, "return x;", 123)

    def test_extended_text_backgrounds_share_only_compatible_colors(self):
        make_rom(self.rom, words(0xe12fff1e))
        output = self.directory / "native"
        command(self.rom, "-o", output, "--strict")
        harness = self.directory / "palette.c"
        harness.write_text(r"""
#include "ntr_runtime.h"
#include <assert.h>

static uint8_t vram[0x80000], bank[0x8000];

int main(void)
{
    const uint16_t palette[] = {31, 31 << 10, 42, 43};
    uint16_t block[4];
    assert(ntr_texture_block_palette(0, palette, block) == 3 && block[2] == 42);
    assert(ntr_texture_block_palette(1, palette, block) == 3 && block[2] == (15 | (15 << 10)));
    assert(ntr_texture_block_palette(2, palette, block) == 4 && block[3] == 43);
    assert(ntr_texture_block_palette(3, palette, block) == 4);
    assert(block[2] == (19 | (11 << 10)) && block[3] == (11 | (19 << 10)));

    /* 3D BG0, text BG1 and BG3. BG1 uses the second screen block of a wide map. */
    const uint32_t display = 0x40000b08;
    uint16_t control[4] = {0x80, 0x5084, 0, 0x1280};
    uint16_t colors[256];
    vram[0x8800] = 1;
    vram[0x8801] = 0x20; /* BG1, tile 1, palette 2 */
    vram[0x4000 + 64] = 7;
    vram[0x9000] = 2;
    vram[2 * 64] = 8;
    bank[0x2000 + 2 * 512 + 7 * 2] = 11;
    bank[0x6000 + 8 * 2] = 22;
    assert(ntr_text_bg_palette(display, control, vram, bank, colors));
    assert(colors[7] == 11 && colors[8] == 22);
    assert(!ntr_text_bg_palette(display & ~(1u << 30), control, vram, bank, colors));

    /* A conflicting index must leave the guest palette alone. */
    vram[2 * 64] = 7;
    bank[0x6000 + 7 * 2] = 33;
    assert(!ntr_text_bg_palette(display, control, vram, bank, colors));
    assert(bank[7 * 2] == 0);
    bank[0x6000 + 7 * 2] = 11;
    assert(ntr_text_bg_palette(display, control, vram, bank, colors));
    assert(colors[7] == 11);
    return 0;
}
""")
        binary = self.directory / ("palette.exe" if os.name == "nt" else "palette")
        subprocess.run([*CC, "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-I", output, harness, output / "ntr_runtime.c", output / "ntr_arm.c",
                        "-o", binary], check=True)
        subprocess.run([binary], check=True, timeout=10)

    def test_touch_fifo_delivers_requested_samples_per_frame(self):
        make_rom(self.rom, words(0xe12fff1e))
        output = self.directory / "native"
        command(self.rom, "-o", output, "--strict")
        harness = self.directory / "touch.c"
        harness.write_text(r"""
#include "ntr_runtime.h"
#include <assert.h>

static void wait_interrupt(unsigned clear, uint32_t mask)
{
    (void)clear;
    assert(mask == 1);
}

int main(void)
{
    const uint32_t control = 0x04000184u, send = 0x04000188u, receive = 0x04100000u;
    const uint32_t start = 1u << 25, end = 1u << 24, tag = 6;
    NtrPxi pxi = {0};
    NtrState s = {.pxi = &pxi, .wait_interrupt = wait_interrupt};
    ntr_store(&s, control, 2, 0x8400);
    ntr_store(&s, send, 4, ((start | 0x0103u) << 6) | tag);
    ntr_wait_irq(&s, 0, 1);
    assert(ntr_load(&s, control, 2, 0) & 0x0100u);

    ntr_store(&s, send, 4, ((end | 0x1000au) << 6) | tag);
    ntr_wait_irq(&s, 0, 1);
    assert(ntr_load(&s, receive, 4, 0) == (((end | 0x8100u) << 6) | tag));
    for (unsigned i = 0; i < 3; ++i) {
        assert(!(ntr_load(&s, control, 2, 0) & 0x0100u));
        assert(ntr_load(&s, receive, 4, 0) == ((0x1000u << 6) | tag));
    }
    assert(ntr_load(&s, control, 2, 0) & 0x0100u);

    ntr_wait_irq(&s, 0, 1);
    ntr_store(&s, send, 4, ((start | end | 0x0200u) << 6) | tag);
    assert(ntr_load(&s, receive, 4, 0) == (((end | 0x8200u) << 6) | tag));
    ntr_wait_irq(&s, 0, 1);
    assert(ntr_load(&s, control, 2, 0) & 0x0100u);
    return 0;
}
""")
        binary = self.directory / ("touch.exe" if os.name == "nt" else "touch")
        subprocess.run([*CC, "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-I", output, harness, output / "ntr_runtime.c", output / "ntr_arm.c",
                        "-o", binary], check=True)
        subprocess.run([binary], check=True, timeout=10)

    def test_offline_wireless_menu(self):
        make_rom(self.rom, words(0xe12fff1e))
        output = self.directory / "native"
        command(self.rom, "-o", output, "--strict")
        harness = self.directory / "wireless.c"
        harness.write_text(r"""
#include "ntr_runtime.h"
#include <assert.h>

static void wait_interrupt(unsigned clear, uint32_t mask)
{
    (void)clear;
    assert(mask == 1);
}

int main(void)
{
    static uint8_t ram[NTR_RAM_SIZE], work[4096];
    const NtrRegion region = {0x027ff000, sizeof(work), work, NULL};
    NtrPxi pxi = {0};
    NtrState s = {.pxi = &pxi, .ram = ram, .regions = &region, .region_count = 1,
                  .wait_interrupt = wait_interrupt};
    const uint32_t buf = NTR_RAM_BASE, status = buf + 256;
    const uint32_t send = 0x04000188, recv = 0x04100000, msg = (buf << 6) | 10;
    ntr_store(&s, 0x04000184, 2, 0x8400);
    ntr_store(&s, buf + 8, 4, status);
    ntr_store(&s, send, 4, msg);
    assert(ntr_load(&s, recv, 4, 0) == msg);
    assert(ntr_load(&s, status, 2, 0) == 2);
    assert(ntr_load(&s, 0x027ffcfa, 2, 0) == 0x7ff);
    ntr_store(&s, buf, 4, (6 << 16) | 10);
    ntr_store(&s, send, 4, msg);
    assert(ntr_load(&s, recv, 4, 0) == 0);
    ntr_wait_irq(&s, 0, 1);
    assert(ntr_load(&s, recv, 4, 0) == msg);
    assert(ntr_load(&s, buf + 8, 2, 0) == 4);
    assert(ntr_load(&s, buf + 16, 2, 0) == 6);
    for (unsigned api = 1; api <= 2; ++api) {
        ntr_store(&s, buf, 4, api);
        ntr_store(&s, send, 4, msg);
        assert(ntr_load(&s, recv, 4, 0) == msg);
        assert(ntr_load(&s, status, 2, 0) == (api == 1 ? 2u : 0u));
    }
    return 0;
}
""")
        binary = self.directory / ("wireless.exe" if os.name == "nt" else "wireless")
        subprocess.run([*CC, "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-I", output, harness, output / "ntr_runtime.c", output / "ntr_arm.c",
                        "-o", binary], check=True)
        subprocess.run([binary], check=True, timeout=10)

    def test_firmware_settings_fifo(self):
        make_rom(self.rom, words(0xe12fff1e))
        output = self.directory / "native"
        command(self.rom, "-o", output, "--strict")
        harness = self.directory / "firmware.c"
        harness.write_text(r"""
#include "ntr_runtime.h"
#include <assert.h>

static uint8_t ram[NTR_RAM_SIZE];
static NtrPxi pxi;
static NtrState s = {.pxi = &pxi, .ram = ram};

static unsigned request(const uint16_t *packet, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        uint32_t data = (i << 16) | packet[i];
        if (!i) data |= 1u << 25;
        if (i + 1 == count) data |= 1u << 24;
        ntr_store(&s, 0x04000188, 4, (data << 6) | 4);
    }
    uint32_t reply = ntr_load(&s, 0x04100000, 4, 0);
    assert((reply & 31) == 4);
    return (reply >> 6) & 255;
}

int main(void)
{
    ntr_store(&s, 0x04000184, 2, 0x8400);
    const uint16_t header[] = {0x2300, 0x20, 0, 32, 0x0200, 0};
    const uint16_t write[] = {0x2503, 0xfa00, 4, 0x0200, 0};
    const uint16_t read[] = {0x2303, 0xfa00, 0, 4, 0x0200, 8};
    const uint16_t enable[] = {0x2000};
    const uint16_t status[] = {0x2202, 0, 0x1000};
    const uint16_t invalid[] = {0x2303, 0xffff, 0, 4, 0x0200, 8};
    assert(request(header, 6) == 0);
    assert(ntr_load(&s, NTR_RAM_BASE, 2, 0) == 0x7fc0);
    assert(request(write, 5) != 0);
    assert(request(enable, 1) == 0);
    assert(request(status, 3) == 0 && ram[16] == 2);
    assert(request(write, 5) == 0);
    assert(request(status, 3) == 0 && ram[16] == 0);
    assert(request(read, 6) == 0);
    assert(ntr_load(&s, NTR_RAM_BASE + 8, 4, 0) == 0x7fc0);
    assert(request(invalid, 6) != 0);
    return 0;
}
""")
        binary = self.directory / ("firmware.exe" if os.name == "nt" else "firmware")
        subprocess.run([*CC, "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-I", output, harness, output / "ntr_runtime.c", output / "ntr_arm.c",
                        "-o", binary], check=True)
        subprocess.run([binary], check=True, timeout=10)

    def test_card_backup_persists_across_guest_runs(self):
        make_rom(self.rom, words(0xe12fff1e))
        output = self.directory / "native"
        command(self.rom, "-o", output, "--strict")
        # Exercise the host build without downloading the SDK.
        (output / "nitro").mkdir()
        (output / "nitro/card.h").write_text(r"""
#define SAVE_BIN_FILE_PATH "save.bin"
static inline int CARD_ReadBackup(unsigned offset, void *data, unsigned size)
{
    FILE *f = fopen(SAVE_BIN_FILE_PATH, "rb");
    int ok = f && !fseek(f, offset, SEEK_SET) && fread(data, 1, size, f) == size;
    return f && !fclose(f) && ok;
}
static inline int CARD_WriteBackup(unsigned offset, const void *data, unsigned size)
{
    FILE *f = fopen(SAVE_BIN_FILE_PATH, "r+b");
    int ok = f && !fseek(f, offset, SEEK_SET) && fwrite(data, 1, size, f) == size;
    return f && !fclose(f) && ok;
}
""")
        harness = self.directory / "backup.c"
        harness.write_text(r"""
#include "ntr_runtime.h"
#include <assert.h>

static uint8_t ram[NTR_RAM_SIZE];
static NtrCardBackup backup;
static NtrPxi pxi = {.card_backup = &backup};
static NtrState s = {.pxi = &pxi, .ram = ram};

static unsigned request(unsigned op, unsigned src, unsigned dst, unsigned size)
{
    ntr_store(&s, NTR_RAM_BASE + 12, 4, src);
    ntr_store(&s, NTR_RAM_BASE + 16, 4, dst);
    ntr_store(&s, NTR_RAM_BASE + 20, 4, size);
    ntr_store(&s, 0x04000188, 4, (op << 6) | 0x2b);
    assert(ntr_load(&s, 0x04100000, 4, 0) == 0x6b);
    return ntr_load(&s, NTR_RAM_BASE, 4, 0);
}

int main(int argc, char **argv)
{
    (void)argv;
    unsigned buf = NTR_RAM_BASE + 64;
    ntr_store(&s, 0x04000184, 2, 0x8400);
    ntr_store(&s, 0x04000188, 4, 0x2b);
    assert(request(NTR_RAM_BASE, 0, 0, 0) == 0);
    if (argc == 3) {
        ntr_store(&s, NTR_RAM_BASE + 4, 4, 0x1302);
        assert(request(2, 0, 0, 0) == 0);
        ntr_store(&s, buf, 4, 42);
        assert(request(8, buf, 0x7fffc, 4) == 0);
        assert(request(9, buf, 0x7fffc, 4) == 0);
        assert(request(7, buf, 0x7fffd, 4) == 2);
        assert(request(11, 0, 0x70000, 65536) == 0);
        assert(request(6, 0x7fffc, buf, 4) == 0);
        assert(ntr_load(&s, buf, 4, 0) == UINT32_MAX);
        return 0;
    }
    ntr_store(&s, NTR_RAM_BASE + 4, 4, 0x1001);
    assert(request(2, 0, 0, 0) == 0);
    assert(request(6, 65532, buf, 4) == 0);
    if (argc == 1) {
        assert(ntr_load(&s, buf, 4, 0) == UINT32_MAX);
        ntr_store(&s, buf, 4, 0x12345678);
        assert(request(8, buf, 65532, 4) == 0);
    }
    assert(ntr_load(&s, buf, 4, 0) == 0x12345678);
    assert(request(9, buf, 65532, 4) == 0);
    assert(request(9, buf + 4, 65532, 4) == 1);
    assert(request(7, buf, 65533, 4) == 2);
    assert(request(11, 0, 0, 65536) == 3);
    return 0;
}
""")
        binary = self.directory / ("backup.exe" if os.name == "nt" else "backup")
        subprocess.run([*CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-DSDK_PORT",
                        "-I", output, harness, output / "ntr_runtime.c", output / "ntr_arm.c",
                        "-o", binary], check=True)
        for args in ([], ["reload"]):
            subprocess.run([binary, *args], cwd=self.directory, check=True, timeout=10)
            self.assertEqual((self.directory / "save.bin").read_bytes(),
                             b"\xff" * 65532 + words(0x12345678))

        subprocess.run([binary, "flash", "4mbit"], cwd=self.directory, check=True, timeout=10)
        self.assertEqual((self.directory / "save.bin").stat().st_size, 0x80000)
        # Super Scribblenauts probes a smaller EEPROM after flash.
        save = self.directory / "save.bin"
        before = save.read_bytes()
        subprocess.run([binary, "reload"], cwd=self.directory, check=True, timeout=10)
        self.assertEqual(save.read_bytes(), before)

    def test_sound_fifo_forwards_command_lists_and_polls_on_vblank(self):
        make_rom(self.rom, words(0xe12fff1e))
        output = self.directory / "native"
        command(self.rom, "-o", output, "--strict")
        self.assertTrue((output / "ntr_sound.c").is_file())

        harness = self.directory / "sound.c"
        harness.write_text(r"""
#include "ntr_runtime.h"
#include <assert.h>

static uint8_t ram[NTR_RAM_SIZE];
static unsigned calls;

static void sound_commands(NtrState *s, uint32_t commands)
{
    ++calls;
    assert(commands == (calls == 1 ? NTR_RAM_BASE : 0));
    s->pxi->sound_work = NTR_RAM_BASE + 24;
}

static void wait_interrupt(unsigned clear, uint32_t mask)
{
    assert(!clear && mask == 1);
}

int main(void)
{
    const uint32_t control = 0x04000184u, send = 0x04000188u;
    NtrPxi pxi = {.sound_shared_work_command = 29, .sound_commands = sound_commands};
    NtrState s = {.pxi = &pxi, .ram = ram, .wait_interrupt = wait_interrupt};
    ntr_store(&s, control, 2, 0x8400);
    ntr_wait_irq(&s, 0, 1);
    assert(calls == 0);
    ntr_store(&s, send, 4, (NTR_RAM_BASE << 6) | 7u);
    ntr_wait_irq(&s, 0, 1);
    assert(calls == 2);

    pxi.sound_commands = NULL;
    pxi.sound_work = 0;
    ntr_store(&s, NTR_RAM_BASE + 4, 4, 29);
    ntr_store(&s, NTR_RAM_BASE + 8, 4, NTR_RAM_BASE + 24);
    ntr_store(&s, send, 4, (NTR_RAM_BASE << 6) | 7u);
    assert(ntr_load(&s, NTR_RAM_BASE + 24, 4, 0) == 1);
    return 0;
}
""")
        binary = self.directory / ("sound.exe" if os.name == "nt" else "sound")
        subprocess.run([*CC, "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-I", output, harness, output / "ntr_runtime.c", output / "ntr_arm.c",
                        "-o", binary], check=True)
        subprocess.run([binary], check=True, timeout=10)

    def test_computed_arm_target_reaches_math_registers(self):
        image = words(0xe59f0000, 0xe12fff10, RAM_BASE + 12,
                      0xe59f1014, 0xe3a02063, 0xe5812000, 0xe3a02009,
                      0xe5812008, 0xe5910010, 0xe12fff1e, 0x04000290)
        make_rom(self.rom, image)
        output = self.directory / "native"
        command(self.rom, "-o", output, "--strict")
        self.assertNotIn("case 0x0200000cu:", (output / "recompiled.c").read_text())
        self.run_native(output, "return x;", 11)

    def test_strict_unsupported_instruction_leaves_no_output(self):
        make_rom(self.rom, words(0xee100f10, 0xe12fff1e))  # MRC p15, 0, r0, c0, c0, 0
        output = self.directory / "native"
        result = command(self.rom, "--output", output, "--strict", check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("unsupported instruction 0xee100f10", result.stderr)
        self.assertFalse(output.exists())


if __name__ == "__main__":
    unittest.main()
