#!/bin/sh
set -eu
export TMPDIR=/srv/storage/tmp
[ "$#" -ge 1 ] || { echo 'Usage: make-run.sh <tarball.tar.gz> [--out DIR]' >&2; exit 1; }
payload=$1; shift
out=.
while [ "$#" -gt 0 ]; do
    case $1 in --out) [ "$#" -ge 2 ] || exit 1; out=$2; shift 2 ;; *) echo "Unknown argument: $1" >&2; exit 1 ;; esac
done
case $(basename "$payload") in *-linux-x86_64*.tar.gz) arch=x86_64 ;; *-linux-aarch64*.tar.gz) arch=aarch64 ;; *) echo 'Cannot determine payload architecture' >&2; exit 1 ;; esac
if command -v sha256sum >/dev/null 2>&1; then hash=$(sha256sum "$payload"); else hash=$(shasum -a 256 "$payload"); fi
hash=${hash%% *}
mkdir -p "$out"
name=$(basename "$payload" .tar.gz)
case $name in *[!0-9A-Za-z._-]*|'') echo 'Invalid payload name' >&2; exit 1 ;; esac
work=$(mktemp -d "$TMPDIR/inquisitor-run.XXXXXXXX")
trap 'rm -rf "$work"' EXIT HUP INT TERM
cat > "$work/header" <<'HEADER'
#!/bin/sh
set -eu
expected_arch=@ARCH@
expected_hash=@HASH@
case $(uname -m) in amd64) host=x86_64 ;; arm64) host=aarch64 ;; *) host=$(uname -m) ;; esac
if [ "${INQ_IGNORE_ARCH:-0}" != 1 ] && [ "$host" != "$expected_arch" ]; then
    echo "This package requires $expected_arch (host: $host)." >&2; exit 1
fi
WORK_DIR=$(mktemp -d "${TMPDIR:-/tmp}/inquisitor-payload.XXXXXXXX")
trap 'rm -rf "$WORK_DIR"' EXIT HUP INT TERM
tail -n +@PAYLOAD_LINE@ "$0" > "$WORK_DIR/payload.tar.gz"
if command -v sha256sum >/dev/null 2>&1; then actual=$(sha256sum "$WORK_DIR/payload.tar.gz"); elif command -v shasum >/dev/null 2>&1; then actual=$(shasum -a 256 "$WORK_DIR/payload.tar.gz"); else echo 'sha256sum or shasum is required' >&2; exit 1; fi
[ "${actual%% *}" = "$expected_hash" ] || { echo 'Payload SHA-256 mismatch' >&2; exit 1; }
if [ "${1:-}" = --extract-only ]; then
    [ "$#" -eq 2 ] || { echo 'Usage: --extract-only DIR' >&2; exit 1; }
    mkdir -p "$2"
    tail -n +@PAYLOAD_LINE@ "$0" | gzip -dc | tar xf - -C "$2"
    exit 0
fi
tail -n +@PAYLOAD_LINE@ "$0" | gzip -dc | tar xf - -C "$WORK_DIR"
PKG_DIR=$WORK_DIR
export GOGSETUP_PKG_DIR="$PKG_DIR"
if [ -x "$PKG_DIR/bin/inquisitor-setup-gui" ]; then
case ${1:-} in
    --engine) shift; "$PKG_DIR/bin/inquisitorport" "$@" ;;
    --gui) shift; "$PKG_DIR/bin/inquisitor-setup-gui" "$@" ;;
    --cli|--auto-install) "$PKG_DIR/bin/inquisitor-setup-gui" "$@" ;;
    '') if [ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]; then "$PKG_DIR/bin/inquisitor-setup-gui"; else echo 'No graphical display detected. Use --cli or --auto-install for headless setup, --engine to run the engine, or --extract-only DIR.' >&2; exit 1; fi ;;
    *) "$PKG_DIR/bin/inquisitor-setup-gui" --cli "$@" ;;
esac
elif [ -x "$PKG_DIR/@BASE@/install" ]; then
    [ "${1:-}" = --cli ] && shift
    "$PKG_DIR/@BASE@/install" "$@"
else
    echo 'No executable installer found in package' >&2
    exit 1
fi
exit $?
HEADER
line=$(($(wc -l < "$work/header") + 1))
sed -e "s/@ARCH@/$arch/g" -e "s/@HASH@/$hash/g" -e "s/@BASE@/$name/g" -e "s/@PAYLOAD_LINE@/$line/g" "$work/header" > "$out/$name.run"
cat "$payload" >> "$out/$name.run"
chmod 755 "$out/$name.run"
