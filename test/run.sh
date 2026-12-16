#!/bin/sh
# ivory's tests. A build with the address and undefined behaviour sanitizers
# runs on a headless sway in a private runtime dir, and is driven with a virtual
# pointer; what it draws is checked with grim. TAP output; exits 1 if anything
# failed. SWAY and SWAYMSG name other binaries to use.
set -u
src=$(cd "$(dirname "$0")/.." && pwd)
t=$(mktemp -d)
SWAY=${SWAY:-sway}
SWAYMSG=${SWAYMSG:-swaymsg}
pids=
sock=
pass=0
fail=0
# the current workspace's colour, as grim's bytes
purple=$(sed -n 's/.*selbg *= *0x\(..\)\(..\)\(..\).*/\1 \2 \3/p' "$src/config.h")

cleanup() {
	for p in $pids; do kill "$p" 2>/dev/null; done
	sleep 0.2
	for p in $pids; do kill -9 "$p" 2>/dev/null; done
	rm -rf "$t"
}
trap cleanup EXIT
trap 'exit 1' INT TERM HUP

ok() { pass=$((pass + 1)); echo "ok $((pass + fail)) - $1"; }
no() { fail=$((fail + 1)); echo "not ok $((pass + fail)) - $1"; [ -z "${sock:-}" ] || c state 2>&1 | sed 's/^/#   /'; }
check() { d=$1; shift; if "$@"; then ok "$d"; else no "$d"; fi; }
# retry a test for up to 5 seconds
soon() { i=0; while [ $i -lt 50 ]; do "$@" && return 0; sleep 0.1; i=$((i + 1)); done; return 1; }
alive() { kill -0 "$1" 2>/dev/null; }
dead() { ! alive "$1"; }

WP=$(pkg-config --variable=pkgdatadir wayland-protocols)
run() { env -i PATH="$PATH" HOME="$t" XDG_RUNTIME_DIR="$t/run" WAYLAND_DISPLAY="$sock" \
	SWAYSOCK="$swaysock" XDG_DATA_DIRS=/usr/share "$@"; }
# in the background, so that $bgpid is the program itself
xrun() { exec env -i PATH="$PATH" HOME="$t" XDG_RUNTIME_DIR="$t/run" WAYLAND_DISPLAY="$sock" \
	SWAYSOCK="$swaysock" XDG_DATA_DIRS=/usr/share "$@"; }
c() { run "$t/wltest" "$@"; }
cbg() { xrun "$t/wltest" "$@" & bgpid=$!; pids="$pids $bgpid"; }
msg() { run "$SWAYMSG" "$@"; }
has() { c state | grep -qx "$1"; }
# how many pixels of colour $2 are in the box $1 (x,y wxh) on screen
pixels() {
	n=$(run grim -t ppm -g "$1" - 2>/dev/null | tail -c "$(($(echo "$1" | sed 's/.* \([0-9]*\)x\([0-9]*\)/\1 * \2/') * 3))" |
		od -An -v -tx1 -w3 | grep -c "$2")
	echo "$n"
}
some() { [ "$(pixels "$1" "$2")" -gt "${3:-20}" ]; }
none() { [ "$(pixels "$1" "$2")" -eq 0 ]; }
zone() { msg -t get_workspaces | grep -q "\"x\": $1,"; }

echo "# building in $t"
mkdir -p "$t/build/protocols" "$t/run" && chmod 700 "$t/run"
cp "$src/ivory.c" "$src/config.h" "$src/Makefile" "$t/build/"
cp "$src/protocols/"*.xml "$t/build/protocols/"
check "builds without warnings" make -s -C "$t/build" CFLAGS=-Werror
make -s -C "$t/build" clean
cc -c -o "$t/lsan.o" "$src/test/lsan.c"
check "builds with the sanitizers" make -s -C "$t/build" DEBUG=1 \
	CFLAGS='-Werror -fsanitize=address,undefined -fno-omit-frame-pointer' \
	LDFLAGS="-fsanitize=address,undefined $t/lsan.o"

mkdir -p "$t/wl"
for x in "$WP/stable/xdg-shell/xdg-shell.xml" "$WP/staging/ext-workspace/ext-workspace-v1.xml" \
		"$WP/staging/ext-session-lock/ext-session-lock-v1.xml" \
		"$src/protocols/wlr-layer-shell-unstable-v1.xml" \
		"$src/protocols/wlr-foreign-toplevel-management-unstable-v1.xml" \
		"$src/test/wlr-virtual-pointer-unstable-v1.xml"; do
	n=$(basename "$x" .xml)
	wayland-scanner client-header "$x" "$t/wl/$n-client-protocol.h"
	wayland-scanner private-code "$x" "$t/wl/$n-protocol.c"
