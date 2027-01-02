#!/usr/bin/env python3
"""MyStats shows every device of the computer on the Xfce panel: processor, graphics, memory,
disks, networks, Bluetooth, battery and sensors, each with a live number or chart and a popup of details.

This is its settings window: a process of its own, started from the popup's gear or the panel's
"Properties", and gone when it is closed. Every setting of the plugin has a row here (a test
holds that). A change is saved at once and the panel follows it at once.
"""

import functools
import os
import shutil
import subprocess
import sys

__version__ = "0.17.0"

HOMEPAGE = "https://github.com/mylibsystems/mystats"
CLI = os.environ.get("MYSTATS_CLI") or shutil.which("mystats") or "/usr/local/bin/mystats"
KINDS = ["cpu", "gpu", "memory", "disk", "network", "bluetooth", "sound", "usb", "keyboard", "pointer", "camera", "sensors", "battery"]
KIND_TITLES = {"cpu": "Processor", "gpu": "Graphics", "memory": "Memory", "disk": "Disks", "network": "Networks",
               "sensors": "Sensors", "battery": "Battery", "bluetooth": "Bluetooth", "sound": "Sound", "camera": "Camera",
               "keyboard": "Keyboard", "pointer": "Pointing devices", "usb": "USB"}
WIDGET_TITLES = {"icon": "Picture", "label": "Name", "mini": "Name over value", "line_chart": "Line chart",
                 "bar_chart": "Bars", "pie_chart": "Pie", "speed": "Two speeds", "battery": "Battery"}
# the widgets each kind of device can show on the panel
WIDGETS = {
    "cpu": ["icon", "label", "mini", "line_chart", "bar_chart", "pie_chart"],
    "gpu": ["icon", "label", "mini", "line_chart", "bar_chart", "pie_chart"],
    "memory": ["icon", "label", "mini", "line_chart", "bar_chart", "pie_chart"],
    "disk": ["icon", "label", "mini", "line_chart", "bar_chart", "pie_chart", "speed"],
    "network": ["icon", "label", "mini", "line_chart", "speed"],
    "battery": ["icon", "label", "mini", "battery", "bar_chart", "pie_chart", "line_chart"],
    "sensors": ["icon", "label", "mini", "line_chart", "bar_chart"],
    "bluetooth": ["icon", "label", "mini"],
    "sound": ["icon", "label", "mini", "bar_chart", "pie_chart"],
    "camera": ["icon", "label", "mini"],
    "keyboard": ["icon", "label", "mini"],
    "pointer": ["icon", "label", "mini"],
    "usb": ["icon", "label", "mini"],
}
# the tabs of the Devices page
DEVICE_TABS = [("Computer", ["cpu", "gpu", "memory", "sound"]), ("Disks", ["disk"]), ("Networks", ["network", "bluetooth"]),
               ("Plugged in", ["usb", "keyboard", "pointer", "camera"]),
               ("Power and heat", ["sensors", "battery"])]
WIDGETS_DOC = "Ticked ones are drawn, from the top of the list to the bottom. The arrows move a row."


def kind_page(kind, extra=()):
    return (kind, KIND_TITLES[kind], [
        ("On the panel", [
            (kind, "enabled", "Show " + (KIND_TITLES[kind] if KIND_TITLES[kind].isupper() else KIND_TITLES[kind].lower()), "Off removes it from the panel and its popup.", "switch", None),
            (kind, "widgets", "What is drawn", WIDGETS_DOC, "chooser", WIDGETS[kind]),
        ]),
    ] + list(extra))


