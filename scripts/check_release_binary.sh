#!/bin/sh
set -eu
export LC_ALL=C

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
dev_switches=$(grep -hEo 'mw2_development_env\("MW2_[A-Z0-9_]+"' \
    "$root"/src/*.[ch] "$root"/tools/common3d.h "$root"/tools/glview.c "$root"/tools/mw2shell.c "$root"/tools/mapview.c |
    cut -d '"' -f 2 | sort -u)
test -n "$dev_switches"

for binary do
    # Some targets keep a symbol table even after debug data is stripped.
    # Detect test helpers there even if their switch strings were optimized away.
    if symbols=$(nm "$binary" 2>/dev/null) &&
       matches=$(printf '%s\n' "$symbols" | grep -E '[[:space:]]_?(combat_(crit_ammo|damage_src|test_wheat)|msim_test_[[:alnum:]_]+|msim_block_what|glr_billboard_count|g12_(trace|nofog)|nsc55_test_all_voices|sfx_log_time)$'); then
        printf '%s contains test helpers:\n%s\n' "$binary" "$matches" >&2
        exit 1
    fi
    contents=$(strings -a "$binary")
    if matches=$(printf '%s\n' "$contents" | grep -Fx "$dev_switches"); then
        printf '%s contains development switches:\n%s\n' "$binary" "$matches" >&2
        exit 1
    fi
    if matches=$(printf '%s\n' "$contents" | grep -E '^(MW2_(DEBUG|DBG|TEST)(_|$)|MW2_(NO_INTRO|NO_LOADING|VOICE_TEXT)$)'); then
        printf '%s contains development switches:\n%s\n' "$binary" "$matches" >&2
        exit 1
    fi
    if matches=$(printf '%s\n' "$contents" | grep -E '^(STATE |SFXLOG |SFXSTART tick |SFXPAN tick |VQDROP now=|mshot ai |mwarn ai |SATITEM |walkblk |RADIO now=|menu: (open sel=|choose %d|sel=)|sc: (name %d|change mech slot)|damage %s %s %s loc|perf: |%sMW2-Perf\.log$|WRITE-LCD:|Unknown (read|write) %x|sm: unknown (sys )?(read|write) %x|%\.2x %\.4x\\n$|%\.4x\\n$)'); then
        printf '%s contains development diagnostic messages:\n%s\n' "$binary" "$matches" >&2
        exit 1
    fi
    if matches=$(printf '%s\n' "$contents" | grep -E '^([._]|__)(debug_(info|line|abbrev|str)|zdebug_info)$|^__(asan|ubsan|tsan|msan)_init$'); then
        printf '%s contains debug or sanitizer metadata:\n%s\n' "$binary" "$matches" >&2
        exit 1
    fi
    if matches=$(printf '%s\n' "$contents" | grep -E 'Partial Usage:|^(processStatusByte|parseShortMessageDataBytes|parseSysex(Fragment)?|playSysexWithout(Framing|Header)):'); then
        printf '%s contains MT-32 development diagnostics:\n%s\n' "$binary" "$matches" >&2
        exit 1
    fi
    case "$binary" in
        */mw2.exe|mw2.exe)
            if matches=$(printf '%s\n' "$contents" | grep -E '^\[(WASAPI|WinMM)\]'); then
                printf '%s contains unused miniaudio device diagnostics:\n%s\n' "$binary" "$matches" >&2
                exit 1
            fi
            ;;
    esac
done