done
# shellcheck disable=SC2046 # one word per flag
check "the test client builds" cc -std=c11 -Wall -Wextra -Wno-unused-parameter -I"$t/wl" -o "$t/wltest" \
	"$src/test/client.c" "$t"/wl/*.c $(pkg-config --cflags --libs wayland-client)
[ $fail -eq 0 ] || exit 1

echo "# starting sway headless"
# a copy, without the cap_sys_nice Arch gives sway, which containers refuse to exec
cp "$(command -v "$SWAY")" "$t/sway"
printf 'xwayland disable\nfocus_follows_mouse no\n' > "$t/sway.conf"
env -i PATH="$PATH" HOME="$t" XDG_RUNTIME_DIR="$t/run" WLR_BACKENDS=headless WLR_RENDERER=pixman \
	WLR_HEADLESS_OUTPUTS=1 WLR_LIBINPUT_NO_DEVICES=1 "$t/sway" -c "$t/sway.conf" > "$t/sway.log" 2>&1 &
sw=$!
pids="$pids $sw"
soon ls "$t/run/wayland-"? > /dev/null 2>&1
sock=$(cd "$t/run" && echo wayland-?)
soon ls "$t/run/"sway-ipc.*.sock > /dev/null 2>&1
swaysock=$(echo "$t/run/"sway-ipc.*.sock)
check "sway is up" soon msg -q -t get_version
[ $fail -eq 0 ] || { echo "# sway's log:"; tail -n 40 "$t/sway.log" | sed 's/^/# /'; exit 1; }
check "with nothing reserved" zone 0

# menus only say which was asked for
mkdir -p "$t/bin"
# shellcheck disable=SC2016 # $1 is the stub's
printf '#!/bin/sh\necho "$1" >> "%s/menus"\n' "$t" > "$t/bin/ivory-menu"
printf '#!/bin/sh\necho "$*" >> "%s/signals"\n' "$t" > "$t/bin/pkill"
chmod +x "$t/bin/ivory-menu" "$t/bin/pkill"
(PATH="$t/bin:$PATH"; xrun ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 UBSAN_OPTIONS=print_stacktrace=1 \
	"$t/build/ivory" > "$t/log" 2>&1) &
iv=$!
pids="$pids $iv"
check "ivory takes its 48 px" soon zone 48
check "and draws the current workspace in purple" soon some "0,0 48x16" "$purple"

cbg window a > "$t/a"; wa=$bgpid
cbg window b > "$t/b"; wb=$bgpid
soon has "ws 1 active" && soon has "top b active shown"
msg -q workspace 2
cbg window c > "$t/c"
soon has "top c active shown"
msg -q workspace 1
check "a second workspace shows up" soon has "ws 2"

c click 24 35 272
check "clicking another workspace goes there" soon has "ws 2 active"
c scroll 24 4 -1
check "scrolling over the workspaces steps them" soon has "ws 1 active"

if has "top a active shown"; then next=b; pid=$wb; else next=a; pid=$wa; fi
c scroll 24 150 1
check "scrolling over the bar steps the apps" soon has "top $next active shown"
c click 24 150 274
check "a middle click on the bar closes the current app" soon grep -qx closed "$t/$next"
check "and the client goes" soon dead "$pid"
c click 24 150 272
c click 24 150 273
check "left and right clicks on empty space toggle the splits" \
	soon grep -qz -- '-RTMIN+21 -x moonchild.-RTMIN+22 -x moonchild' "$t/signals"
c click 24 700 272
c click 24 700 273
check "and on the clock open the launcher and the clipboard" soon grep -qz 'launcher.clipboard' "$t/menus"
c click 24 35 273
c click 24 35 274
check "right and middle clicks on another workspace ask to move the window there, following it or not" \
	soon grep -qz -- '-RTMIN+2 -x moonchild.-RTMIN+12 -x moonchild' "$t/signals"
c click 24 35 272
soon has "ws 2 active"
c click 24 680 274
check "and one on the clock closes its app" soon grep -qx closed "$t/c"

check "the clock isn't highlighted" none "0,640 48x80" "$purple"
kill -RTMIN "$iv"
check "SIGRTMIN turns caffeine on and highlights the clock" soon some "0,640 48x80" "$purple"
kill -RTMIN "$iv"
check "and off again" soon none "0,640 48x80" "$purple"

msg -q create_output
check "a new output gets a bar" soon zone 1328
msg -q output HEADLESS-2 unplug
sleep 0.5
check "ivory survives an output going" alive "$iv"
check "and keeps its bar on the other" zone 48

kill "$iv"
check "SIGTERM stops it" soon dead "$iv"
alive "$iv" || { wait "$iv"; check "with status 0" [ $? -eq 0 ]; }

if grep -qE 'ERROR: (Address|Leak)Sanitizer|runtime error|ptrace appears to be blocked' "$t/log"; then
	no "no sanitizer errors"
	grep -E -A 20 'ERROR: |runtime error|ptrace appears' "$t/log" | sed 's/^/# /'
else
	ok "no sanitizer errors"
fi

echo "1..$((pass + fail))"
echo "# $pass passed, $fail failed"
[ $fail -eq 0 ] || { echo "# ivory's log:"; tail -n 30 "$t/log" | sed 's/^/# /'; exit 1; }
