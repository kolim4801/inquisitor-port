#!/bin/sh
set -eu

unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_OBJECT_DIRECTORY \
      GIT_ALTERNATE_OBJECT_DIRECTORIES GIT_COMMON_DIR GIT_NAMESPACE \
      GIT_CONFIG GIT_CONFIG_GLOBAL GIT_CONFIG_SYSTEM \
      GIT_CONFIG_PARAMETERS GIT_CONFIG_COUNT GIT_REPLACE_REF_BASE \
      GIT_GRAFT_FILE GIT_SHALLOW_FILE GIT_EXEC_PATH \
      GIT_EXTERNAL_DIFF GIT_TEMPLATE_DIR \
      GCC_EXEC_PREFIX COMPILER_PATH CPATH C_INCLUDE_PATH LIBRARY_PATH
export GIT_NO_REPLACE_OBJECTS=1 GIT_NO_LAZY_FETCH=1 GIT_ALLOW_PROTOCOL= \
       GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null LC_ALL=C

allow_self=${INQ_ALLOW_SELF_CHECK:-0}
if [ "${1:-}" = "--allow-self-check" ]; then
    allow_self=1
    shift
fi
case "${1:-}" in
    -*)
        printf '%s\n' 'check-clean: unknown option' >&2
        exit 1
        ;;
esac
if [ "$#" -gt 1 ]; then
    printf '%s\n' 'check-clean: too many arguments' >&2
    exit 1
fi
root=${1:-${INQ_SOURCE_DIR:-.}}
if ! root_real=$(CDPATH= cd -- "$root" 2>/dev/null && pwd -P) || [ "$root_real" = "/" ]; then
    printf '%s\n' 'check-clean: target directory is missing or inaccessible' >&2
    exit 1
fi
repo_root=$root_real
walk=$root_real
while :; do
    if [ -f "$walk/.git" ] || { [ -d "$walk/.git" ] && [ -e "$walk/.git/HEAD" ]; }; then
        repo_root=$walk
    fi
    [ "$walk" != "/" ] || break
    next=${walk%/*}
    [ -n "$next" ] || next=/
    [ "$next" != "$walk" ] || break
    walk=$next
done
case "$0" in
    */*) sp=${0%/*}; [ -n "$sp" ] || sp=/ ;;
    *) sp=. ;;
esac
script_dir=$(CDPATH= cd -- "$sp" && pwd -P)

path_in_repo() {
    case "$1" in
        "$root_real"|"$root_real"/*|"$repo_root"|"$repo_root"/*) return 0 ;;
    esac
    return 1
}

for sysdir in /usr/bin /bin; do
    if [ -d "$sysdir" ]; then
        sys_real=$(CDPATH= cd -- "$sysdir" 2>/dev/null && pwd -P) || sys_real=$sysdir
        if path_in_repo "$sysdir" || path_in_repo "$sys_real"; then
            printf '%s\n' 'check-clean: system PATH overlaps target repository' >&2
            exit 1
        fi
    fi
done
PATH=/usr/bin:/bin
export PATH
readlink_bin=""
for rl in /usr/bin/readlink /bin/readlink; do
    if [ -f "$rl" ] && [ ! -L "$rl" ] && [ -x "$rl" ]; then
        readlink_bin=$rl
        break
    fi
done

is_path_outside() {
    cur=$1
    need=$2
    if [ "$need" = "x" ]; then
        [ -f "$cur" ] && [ -x "$cur" ] || return 1
    else
        [ -f "$cur" ] && [ -r "$cur" ] || return 1
    fi
    orig_par=${cur%/*}
    [ -n "$orig_par" ] || orig_par=/
    orig_dir=$(CDPATH= cd -- "$orig_par" 2>/dev/null && pwd -P) || return 1
    path_in_repo "$orig_dir" && return 1
    hops=0
    while [ -L "$cur" ]; do
        [ -n "$readlink_bin" ] || return 1
        [ "$hops" -lt 16 ] || return 1
        tgt=$("$readlink_bin" "$cur") || return 1
        case "$tgt" in
            /*) cur=$tgt ;;
            *)
                par=${cur%/*}
                [ -n "$par" ] || par=/
                cur="$par/$tgt"
                ;;
        esac
        hops=$((hops + 1))
    done
    if [ "$need" = "x" ]; then
        [ -f "$cur" ] && [ -x "$cur" ] || return 1
    else
        [ -f "$cur" ] && [ -r "$cur" ] || return 1
    fi
    par=${cur%/*}
    [ -n "$par" ] || par=/
    dir_real=$(CDPATH= cd -- "$par" 2>/dev/null && pwd -P) || return 1
    path_in_repo "$dir_real" && return 1
    path_in_repo "$dir_real/${cur##*/}" && return 1
    return 0
}

