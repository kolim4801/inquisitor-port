#!/bin/sh
set -eu
[ "$#" -eq 3 ] || { echo "Usage: $0 win64|macos-arm64 SOURCE_ARCHIVE_DIR INSTALL_PREFIX" >&2; exit 1; }
target=$1
case "$target" in
    win64) export TMPDIR=/srv/storage/tmp ;;
    macos-arm64)
        [ "$(uname -s):$(uname -m)" = Darwin:arm64 ] || { echo 'Native Apple Silicon macOS required' >&2; exit 1; }
        export TMPDIR=${TMPDIR:-/srv/storage/tmp} ;;
    *) echo "Unsupported target: $target" >&2; exit 1 ;;
esac

sources=$(CDPATH= cd -- "$2" && pwd -P)
mkdir -p "$3"
prefix=$(CDPATH= cd -- "$3" && pwd -P)
work=$(mktemp -d "$TMPDIR/inquisitor-codecs.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT TERM
host=x86_64-w64-mingw32
jobs=${INQ_BUILD_JOBS:-4}
check_hashes() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum -c -
    else
        shasum -a 256 -c -
    fi
}

cd "$sources"
check_hashes <<'CHECKSUMS'
8155bdaf6640bfcec206d543a152832d1737a225eb64edf7d9e4f912f0f04bac  ffmpeg-8.1.4.tar.xz
5c8253428e181840cd20d41f3ca16557a9cc04bad4a3d04cce84808677fa1061  libogg-1.3.6.tar.xz
b33cc4934322bcbf6efcbacf49e3ca01aadbea4114ec9589d1b1e9d20f72954b  libvorbis-1.3.7.tar.xz
CHECKSUMS
for source in ffmpeg-8.1.4 libogg-1.3.6 libvorbis-1.3.7; do
    tar -xf "$sources/$source.tar.xz" -C "$work"
done

export PKG_CONFIG_PATH=
export PKG_CONFIG_LIBDIR="$prefix/lib/pkgconfig"
if [ "$target" = win64 ]; then
    export CC="$host-gcc-posix"
    set -- --host="$host" --disable-shared --enable-static
else
    set -- --build=aarch64-apple-darwin --enable-shared --disable-static
fi

cd "$work/libogg-1.3.6"
./configure --prefix="$prefix" "$@"
make -j"$jobs"
make install

cd "$work/libvorbis-1.3.7"
CPPFLAGS="-I$prefix/include" LDFLAGS="-L$prefix/lib" \
    ./configure --prefix="$prefix" "$@"
set --
if [ "$target" = macos-arm64 ]; then
    # Vorbis 1.3.7's Darwin flags include an obsolete CPU subtype linker option.
    set -- 'CFLAGS=-O2 -DDARWIN -fsigned-char -DUSE_MEMORY_H'
fi
make -j"$jobs" "$@"
make "$@" install

cd "$work/ffmpeg-8.1.4"
if [ "$target" = win64 ]; then
    set -- --arch=x86_64 --target-os=mingw32 --enable-cross-compile \
        --cross-prefix="$host-" --cc="$CC" --extra-ldflags=-static-libgcc
else
    set -- --arch=aarch64 --target-os=darwin
fi
./configure --prefix="$prefix" "$@" \
    --disable-static --enable-shared --disable-autodetect --disable-network \
    --disable-programs --disable-doc --disable-avdevice --disable-avfilter \
    --disable-everything --disable-x86asm --disable-debug \
    --enable-demuxer=asf --enable-decoder=wmv2,wmv3,wmav2,wmapro
make -j"$jobs"
make install

mkdir -p "$prefix/licenses"
cp "$work/ffmpeg-8.1.4/COPYING.LGPLv2.1" "$prefix/licenses/FFmpeg-LGPL-2.1.txt"
cp "$work/libogg-1.3.6/COPYING" "$prefix/licenses/libogg.txt"
cp "$work/libvorbis-1.3.7/COPYING" "$prefix/licenses/libvorbis.txt"
