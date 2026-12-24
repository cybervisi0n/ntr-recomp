.PHONY: win64 test-win64 package-win64

win64:
	meson setup --reconfigure --buildtype=release -Dbuild_target=win64 build_win64
	meson compile -C build_win64

test-win64: win64
	meson test -C build_win64 --print-errorlogs

package-win64: win64
	bash tools/package_win64.sh
