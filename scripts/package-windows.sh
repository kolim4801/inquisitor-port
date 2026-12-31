#!/bin/sh
set -eu
export TMPDIR=/srv/storage/tmp
ver= out= media=
while [ "$#" -gt 0 ]; do
    case $1 in
        --version|--out|--media-dir)
            [ "$#" -ge 2 ] || { echo "Missing value for $1" >&2; exit 1; }
            case $1 in --version) ver=$2 ;; --out) out=$2 ;; --media-dir) media=$2 ;; esac
            shift 2 ;;
        *) echo "Unknown argument: $1" >&2; exit 1 ;;
    esac
done
case $ver in ''|*[!0-9A-Za-z._-]*) echo 'Invalid version' >&2; exit 1 ;; esac
[ -n "$out" ] || { echo 'Missing --out' >&2; exit 1; }
[ -n "$media" ] || { echo 'Specify --media-dir from release-codecs.sh' >&2; exit 1; }
media=$(CDPATH= cd -- "$media" && pwd -P)
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd -P)
mkdir -p "$out"
out=$(CDPATH= cd -- "$out" && pwd -P)
sdl=/srv/storage/tmp/ja2-win64-deps/sdl2-unpack/SDL2-2.30.11/x86_64-w64-mingw32
work=$(mktemp -d "$TMPDIR/inquisitor-windows.XXXXXXXX")
trap 'rm -rf "$work"' EXIT HUP INT TERM
stage=$work/stage
mkdir -p "$stage/bin" "$stage/manifests" "$stage/codec-licenses"
cat > "$work/toolchain.cmake" <<'TOOLCHAIN'
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(CMAKE_C_COMPILER x86_64-w64-mingw32-gcc-posix)
set(CMAKE_FIND_ROOT_PATH /usr/x86_64-w64-mingw32 /srv/storage/tmp/ja2-win64-deps/sdl2-unpack/SDL2-2.30.11/x86_64-w64-mingw32)
list(APPEND CMAKE_FIND_ROOT_PATH "${INQ_WINDOWS_MEDIA_ROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
TOOLCHAIN
PKG_CONFIG_PATH= PKG_CONFIG_LIBDIR="$media/lib/pkgconfig" PKG_CONFIG_SYSROOT_DIR= \
cmake -S "$root" -B "$work/build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$work/toolchain.cmake" -DINQ_BUILD_TESTS=OFF -DINQ_BUILD_INSTALLER=ON \
    -DINQ_WINDOWS_MEDIA=ON -DINQ_WINDOWS_MEDIA_ROOT="$media" -DPKG_CONFIG_USE_CMAKE_PREFIX_PATH=OFF \
    -DSDL2_DIR="$sdl/lib/cmake/SDL2" -DINQ_SDL2_INCLUDE_DIR="$sdl/include/SDL2" -DINQ_SDL2_LIBRARY="$sdl/lib/libSDL2.dll.a" \
    '-DCMAKE_EXE_LINKER_FLAGS=-static-libgcc'
cmake --build "$work/build" --target inquisitorport inquisitor-setup-gui
cp "$work/build/inquisitorport.exe" "$work/build/inquisitor-setup-gui.exe" "$sdl/bin/SDL2.dll" "$stage/bin/"
for lib in avcodec avformat avutil swresample swscale; do
    set -- "$media/bin/$lib"-*.dll
    [ "$#" -eq 1 ] && [ -f "$1" ] || { echo "Expected one Windows $lib DLL" >&2; exit 1; }
    cp "$1" "$stage/bin/"
done
cp "$media/licenses/FFmpeg-LGPL-2.1.txt" "$media/licenses/libogg.txt" \
    "$media/licenses/libvorbis.txt" "$stage/codec-licenses/"
x86_64-w64-mingw32-objdump -p "$stage/bin/inquisitorport.exe" "$stage"/bin/*.dll > "$work/media-imports"
if grep -iq 'DLL Name: libwinpthread-1.dll' "$work/media-imports"; then
    cp /usr/x86_64-w64-mingw32/lib/libwinpthread-1.dll "$stage/bin/"
fi
system_dll() {
    case $1 in
        kernel32.dll|kernelbase.dll|user32.dll|gdi32.dll|gdi32full.dll|advapi32.dll|shell32.dll|ole32.dll|oleaut32.dll|comdlg32.dll|comctl32.dll|winmm.dll|winspool.drv|imm32.dll|version.dll|setupapi.dll|cfgmgr32.dll|ws2_32.dll|iphlpapi.dll|psapi.dll|ntdll.dll|msvcrt.dll|ucrtbase.dll|shlwapi.dll|bcrypt.dll|crypt32.dll|secur32.dll|rpcrt4.dll|dwmapi.dll|hid.dll|wininet.dll|winhttp.dll|avrt.dll|normaliz.dll|api-ms-win-*.dll|ext-ms-win-*.dll) return 0 ;;
        *) return 1 ;;
    esac
}
imports() {
    x86_64-w64-mingw32-objdump -p "$1" > "$work/imports" || return 1
    awk '/DLL Name:/ {print $3}' "$work/imports" > "$work/dlls"
    [ -s "$work/dlls" ] || return 1
    while IFS= read -r dll; do
        lower=$(printf '%s' "$dll" | tr '[:upper:]' '[:lower:]')
        if system_dll "$lower"; then continue; fi
        if [ "$2" = bundled ]; then
            case $lower in
                sdl2.dll) [ -f "$stage/bin/SDL2.dll" ] && continue ;;
                libwinpthread-1.dll|avcodec-*.dll|avformat-*.dll|avutil-*.dll|swresample-*.dll|swscale-*.dll)
                    [ -f "$stage/bin/$lower" ] && continue ;;
            esac
        fi
        echo "Unapproved import in $1: $dll" >&2; return 1
    done < "$work/dlls"
}
inno=/srv/storage/projects/realmrun/stage/innoextract/win64/innoextract.exe
if [ -f "$inno" ] && imports "$inno" system; then cp "$inno" "$stage/bin/"; fi
for binary in "$stage"/bin/*.exe "$stage"/bin/*.dll; do imports "$binary" bundled || exit 1; done
cp "$root"/packaging/windows/Play.bat "$root"/packaging/windows/Setup.bat "$root"/packaging/windows/SETUP-WINDOWS.txt "$stage/"
cp "$root"/manifests/*.sha256 "$stage/manifests/"
for file in README.md LICENSE LICENSE-docs CREDITS.md LEGAL.md THIRD_PARTY.md; do cp "$root/$file" "$stage/"; done
base=inquisitor-port-$ver-win64
(cd "$stage" && zip -qr "$out/$base.zip" .)
makensis -WX "-DVERSION=$ver" "-DSTAGE=$stage" "-DOUTPUT=$out/$base-setup.exe" "$root/packaging/windows/inquisitor-installer.nsi"
(cd "$out" && sha256sum "$base.zip" "$base-setup.exe" > "$base.sha256")
