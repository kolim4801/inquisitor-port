#!/bin/sh
set -eu
ver=1.0.5
out= codecs=
while [ "$#" -gt 0 ]; do
    case "$1" in
        --version|--out|--codecs-dir)
            [ "$#" -ge 2 ] || { printf 'Missing value for %s\n' "$1" >&2; exit 1; }
            case "$1" in --version) ver=$2 ;; --out) out=$2 ;; --codecs-dir) codecs=$2 ;; esac
            shift 2 ;;
        --help) printf '%s\n' 'Usage: package-macos.sh [--version VER] --out DIR [--codecs-dir DIR]'; exit 0 ;;
        *) printf 'Unknown argument: %s\n' "$1" >&2; exit 1 ;;
    esac
done
case "$ver" in ''|*[!0-9A-Za-z._-]*) printf '%s\n' 'Invalid version' >&2; exit 1 ;; esac
[ -n "$out" ] || { printf '%s\n' 'Missing --out DIR' >&2; exit 1; }
[ "$(uname -s)" = Darwin ] && [ "$(uname -m)" = arm64 ] || { printf '%s\n' 'Native Apple Silicon macOS required' >&2; exit 1; }
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd -P)
mkdir -p "$out"
out=$(CDPATH= cd -- "$out" && pwd -P)
work=$(mktemp -d "${TMPDIR:-/srv/storage/tmp}/inquisitor-macos.XXXXXXXX")
locked=no
cleanup() { [ "$locked" = no ] || rmdir "$out/.publish.lock"; rm -rf "$work"; }
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
if [ -n "$codecs" ]; then
    codecs=$(cd -- "$codecs" && pwd -P)
    export PKG_CONFIG_PATH="$codecs/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
fi
cmake -S "$root" -B "$work/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DINQ_BUILD_TESTS=OFF -DINQ_BUILD_INSTALLER=ON -DCMAKE_PREFIX_PATH=/opt/homebrew -DCMAKE_OSX_ARCHITECTURES=arm64
cmake --build "$work/build" --target inquisitorport inquisitor-setup-gui
exe=$work/build/inquisitorport
if [ -n "$codecs" ]; then
    for lib in avcodec avformat avutil swresample swscale vorbisfile; do
        otool -L "$exe" | grep -F "$codecs/lib/lib$lib." >/dev/null ||
            { printf 'Missing release codec: %s\n' "$lib" >&2; exit 1; }
    done
fi
lipo -verify_arch arm64 "$exe"
otool -hv "$exe" | awk '$0 ~ /(^|[[:space:]])EXECUTE([[:space:]]|$)/ { found=1 } END { exit !found }' || { printf '%s\n' 'Executable is not MH_EXECUTE' >&2; exit 1; }
stage=$work/portable
mkdir -p "$stage/bin" "$stage/lib"
if [ -n "$codecs" ]; then
    mkdir -p "$stage/codec-licenses"
    cp "$codecs/licenses/FFmpeg-LGPL-2.1.txt" "$codecs/licenses/libogg.txt" \
        "$codecs/licenses/libvorbis.txt" "$stage/codec-licenses/"
fi
cp "$exe" "$stage/bin/inquisitorport"
cp "$work/build/inquisitor-setup-gui" "$stage/bin/inquisitor-setup-gui"
lipo -verify_arch arm64 "$stage/bin/inquisitor-setup-gui"
for file in README.md LICENSE LICENSE-docs CREDITS.md LEGAL.md THIRD_PARTY.md; do
    [ ! -f "$root/$file" ] || cp "$root/$file" "$stage/$file"
done
mkdir -p "$stage/manifests"
for file in "$root"/manifests/gog-1.10.18-*.sha256; do
    [ ! -f "$file" ] || cp "$file" "$stage/manifests/"
