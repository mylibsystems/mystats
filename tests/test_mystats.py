"""MyStats against a made-up computer (tests/fixture.py). Nothing here reads this computer's
/proc or /sys, opens a window or touches the settings file of the user."""

import os
import struct
import subprocess
import sys
import tempfile
import unittest

from tests import fixture

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
CLI = os.path.join(REPO, "build", "mystats")
os.environ["MYSTATS_CLI"] = CLI
sys.path.insert(0, os.path.join(REPO, "settings"))
import mystats_settings as ui  # noqa: E402

MB = 1024 * 1024


class Machine(unittest.TestCase):
    """Two samples of the made-up computer, two seconds apart."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.first = os.path.join(self.tmp.name, "first")
        self.second = os.path.join(self.tmp.name, "second")
        self.settings = os.path.join(self.tmp.name, "settings.ini")

    def machine(self, first=None, second=None):
        fixture.build(self.first, **(first or {}))
        fixture.build(self.second, later=True, **(second if second is not None else first or {}))

    def run_cli(self, *args, check=True, swap=False):
        first, second = (self.second, self.first) if swap else (self.first, self.second)  # swap: time runs back
        return subprocess.run([CLI, "--settings", self.settings, "--root", first, "--root2", second,
                               "--dt", "2", "--wait", "0", *args], capture_output=True, text=True, check=check)

    def dump(self, *args, swap=False):
        out = {}
        for line in self.run_cli(*args, "--dump", swap=swap).stdout.splitlines():
            key, _, value = line.partition("=")
            out[key] = value
        return out

    def set(self, **sections):
        settings = ui.load(self.settings)
        for section, keys in sections.items():
            settings[section].update(keys)
        ui.save(settings, self.settings)


class CollectTest(Machine):
    def test_the_processor(self):
        self.machine()
        d = self.dump()
        self.assertEqual(d["cpu.model"], "Intel Core i5-0000U")
        self.assertEqual(d["cpu.cores"], "2")
        # core 0: 100 of 200 ticks busy; core 1: idle; together 100 of 400
        self.assertEqual((d["cpu.core0"], d["cpu.core1"], d["cpu.total"]), ("50.0", "0.0", "25.0"))
        self.assertEqual((d["cpu.user"], d["cpu.sys"]), ("20.0", "5.0"))
        self.assertEqual((d["cpu.mhz"], d["cpu.mhz_max"]), ("2000", "3000"))
        self.assertEqual(d["cpu.load"], "1.50 1.00 0.50")
        self.assertEqual(d["cpu.temp"], "61.0")

    def test_the_technical_details_of_the_processor_the_memory_and_the_graphics(self):
        self.machine()
        d = self.dump()
        self.assertEqual((d["cpu.tech.PROCESSOR.Cores"], d["cpu.tech.PROCESSOR.Threads"]), ("1", "2"))
        self.assertEqual((d["cpu.tech.PROCESSOR.Slowest"], d["cpu.tech.PROCESSOR.Fastest"]), ("0.80 GHz", "3.00 GHz"))
        self.assertEqual((d["cpu.tech.PROCESSOR.Turbo"], d["cpu.tech.PROCESSOR.Governor"]), ("On", "schedutil"))
        self.assertNotIn("cpu.tech.PROCESSOR.Two threads a core", d)  # told only when switched off
        self.assertEqual([d[f"cpu.tech.PROCESSOR.L{n} cache"] for n in (1, 2, 3)], ["32K", "256K", "8M"])
        self.assertEqual((d["cpu.tech.PROCESSOR.Virtualization"], d["cpu.tech.PROCESSOR.Instructions"]), ("VT-x", "AVX, SSE4.2, AES"))
        self.assertEqual((d["cpu.tech.PROCESSOR.Family"], d["cpu.tech.PROCESSOR.Microcode"]), ("6-58-9", "0x21"))
        # what is patched is counted; only a weakness left open has a row, with the kernel's reason
        self.assertEqual((d["cpu.tech.SECURITY PATCHES.Patching"], d["cpu.tech.SECURITY PATCHES.Patched"]), ("On", "2"))
        self.assertEqual(d["cpu.tech.SECURITY PATCHES.SRBDS"], "Open: No microcode")
        self.assertNotIn("cpu.tech.SECURITY PATCHES.Meltdown", d)
        self.assertNotIn("cpu.tech.SECURITY PATCHES.Retbleed", d)
        # the modules: an empty slot is counted, not listed
        self.assertEqual(d["memory.tech.MODULES.Slots"], "1 of 2 used, up to 16 GB")
        self.assertEqual(d["memory.tech.MODULES.Slot A"], "8 GB DDR3-1600 SODIMM")
        self.assertEqual(d["memory.tech.MODULES.   made by"], "Fakesung FK-8G")
        self.assertNotIn("memory.tech.MODULES.Slot B", d)
        self.assertEqual((d["memory.tech.SYSTEM.Swap swap.img"], d["memory.tech.SYSTEM.Swappiness"]), ("488 MB / 1.9 GB", "60"))
        self.assertEqual((d["gpu.card0.tech.HARDWARE.Role"], d["gpu.card0.tech.HARDWARE.Power state"]), ("Main card", "D0, running"))
        self.assertEqual(d["gpu.card0.tech.HARDWARE.PCIe link"], "5.0 GT/s ×16")
        # a screen, from what the screen itself tells: its picture and how often it is drawn, its size, its light
        self.assertEqual(d["gpu.card0.tech.DISPLAY LVDS-1.Picture"], "1366 × 768, 60 Hz")
        self.assertEqual(d["gpu.card0.tech.DISPLAY LVDS-1.Name"], "Chi Mei panel")
        self.assertEqual(d["gpu.card0.tech.DISPLAY LVDS-1.Size"], "15.5″, 34 × 19 cm")
        self.assertEqual(d["gpu.card0.tech.DISPLAY LVDS-1.Brightness"], "30 %")
        self.assertEqual(d["gpu.card0.tech.DISPLAY LVDS-1.Density"], "101 ppi")
        self.assertNotIn("gpu.card0.tech.DISPLAY LVDS-1.Made", d)  # the year it was made helps nobody: the room is the processes'
        self.assertEqual(d["gpu.card0.tech.DISPLAY LVDS-1.Signal"], "Digital, 6-bit colour")
        self.assertNotIn("gpu.card0.tech.DISPLAY HDMI-A-1.Picture", d)
        # a disk: how fast it spins and talks, its firmware, and the USB box it sits in by the box's own name
        self.assertEqual((d["disk.sdb.tech.HARDWARE.Spins"], d["disk.sdb.tech.HARDWARE.SATA"]), ("7200 rpm", "3 Gb/s"))
        self.assertEqual((d["disk.sdb.tech.HARDWARE.Firmware"], d["disk.sdb.tech.HARDWARE.Table"]), ("02.01A02", "GPT"))
        # a disk on a port of the computer: the speed the kernel settled with it, not the disk's own shorter list
        self.assertEqual(d["disk.sda.tech.HARDWARE.SATA"], "6 Gb/s")
        # what a disk tells of its health and wear: life left, written in its life, times switched on
        self.assertEqual(d["disk.sda.smart"], "2 bad=0 hours=30 life=97 written=765510000000 cycles=8")
        self.assertEqual(d["disk.sdb.smart"], "3 bad=2 hours=52665 life=-1 written=0 cycles=0")
        self.assertEqual((d["disk.sdb.tech.HARDWARE.Sector"], d["disk.sdb.tech.HARDWARE.Serial"]), ("512 / 4096", "FK-123"))
        self.assertEqual(d["disk.sdb.tech.HARDWARE.USB box"], "BOXCO FAKE STICK (uas)")
        self.assertEqual(d["network.eth0.tech.HARDWARE.MTU"], "1500")
        self.assertFalse([k for k in d if k.startswith("network.tun0.tech")])  # a VPN has no hardware
        self.assertEqual((d["bluetooth.hci0.tech.HARDWARE.Bus"], d["bluetooth.hci0.tech.HARDWARE.Number"]), ("USB", "8087:07da"))
        self.tmp.cleanup()
        self.setUp()
        self.machine(first={"patches_off": True}, second={"patches_off": True})
        self.assertEqual(self.dump()["cpu.tech.SECURITY PATCHES.Patching"], "Off")
        self.tmp.cleanup()
        self.setUp()
        # a card that sleeps is not asked for its link or its displays; the switch takes the details away
        self.machine(first={"gpu_asleep": True}, second={"gpu_asleep": True})
        d = self.dump()
        self.assertEqual(d["gpu.card0.tech.HARDWARE.Power state"], "D3cold, powered down")
        self.assertNotIn("gpu.card0.tech.HARDWARE.PCIe link", d)
        self.assertNotIn("gpu.card0.tech.DISPLAY LVDS-1.Picture", d)

    def test_the_bluetooth_devices(self):
        # each device a radio knows: what it is, what it can do, and of a connected one its audio link
        self.machine()
        d = self.dump()
        dev = {k.split(".device.")[1]: v for k, v in d.items() if k.startswith("bluetooth.hci0.device.")}
        self.assertEqual(dev["Fake Buds"], "connected|Headphones|A2DP, AVRCP, HFP|aptX HD, playing, volume 79 %|battery 80|Song · Artist|classic")
        self.assertEqual(dev["Fake Boom"], "connected|Speaker|A2DP|SBC 44.1 kHz|battery -1||classic")
        self.assertEqual(dev["Fake Band"], "connected|Watch|Heart rate, Battery||battery -1||low energy")
        self.assertEqual(dev["Fake Band.signal"], "-60")
        self.assertEqual(dev["Fake Keys"], "not connected|Keyboard|HID||battery -1||classic")
        self.assertNotIn("Somebody Else", dev)                   # neither paired nor connected
        # the connected ones first, then by name
        self.assertEqual([k for k in dev if "." not in k], ["Fake Band", "Fake Boom", "Fake Buds", "Fake Keys"])

    def test_the_sound(self):
        # the output in use first, with its volume; the microphone; the programs playing and recording
        self.machine()
        d = self.dump()
        self.assertEqual((d["sound.server"], d["sound.volume"], d["sound.muted"]), ("FakeWire 1.0", "65", "0"))
        self.assertEqual(d["sound.output.0"], "Fake Buds|65|on|in use||48 kHz, 24-bit, stereo|aptX HD")
        self.assertEqual(d["sound.output.1"], "Fake Speakers|50|on|idle|Speakers|48 kHz, 16-bit, stereo|")
        self.assertEqual(d["sound.input.0"], "Fake Microphone|16|on|idle|Internal Microphone|44.1 kHz, 16-bit, mono|")
        self.assertEqual(d["sound.playing.0"], "Fake Player|Song · Artist|80|playing")
        self.assertEqual(d["sound.playing.1"], "Browser||-1|paused")
        self.assertEqual(d["sound.recording.0"], "Fake Call||-1|playing")
        self.assertIn("sound:sound\tSound (Fake Buds)\tshown\n", self.run_cli("--devices").stdout)

    def test_the_sound_muted_and_a_computer_without_a_sound_server(self):
        self.machine(first={"sound_muted": True})
        d = self.dump()
        self.assertEqual((d["sound.muted"], d["sound.output.0"].split("|")[2]), ("1", "muted"))
        self.tmp.cleanup()
        self.setUp()
        self.machine(first={"sound_off": True})
        self.assertFalse([k for k in self.dump() if k.startswith("sound.")])
        self.assertNotIn("sound:", self.run_cli("--devices").stdout)       # no sound server, no widget

    def test_the_usb_devices(self):
        # each device: its name, what it is, its link, built in or plugged in, asleep or awake
        self.machine()
        d = self.dump()
        self.assertEqual(d["usb.1-2"], "Bluetooth 8087:07da|Bluetooth|USB 2.0, 12 Mb/s|8087:07da|0 mA|btusb|built-in|asleep")
        self.assertEqual(d["usb.1-3"], "Fake Cam|Camera|USB 2.0, 480 Mb/s|04f2:0001|500 mA|uvcvideo|built-in|asleep")
        self.assertEqual(d["usb.1-4"], "Mouser USB Receiver|Wireless receiver|USB 2.0, 12 Mb/s|046d:0001|98 mA|usbhid|plugged in|awake")
        self.assertEqual(d["usb.1-5"].split("|")[:2], ["Fakeprint FP100", "Fingerprint reader"])     # named from the list of USB parts
        self.assertEqual(d["usb.1-6.1"].split("|")[:2], ["USB Serial", "Serial adapter"])            # known by its driver
        self.assertNotIn("usb.1-6", d)                                                               # a hub is counted, not listed
        self.assertEqual((d["usb.devices"], d["usb.hubs"], d["usb.controllers"]), ("5", "1", "1"))
        self.set(usb={"hubs": "true"})
        self.assertEqual(self.dump()["usb.1-6"].split("|")[1], "Hub")

    def test_a_usb_device_that_is_plugged_in_appears(self):
        self.machine(first={}, second={"usb_stick": True})
        d = self.dump()
        self.assertEqual(d["usb.1-7"].split("|")[:3], ["FakeDisk Ultra", "Storage", "USB 3.0, 5 Gb/s"])
        self.assertEqual((d["usb.devices"], d["usb.fastest"]), ("6", "USB 3.0, 5 Gb/s"))

    def test_the_camera_and_whether_it_is_in_use(self):
        self.machine()
        self.assertEqual(self.dump()["camera.0"], "Fake Cam|Built-in|USB 2.0, 480 Mb/s|04f2:0001|uvcvideo|video0|idle")
        self.assertNotIn("camera.1", self.dump())                 # its second door is the same camera
        self.tmp.cleanup()
        self.setUp()
        self.machine(first={"camera_on": True})
        self.assertTrue(self.dump()["camera.0"].endswith("|in use"))

    def test_the_keyboards_the_pointing_devices_and_the_buttons(self):
        self.machine()
        d = self.dump()
        self.assertEqual(d["keyboard.0"], "Built-in keyboard|Keyboard|Built-in, PS/2|0001:0001|caps off")
        self.assertEqual(d["keyboard.layout"], "us,ua")
        self.assertEqual(d["keyboard.button.0"], "Lid Switch|Lid|Built-in|0000:0005|Open")
        self.assertEqual(d["keyboard.button.1"].split("|")[:2], ["Power Button", "Buttons"])
        self.assertEqual(d["pointer.0"], "Mouser M1|Mouse|USB|046d:1028|3 buttons|wheel|0 fingers||battery 20")
        self.assertEqual(d["pointer.1"], "Fake TouchPad|Touchpad|Built-in, PS/2|0002:0007|1 buttons|no wheel|3 fingers|clickpad|battery -1")
        self.assertEqual(d["pointer.2"].split("|")[:3], ["Fake Pad", "Game controller", "USB"])
        # a headphone socket, a program's keyboard and a motion sensor are no keyboards and no pointing devices
        self.assertFalse([v for k, v in d.items() if k.startswith(("keyboard.", "pointer.")) and ("Headphone" in v or "Program" in v or "Motion" in v)])
        self.tmp.cleanup()
        self.setUp()
        self.machine(first={"caps_on": True})
        self.assertTrue(self.dump()["keyboard.0"].endswith("|caps on"))

    def test_a_kind_of_device_the_computer_lacks_has_no_widget_and_one_switched_off_neither(self):
        self.machine(first={"peripherals_off": True})
        devices = self.run_cli("--devices").stdout
        for kind in ("camera", "keyboard", "pointer", "usb"):
            self.assertNotIn(kind + ":", devices)
        self.tmp.cleanup()
        self.setUp()
        self.machine()
        self.assertIn("camera:camera\tFake Cam\tshown", self.run_cli("--devices").stdout)       # found: shown without being asked
        self.set(camera={"enabled": "false"}, usb={"enabled": "false"})
        devices = self.run_cli("--devices").stdout
        self.assertNotIn("camera:", devices)
        self.assertNotIn("usb:", devices)
        self.assertIn("keyboard:keyboard\tBuilt-in keyboard\tshown", devices)
        self.assertFalse([k for k in self.dump() if k.startswith(("camera.", "usb."))])           # and nothing of it is read

    def test_what_the_graphics_card_accelerates(self):
        # the answer its drivers gave once is kept in a file; the card shows the rows as they are
        self.machine()
        d = self.dump()
        self.assertEqual((d["gpu.card0.tech.ACCELERATION.OpenGL"], d["gpu.card0.tech.ACCELERATION.OpenGL ES"]), ("4.6", "3.1"))
        self.assertEqual(d["gpu.card0.tech.ACCELERATION.Vulkan"], "not supported")
        self.assertEqual(d["gpu.card0.tech.ACCELERATION.Video decoding"], "H.264, MPEG-2, VC-1")
        self.assertEqual(d["gpu.card0.tech.ACCELERATION.Video encoding"], "not supported")
        self.assertEqual(len([k for k in d if k.startswith("gpu.card0.tech.ACCELERATION.")]), 5)   # a broken line is no row
        keys = [k for k in d if k.startswith("gpu.card0.tech.")]
        self.assertGreater(keys.index("gpu.card0.tech.ACCELERATION.OpenGL"), keys.index("gpu.card0.tech.DISPLAY LVDS-1.Picture"))
        self.tmp.cleanup()
        self.setUp()
        # a card that sleeps still tells it: the file is read, the card is not asked
        self.machine(first={"gpu_asleep": True}, second={"gpu_asleep": True})
        d = self.dump()
        self.assertEqual(d["gpu.card0.tech.ACCELERATION.OpenGL"], "4.6")
        self.assertNotIn("gpu.card0.tech.DISPLAY LVDS-1.Picture", d)
        # a card nobody has asked yet has no such rows; the switch takes them away
        os.remove(os.path.join(self.first, "cache/mystats/gpu-1002-1234.caps"))
        os.remove(os.path.join(self.second, "cache/mystats/gpu-1002-1234.caps"))
        self.assertFalse([k for k in self.dump() if ".ACCELERATION." in k])
        self.tmp.cleanup()
        self.setUp()
        self.machine()
        self.set(general={"acceleration": "false"})
        d = self.dump()
        self.assertFalse([k for k in d if ".ACCELERATION." in k])
        self.assertEqual(d["gpu.card0.tech.HARDWARE.Role"], "Main card")

    def test_the_memory(self):
        self.machine()
        d = self.dump()
        kb = 1024
        self.assertEqual(int(d["memory.total"]), 8000000 * kb)
        self.assertEqual(int(d["memory.used"]), 3000000 * kb)            # total - available
        self.assertEqual(int(d["memory.cache"]), 3400000 * kb)           # buffers + cached + reclaimable - shared
        self.assertEqual(int(d["memory.app"]), (8000000 - 1000000 - 3400000) * kb)
        self.assertEqual(int(d["memory.swap_used"]), 500000 * kb)
        self.assertEqual(d["memory.pct"], "37.5")

    def test_the_disks_and_their_rates(self):
        self.machine()
        d = self.dump()
        self.assertEqual((d["disk.sda.bus"], d["disk.sda.tag"], d["disk.sda.model"]), ("SATA", "HDD", "FAKE HDD 500"))
        self.assertEqual(d["disk.sdb.model"], "FAKE DRIVE 200")  # the drive in the USB box, not the box
        self.assertEqual((d["disk.sdb.bus"], d["disk.sdb.tag"]), ("USB", "DATA"))
        self.assertEqual(int(d["disk.sda.size"]), 1000000000 * 512)
        # 8192 sectors read and 4096 written in two seconds
        self.assertEqual((d["disk.sda.read_bps"], d["disk.sda.write_bps"]), (str(8192 * 512 // 2), str(4096 * 512 // 2)))
        self.assertEqual((d["disk.sdb.read_bps"], d["disk.sdb.write_bps"]), ("0", "0"))
        self.assertEqual(d["disk.sda.temp"], "33.0")
        self.assertEqual(d["disk.sdb.temp"], "-1.0")
        self.assertEqual(d["disk.sda.mount0"], "sda1 / ext4")
        self.assertNotIn("disk.sda.mount1", d)  # a folder of it mounted a second time is not a second volume
        self.assertEqual(d["disk.sdb.mount0"], "sdb1 /mnt/data vfat")
        self.assertFalse([k for k in d if k.startswith(("disk.loop", "disk.sr"))])

    def test_a_disk_that_is_plugged_in_appears_and_one_pulled_out_goes(self):
        self.machine(first={"usb_disk": False}, second={"usb_disk": True})
        self.assertEqual(self.dump()["disk.sdb.visible"], "1")
        self.tmp.cleanup()
        self.setUp()
        self.machine(first={"usb_disk": True}, second={"usb_disk": False})
        d = self.dump()
        self.assertIn("disk.sda.size", d)
        self.assertFalse([k for k in d if k.startswith("disk.sdb")])

    def test_the_networks(self):
        self.machine()
        d = self.dump()
        self.assertEqual((d["network.eth0.type"], d["network.eth0.up"], d["network.eth0.speed"]), ("ethernet", "1", "1000"))
        self.assertEqual((d["network.eth0.rx_bps"], d["network.eth0.tx_bps"]), (str(MB), str(MB // 2)))
        self.assertEqual(d["network.wlan0.type"], "wifi")
        # the adapter by its own name: the maker's first word, without the words for the slot and the kind of part
        self.assertEqual(d["network.eth0.model"], "Fakeware FK8111 Gigabit")
        self.assertEqual(d["network.wlan0.model"], "Fake Air 6000")
        self.assertEqual(d["network.tun0.model"], "")
        self.assertFalse([k for k in d if k.startswith("network.lo")])

    def test_a_network_without_a_link_is_not_shown_until_it_has_one(self):
        self.machine()
        d = self.dump()
        self.assertEqual((d["network.eth0.visible"], d["network.wlan0.visible"]), ("1", "0"))
        self.assertNotIn("network:wlan0\twlan0 (wifi, no link)\tshown", self.run_cli("--devices").stdout)
        self.tmp.cleanup()
        self.setUp()
        self.machine(first={"wifi_link": False}, second={"wifi_link": True})
        d = self.dump()
        self.assertEqual((d["network.wlan0.visible"], d["network.wlan0.quality"]), ("1", "50"))
        self.assertEqual(d["network.wlan0.signal_dbm"], "-75")  # read as 0 until v0.11.1: the level was never taken

    def test_a_vpn_is_no_device_of_its_own(self):
        self.machine()
        d = self.dump()
        self.assertEqual((d["network.tun0.type"], d["network.tun0.software"], d["network.tun0.visible"]), ("vpn", "1", "0"))
        self.assertEqual((d["network.eth0.software"], d["network.tun0.rx_bps"]), ("0", "1000"))
        with_vpn = self.card_height("network")
        self.set(network={"ignore": "lo;tun"})
        self.assertLess(self.card_height("network"), with_vpn)  # the card of the network in use carries the VPN's rows
        self.set(network={"ignore": "lo", "show_software": "true"})
        self.assertEqual(self.dump()["network.tun0.visible"], "1")

    def card_height(self, kind):
        png = os.path.join(self.tmp.name, "card.png")
        self.run_cli("--render-popup", kind, png)
        with open(png, "rb") as f:
            return struct.unpack(">II", f.read()[16:24])[1]

    def test_a_network_without_a_link_is_shown_when_the_settings_say_so(self):
        self.machine()
        self.set(network={"show_inactive": "true"})
        self.assertEqual(self.dump()["network.wlan0.visible"], "1")

    def test_a_graphics_card_that_is_powered_down_is_not_shown_and_not_asked(self):
        self.machine()
        d = self.dump()
        self.assertEqual((d["gpu.card0.vendor"], d["gpu.card0.name"], d["gpu.card0.busy"]), ("AMD", "Radeon Fake 9000", "42.0"))
        self.assertIn("gpu:card0\tRadeon Fake 9000\tshown", self.run_cli("--devices").stdout)
        self.tmp.cleanup()
        self.setUp()
        self.machine(first={"gpu_asleep": True})
        d = self.dump()
        self.assertEqual((d["gpu.card0.asleep"], d["gpu.card0.busy"]), ("1", "-1.0"))
        self.assertIn("gpu:card0\tRadeon Fake 9000\thidden", self.run_cli("--devices").stdout)
        self.set(gpu={"show_asleep": "true"})
        self.assertIn("gpu:card0\tRadeon Fake 9000\tshown", self.run_cli("--devices").stdout)

    def test_bluetooth_is_shown_while_its_radio_is_on(self):
        self.machine()
        d = self.dump()
        self.assertEqual((d["bluetooth.hci0.on"], d["bluetooth.hci0.links"], d["bluetooth.hci0.visible"]), ("1", "2", "1"))
        self.assertEqual((d["bluetooth.hci0.rx_bps"], d["bluetooth.hci0.tx_bps"]), ("10000", "2000"))
        self.assertEqual(d["bluetooth.hci0.model"], "Fakeware Blue Radio 4")
        self.tmp.cleanup()
        self.setUp()
        self.machine(first={"bluetooth_off": True})
        d = self.dump()
        self.assertEqual((d["bluetooth.hci0.on"], d["bluetooth.hci0.visible"]), ("0", "0"))
        self.set(bluetooth={"show_off": "true"})
        self.assertEqual(self.dump()["bluetooth.hci0.visible"], "1")

    def test_the_slow_questions_answer_the_same_from_their_own_thread(self):
        """The panel plugin asks how full the disks are and how warm the drives are in a worker
        thread, so a disk that hangs cannot stall the panel: the answers must be the same."""
        self.machine()
        inline = self.dump()
        threaded = self.dump("--background")
        self.assertEqual(threaded, inline)
        self.assertEqual((inline["disk.sda.pct"] != "-1.0", inline["disk.sda.temp"]), (True, "33.0"))

    def test_a_counter_that_steps_back_is_no_speed(self):
        """A disk or a network that comes back under the same name starts counting at zero: that
        is no transfer, and must not show as an absurd speed."""
        self.machine()
        d = self.dump(swap=True)
        for key in ("disk.sda.read_bps", "disk.sda.write_bps", "network.eth0.rx_bps", "network.eth0.tx_bps",
                    "bluetooth.hci0.rx_bps"):
            self.assertEqual(d[key], "0", key)

    def test_launch_at_login_is_a_setting_and_a_command_starts_it_by_hand(self):
        self.assertEqual(ui.defaults()["general"]["autostart"], "true")
        runtime = os.path.join(self.tmp.name, "run")
        os.makedirs(runtime)
        env = dict(os.environ, XDG_RUNTIME_DIR=runtime, XDG_SESSION_ID="7")
        subprocess.run([CLI, "--show"], check=True, env=env)
        with open(os.path.join(runtime, "mystats-started")) as f:
            self.assertEqual(f.read(), "7")

    def test_the_disks_mounted_over_the_network_are_on_the_network_card(self):
        self.machine()
        d = self.dump()
        self.assertEqual(d["share.0"], "/mnt/nas/media media NFS nas.lan answered=1 sized=1")
        self.assertEqual(d["share.1"], "/mnt/nas/My Backups My Backups SMB nas.lan answered=1 sized=1")
        # its folder is not there: the server does not answer, and nothing waits for it
        self.assertEqual(d["share.2"], "/mnt/gone gone SSH far.example answered=0 sized=0")
        with_them = self.card_height("network")
        self.set(network={"shares": "false"})
        self.assertNotIn("share.0", self.dump())
        self.assertLess(self.card_height("network"), with_them)

    def test_a_network_disk_that_hangs_reads_not_answering_alone(self):
        """A server that is gone keeps whoever asks it waiting. That may cost the one disk its
        numbers, never the other network disks, and never more than a moment."""
        import time
        self.machine()
        hung = os.path.join(self.second, "mnt/nas/media")
        for extra in ((), ("--background",)):
            started = time.monotonic()
            d = self.dump("--slow-share", hung, "30", *extra)
            self.assertLess(time.monotonic() - started, 8)
            self.assertEqual(d["share.0"], "/mnt/nas/media media NFS nas.lan answered=0 sized=0")
            self.assertEqual(d["share.1"], "/mnt/nas/My Backups My Backups SMB nas.lan answered=1 sized=1")
            self.assertNotEqual(d["disk.sda.pct"], "-1.0")  # the disks of this computer are told as ever

    def test_the_battery(self):
        self.machine()
        d = self.dump()
        self.assertEqual((d["battery.BAT0.pct"], d["battery.BAT0.status"]), ("50", "Discharging"))
        self.assertEqual((d["battery.BAT0.watts"], d["battery.BAT0.hours"]), ("10.00", "2.00"))  # 20 Wh at 10 W
        self.assertEqual((d["battery.BAT0.health"], d["battery.BAT0.wh_full"]), ("80.0", "40.00"))
        # what it holds now and held new, also in mAh (worked out at the rated 10 V), and what it tells of itself
        self.assertEqual((d["battery.BAT0.wh_design"], d["battery.BAT0.mah_full"], d["battery.BAT0.mah_design"]), ("50.00", "4000", "5000"))
        self.assertEqual((d["battery.BAT0.cycles"], d["battery.BAT0.tech"], d["battery.BAT0.serial"]), ("120", "Li-ion", "00042 2024/01/02"))
        self.assertEqual(d["battery.ac"], "0")
        self.assertEqual(d["battery.device0"], "Mouser M1 20")

    def test_the_sensors(self):
        self.machine()
        d = self.dump()
        self.assertEqual(d["sensors.main"], "80.0")              # the hottest sensor, unless the settings name another
        self.assertEqual(d["sensors.C.CPU Core 0"], "59.0")
        self.assertEqual(d["sensors.C.Thermal zone 1"], "-1.0")  # 127 °C: nothing is connected there
        self.assertEqual(d["sensors.C.Thermal zone 2"], "80.0")
        self.assertEqual(d["sensors.C.Disk sda"], "33.0")
        self.assertEqual(d["sensors.R.Fan 1 (thinkpad)"], "2400.0")

    def test_the_sensor_on_the_panel_is_a_setting(self):
        self.machine()
        self.set(sensors={"sensor": "cpu"})
        self.assertEqual(self.dump()["sensors.main"], "61.0")
        self.set(sensors={"sensor": "Disk sda"})
        self.assertEqual(self.dump()["sensors.main"], "33.0")

    def test_the_largest_process(self):
        self.machine()
        self.assertEqual(self.dump()["top.memory0"], f"worker {5000 * os.sysconf('SC_PAGESIZE')}")


class SettingsTest(Machine):
    def test_a_hidden_device_is_hidden_and_the_others_stay(self):
        self.machine()
        self.set(devices={"hidden": "disk:sdb"})
        d = self.dump()
        self.assertEqual((d["disk.sda.visible"], d["disk.sdb.visible"]), ("1", "0"))
        self.assertIn("disk:sdb\tDATA (FAKE DRIVE 200, USB)\thidden", self.run_cli("--devices").stdout)

    def test_a_kind_that_is_ignored_by_name(self):
        self.machine()
        self.set(disk={"ignore": "loop;sr;sdb"}, network={"ignore": "lo;eth"})
        d = self.dump()
        self.assertFalse([k for k in d if k.startswith(("disk.sdb", "network.eth0"))])

    def test_the_settings_file_of_the_window_is_read_by_the_plugin(self):
        self.machine()
        self.set(cpu={"enabled": "false"}, memory={"enabled": "false"}, gpu={"enabled": "false"}, disk={"enabled": "false"},
                 network={"enabled": "false"}, battery={"enabled": "false"}, sensors={"enabled": "false"},
                 bluetooth={"enabled": "false"}, sound={"enabled": "false"},
                 camera={"enabled": "false"}, keyboard={"enabled": "false"}, pointer={"enabled": "false"}, usb={"enabled": "false"})
        self.assertEqual(self.run_cli("--devices").stdout, "")
        png = os.path.join(self.tmp.name, "none.png")
        self.assertEqual(self.run_cli("--render-panel", png, check=False).returncode, 1)

    def test_a_broken_settings_file_reads_as_the_defaults(self):
        self.machine()
        with open(self.settings, "w", encoding="utf-8") as f:
            f.write("this is not a settings file\n[general\ninterval_s=banana\n")
        self.assertEqual(self.dump()["cpu.total"], "25.0")


class PictureTest(Machine):
    def size(self, *args):
        png = os.path.join(self.tmp.name, "out.png")
        self.run_cli(*args, png)
        with open(png, "rb") as f:
            data = f.read()
        self.assertEqual(data[:8], b"\x89PNG\r\n\x1a\n")
        return struct.unpack(">II", data[16:24])

    def test_the_panel_strip_and_every_popup_are_painted(self):
        self.machine()
        width, height = self.size("--render-panel")
        self.assertEqual(height, 24 + 8)
        self.assertGreater(width, 200)
        for kind in ("cpu", "gpu", "memory", "disk", "network", "bluetooth", "sound", "usb", "keyboard", "pointer", "camera", "battery", "sensors", "all"):
            w, h = self.size("--render-popup", kind)
            self.assertGreaterEqual(w, 300, kind)
            self.assertGreater(h, 100, kind)

    def test_the_sound_card_lists_the_programs_unless_switched_off(self):
        self.machine()
        _, with_programs = self.size("--render-popup", "sound")
        self.set(sound={"programs": "false"})
        self.assertLess(self.size("--render-popup", "sound")[1], with_programs)

    def test_a_card_is_solid_unless_the_settings_make_it_see_through(self):
        self.machine()
        self.assertEqual(ui.defaults()["popup"]["opacity_percent"], "100")
        png = os.path.join(self.tmp.name, "out.png")
        self.size("--render-popup", "cpu")
        with open(png, "rb") as f:
            solid = f.read()
        self.set(popup={"opacity_percent": "60"})
        self.size("--render-popup", "cpu")
        with open(png, "rb") as f:
            self.assertNotEqual(f.read(), solid)

    def test_the_strip_draws_itself_tighter_to_fit(self):
        self.machine()
        free, _ = self.size("--render-panel")
        last = free
        for room in (free - 40, free - 120, free // 2):
            width, _ = self.size("--max-width", str(room), "--render-panel")
            self.assertLessEqual(width, last)
            last = width
        self.assertLess(last, free * 0.75)

    def test_a_device_that_goes_takes_its_place_on_the_panel_with_it(self):
        self.machine()
        with_stick, _ = self.size("--render-panel")
        self.tmp.cleanup()
        self.setUp()
        self.machine(first={"usb_disk": True}, second={"usb_disk": False})
        self.assertLess(self.size("--render-panel")[0], with_stick)

    def test_the_cards_of_one_kind_flow_side_by_side_and_wrap(self):
        self.machine()
        one, _ = self.size("--render-popup", "sensors")  # one card
        two, _ = self.size("--render-popup", "disk")  # two disks: taller than the screen allows in one column
        self.set(popup={"card_width_px": "400"})
        wide, _ = self.size("--render-popup", "sensors")
        self.assertEqual(wide - one, 100)
        self.assertGreaterEqual(two, one)

    def test_an_unknown_kind_is_refused(self):
        self.machine()
        self.assertEqual(self.run_cli("--render-popup", "toaster", os.path.join(self.tmp.name, "x.png"), check=False).returncode, 2)


class SettingsWindowTest(unittest.TestCase):
    """The table of rows of the settings window (the window itself needs a display and is not opened)."""

    def test_every_setting_has_exactly_one_row(self):
        shown = [(section, key) for section, key, *_ in ui.rows()] + ui.UNLISTED
        every = [(section, key) for section, keys in ui.defaults().items() for key in keys]
        self.assertEqual(sorted(shown), sorted(every))

    def test_every_row_has_a_control_that_takes_its_default(self):
        defaults = ui.defaults()
        for section, key, label, _doc, kind, extra in ui.rows():
            value, where = defaults[section][key], f"{section}.{key}"
            self.assertTrue(label, where)
            if kind == "switch":
                self.assertIn(value, ("true", "false"), where)
            elif kind == "spin":
                self.assertTrue(extra[0] <= int(value) <= extra[1], where)
            elif kind == "combo":
                self.assertIn(value, extra, where)
            elif kind == "pick":
                self.assertIn(value, [v for v, _label in ui.choices(extra)], where)
            elif kind == "set":
                for name in value.split(";"):
                    self.assertIn(name, [v for v, _label in ui.choices(extra)], where)
            elif kind == "chooser":
                for name in value.split(";"):
                    self.assertIn(name, extra, where)
            elif kind == "color":
                self.assertRegex(value, r"^#[0-9A-F]{6}$", where)
            else:
                self.fail(where + ": a setting is chosen from a list, never typed into a bare text field")

    def test_the_sensor_and_the_font_are_picked_from_what_the_computer_has(self):
        class Out:
            stdout = "cpu.temp=50.0\nsensors.main=50.0\nsensors.C.CPU=50.0\nsensors.C.Disk sda=36.0\nsensors.C.Asleep=-1.0\nsensors.R.Fan=900\n"
        picks = ui.sensor_choices(run=lambda *a, **k: Out)
        self.assertEqual([v for v, _ in picks], ["cpu", "hottest", "average", "Disk sda", "Asleep"])
        self.assertEqual(picks[-1][1], "Asleep (not reading now)")                 # a device that sleeps can still be chosen
        self.assertEqual(picks[0][1], "Processor")
        self.assertEqual(ui.font_choices()[0], ("", "The system's font"))

        class Devices:
            stdout = "disk:sda\tHard disk\tshown\nnetwork:enp5s0\tEthernet\tshown\n"
        disks = ui.choices("disks", run=lambda *a, **k: Devices)
        self.assertEqual(disks[0][0], "loop")
        self.assertEqual(disks[-1], ("sda", "sda: here now"))                      # the disks of this computer are suggested too
        self.assertEqual(ui.choices("networks", run=lambda *a, **k: Devices)[-1][0], "enp5s0")

    def test_a_saved_file_is_read_back_and_unknown_keys_are_dropped(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "deep", "settings.ini")
            settings = ui.load(path)
            self.assertEqual(settings, ui.defaults())
            settings["general"]["interval_s"] = "5"
            settings["devices"]["hidden"] = "disk:sdb;network:tun0"
            ui.save(settings, path)
            with open(path, "a", encoding="utf-8") as f:
                f.write("\n[general]\nnot_a_setting=1\n[nowhere]\nx=1\n")
            again = ui.load(path)
            self.assertEqual((again["general"]["interval_s"], again["devices"]["hidden"]), ("5", "disk:sdb;network:tun0"))
            self.assertNotIn("not_a_setting", again["general"])
            self.assertNotIn("nowhere", again)
            self.assertEqual(ui.hidden_list(again["devices"]["hidden"]), ["disk:sdb", "network:tun0"])

    def test_the_pages(self):
        self.assertEqual(len(set(ui.PAGE_NAMES)), len(ui.PAGE_NAMES))
        for name in ("general", "panel", "popup", "cpu", "gpu", "memory", "disk", "network", "bluetooth", "sound", "usb", "keyboard", "pointer", "camera", "battery", "sensors", "devices", "about"):
            self.assertIn(name, ui.PAGE_NAMES)

    def test_one_version_everywhere(self):
        cli = subprocess.run([CLI, "--version"], capture_output=True, text=True, check=True).stdout.strip()
        with open(os.path.join(REPO, ".cz.toml"), encoding="utf-8") as f:
            cz = [line.split('"')[1] for line in f if line.startswith("version = ")][0]
        self.assertEqual((cli, cz), (ui.__version__, ui.__version__))
        self.assertEqual(dict(ui.about_rows())["Version"], ui.__version__)


if __name__ == "__main__":
    unittest.main()


class UsesTest(Machine):
    """The processes that use a device most, under TOP PROCESSES on its card."""

    def test_who_uses_the_graphics_card_by_its_time_on_it(self):
        self.machine()
        d = self.dump()
        # the player's two doors are one program of the card's: 0.3 s of the card in 2 s
        self.assertEqual(d["gpu.card0.top0"], f"player|15.0|{2048 * 1024}|video")
        self.assertEqual(d["gpu.card0.top1"], f"painter|5.0|{4096 * 1024}|")
        self.assertNotIn("gpu.card0.top2", d)

    def test_a_driver_that_counts_no_time_lists_who_decodes_video_first(self):
        self.machine(first={"gpu_untimed": True})
        d = self.dump()
        self.assertEqual(d["gpu.card0.top0"], f"player|-1.0|{2048 * 1024}|video")
        self.assertEqual(d["gpu.card0.top1"], f"painter|-1.0|{4096 * 1024}|")

    def test_the_helpers_of_a_program_are_one_line_under_its_name(self):
        self.machine(first={"helpers": True})
        d = self.dump()
        self.assertEqual(d["gpu.card0.top0"], f"firefox|20.0|{1536 * 1024}|video")
        self.assertEqual(d["gpu.card0.top1"], f"player|15.0|{2048 * 1024}|video")
        self.assertEqual(d["gpu.card0.top2"], f"painter|5.0|{4096 * 1024}|")
        # what each plays: the browser tells the desktop, the player's audio stream carries its title
        self.assertEqual(d["gpu.card0.top0.title"], "A Film")
        self.assertEqual(d["gpu.card0.top1.title"], "Song · Artist")
        self.assertNotIn("gpu.card0.top2.title", d)

    def test_a_card_that_sleeps_lists_nobody(self):
        self.machine(first={"gpu_asleep": True})
        self.assertNotIn("gpu.card0.top0", self.dump())

    def test_who_reads_and_writes_each_disk(self):
        self.machine()
        d = self.dump()
        # its speed now, read and written, and all it has read and written since the card opened (two seconds)
        self.assertEqual(d["disk.sdb.top0"], f"copier|{3 * MB}|{6 * MB}")
        self.assertEqual(d["disk.sda.top0"], f"indexer|{MB // 2}|{MB}")
        self.assertNotIn("disk.sda.top1", d)

    def test_a_process_with_no_file_on_a_disk_shown_counts_for_the_system_disk(self):
        self.machine(first={"usb_disk": False})
        d = self.dump()
        self.assertEqual(d["disk.sda.top0"], f"copier|{3 * MB}|{6 * MB}")
        self.assertEqual(d["disk.sda.top1"], f"indexer|{MB // 2}|{MB}")

    def test_who_uses_the_network_and_a_vpn_counts_for_the_network_in_use(self):
        self.machine()
        d = self.dump()
        # its speed now both ways, and all its connections have carried: 6500 bytes at the first reading, then 3.5 MB more
        self.assertEqual(d["network.eth0.top0"], f"fetcher|{MB + MB // 2 + MB // 4}|{6500 + 3 * MB + MB // 2}")
        self.assertNotIn("network.tun0.top0", d)

    def test_a_python_or_a_shell_goes_by_what_it_runs(self):
        self.machine(first={"scripts": True})
        self.set(battery={"idle_watts": "4"})
        d = self.dump()
        # the module and its worker are one line under the module's name; the shell that tells nothing shows its folder
        self.assertEqual(d["battery.top0"], f"mediasync|{6 * 500 / 690:.2f}")
        self.assertEqual(d["battery.top1"], f"worker|{6 * 100 / 690:.2f}")
        self.assertEqual(d["battery.top2"], f"bash · thing|{6 * 50 / 690:.2f}")

    def test_what_drains_the_battery(self):
        self.machine()
        self.set(battery={"idle_watts": "4"})
        d = self.dump()
        # 10 W drawn, 4 of them by the idle computer: 6 W shared by the processor time of the worker (100 ticks) and the player (40)
        self.assertEqual(d["battery.top0"], f"worker|{6 * 100 / 140:.2f}")
        self.assertEqual(d["battery.top1"], f"player|{6 * 40 / 140:.2f}")
        self.assertNotIn("battery.top2", d)

    def test_how_many_are_listed_is_a_setting(self):
        self.machine()
        self.set(popup={"device_processes": "1"})
        d = self.dump()
        self.assertIn("gpu.card0.top0", d)
        self.assertNotIn("gpu.card0.top1", d)
        self.set(popup={"device_processes": "0"})
        d = self.dump()
        for key in ("gpu.card0.top0", "disk.sda.top0", "network.eth0.top0", "battery.top0"):
            self.assertNotIn(key, d)

    def test_the_processes_that_play_and_record(self):
        self.machine()
        d = self.dump()
        self.assertEqual(d["sound.playing.0.process"], "player|bluetooth")
        self.assertEqual(d["sound.playing.1.process"], "browser|")
        self.assertEqual(d["sound.recording.0.process"], "fakecall|")

    def test_the_cards_with_their_processes_fit_under_the_panel(self):
        self.machine()
        for kind in ("gpu", "disk", "network", "battery", "sound", "bluetooth"):
            png = os.path.join(self.tmp.name, kind + ".png")
            self.run_cli("--render-popup", kind, png)
            with open(png, "rb") as f:
                width, height = struct.unpack(">II", f.read(24)[16:24])
            self.assertLessEqual(height, 743 + 20, kind)  # the picture has 10 px around the card
            self.assertGreater(width, 300, kind)
