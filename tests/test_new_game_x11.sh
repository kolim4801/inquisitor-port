#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Run in a private X11 session (e.g. xvfb-run -a) with the owner's English
# GameData and an 800x600 window with borders off. Pass the launch command.
set -euo pipefail
export LC_ALL=C

mode=complete
case "${1:-}" in
    --skip|--no-decoder) mode=${1#--}; shift ;;
esac
if [ "$#" -eq 0 ]; then
    printf 'Usage: %s [--skip|--no-decoder] <launch command> [args...]\n' "$0" >&2
    exit 2
fi
for tool in xdotool import convert awk; do
    command -v "$tool" >/dev/null
done

scratch=$(mktemp -d)
screen=$scratch/screen.png
window=
"$@" &
launcher=$!
# Invoked by the EXIT trap.
# shellcheck disable=SC2317
cleanup() {
    if [ -n "$window" ]; then
        xdotool windowfocus "$window" key alt+F4 2>/dev/null || true
        for ((i = 0; i < 20; ++i)); do
            xdotool getwindowname "$window" >/dev/null 2>&1 || break
            sleep .1
        done
    fi
    kill "$launcher" 2>/dev/null || true
    wait "$launcher" 2>/dev/null || true
    rm -rf "$scratch"
}
trap cleanup EXIT
fail() { printf '%s\n' "$*" >&2; exit 1; }

for ((i = 0; i < 200; ++i)); do
    window=$(xdotool search --onlyvisible --name '^Inquisitor$' | head -n 1 || true)
    [ -z "$window" ] || break
    sleep .1
done
[ -n "$window" ] || fail 'Game window did not open'
xdotool windowfocus "$window"
snapshot() { import -window "$window" "$screen"; }
snapshot
[ "$(convert "$screen" -format '%wx%h' info:)" = 800x600 ] ||
    fail 'Expected an 800x600 game window'

# Both videos are wider than 4:3. Require a black top band and visibly
# changing, non-black pixels inside the picture. The menu and Act I panel
# both paint the top band.
letterboxed() {
    [ "$(convert "$screen" -crop 60x25+32+10 -format '%[fx:maxima]' info:)" = 0 ]
}
wait_for_picture() {
    local i light signature first=
    for ((i = 0; i < 60; ++i)); do
        snapshot
        if letterboxed; then
            read -r light signature < <(convert "$screen" -crop 400x280+200+160 \
                -format '%[fx:maxima] %#\n' info:)
            if awk -v light="$light" 'BEGIN { exit !(light > 0.02) }'; then
                if [ -z "$first" ]; then first=$signature
                elif [ "$first" != "$signature" ]; then return 0
                fi
            fi
        fi
        sleep .15
    done
    return 1
}
wait_for_panel() {
    local timeout=$1
    local until=$((SECONDS + timeout))
    while [ "$SECONDS" -lt "$until" ]; do
        snapshot
        if ! letterboxed; then return 0; fi
        sleep .2
    done
    fail "Gameplay or menu panel did not appear within $timeout seconds"
}
point() { xdotool mousemove --window "$window" "$1" "$2"; }
click() { point "$1" "$2"; xdotool click 1; sleep .25; }

if [ "$mode" != no-decoder ]; then
    wait_for_picture || fail 'Startup FMV did not present moving frames'
    printf '%s\n' 'Startup FMV presented moving frames'
    xdotool key Escape
fi
wait_for_panel 10
menu_corner=$(convert "$screen" -crop 60x25+32+10 -format '%#' info:)
click 130 67 # New Game
click 530 266 # Normal difficulty

failures=0
for figure in '291 85x90+245+399 Paladin' '433 70x90+399+399 Priest' '568 70x90+539+399 Thief'; do
    read -r x crop name <<<"$figure"
    point "$x" 570
    sleep .12
    snapshot
    first=$(convert "$screen" -crop "$crop" -format '%#' info:)
    changed=no
    for ((i = 0; i < 8; ++i)); do
        sleep .12
        snapshot
        if [ "$(convert "$screen" -crop "$crop" -format '%#' info:)" != "$first" ]; then
            changed=yes
            break
        fi
    done
    if [ "$changed" = yes ]; then
        printf '%s preview presented changing sprite pixels\n' "$name"
    else
        printf '%s preview sprite stayed static\n' "$name" >&2
        failures=1
    fi
done

click 294 575 # Paladin
click 612 490 # Start Game
xdotool key Return # auto-distribute points
sleep .2
click 612 490
xdotool key Return # auto-distribute magic books
sleep .2
click 612 490

if [ "$mode" = no-decoder ]; then
    wait_for_panel 10
    printf '%s\n' 'Campaign panel opened with the decoder unavailable'
elif wait_for_picture; then
    printf '%s\n' 'New-game intro presented moving frames'
    if [ "$mode" = skip ]; then xdotool key Escape; fi
    wait_for_panel 160
    printf 'Act I panel opened after intro %s\n' "$mode"
else
    printf '%s\n' 'New-game intro did not present moving frames' >&2
    failures=1
fi

# Enter dismisses the Act I panel. Escape then opens the in-game menu,
# which lets us confirm both that the world was active and that input works.
snapshot
panel=$(convert "$screen" -crop 80x55+360+155 -format '%#' info:)
xdotool key Return
sleep .6
snapshot
[ "$(convert "$screen" -crop 80x55+360+155 -format '%#' info:)" != "$panel" ] ||
    fail 'Act I panel did not dismiss'
xdotool key Escape
sleep .4
snapshot
[ "$(convert "$screen" -crop 60x25+32+10 -format '%#' info:)" = "$menu_corner" ] ||
    fail 'Game menu did not open from the active world'
printf '%s\n' 'Act I panel dismissed and in-game menu opened'
exit "$failures"
