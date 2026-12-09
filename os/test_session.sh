#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Tests the state machine of os/zsos-session with a fake emulator that answers
# from a list of exit statuses. No window, GPU, BIOS or disc.
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
fail=0; checks=0
check() { checks=$((checks + 1)); if [ "$2" = "$3" ]; then :; else echo "FAIL: $1 (got '$2', want '$3')"; fail=$((fail + 1)); fi; }

# fake emulator: pops the next status from $tmp/seq, records the environment
cat > "$tmp/fake" <<'EOS'
#!/bin/sh
d=$(dirname "$0")
echo "$ZS1_SESSION|${SDL_VIDEODRIVER:-}|$ZS1_UI|$*" >> "$d/runs"
rc=$(head -n 1 "$d/seq"); sed -i 1d "$d/seq"
exit "${rc:-0}"
EOS
chmod +x "$tmp/fake"

run() { # $1 = status list, rest = extra args; prints the exit code of the session
    printf '%s\n' $1 > "$tmp/seq"; : > "$tmp/runs"; shift
    env -u DISPLAY -u WAYLAND_DISPLAY -u SDL_VIDEODRIVER ZS1_BIN="$tmp/fake" ZSOS_RESTART_DELAY=0 \
        ZSOS_POWEROFF_CMD="echo poweroff >> $tmp/runs" "$here/zsos-session" "$@" 2>/dev/null
    echo $?
}
runs() { grep -c '|' "$tmp/runs"; }

rc=$(run "10 10 0");              check "10,10,0 ends with 0" "$rc" 0
check "10,10,0 ran three times" "$(runs)" 3
check "power off was run" "$(grep -c '^poweroff$' "$tmp/runs")" 1

rc=$(run "0");                    check "plain Quit powers off" "$rc" 0
check "plain Quit ran once" "$(runs)" 1

rc=$(run "1 1 1 0");              check "three crashes in a row give up with 1" "$rc" 1
check "gave up after three runs" "$(runs)" 3
check "no power off after giving up" "$(grep -c '^poweroff$' "$tmp/runs")" 0

rc=$(run "139 10 1 10 0");        check "crashes separated by games continue" "$rc" 0
check "that ran five times" "$(runs)" 5

rc=$(run "10 0" --game=x.bin roms/b.bin); check "args reach the emulator" "$rc" 0
check "args are passed on every run" "$(grep -c '|--game=x.bin roms/b.bin$' "$tmp/runs")" 2
check "ZS1_SESSION=1 is set" "$(cut -d'|' -f1 "$tmp/runs" | grep -v '^$' | sort -u | grep -v poweroff)" 1
check "kmsdrm is the default without a display" "$(cut -d'|' -f2 "$tmp/runs" | grep -v poweroff | sort -u)" kmsdrm
check "gameplay shell is the default" "$(cut -d'|' -f3 "$tmp/runs" | grep -v poweroff | sort -u)" gameplay

printf '0\n' > "$tmp/seq"; : > "$tmp/runs"
DISPLAY=:9 ZS1_BIN="$tmp/fake" "$here/zsos-session" 2>/dev/null
check "a display server keeps SDL's own choice" "$(cut -d'|' -f2 "$tmp/runs" | head -n1)" ""

echo "zsos-session: $checks checks, $fail failed"
[ "$fail" -eq 0 ]
