#!/usr/bin/env bash
set -eu

# Native UCRT64 Meson, Python and GCC must agree on the host and file paths.
pacman -S --needed --noconfirm make git flex bison \
    mingw-w64-ucrt-x86_64-{gcc,boost,openssl,meson,ninja,pkgconf,python} \
    mingw-w64-ucrt-x86_64-{nasm,sdl2-compat,enet,arm-none-eabi-binutils}
