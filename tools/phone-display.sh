#!/usr/bin/env bash
# A screen for the BB Display phone app, the phone's size (480x360), over VNC.
#
# On an X11 desktop it adds a 480x360 monitor to the right of the screen and
# shares only that monitor (TigerVNC's x0vncserver): drag windows onto it.
# Otherwise (no desktop, a Wayland desktop, or --standalone) it starts a
# separate 480x360 virtual desktop (TigerVNC's Xvnc) running PROGRAM, or a
# window manager and a terminal.
#
# The password is the one set with vncpasswd. Ctrl+C stops the server and
# removes the monitor.
#
# Usage: phone-display.sh [--extend | --standalone] [--port N] [--size WxH] [-- PROGRAM ARGS...]
#   then in the phone app: VNC server, this computer's address, port N (default 5900).
set -euo pipefail

mode=auto
port=5900
size=480x360
while [ $# -gt 0 ]; do
    case "$1" in
    --extend) mode=extend ;;
    --standalone) mode=standalone ;;
    --port) port=$2; shift ;;
    --size) size=$2; shift ;;
    --) shift; break ;;
    -h | --help) sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "unknown option: $1 (see --help)" >&2; exit 2 ;;
    esac
    shift
done
w=${size%x*}
h=${size#*x}

# First of the given commands that is installed (Debian names TigerVNC's differently)
pick() {
    local c
    for c in "$@"; do
        if command -v "$c" > /dev/null; then
            echo "$c"
            return 0
        fi
    done
    return 1
}

# TigerVNC keeps the password here since 1.14, in ~/.vnc before
passwd=
for f in "${XDG_CONFIG_HOME:-$HOME/.config}/tigervnc/passwd" "$HOME/.vnc/passwd"; do
    if [ -f "$f" ]; then
        passwd=$f
        break
    fi
done
if [ -z "$passwd" ]; then
    echo "No VNC password yet: run vncpasswd first." >&2
    exit 1
fi

# Extend a running X11 desktop when there is one we can change
if [ "$mode" = auto ]; then
    if [ -n "${DISPLAY:-}" ] && [ -z "${WAYLAND_DISPLAY:-}" ] && [ "${XDG_SESSION_TYPE:-x11}" != wayland ] \
       && command -v xrandr > /dev/null && pick x0vncserver x0tigervncserver > /dev/null; then
        mode=extend
    else
        mode=standalone
    fi
fi

pid=
cleanup_extra=:
cleanup() {
    if [ -n "$pid" ]; then
        kill "$pid" 2> /dev/null || true
        wait "$pid" 2> /dev/null || true
    fi
    eval "$cleanup_extra"
}
trap cleanup EXIT
trap 'exit 0' INT TERM

addresses() {
    hostname -I 2> /dev/null | tr ' ' '\n' | grep -E '^[0-9.]+$' | tr '\n' ' ' || true
}

if [ "$mode" = extend ]; then
    server=$(pick x0vncserver x0tigervncserver) || {
        echo "x0vncserver not found (Debian/Ubuntu: apt install tigervnc-scraping-server)." >&2
        exit 1
    }
    # The screen as it is now: "Screen 0: minimum 8 x 8, current 1920 x 1080, maximum ..."
    read -r sw sh < <(xrandr --current | sed -n 's/.* current \([0-9]*\) x \([0-9]*\),.*/\1 \2/p' | head -n 1) || true
    if [ -z "${sw:-}" ]; then
        echo "Could not read the screen size from xrandr." >&2
        exit 1
    fi
    xrandr --delmonitor BBPHONE 2> /dev/null || true # a leftover from a run that was killed
    # A bigger screen, and a monitor (no real output behind it) in the new part. Desktops
    # that read RandR monitors place and maximise windows on it like on a real one.
    xrandr --fb "$((sw + w))x$((sh > h ? sh : h))"
    cleanup_extra="xrandr --delmonitor BBPHONE 2> /dev/null || true; xrandr --fb ${sw}x${sh} 2> /dev/null || true"
    xrandr --setmonitor BBPHONE "$w/$((w * 254 / 960))x$h/$((h * 254 / 960))+$sw+0" none
    echo "Phone monitor: ${w}x${h} to the right of your screen. VNC on port $port ($(addresses)). Ctrl+C to stop."
    "$server" -display "$DISPLAY" -Geometry "${w}x${h}+${sw}+0" -rfbport "$port" \
        -SecurityTypes VncAuth -PasswordFile "$passwd" -AlwaysShared &
    pid=$!
    wait "$pid"
    exit
fi

# ---- standalone: a separate virtual desktop ---------------------------------

server=$(pick Xvnc Xtigervnc) || {
    echo "Xvnc not found (Debian/Ubuntu: apt install tigervnc-standalone-server)." >&2
    exit 1
}
for c in xauth mcookie; do
    command -v "$c" > /dev/null || { echo "$c not found (apt install xauth / util-linux)." >&2; exit 1; }
done

# The first free X display number
n=1
while [ -e "/tmp/.X$n-lock" ] || [ -e "/tmp/.X11-unix/X$n" ]; do
    n=$((n + 1))
done

# Only programs with this cookie may draw on the display; the phone uses the VNC password
auth=$(mktemp)
cleanup_extra="rm -f '$auth'"
xauth -q -f "$auth" add ":$n" MIT-MAGIC-COOKIE-1 "$(mcookie)"

"$server" ":$n" -auth "$auth" -geometry "$size" -depth 24 -rfbport "$port" \
    -SecurityTypes VncAuth -PasswordFile "$passwd" -AlwaysShared > "$auth.log" 2>&1 &
pid=$!
cleanup_extra="$cleanup_extra; rm -f '$auth.log'"
for _ in $(seq 50); do
    [ -S "/tmp/.X11-unix/X$n" ] && break
    kill -0 "$pid" 2> /dev/null || { cat "$auth.log" >&2; exit 1; }
    sleep 0.1
done
export DISPLAY=":$n" XAUTHORITY="$auth"
unset WAYLAND_DISPLAY
echo "Virtual desktop :$n, ${size}. VNC on port $port ($(addresses)). Ctrl+C to stop."

# What runs on it: the given program, else a light desktop or window manager plus a terminal
if [ $# -gt 0 ]; then
    "$@" &
else
    session=$(pick startxfce4 startlxqt mate-session openbox-session fluxbox icewm-session icewm twm || true)
    run=
    if [ -n "$session" ] && command -v dbus-run-session > /dev/null; then
        run=dbus-run-session
    fi
    if [ -n "$session" ]; then
        $run "$session" > /dev/null 2>&1 &
    fi
    case "$session" in
    startxfce4 | startlxqt | mate-session) ;; # full desktops bring their own terminal
    *)
        term=$(pick xterm x-terminal-emulator xfce4-terminal lxterminal foot || true)
        if [ -n "$term" ]; then
            "$term" > /dev/null 2>&1 &
        elif [ -z "$session" ]; then
            echo "Nothing to show: install a window manager or terminal, or give a program after --." >&2
        fi
        ;;
    esac
fi
wait "$pid"