# page id, title in the sidebar, [(group heading, [(section, key, label, explanation, kind, extra)])]
# kinds: switch, spin (min, max), combo [choices], entry, color, chooser [choices]
PAGES = [
    ("general", "General", [
        ("Behaviour", [
            ("general", "autostart", "Launch at login", "Off: after a login MyStats stays off the panel until it is started from the applications menu (MyStats).", "switch", None),
            ("general", "interval_s", "Update every, seconds", "How often everything is read and drawn again. 1 is the liveliest, 2 costs half.", "spin", (1, 60)),
            ("general", "history", "Points in a chart", "How far back the line charts look: points times the update interval.", "spin", (10, 240)),
            ("general", "byte_base", "A kilobyte is, bytes", "1024 as disks and memory are sold by Linux tools, 1000 as on the box.", "combo", ["1024", "1000"]),
            ("general", "details", "Show the technical details", "More rows at the end of a card: the processor's cores, caches and security patches, the memory modules, the displays, a disk's speed, firmware and serial, an adapter's driver and slot.", "switch", None),
            ("general", "details_every_s", "Technical details read every, seconds", "Only while their popup is open; nothing is read while it is closed.", "spin", (2, 3600)),
            ("general", "peripherals_every_s", "Look for plugged-in devices every, seconds", "Cameras, keyboards, pointing devices and USB devices: one that is plugged in appears, one that is pulled out goes. Whether a camera is in use is read as often.", "spin", (1, 3600)),
            ("general", "acceleration", "Show what the graphics card accelerates", "OpenGL, Vulkan, the video it decodes and encodes. Its drivers are asked once (glxinfo, vulkaninfo, vainfo, those that are installed), which wakes a sleeping second card for a moment; then the answer is kept until the kernel or the drivers change.", "switch", None),
        ]),
        ("Look", [
            ("general", "theme", "Popup colours", "auto follows the panel: a dark panel gets a dark popup.", "combo", ["auto", "dark", "light"]),
            ("general", "popup", "A click opens", "device: the clicked device alone. kind: it and the others of its kind, side by side. combined: every device at once.", "combo", ["device", "kind", "combined"]),
            ("general", "font", "Font", "Of the panel item and the popup.", "pick", "fonts"),
        ]),
        ("Order", [
            ("general", "order", "Order on the panel", "From left to right. The arrows move a row.", "chooser", KINDS),
        ]),
    ]),
    ("panel", "Panel", [
        ("Room", [
            ("panel", "max_width_percent", "Widest, % of the screen", "When every device does not fit in this, the strip is drawn tighter by itself: less space, no pictures, shorter names, then one widget for each device.", "spin", (5, 100)),
        ]),
        ("Sizes", [
            ("panel", "spacing_px", "Space between devices, pixels", "", "spin", (0, 64)),
            ("panel", "chart_width_px", "Width of a line chart, pixels", "", "spin", (12, 200)),
            ("panel", "bar_width_px", "Width of a bar, pixels", "A single bar is drawn twice as wide.", "spin", (2, 24)),
            ("panel", "label_size_percent", "Small text, % of the panel's height", "The name over a value.", "spin", (15, 60)),
            ("panel", "value_size_percent", "Value text, % of the panel's height", "", "spin", (20, 90)),
        ]),
    ]),
    ("popup", "Popup", [
        ("Cards", [
            ("popup", "card_width_px", "Width of a card, pixels", "", "spin", (240, 600)),
            ("popup", "chart_height_px", "Height of a chart, pixels", "", "spin", (24, 240)),
            ("popup", "top_processes", "Processes listed", "The busiest and the largest, read only while a popup is open. 0 lists none.", "spin", (0, 10)),
            ("popup", "device_processes", "Processes listed on a device", "On the cards of the graphics, disks, networks, sound, Bluetooth and battery: the processes that use the device most now. 0 lists none.", "spin", (0, 10)),
            ("popup", "opacity_percent", "Opacity of a card, percent", "100 is solid. Lower lets the windows behind show through the card, their lines and letters with them.", "spin", (20, 100)),
        ]),
    ]),
    kind_page("cpu"),
    kind_page("gpu", [
        ("Which graphics cards", [
            ("gpu", "show_asleep", "Show a card that is powered down", "Off: a second graphics card that sleeps leaves the panel until it wakes.", "switch", None),
        ]),
    ]),
    kind_page("memory"),
    kind_page("disk", [
        ("Which disks", [
            ("disk", "ignore", "Never shown", "Disks whose device name starts with a ticked one. Another name is added in the box under the list.", "set", "disks"),
        ]),
        ("How often", [
            ("disk", "mounts_every_s", "Free space read every, seconds", "", "spin", (1, 3600)),
            ("disk", "temperature_every_s", "Temperature read every, seconds", "Asking a disk too often can keep it from sleeping.", "spin", (1, 3600)),
        ]),
        ("Health", [
            ("disk", "smart", "Show the SMART health", "What each disk says of itself: status, bad sectors, hours powered on. Asked from the system's disk service, which wakes no disk and needs no password.", "switch", None),
            ("disk", "smart_every_s", "Asked every, seconds", "Only while a popup is open.", "spin", (5, 86400)),
            ("disk", "life_warn_percent", "Life left: warn at, percent", "A solid-state disk with this much of its life left or less is shown in the warning colour.", "spin", (0, 100)),
            ("disk", "life_crit_percent", "Life left: critical at, percent", "And in the critical colour at this much or less.", "spin", (0, 100)),
        ]),
    ]),
    kind_page("network", [
        ("Which networks", [
            ("network", "show_inactive", "Show networks without a link", "Off: Wi-Fi switched off or a cable pulled out leaves the panel until it is back.", "switch", None),
            ("network", "show_software", "VPNs as items of their own", "Off: a VPN or tunnel is no device; it is listed on the card of the network it runs over.", "switch", None),
            ("network", "ignore", "Never shown", "Networks whose interface name starts with a ticked one. Another name is added in the box under the list.", "set", "networks"),
            ("network", "unit", "Speeds in", "bytes: MB/s. bits: Mb/s, as providers sell it.", "combo", ["bytes", "bits"]),
        ]),
        ("Network disks", [
            ("network", "shares", "Show the disks mounted over the network", "NFS, Samba and sshfs mounts, on the card of the network in use: how full each is and which shares it holds.", "switch", None),
            ("network", "shares_every_s", "Asked every, seconds", "And at once when the card opens. A server that does not answer never holds the panel up.", "spin", (5, 86400)),
        ]),
    ]),
    kind_page("bluetooth", [
        ("When the radio is off", [
            ("bluetooth", "show_off", "Show Bluetooth while it is switched off", "Off: it leaves the panel until it is switched on again. The number on the panel is the devices connected now.", "switch", None),
        ]),
    ]),
    kind_page("sound", [
        ("In the popup", [
            ("sound", "programs", "Show the programs playing and recording", "Each program that plays or records now, with what it plays. The number on the panel is the volume of the output in use.", "switch", None),
        ]),
    ]),
    kind_page("usb", [
        ("In the popup", [
            ("usb", "hubs", "List the hubs too", "A hub only passes its ports on. Off: the devices alone; the hubs are still counted.", "switch", None),
        ]),
    ]),
    kind_page("keyboard", [
        ("In the popup", [
            ("keyboard", "buttons", "List the buttons and switches", "The power button, the lid, the hotkeys: what the computer has besides its keyboard. The panel shows CAPS while Caps Lock is on.", "switch", None),
        ]),
    ]),
    kind_page("pointer"),
    kind_page("camera"),
    kind_page("battery", [
        ("Details", [
            ("battery", "show_percent", "Percentage beside the battery", "", "switch", None),
            ("battery", "every_s", "Read every, seconds", "While a popup is open it is read at every update.", "spin", (1, 3600)),
            ("battery", "idle_watts", "Draw of the idle computer, watts", "What the screen and the board draw with nothing running. On battery the draw above it is shared among the busiest processes, by the processor time each takes.", "spin", (0, 500)),
        ]),
    ]),
    kind_page("sensors", [
        ("Which temperature the panel shows", [
            ("sensors", "sensor", "Temperature on the panel", "The sensors this computer has now are listed.", "pick", "sensors"),
        ]),
        ("How often", [
            ("sensors", "every_s", "Read every, seconds", "", "spin", (1, 3600)),
            ("sensors", "rescan_s", "Look for new sensors every, seconds", "Also for graphics cards.", "spin", (1, 86400)),
        ]),
    ]),
    ("devices", "Devices", None),  # every device found, with a switch
    ("colors", "Colours and Limits", [
        ("Colours", [
            ("colors", "accent", "Main colour", "Charts, bars, received and read.", "color", None),
            ("colors", "second", "Second colour", "Sent, written, the system's share of the processor.", "color", None),
            ("colors", "ok", "Good", "A charged battery, a connected network.", "color", None),
            ("colors", "warn", "Warning", "", "color", None),
            ("colors", "critical", "Critical", "", "color", None),
        ]),
        ("When a load changes colour", [
            ("thresholds", "load_warn", "Warning from, %", "", "spin", (1, 100)),
            ("thresholds", "load_critical", "Critical from, %", "", "spin", (1, 100)),
        ]),
        ("When a temperature changes colour", [
            ("thresholds", "temp_warn", "Warning from, °C", "", "spin", (1, 150)),
            ("thresholds", "temp_critical", "Critical from, °C", "Also the top of the temperature chart.", "spin", (1, 150)),
        ]),
        ("Battery", [
            ("thresholds", "battery_low", "Low at, %", "", "spin", (0, 100)),
        ]),
    ]),
    ("about", "About", None),
]
PAGE_NAMES = [ident for ident, _title, _groups in PAGES]
UNLISTED = [("devices", "hidden")]  # set on the Devices page, one switch per device


