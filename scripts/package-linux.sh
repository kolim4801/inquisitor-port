#!/bin/sh
set -eu
export TMPDIR=/srv/storage/tmp
ver= arch= engine= setup= out= suffix=
while [ "$#" -gt 0 ]; do
    case $1 in
        --static) suffix=-static; shift ;;
        --version|--arch|--engine-bin|--setup-bin|--out)
            [ "$#" -ge 2 ] || { echo "Missing value for $1" >&2; exit 1; }
            case $1 in --version) ver=$2 ;; --arch) arch=$2 ;; --engine-bin) engine=$2 ;; --setup-bin) setup=$2 ;; --out) out=$2 ;; esac; shift 2 ;;
        *) echo "Unknown argument: $1" >&2; exit 1 ;;
    esac
done
case $ver in ''|*[!0-9A-Za-z._-]*) echo 'Invalid version' >&2; exit 1 ;; esac
case $arch in x86_64|aarch64) ;; *) echo 'Invalid architecture' >&2; exit 1 ;; esac
[ -f "$engine" ] && [ -f "$setup" ] && [ -n "$out" ] || { echo 'Specify both binaries and --out' >&2; exit 1; }
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd -P)
mkdir -p "$out"
out=$(CDPATH= cd -- "$out" && pwd -P)
work=$(mktemp -d "$TMPDIR/inquisitor-linux.XXXXXXXX")
trap 'rm -rf "$work"' EXIT HUP INT TERM
mkdir -p "$work/stage/bin" "$work/stage/manifests"
cp "$engine" "$work/stage/bin/inquisitorport"
cp "$setup" "$work/stage/bin/inquisitor-setup-gui"
chmod 755 "$work/stage/bin/inquisitorport" "$work/stage/bin/inquisitor-setup-gui"
cp "$root"/manifests/*.sha256 "$work/stage/manifests/"
for file in README.md LICENSE LICENSE-docs CREDITS.md LEGAL.md THIRD_PARTY.md; do cp "$root/$file" "$work/stage/"; done
base=inquisitor-port-$ver-linux-$arch$suffix
tar -C "$work/stage" -czf "$out/$base.tar.gz" .
"$root/scripts/make-run.sh" "$out/$base.tar.gz" --out "$out"
(cd "$out" && sha256sum "$base.tar.gz" "$base.run" > "$base.sha256")