done
# Resolve each dependency using its own and all ancestor run paths.
# Each recursive invocation runs in a subshell to preserve its caller's context.
bundle() (
    src=$1 dest=$2 inherited=$3
    loader=$(dirname "$src")
    own=$(otool -l "$src" | awk '/^[[:space:]]*cmd LC_RPATH$/ { r=1; next } r && /^[[:space:]]*path / { sub(/^[[:space:]]*path /, ""); sub(/ \(offset [0-9]+\)$/, ""); print; r=0 }')
    paths=$(printf '%s\n%s\n' "$own" "$inherited" | while IFS= read -r p; do
        if [ "${p#@loader_path}" != "$p" ]; then
            p=$loader${p#@loader_path}
        elif [ "${p#@executable_path}" != "$p" ]; then
            p=$(dirname "$exe")${p#@executable_path}
        fi
        [ -z "$p" ] || printf '%s\n' "$p"
    done)
    deps=$(otool -L "$src" | sed '1d; s/^[[:space:]]*//; s/ (compatibility version .*//')
    printf '%s\n' "$deps" | while IFS= read -r dep; do
        [ -n "$dep" ] || continue
        case "$dep" in /usr/lib/*|/System/Library/*) continue ;; esac
        candidate=
        case "$dep" in
            @rpath/*)
                suffix=${dep#@rpath/}
                while IFS= read -r p; do
                    [ -f "$p/$suffix" ] || continue
                    if [ -n "$candidate" ] && ! cmp -s "$candidate" "$p/$suffix"; then
                        printf 'Conflicting dylib resolutions: %s\n' "$dep" >&2; exit 1
                    fi
                    candidate=$p/$suffix
                done <<PATHS
$paths
PATHS
                ;;
            @loader_path/*) candidate=$loader/${dep#@loader_path/} ;;
            @executable_path/*) candidate=$(dirname "$exe")/${dep#@executable_path/} ;;
            /*) candidate=$dep ;;
            *) printf 'Unsupported dependency: %s\n' "$dep" >&2; exit 1 ;;
        esac
        [ -n "$candidate" ] && [ -f "$candidate" ] || { printf 'Missing dependency: %s\n' "$dep" >&2; exit 1; }
        name=$(basename "$candidate")
        target=$stage/lib/$name
        if [ -e "$target" ]; then
            cmp -s "$candidate" "$work/original-$name" || { printf 'Conflicting dylib: %s\n' "$name" >&2; exit 1; }
        else
            cp -L "$candidate" "$target"
            cp -L "$candidate" "$work/original-$name"
            chmod u+w "$target"
            lipo -verify_arch arm64 "$target"
            install_name_tool -id "@executable_path/../lib/$name" "$target"
            bundle "$candidate" "$target" "$paths"
        fi
        install_name_tool -change "$dep" "@executable_path/../lib/$name" "$dest"
    done
)
bundle "$exe" "$stage/bin/inquisitorport" ''
exe=$work/build/inquisitor-setup-gui
bundle "$exe" "$stage/bin/inquisitor-setup-gui" ''
# SDL3 installations may provide both a versioned dylib and its linker alias.
if [ -f /opt/homebrew/lib/libSDL3.0.dylib ] && [ ! -e "$stage/lib/libSDL3.0.dylib" ]; then
    cp -L /opt/homebrew/lib/libSDL3.0.dylib "$stage/lib/libSDL3.0.dylib"
    cp -L /opt/homebrew/lib/libSDL3.0.dylib "$work/original-libSDL3.0.dylib"
    chmod u+w "$stage/lib/libSDL3.0.dylib"
    lipo -verify_arch arm64 "$stage/lib/libSDL3.0.dylib"
    install_name_tool -id '@executable_path/../lib/libSDL3.0.dylib' "$stage/lib/libSDL3.0.dylib"
    bundle /opt/homebrew/lib/libSDL3.0.dylib "$stage/lib/libSDL3.0.dylib" ''
fi
[ -f "$stage/lib/libSDL3.0.dylib" ] || { printf '%s\n' 'Missing libSDL3.0.dylib' >&2; exit 1; }
ln -sf libSDL3.0.dylib "$stage/lib/libSDL3.dylib"
find "$stage/bin" "$stage/lib" -type f -print | while IFS= read -r file; do
    dependencies=$(otool -L "$file")
    if printf '%s\n' "$dependencies" | grep -E '/opt/homebrew|/usr/local' >/dev/null; then
        printf 'Unbundled dependency in %s\n' "$file" >&2; exit 1
    fi
    codesign --force --sign - "$file"
done
app="$work/dmg/Inquisitor Setup.app"
mkdir -p "$app/Contents/MacOS" "$app/Contents/lib" "$app/Contents/Resources"
cp "$stage/bin/inquisitor-setup-gui" "$app/Contents/MacOS/"
copy_app_deps() (
    deps=$(otool -L "$1" | sed '1d; s/^[[:space:]]*//; s/ (compatibility version .*//')
    printf '%s\n' "$deps" | while IFS= read -r dep; do
        case "$dep" in
            @executable_path/../lib/*) name=${dep#@executable_path/../lib/} ;;
            *) continue ;;
        esac
        case "$name" in
            libav*|libsw*|libvorbis*) printf 'Excluded app dependency: %s\n' "$name" >&2; exit 1 ;;
            */*|'') printf 'Invalid app dependency: %s\n' "$name" >&2; exit 1 ;;
        esac
        if [ ! -e "$app/Contents/lib/$name" ]; then
            cp -L "$stage/lib/$name" "$app/Contents/lib/$name"
            copy_app_deps "$stage/lib/$name"
        fi
    done
)
copy_app_deps "$stage/bin/inquisitor-setup-gui"
if [ ! -e "$app/Contents/lib/libSDL3.0.dylib" ]; then
    cp -L "$stage/lib/libSDL3.0.dylib" "$app/Contents/lib/libSDL3.0.dylib"
    copy_app_deps "$stage/lib/libSDL3.0.dylib"
fi
ln -sf libSDL3.0.dylib "$app/Contents/lib/libSDL3.dylib"
cp -R "$stage/." "$app/Contents/Resources/"
cat > "$app/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleExecutable</key><string>inquisitor-setup-gui</string>
<key>CFBundleIdentifier</key><string>dev.goodoldgames.inquisitorsetup</string>
<key>CFBundleName</key><string>Inquisitor Setup</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleShortVersionString</key><string>$ver</string>
<key>NSHighResolutionCapable</key><true/>
</dict></plist>
PLIST
cat > "$work/dmg/README.txt" <<'TEXT'
Open Inquisitor Setup.app to start the Setup Wizard. Select your GOG
Inquisitor GameData, choose your settings, and finish setup to launch.

If Gatekeeper blocks the app, copy it to a writable folder and run:
  xattr -cr "Inquisitor Setup.app"
Then open the app again.
TEXT
codesign --force --deep --sign - "$app"
codesign --verify --deep --strict "$app"
base=inquisitor-port-$ver-macos-arm64
mv "$stage" "$work/$base"
(cd "$work" && tar -czf "$base.tar.gz" "$base")
hdiutil create -quiet -volname "Inquisitor Port v$ver" -format UDZO -srcfolder "$work/dmg" "$work/$base.dmg"
(cd "$work" && shasum -a 256 "$base.dmg" "$base.tar.gz" > "$base.sha256")
mkdir "$out/.publish.lock" || { printf '%s\n' 'Publication is locked' >&2; exit 1; }
locked=yes
for suffix in dmg tar.gz sha256; do mv -f "$work/$base.$suffix" "$out/$base.$suffix"; done
