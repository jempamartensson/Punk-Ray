#!/bin/bash
# Runs a command (Houdini with its interface) on an invisible display of its own, apart from the desktop:
#   tests/viewport/hidden.sh [command...]
# Xvfb only, no second GNOME Shell: that one starts its own IBus and desktop icons, which broke the
# desktop's keyboard input (2026-12-14). No session bus, no input method, its own runtime dir.
# For the interface (parameters, shelves, network editor). The viewport stays black: Xvfb has no GPU, and
# the software Vulkan driver used here lacks an extension Houdini's viewport needs. Punk Ray's GPU
# renders don't depend on it. A segfault when Houdini quits from a startup script is Houdini's own.
# XVFB: the binary (default: the one on PATH, else test/xvfb, unpacked from Ubuntu's package with
#   apt-get download xvfb && dpkg -x xvfb_*.deb root).   SCREEN: default 1920x1080x24.
set -uo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
XVFB=${XVFB:-$(command -v Xvfb || echo "$root/test/xvfb/root/usr/bin/Xvfb")}
[ -x "$XVFB" ] || { echo "no Xvfb: see the top of $0"; exit 1; }
[ $# -gt 0 ] || { echo "usage: $0 command..."; exit 1; }
run=$(mktemp -d) && chmod 700 "$run"
unset WAYLAND_DISPLAY XAUTHORITY XMODIFIERS QT_IM_MODULE QT_IM_MODULES GTK_IM_MODULE IBUS_ADDRESS \
      IBUS_DAEMON_PID DESKTOP_STARTUP_ID SESSION_MANAGER
export XDG_RUNTIME_DIR=$run DBUS_SESSION_BUS_ADDRESS=unix:path=$run/no-bus GTK_USE_PORTAL=0 \
       QT_QPA_PLATFORM=xcb
for icd in /usr/share/vulkan/icd.d/lvp_icd*.json; do  # with the AMD driver Houdini crashes on Xvfb
    [ -f "$icd" ] && export VK_DRIVER_FILES=$icd VK_ICD_FILENAMES=$icd
done
"$XVFB" -displayfd 3 -screen 0 "${SCREEN:-1920x1080x24}" -nolisten tcp -noreset \
    3> "$run/display" > "$run/xvfb.log" 2>&1 &
x=$!
trap 'kill $x 2>/dev/null; wait $x 2>/dev/null; rm -rf "$run"' EXIT
for _ in $(seq 50); do [ -s "$run/display" ] && break; sleep .1; done
[ -s "$run/display" ] || { cat "$run/xvfb.log"; exit 1; }
export DISPLAY=:$(cat "$run/display")
"$@"