def rows():
    """Every settings row of the window: (section, key, label, explanation, kind, extra)."""
    return [row for _ident, _title, groups in PAGES for _heading, group in groups or [] for row in group]


def settings_path():
    return os.environ.get("MYSTATS_SETTINGS") or os.path.join(
        os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config"), "mystats", "settings.ini")


def parse(text):
    """{section: {key: value}} of a settings file's text."""
    out, section = {}, None
    for line in text.splitlines():
        line = line.strip()
        if line.startswith("[") and line.endswith("]"):
            section = out.setdefault(line[1:-1], {})
        elif section is not None and "=" in line and not line.startswith("#"):
            key, value = line.split("=", 1)
            section[key.strip()] = value.strip()
    return out


def defaults(run=subprocess.run):
    """Every setting with its default, as the plugin itself knows them (``mystats --defaults``)."""
    return parse(run([CLI, "--defaults"], capture_output=True, text=True, check=True).stdout)


def load(path=None, base=None):
    """The settings file laid over the defaults; keys the plugin does not know are dropped."""
    out = {section: dict(keys) for section, keys in (base if base is not None else defaults()).items()}
    try:
        with open(path or settings_path(), encoding="utf-8") as f:
            stored = parse(f.read())
    except OSError:
        stored = {}
    for section, keys in stored.items():
        for key, value in keys.items():
            if key in out.get(section, {}):
                out[section][key] = value
    return out


def dump(settings):
    lines = ["# MyStats settings. Written by the settings window; the panel follows a change at once."]
    for section, keys in settings.items():
        lines += ["", f"[{section}]"] + [f"{key}={value}" for key, value in keys.items()]
    return "\n".join(lines) + "\n"


def save(settings, path=None):
    """Writes the file whole and at once (a new file put in the old one's place)."""
    path = path or settings_path()
    os.makedirs(os.path.dirname(path), exist_ok=True)
    tmp = f"{path}.{os.getpid()}.tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        f.write(dump(settings))
    os.replace(tmp, path)
    return path


@functools.lru_cache(maxsize=None)
def asked(*args):
    """What the command answers, asked once for as long as the window lives: several rows list the same devices."""
    try:
        return subprocess.run([CLI, *args, "--samples", "1"], capture_output=True, text=True, timeout=20, check=False).stdout
    except (OSError, subprocess.TimeoutExpired):
        return ""


def answer(run, *args):
    """As asked(), or from a test's stand-in for the command."""
    return asked(*args) if run is subprocess.run else run([CLI, *args, "--samples", "1"], capture_output=True, text=True, timeout=20, check=False).stdout


def devices(run=subprocess.run):
    """[(id like "disk:sdb", name)] of every device the plugin finds now."""
    out = answer(run, "--devices")
    return [tuple(line.split("\t")[:2]) for line in out.splitlines() if line.count("\t") >= 2]


SENSOR_PICKS = [("cpu", "Processor"), ("hottest", "The hottest sensor"), ("average", "Average of all sensors")]


def sensor_choices(run=subprocess.run):
    """[(value, label)]: the three summaries, then every temperature sensor the plugin reads now."""
    out = answer(run, "--dump")
    names = []
    for line in out.splitlines():
        key, _, value = line.partition("=")
        if not key.startswith("sensors.C."):
            continue
        try:
            reads = float(value) > 0
        except ValueError:
            reads = False
        name = key[len("sensors.C."):]
        if name.lower() not in dict(SENSOR_PICKS) and name not in [n for n, _label in names]:
            names.append((name, name if reads else name + " (not reading now)"))  # a device that sleeps
    return SENSOR_PICKS + names


def font_choices():
    """[(value, label)]: the system's font (an empty setting), then every font family installed."""
    try:
        import gi
        gi.require_version("PangoCairo", "1.0")
        from gi.repository import PangoCairo
        names = sorted({f.get_name() for f in PangoCairo.FontMap.get_default().list_families()}, key=str.lower)
    except Exception:  # no font library to ask: the system's font alone
        names = []
    return [("", "The system's font")] + [(n, n) for n in names]


# what the "Never shown" lists suggest: the kinds of device nobody wants on a panel, by the start of their name
IGNORE_PICKS = {
    "disks": [("loop", "loop: disk images, snap packages"), ("ram", "ram: disks in memory"), ("zram", "zram: compressed swap in memory"),
              ("sr", "sr: CD and DVD drives"), ("dm-", "dm-: encrypted and LVM volumes"), ("md", "md: software RAID"),
              ("nbd", "nbd: network block devices"), ("fd", "fd: floppy drives")],
    "networks": [("lo", "lo: the computer talking to itself"), ("docker", "docker: containers"), ("veth", "veth: container links"),
                 ("virbr", "virbr: virtual machines"), ("br-", "br-: bridges")],
}


def present(kind, run=subprocess.run):
    """The names of the devices of one kind the plugin shows now: sda, enp5s0."""
    return [ident.split(":", 1)[1] for ident, _name in devices(run) if ident.startswith(kind + ":")]


def choices(which, run=subprocess.run):
    """What a "pick" or "set" row offers: [(value, label)], found on this computer when the window opens."""
    if which == "sensors":
        return sensor_choices(run)
    if which == "fonts":
        return font_choices()
    fixed = IGNORE_PICKS[which]
    here = present("disk" if which == "disks" else "network", run)
    return fixed + [(n, n + ": here now") for n in here if n not in dict(fixed)]


def hidden_list(text):
    return [d for d in (part.strip() for part in text.split(";")) if d]


def about_rows():
    return [("Version", __version__),
            ("Settings file", settings_path()),
            ("Command", CLI),
            ("Homepage", HOMEPAGE)]


def main():
    import gi
    gi.require_version("Gtk", "3.0")
    gi.require_version("Gdk", "3.0")
    from gi.repository import Gdk, GLib, Gtk

    base = defaults()
    settings = load(base=base)
    pending = {"source": 0}

    win = Gtk.Window(title="MyStats Settings")
    win.set_default_size(820, 700)
    win.set_icon_name("utilities-system-monitor")
    win.set_border_width(12)
    box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
    win.add(box)
    head = Gtk.Label(xalign=0)
    head.set_line_wrap(True)
    head.set_markup(f"<b>MyStats {GLib.markup_escape_text(__version__)}</b>\n"
                    "Every device of this computer on the panel. A change here is saved and shown at once.")
    box.pack_start(head, False, False, 0)
    note = Gtk.Label(xalign=0)
    note.get_style_context().add_class("dim-label")

    def write():
        pending["source"] = 0
        try:
            note.set_text(f"Saved to {save(settings)}.")
        except OSError as e:
            note.set_text(f"Not saved: {e}")
        return False

    def changed(section, key, value):
        """One setting changed: remember it, and save a moment later (typing saves once)."""
        if settings[section].get(key) == value:
            return
        settings[section][key] = value
        if pending["source"]:
            GLib.source_remove(pending["source"])
        pending["source"] = GLib.timeout_add(300, write)

    def chooser(section, key, choices):
        """A list to tick and to put in order: the value is the ticked names, top to bottom."""
        chosen = [n for n in settings[section][key].replace(",", ";").split(";") if n in choices]
        order = chosen + [n for n in choices if n not in chosen]
        frame = Gtk.Frame()
        listbox = Gtk.ListBox(selection_mode=Gtk.SelectionMode.NONE)
        frame.add(listbox)
        everything = section == "general"  # the order of the kinds: nothing to tick

        def value():
            names = []
            for row in listbox.get_children():
                if everything or row.check.get_active():
                    names.append(row.name)
            return ";".join(names)

        def move(_button, row, step):
            at = row.get_index() + step
            if 0 <= at < len(listbox.get_children()):
                listbox.remove(row)
                listbox.insert(row, at)
                changed(section, key, value())

        for name in order:
            row = Gtk.ListBoxRow()
            row.name = name
            line = Gtk.Box(spacing=8, border_width=4)
            title = (KIND_TITLES if everything else WIDGET_TITLES).get(name, name)
            row.check = Gtk.CheckButton(label=title, active=name in chosen)
            if everything:
                line.pack_start(Gtk.Label(label=title, xalign=0, margin_start=6), True, True, 0)
            else:
                row.check.connect("toggled", lambda _c: changed(section, key, value()))
                line.pack_start(row.check, True, True, 0)
            for icon, step, tip in (("go-up-symbolic", -1, "Earlier"), ("go-down-symbolic", 1, "Later")):
                b = Gtk.Button.new_from_icon_name(icon, Gtk.IconSize.MENU)
                b.set_relief(Gtk.ReliefStyle.NONE)
                b.set_tooltip_text(tip)
                b.connect("clicked", move, row, step)
                line.pack_start(b, False, False, 0)
            row.add(line)
            listbox.add(row)
        frame.set_size_request(250, -1)
        return frame

    def widget(section, key, kind, extra):
        """The control of one setting; it reports every change itself."""
        value = settings[section][key]
        if kind == "switch":
            w = Gtk.Switch(active=value.lower() in ("true", "1", "yes", "on"))
            w.connect("notify::active", lambda s, _p: changed(section, key, "true" if s.get_active() else "false"))
            return w
        if kind == "combo":
            w = Gtk.ComboBoxText()
            options = list(extra) + ([value] if value not in extra else [])
            for o in options:
                w.append_text(o)
            w.set_active(options.index(value))
            w.connect("changed", lambda c: changed(section, key, c.get_active_text()))
            return w
        if kind == "pick":  # one of what this computer has: never typed by hand
            options = list(choices(extra))
            if value not in [v for v, _label in options]:
                options.append((value, value))  # what the file holds stays selectable, even if it is gone now
            w = Gtk.ComboBoxText()
            for _v, label in options:
                w.append_text(label)
            w.set_active([v for v, _label in options].index(value))
            w.connect("changed", lambda c: changed(section, key, options[c.get_active()][0]))
            return w
        if kind == "set":  # several of a list of suggestions; another is typed or picked in the editable box under it
            chosen = hidden_list(value)
            offered = list(choices(extra))
            offered += [(v, v) for v in chosen if v not in [o for o, _label in offered]]
            checks = []
            summary = Gtk.Label(xalign=0)
            w = Gtk.MenuButton()
            w.add(summary)
            pop = Gtk.Popover()
            w.set_popover(pop)
            box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=6, margin=10)
            ticks = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)

            def picked():
                return [v for v, c in checks if c.get_active()]

            def show_summary():
                text = ", ".join(picked()) or "Nothing"
                summary.set_text(text if len(text) <= 30 else text[:29] + "…")

            def report(*_args):
                show_summary()
                changed(section, key, ";".join(picked()))

            def add(v, label, on):
                c = Gtk.CheckButton(label=label, active=on)
                c.connect("toggled", report)
                checks.append((v, c))
                ticks.pack_start(c, False, False, 0)
                c.show()

            for v, label in offered:
                add(v, label, v in chosen)
            other = Gtk.ComboBoxText.new_with_entry()
            for v, _label in offered[len(IGNORE_PICKS[extra]):]:
                other.append_text(v)
            other.get_child().set_placeholder_text("Another name")
            other.get_child().set_width_chars(16)
            button = Gtk.Button(label="Add")

            def add_other(*_args):
                text = other.get_child().get_text().strip().replace(";", "")
                if not text:
                    return
                for v, c in checks:
                    if v == text:
                        c.set_active(True)
                        break
                else:
                    add(text, text, True)
                    report()
                other.get_child().set_text("")
            button.connect("clicked", add_other)
            other.get_child().connect("activate", add_other)
            line = Gtk.Box(spacing=6)
            line.pack_start(other, True, True, 0)
            line.pack_start(button, False, False, 0)
            box.pack_start(ticks, False, False, 0)
            box.pack_start(line, False, False, 0)
            box.show_all()
            pop.add(box)
            show_summary()
            return w
        if kind == "spin":
            try:
                number = int(value)
            except ValueError:
                number = int(base[section][key])
            w = Gtk.SpinButton.new_with_range(extra[0], extra[1], 1)
            w.set_value(min(max(number, extra[0]), extra[1]))
            w.set_width_chars(7)
            w.connect("value-changed", lambda s: changed(section, key, str(s.get_value_as_int())))
            return w
        if kind == "color":
            rgba = Gdk.RGBA()
            if not rgba.parse(value):
                rgba.parse(base[section][key])
            w = Gtk.ColorButton(rgba=rgba, use_alpha=False, title=key)

            def picked(button):
                c = button.get_rgba()
                changed(section, key, "#%02X%02X%02X" % (round(c.red * 255), round(c.green * 255), round(c.blue * 255)))
            w.connect("color-set", picked)
            return w
        if kind == "chooser":
            return chooser(section, key, extra)
        w = Gtk.Entry(text=value, width_chars=28)
        w.connect("changed", lambda e: changed(section, key, e.get_text().strip()))
        return w

    def caption(label, doc):
        """The row's name with its explanation under it."""
        text = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2, hexpand=True)
        text.pack_start(Gtk.Label(label=label, xalign=0), False, False, 0)
        if doc:
            small = Gtk.Label(xalign=0, wrap=True, max_width_chars=52)
            small.set_markup(f"<small>{GLib.markup_escape_text(doc)}</small>")
            small.get_style_context().add_class("dim-label")
            text.pack_start(small, False, False, 0)
        return text

    def framed_list(page_box, heading):
        if heading:  # under a tab the tab is the heading
            title = Gtk.Label(xalign=0, margin_top=8)
            title.set_markup(f"<b>{GLib.markup_escape_text(heading)}</b>")
            page_box.pack_start(title, False, False, 0)
        frame = Gtk.Frame()
        listbox = Gtk.ListBox(selection_mode=Gtk.SelectionMode.NONE)
        frame.add(listbox)
        page_box.pack_start(frame, False, False, 0)
        return listbox

    def scrolled(child):
        scroll = Gtk.ScrolledWindow(hscrollbar_policy=Gtk.PolicyType.NEVER)
        scroll.add(child)
        return scroll

    def tabbed(tabs):
        """One tab for each group of a page, so a page is as tall as its longest group and not as
        all of them together. A page of one group needs no tab."""
        if len(tabs) == 1:
            return scrolled(tabs[0][1])
        book = Gtk.Notebook(border_width=10, scrollable=True)
        for heading, child in tabs:
            book.append_page(scrolled(child), Gtk.Label(label=heading))
        return book

    def settings_page(groups):
        tabs = []
        for heading, group in groups:
            page_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=6, border_width=14)
            listbox = framed_list(page_box, heading if len(groups) == 1 else None)
            for section, key, label, doc, kind, extra in group:
                row = Gtk.Box(spacing=16, border_width=10)
                row.pack_start(caption(label, doc), True, True, 0)
                w = widget(section, key, kind, extra)
                w.set_valign(Gtk.Align.CENTER)
                row.pack_end(w, False, False, 0)
                listbox.add(row)
            tabs.append((heading, page_box))
        return tabbed(tabs)

    def devices_page():
        """Every device found now, with a switch. A device that comes later is shown by itself."""
        whole = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
        intro = Gtk.Label(xalign=0, wrap=True, margin=14, margin_bottom=0)
        intro.set_text("Every device is found and shown by itself: a disk that is plugged in appears, a network "
                       "that loses its link leaves. Switch off the ones you never want to see.")
        whole.pack_start(intro, False, False, 0)
        tabs = []
        found = devices()
        hidden = hidden_list(settings["devices"]["hidden"])
        known = [ident for ident, _name in found]

        def toggled(switch, _param, ident):
            now = [d for d in hidden_list(settings["devices"]["hidden"]) if d != ident]
            if not switch.get_active():
                now.append(ident)
            changed("devices", "hidden", ";".join(now))

        for tab, kinds in DEVICE_TABS:
            page_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=6, border_width=14)
            for kind in kinds:
                mine = [(ident, name) for ident, name in found if ident.split(":")[0] == kind]
                mine += [(ident, "not connected now") for ident in hidden if ident.split(":")[0] == kind and ident not in known]
                if not mine:
                    continue
                listbox = framed_list(page_box, KIND_TITLES[kind])
                for ident, name in mine:
                    row = Gtk.Box(spacing=16, border_width=10)
                    row.pack_start(caption(name, ident), True, True, 0)
                    w = Gtk.Switch(active=ident not in hidden, valign=Gtk.Align.CENTER)
                    w.connect("notify::active", toggled, ident)
                    row.pack_end(w, False, False, 0)
                    listbox.add(row)
            if page_box.get_children():
                tabs.append((tab, page_box))
        if tabs:
            whole.pack_start(tabbed(tabs), True, True, 0)
        return whole

    def about_page():
        about = Gtk.Grid(column_spacing=16, row_spacing=8, border_width=18)
        title = Gtk.Label(xalign=0)
        title.set_markup(f"<span size='x-large' weight='bold'>MyStats {GLib.markup_escape_text(__version__)}</span>")
        about.attach(title, 0, 0, 2, 1)
        what = Gtk.Label(label=(__doc__ or "").strip().split("\n\n")[0].replace("\n", " "), xalign=0)
        what.set_line_wrap(True)
        about.attach(what, 0, 1, 2, 1)
        for r, (label, value) in enumerate(about_rows(), start=2):
            about.attach(Gtk.Label(label=label, xalign=0), 0, r, 1, 1)
            v = Gtk.Label(label=value, xalign=0, selectable=True)
            v.set_line_wrap(True)
            about.attach(v, 1, r, 1, 1)
        return about

    stack = Gtk.Stack(hexpand=True, vexpand=True)

    def fill():
        for ident, title, groups in PAGES:
            child = settings_page(groups) if groups else devices_page() if ident == "devices" else about_page()
            stack.add_titled(child, ident, title)

    fill()
    sidebar = Gtk.StackSidebar(stack=stack)
    sidebar.set_size_request(180, -1)
    body = Gtk.Box(spacing=0)
    body.pack_start(sidebar, False, False, 0)
    body.pack_start(Gtk.Separator(orientation=Gtk.Orientation.VERTICAL), False, False, 0)
    body.pack_start(stack, True, True, 0)
    outer = Gtk.Frame()
    outer.add(body)
    box.pack_start(outer, True, True, 0)
    box.pack_start(note, False, False, 0)

    def restore_defaults(_button):
        """Every setting back at its default, saved at once. Hidden devices are shown again."""
        visible = stack.get_visible_child_name()
        for section, keys in base.items():
            settings[section] = dict(keys)
        for child in stack.get_children():
            stack.remove(child)
        fill()
        stack.show_all()
        stack.set_visible_child_name(visible)
        write()
        note.set_text("Every setting is back at its default.")

    buttons = Gtk.Box(spacing=8)
    box.pack_start(buttons, False, False, 0)
    for label, icon, handler, end in (("Defaults", "edit-undo", restore_defaults, False),
                                      ("Close", "window-close", lambda _b: win.close(), True)):
        b = Gtk.Button(label=label, image=Gtk.Image.new_from_icon_name(icon, Gtk.IconSize.BUTTON), always_show_image=True)
        b.connect("clicked", handler)
        (buttons.pack_end if end else buttons.pack_start)(b, False, False, 0)

    def closing(*_args):
        if pending["source"]:
            GLib.source_remove(pending["source"])
            write()
        Gtk.main_quit()

    win.connect("destroy", closing)
    win.show_all()
    if len(sys.argv) > 1 and sys.argv[1] in PAGE_NAMES:
        stack.set_visible_child_name(sys.argv[1])
    Gtk.main()
    return 0


if __name__ == "__main__":
    if "--version" in sys.argv:
        print(__version__)
        sys.exit(0)
    sys.exit(main())
