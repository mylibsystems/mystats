# MyStats

Every device of the computer on the Xfce panel, live: processor, graphics, memory, disks, networks,
Bluetooth, sound, USB, keyboards, pointing devices, cameras, battery and sensors. Each device is its own small item (a number, a chart, bars, two speeds) and a
click opens a popup with its details. It is what [Stats](https://github.com/exelban/stats) is on
macOS, made for Xubuntu.

![The panel strip](docs/panel.png)

| Processor | Memory |
|---|---|
| ![Processor](docs/cpu.png) | ![Memory](docs/memory.png) |

![Disks](docs/disk.png)

## What it does

- **Finds the devices by itself.** A USB disk that is plugged in appears on the panel one update
  later with its own usage and speed; pulled out, it goes. A network without a link (Wi-Fi switched
  off, a cable pulled out) and a graphics card that is powered down leave the panel and come back
  when they are on again. Nothing is configured per device; a device can be switched off for good.
  A VPN is no device: it has no item of its own and is listed on the card of the network in use.
- **One item per device**, drawn from the widgets you pick and order per kind of device: picture,
  name, name over value, line chart, bars (one per processor thread), pie, two speeds, battery.
- **A popup for the device you click**, opened under it. It can also show every device of that
  kind, or every device at once: the cards then flow side by side and into columns when one column
  would be taller than the screen. No scroll bars.

  | Kind | On the card |
  |---|---|
  | Processor | load chart; system, user, waiting, idle; temperature; frequency; load average; uptime; every thread; busiest processes |
  | Graphics | usage chart, temperature, frequency, memory, driver (Intel i915, AMD amdgpu; others as far as the kernel tells); each connected display: its name and maker, picture and refresh rate, size in inches, density, refresh range, signal, and the brightness of the laptop's own panel; the processes that use the card most (by their time on it, or, with a driver that counts none, who decodes video on it and who holds most of its memory), with the title of the video it plays where its media player or its audio stream tells it |
  | Memory | usage chart; applications, cache, free; swap; compressed memory (zram); largest processes |
  | Disks | read and write chart and speeds, how busy, temperature, totals since start, SMART health (status, bad sectors, the life a solid-state disk has left, what was written to it in its life, hours powered on, times switched on, last self-test), every mounted volume with its space; the processes that have read and written it most since the card opened (by the total, with the speed now beside it) |
  | Networks | download and upload chart and speeds, link speed, Wi-Fi network, signal and band, IPv4, IPv6, MAC, totals; the VPN running over it; the disks mounted over the network, by server (how full each mount is); the processes that have sent and received most over it (their TCP connections; by the total, with the speed now beside it) |
  | Bluetooth | radio on or off, transfer speed with its chart and totals, the devices it knows and which are connected; of each device what it is (headphones, speaker, keyboard, mouse, gamepad, watch, phone, hearing aid and many more), what it can do (A2DP, HFP, HID, LE Audio...), its battery, signal, the audio codec in use (SBC, AAC, aptX, aptX HD, LDAC, LC3...) and what it plays; the processes that play through or record from a Bluetooth device |
  | Sound | the volume of the output in use, muted or not, what it plays through (speakers, headphones), its format and Bluetooth codec, the microphone and its level, the programs playing and recording now, the other outputs and inputs, the sound server; the processes that play and record |
  | USB | every device on the USB buses: its name, what it is (storage, camera, audio, Bluetooth, printer, phone, wireless receiver, keyboard, mouse, game controller, serial adapter, network adapter, card reader, fingerprint reader, smart card reader, hub...), its USB version and speed, the current it may draw, built in or plugged in, asleep or awake; how many devices, hubs and controllers |
  | Keyboard | each keyboard, built in or plugged in, with Caps Lock and Num Lock, the layouts, and the computer's buttons and switches (power, lid, hotkeys); the panel shows `CAPS` while Caps Lock is on |
  | Pointing devices | mice, touchpads, trackballs, pointing sticks, touchscreens, drawing tablets, game controllers: what each is, how it is connected, its buttons and wheel or its fingers, the battery of a wireless one |
  | Camera | each camera, built in or plugged in: in use or idle (the panel shows `on` while something films), its largest picture and formats, link, driver, device |
| Battery | level, state, time left, power draw, charge, health, cycles, voltage; batteries of mice, keyboards, phones; the processes that drain it most (on battery an estimate in watts, on mains each one's share of the work) |
  | Sensors | every temperature and fan the kernel offers, coloured by how hot |

- **Fits the panel.** The strip never takes more than a share of the screen (35% unless you say
  otherwise). When the devices do not fit, it draws itself tighter step by step: less space, no
  pictures, shorter names, then one widget per device.
- **Light.** One small process that the panel starts and restarts, written in C. It reads `/proc`
  and `/sys` with plain `read()` calls every 2 seconds: no command is started and no file is kept
  open. What only a popup shows (processes, addresses, frequencies) is read only
  while a popup is open. A device that sleeps is never woken to be measured.
- **A settings window** in plain GTK, one page per kind of device. A change is saved and shown on
  the panel at once.

## Install

From a release (Xubuntu, x86-64): download `mystats-<version>-linux-x86_64.tar.gz` from
[Releases](https://github.com/mylibsystems/mystats/releases), then

```bash
tar xzf mystats-*-linux-x86_64.tar.gz && cd mystats-*/
sudo ./install.sh
```

From the sources:

```bash
git clone https://github.com/mylibsystems/mystats && cd mystats
make setup      # the compiler and the build libraries (apt)
make install    # builds, installs, puts the plugin on the panel
```

The installer puts MyStats at the end of the panel; right-click it and choose **Move** to place it.
If it is not there, right-click the panel, **Panel, Add New Items**, MyStats. To update, install a
newer version the same way: the panel restarts the plugin by itself. `make uninstall` (or
`sudo ./install.sh uninstall`) removes it; the settings file stays.

The settings window needs `python3-gi` and `gir1.2-gtk-3.0`, which Xubuntu has.

## Use

- **Click a device**: its popup. Click it again, click elsewhere or press Esc: it closes.
- **The gear** in the popup, or right-click, **Properties**: the settings window.
- `mystats --dump` prints every device and its numbers; `mystats --devices` lists the devices;
  `mystats --render-panel FILE.png` and `mystats --render-popup KIND FILE.png` paint what the panel
  would show into a picture. `mystats --help` has the rest.

## Settings

`~/.config/mystats/settings.ini`, written by the settings window and read again by the plugin
whenever it changes. `mystats --defaults` prints every key with its default.

| Section | Keys |
|---|---|
| `general` | `autostart` (Launch at login, true; false keeps it off the panel after a login until `mystats --show` or MyStats in the applications menu starts it), `interval_s` (2), `history` (points in a chart, 60), `details` (true: a card ends with the technical details of its device), `details_every_s`, `peripherals_every_s` (3: how often cameras, keyboards, pointing devices and USB devices are looked for) (10, read only while their popup is open), `acceleration` (true: the graphics card's card tells the OpenGL and Vulkan versions and the video it decodes and encodes; its drivers are asked once through `glxinfo`, `vulkaninfo` and `vainfo`, those that are installed, and the answer is kept in `~/.cache/mystats/` until the kernel or the drivers change), `theme` (auto, dark, light), `popup` (device, kind, combined), `order` (the kinds from left to right), `font`, `byte_base` (1024, 1000) |
| `panel` | `max_width_percent` (35), `spacing_px`, `chart_width_px`, `bar_width_px`, `label_size_percent`, `value_size_percent` |
| `popup` | `card_width_px` (300), `chart_height_px`, `top_processes` (5), `device_processes` (3: the processes that use a device most, on the cards of the graphics, disks, networks, sound, Bluetooth and battery; fewer where a card would not fit under the panel; a helper process goes by its program, so a browser is one line, and on every card a python, a shell, node, perl, ruby or java goes by what it runs (`python -m mediasync` is mediasync, its workers too; one that tells nothing shows its folder); 0 lists none), `opacity_percent` (100: a card is solid; lower lets the windows behind show through) |
| `cpu`, `gpu`, `memory`, `disk`, `network`, `bluetooth`, `sound`, `usb`, `keyboard`, `pointer`, `camera`, `battery`, `sensors` | `enabled`, `widgets` (in the order drawn: `icon`, `label`, `mini`, `line_chart`, `bar_chart`, `pie_chart`, `speed`, `battery`) |
| `gpu` | `show_asleep` (false: a powered-down card is not shown) |
| `disk` | `ignore` (name prefixes never shown), `mounts_every_s`, `temperature_every_s`, `smart` (true), `smart_every_s`, `life_warn_percent` (20) and `life_crit_percent` (5): a solid-state disk with that much life left or less is coloured |
| `network` | `show_inactive` (false: no link, not shown), `show_software` (false: a VPN is not an item of its own), `ignore`, `unit` (bytes, bits), `shares` (true: the disks mounted over the network, NFS, Samba, sshfs, are listed on the network's card), `shares_every_s` (60) |
| `bluetooth` | `show_off` (false: a radio that is switched off is not shown) |
| `sound` | `programs` (true: the popup lists the programs playing and recording now) |
| `battery` | `idle_watts` (10: what the computer draws with nothing running; on battery the draw above it is shared among the busiest processes by the processor time each takes) |
| `usb` | `hubs` (false: the hubs are counted, not listed) |
| `keyboard` | `buttons` (true: the popup lists the computer's buttons and switches) |
| `battery` | `show_percent`, `every_s` |
| `sensors` | `sensor` (the one on the panel: `hottest` by default, `cpu`, `average`, or a sensor's name; the settings window lists them), `every_s`, `rescan_s` |
| `devices` | `hidden` (devices switched off for good, like `disk:sdb;network:tun0`) |
| `thresholds` | `load_warn`, `load_critical`, `temp_warn`, `temp_critical`, `battery_low` |
| `colors` | `accent`, `second`, `ok`, `warn`, `critical` |

## How it is built

| Part | File | What |
|---|---|---|
| Model | `src/model.h` | every device and its history; knows nothing of GTK |
| Collector | `src/collect.c` | fills the model from `/proc` and `/sys` |
| Slow lane | `src/slow.c` | what waits for a device or another program, in one worker thread so the panel never stalls: how full the file systems are, the drives' temperatures, SMART (from UDisks2 over D-Bus), the Bluetooth devices (from BlueZ over D-Bus) |
| Sound | `src/sound.c` | the sound system, from PipeWire (through its PulseAudio door) or PulseAudio: asked once, then the server tells by itself when a volume, a device or a stream changes, on a thread of its own; nothing is polled. A test reads the answers from `sound.ini` under its made-up root |
| Settings | `src/config.c` | the one list of settings and defaults; reads the ini file |
| Drawing | `src/draw.c` | the panel strip and the popup cards, cairo and pango only |
| Plugin | `src/plugin.c` | the Xfce panel plugin: one strip, one timer, one popup window |
| Command | `src/cli.c` | `mystats`: the same model and drawing as text and PNG files |
| Settings window | `settings/mystats_settings.py` | GTK 3, a process of its own, gone when closed |

The plugin runs in the panel's wrapper process (`X-XFCE-Internal=FALSE`), so a fault in it cannot
take the panel down, and the panel restarts it.

Where the numbers come from: `/proc/stat`, `/proc/meminfo`, `/proc/net/dev`, `/proc/self/mountinfo`
with `statvfs`, `/sys/block/*/stat`, `/sys/class/net/*`, `/sys/class/power_supply/*/uevent`,
`/sys/class/hwmon/*`, `/sys/class/drm/card*`. SMART comes from UDisks2, which reads the disks on its
own schedule and answers any user: no password, and no disk is woken by the question. An Intel graphics card does not say how busy it is;
its usage is the share of time it was not in its sleep state (RC6). Wi-Fi name, band and rate come
from the wireless extensions, which newer Wi-Fi 7 drivers no longer offer: those rows are then left
out.

## Develop

```bash
make build      # build/libmystats.so and build/mystats
make test       # the suite: a made-up /proc and /sys in a temp folder, never this computer's
make lint
make preview    # paint the strip and every popup into ~/.cache/mystats/preview
make install    # install what was built; the panel restarts the plugin
```

A new setting is one line in `CONFIG_DEFAULTS` (`src/config.c`), one field read in `config_load`
and one row in `PAGES` (`settings/mystats_settings.py`); a test fails when the row is missing.

## Release

Conventional Commits; `make release MSG="feat: ..."` commits and pushes to `main`. The GitHub
workflow builds, lints and tests, bumps the version from the commits (commitizen), tags it, builds
the bundle (the sources plus the built plugin), unpacks and checks it, and publishes a GitHub
Release that carries it.

## License

MIT
