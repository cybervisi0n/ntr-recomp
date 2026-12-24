#!/usr/bin/env bash
set -euo pipefail

out=build_win64/release
mkdir -p "$out/licenses"
cp build_win64/ntr-recomp.exe LICENSE "$out/"

# Include transitive UCRT64 dependencies, leaving Windows system DLLs alone.
ldd build_win64/ntr-recomp.exe | awk '$3 ~ /^\/ucrt64\/bin\// {print $3}' |
while read -r dll; do
    cp "$dll" "$out/"
    package=$(pacman -Qqo "$dll")
    license="/ucrt64/share/licenses/${package#mingw-w64-ucrt-x86_64-}"
    if [[ -d $license ]]; then
        cp -r "$license" "$out/licenses/"
    fi
done

# Check that the executable starts without access to the toolchain DLLs.
PATH=/usr/bin "$out/ntr-recomp.exe" --help >/dev/null
