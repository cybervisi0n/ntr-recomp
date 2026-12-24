# ntr-recomp

A WIP tool to create static recompilations of DS games using [libntr](https://github.com/cybervisi0n/libntr).

This tool was made with AI assistance, however, libntr is not made by AI and there is no plans for it to be.

## Windows (x86-64)

From the repository root in PowerShell 7, install the portable MSYS2 environment
and build with the UCRT64 toolchain. The installer downloads the latest MSYS2
base archive, updates the local `msys64` directory and installs the dependencies
for both the recompiler and generated projects.

```powershell
.\Install_MSys2.ps1
.\Launch_MSys2.ps1 "make win64"
.\Launch_MSys2.ps1 "make test-win64"
```

Run `.\Launch_MSys2.ps1` without arguments for an interactive UCRT64 shell.
If you already use MSYS2 or your PowerShell policy blocks local scripts, run
`bash tools/setup_msys2.sh` from the repository root in an up-to-date
[MSYS2](https://www.msys2.org/) UCRT64 shell and then run `make win64`.

The executable is `build_win64/ntr-recomp.exe`. To run it outside MSYS2, use
`make package-win64` and keep the files in `build_win64/release` together.

### Build a generated project

In the UCRT64 shell, replace the example ROM path with your own and choose
a new output directory. Meson fetches the pinned libntr revision on first
setup.

```bash
./build_win64/ntr-recomp.exe "/c/roms/My Game.nds" --output build_win64/game
cd build_win64/game
meson setup build
meson compile -C build ntr-recompiled-rom
./build/ntr-recompiled-rom.exe
```

`make win64` sets `-Dbuild_target=win64` for the recompiler. If you build the
recompiler directly with Meson, pass the same option for Windows. The default
is `linux`. Generated projects inherit this setting and pass it to libntr.
You can override it at setup time, for example with
`meson setup build -Dbuild_target=win64`.

Keep the original ROM in place or set `NTR_ROM` to its new Windows path.
For a local SDK, pass `--libntr /c/path/to/libntr` when generating the project.
If Windows denies symlink creation, the recompiler copies the SDK sources.
Regenerate the project to pick up changes to a copied SDK.