is_exec_outside() { is_path_outside "$1" x; }
is_file_outside() { is_path_outside "$1" r; }

find_safe_bin() {
    for std in "/usr/bin/$1" "/bin/$1"; do
        if is_exec_outside "$std"; then
            printf '%s\n' "$std"
            return 0
        fi
    done
    return 1
}

tmp_root=${TMPDIR:-}
if [ -z "$tmp_root" ]; then
    for candidate in /srv/storage/tmp /var/tmp; do
        if [ -d "$candidate" ] && [ -w "$candidate" ]; then
            tmp_root=$candidate
            break
        fi
    done
fi
if [ -z "$tmp_root" ] || ! { [ -d "$tmp_root" ] && [ -w "$tmp_root" ]; } ||
   ! tmp_root=$(CDPATH= cd -- "$tmp_root" 2>/dev/null && pwd -P); then
    printf '%s\n' 'check-clean: temporary directory from TMPDIR or fallback is missing or unwritable' >&2
    exit 1
fi
case "$tmp_root" in
    /tmp|/tmp/*|"$root_real"|"$root_real"/*|"$repo_root"|"$repo_root"/*)
        printf '%s\n' 'check-clean: temporary directory must be outside /tmp and the scanned repository' >&2
        exit 1
        ;;
esac
export TMPDIR="$tmp_root"
if [ -n "${INQ_CHECK_CLEAN_BIN:-}" ]; then
    case "$INQ_CHECK_CLEAN_BIN" in
        */..|*/../*|*/.|*/./*|*/)
            printf '%s\n' 'check-clean: INQ_CHECK_CLEAN_BIN path is invalid' >&2
            exit 1
            ;;
        /*)
            if ! is_exec_outside "$INQ_CHECK_CLEAN_BIN"; then
                printf '%s\n' 'check-clean: INQ_CHECK_CLEAN_BIN is invalid or inside repository' >&2
                exit 1
            fi
            check_bin=$INQ_CHECK_CLEAN_BIN
            ;;
        */*)
            printf '%s\n' 'check-clean: INQ_CHECK_CLEAN_BIN must not use a relative path' >&2
            exit 1
            ;;
        *)
            if ! check_bin=$(find_safe_bin "$INQ_CHECK_CLEAN_BIN"); then
                printf '%s\n' 'check-clean: executable specified by INQ_CHECK_CLEAN_BIN was not found' >&2
                exit 1
            fi
            ;;
    esac
    "$check_bin" "$root_real"
    exit $?
fi
if ! is_file_outside "$script_dir/check_clean.c" && [ "$allow_self" != "1" ]; then
    printf '%s\n' 'check-clean: refusing to compile repository-controlled check_clean.c (use INQ_CHECK_CLEAN_BIN, run from a trusted external copy, or pass --allow-self-check for a trusted local checkout)' >&2
    exit 1
fi
if ! mktemp_bin=$(find_safe_bin mktemp) || ! rm_bin=$(find_safe_bin rm); then
    printf '%s\n' 'check-clean: cannot locate safe mktemp or rm executable' >&2
    exit 1
fi
tmpdir=$("$mktemp_bin" -d "$tmp_root/inq-check-clean.XXXXXX")
trap '"$rm_bin" -rf -- "$tmpdir"' EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
bin="$tmpdir/check_clean"
if [ -n "${HOST_CC:-}" ]; then
    case "$HOST_CC" in
        */..|*/../*|*/.|*/./*|*/)
            printf '%s\n' 'check-clean: HOST_CC path is invalid' >&2
            exit 1
            ;;
        /*)
            if ! is_exec_outside "$HOST_CC"; then
                printf '%s\n' 'check-clean: host C compiler specified by HOST_CC is invalid or inside repository' >&2
                exit 1
            fi
            host_cc=$HOST_CC
            ;;
        */*)
            printf '%s\n' 'check-clean: HOST_CC must not use a relative path' >&2
            exit 1
            ;;
        *)
            if ! host_cc=$(find_safe_bin "$HOST_CC"); then
                printf '%s\n' 'check-clean: host C compiler specified by HOST_CC was not found' >&2
                exit 1
            fi
            ;;
    esac
else
    host_cc=
    for candidate in cc gcc clang; do
        if host_cc=$(find_safe_bin "$candidate"); then
            break
        fi
    done
    if [ -z "$host_cc" ]; then
        printf '%s\n' 'check-clean: no host C compiler found (set HOST_CC)' >&2
        exit 1
    fi
fi
"$host_cc" -std=c11 -O2 -Wall -Wextra -Wpedantic -o "$bin" "$script_dir/check_clean.c"
"$bin" "$root_real"
