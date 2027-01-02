# ntr-recomp

A WIP tool to create static recompilations of DS games using [libntr](https://github.com/cybervisi0n/libntr).

This tool was made with AI assistance, however, libntr is not made by AI and there is no plans for it to be.

## Screenshots
<img src="screenshots/bh2e.png" alt="Super Scribblenauts" height="300">

## Windows (x86-64)

Build for windows by using the portable msys2 environment, it installs to ./msys64

Use Install_MSys2.ps1 to install, then to launch use Launch_MSys2.ps1

To setup the build, use meson setup build -Dbuild_target=win64

To compile, use meson compile -C build