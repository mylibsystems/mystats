#!/usr/bin/env bash
# Installs MyStats (run through `make install`, or `sudo ./install.sh` in an unpacked release):
#   <xfce plugins>/libmystats.so                     the panel plugin
#   /usr/share/xfce4/panel/plugins/mystats.desktop   what tells the panel about it
#   <prefix>/bin/mystats                             the command (dump, devices, pictures)
#   <prefix>/bin/mystats-settings                    the settings window (<prefix>/lib/mystats)
# and puts the plugin on the desktop user's panel, or restarts it there when it already is.
# `install.sh uninstall` removes all of it; the settings file stays.
set -euo pipefail

PREFIX="${PREFIX:-/usr/local}"
USER_NAME="${MYSTATS_USER:-${SUDO_USER:-}}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LIB="$PREFIX/lib/mystats"
DESCRIPTOR=/usr/share/xfce4/panel/plugins/mystats.desktop
LAUNCHER="$PREFIX/share/applications/mystats-settings.desktop"
STARTER="$PREFIX/share/applications/mystats.desktop"

# Where this system's panel keeps its plugins.
plugin_dir() {
    local d
    for d in /usr/lib/*/xfce4/panel/plugins /usr/lib64/xfce4/panel/plugins /usr/lib/xfce4/panel/plugins; do
        if [ -d "$d" ]; then echo "$d"; return; fi
    done
}
PLUGINS="${PLUGIN_DIR:-$(plugin_dir)}"

[ "$(id -u)" = 0 ] || { echo "Run it with sudo (make install)." >&2; exit 1; }
[ -n "$PLUGINS" ] || { echo "The Xfce panel is not installed here: no xfce4/panel/plugins folder under /usr/lib." >&2; exit 1; }

# A command in the desktop session of the user: the panel is asked over the session's bus.
in_session() {
    local uid
    uid="$(id -u "$USER_NAME")"
    [ -S "/run/user/$uid/bus" ] || return 1
    sudo -u "$USER_NAME" env DISPLAY="${DISPLAY:-:0}" XDG_RUNTIME_DIR="/run/user/$uid" \
        DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$uid/bus" "$@"
}
on_panel() { in_session xfconf-query -c xfce4-panel -lv 2>/dev/null | grep -Eq '^/plugins/plugin-[0-9]+ +mystats$'; }
# The process the panel runs the plugin in. Stopping it makes the panel start it again.
plugin_pids() { pgrep -f "wrapper-2.0 $PLUGINS/libmystats.so " || true; }

# The panel learns of a new plugin only when it starts, and says nothing when asked to add one it
# does not know: ask, look, and if it is not there restart the panel once and ask again.
add_to_panel() {
    local try
    for try in 1 2; do
        in_session xfce4-panel --add=mystats >/dev/null 2>&1 || return 1
        sleep 3
        if on_panel; then return 0; fi
        [ "$try" = 2 ] || { in_session xfce4-panel -r >/dev/null 2>&1 || return 1; sleep 8; }
    done
    return 1
}

if [ "${1:-install}" = uninstall ]; then
    was_on_panel=no
    if [ -n "$USER_NAME" ] && on_panel; then was_on_panel=yes; fi
    rm -rf "$LIB" "$PLUGINS/libmystats.so" "$DESCRIPTOR" "$LAUNCHER" "$STARTER" "$PREFIX/bin/mystats" "$PREFIX/bin/mystats-settings"
    for pid in $(plugin_pids); do kill "$pid" 2>/dev/null || true; done
    echo "Removed. The settings file (~/.config/mystats/settings.ini) stays."
    [ "$was_on_panel" = no ] || echo "It is still listed on the panel: right-click the empty place it left, Remove."
    exit 0
fi

# the plugin and the command: built here (make build), or the ones a release bundle brings
if [ -f "$HERE/build/libmystats.so" ] && [ -x "$HERE/build/mystats" ]; then
    BUILT="$HERE/build"
elif [ -f "$HERE/prebuilt/libmystats.so" ] && [ -x "$HERE/prebuilt/mystats" ]; then
    BUILT="$HERE/prebuilt"
    if ldd "$BUILT/libmystats.so" | grep -q "not found"; then
        echo "The prebuilt plugin does not fit this system:" >&2
        ldd "$BUILT/libmystats.so" | grep "not found" >&2
        echo "Build it here instead: make setup && make install" >&2
        exit 1
    fi
else
    echo "Nothing is built: make build" >&2
    exit 1
fi
command -v python3 >/dev/null || echo "python3 is missing, so the settings window will not open (the plugin itself works)." >&2

install -d "$LIB" "$PREFIX/bin" "$PREFIX/share/applications" "$(dirname "$DESCRIPTOR")"
# a new file put in the old one's place: the running plugin keeps the old one until it restarts
install -m 644 "$BUILT/libmystats.so" "$PLUGINS/libmystats.so.new"
mv -f "$PLUGINS/libmystats.so.new" "$PLUGINS/libmystats.so"
install -m 755 "$BUILT/mystats" "$PREFIX/bin/mystats.new"
mv -f "$PREFIX/bin/mystats.new" "$PREFIX/bin/mystats"
install -m 644 "$HERE/settings/mystats_settings.py" "$HERE/settings/mystats_gpu_caps.py" "$LIB/"
printf '#!/bin/sh\nMYSTATS_CLI=%s exec /usr/bin/python3 %s "$@"\n' "$PREFIX/bin/mystats" "$LIB/mystats_settings.py" > "$PREFIX/bin/mystats-settings"
chmod 755 "$PREFIX/bin/mystats-settings"
install -m 644 "$HERE/data/mystats.desktop" "$DESCRIPTOR"
sed -e "s|@BIN@|$PREFIX/bin|g" "$HERE/data/mystats-settings.desktop" > "$LAUNCHER"
sed -e "s|@BIN@|$PREFIX/bin|g" "$HERE/data/mystats-show.desktop" > "$STARTER"

echo "Installed MyStats $("$PREFIX/bin/mystats" --version)."
if [ -z "$USER_NAME" ] || ! id "$USER_NAME" >/dev/null 2>&1; then
    echo "Add it to the panel: right-click the panel, Panel, Add New Items, MyStats."
elif on_panel; then
    for pid in $(plugin_pids); do kill "$pid" 2>/dev/null || true; done
    echo "It is on the panel already; the panel starts the new version."
elif add_to_panel; then
    echo "It is on the panel now. Move it: right-click it, Move. Settings: click a device, then the gear."
else
    echo "Add it to the panel: right-click the panel, Panel, Add New Items, MyStats."
fi
