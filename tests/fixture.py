"""A made-up computer: the /proc and /sys files MyStats reads, written into a temp folder.

Two samples of it (``build(folder)`` and ``build(folder, later=True)``) are two seconds apart:
the counters of the second one have moved by known amounts, so every rate has one right answer.
"""

import os

MB = 1024 * 1024


def write(root, path, text):
    full = os.path.join(root, path.lstrip("/"))
    os.makedirs(os.path.dirname(full), exist_ok=True)
    with open(full, "w", encoding="utf-8") as f:
        f.write(text if text.endswith("\n") else text + "\n")


def link(root, path, target):
    full = os.path.join(root, path.lstrip("/"))
    os.makedirs(os.path.dirname(full), exist_ok=True)
    os.symlink(target, full)


def usb_device(root, port, number, cls, speed="480", version=" 2.00", faces=(), driver=None, **texts):
    """One device on the made-up USB bus; faces: (class, subclass, protocol) of each interface."""
    base = f"/sys/devices/usb1/{port}" if port != "usb1" else "/sys/devices/usb1"
    vendor, product = number.split(":")
    for name, text in {"idVendor": vendor, "idProduct": product, "bDeviceClass": cls, "speed": speed, "version": version,
                       "bNumInterfaces": str(max(len(faces), 1)), "bConfigurationValue": "1", "power/runtime_status": "suspended",
                       "power/control": "auto", **texts}.items():
        write(root, f"{base}/{name.replace('__', '/')}", text)
    for i, (c, s, p) in enumerate(faces):
        face = f"{base}/{port}:1.{i}"
        write(root, face + "/bInterfaceClass", c)
        write(root, face + "/bInterfaceSubClass", s)
        write(root, face + "/bInterfaceProtocol", p)
        if driver and not os.path.lexists(os.path.join(root, face.lstrip("/"), "driver")):
            link(root, face + "/driver", "../../../../bus/usb/drivers/" + driver)
    link(root, f"/sys/bus/usb/devices/{port}", "../../../devices/usb1" + ("" if port == "usb1" else "/" + port))


INPUT = """I: Bus={bus} Vendor={vendor} Product={product} Version=0001
N: Name="{name}"
P: Phys={phys}
S: Sysfs=/devices/made/up/input/input{n}
H: Handlers=event{n}
{bits}

"""


def peripherals(root, camera_on, caps_on, usb_stick):
    """The devices plugged into the made-up computer and built into it: USB, a camera, keyboards, pointing devices."""
    usb_device(root, "usb1", "1d6b:0002", "09", product="Fake Host Controller")
    usb_device(root, "1-2", "8087:07da", "e0", speed="12", faces=[("e0", "01", "01")], driver="btusb", removable="fixed")
    usb_device(root, "1-3", "04f2:0001", "ef", faces=[("0e", "01", "00"), ("0e", "02", "00")], driver="uvcvideo", removable="fixed",
               product="Fake Cam [Fixed]", manufacturer="Fakecam Inc.", bMaxPower="500mA",
               power__runtime_status="active" if camera_on else "suspended")
    usb_device(root, "1-4", "046d:0001", "00", speed="12", faces=[("03", "01", "01"), ("03", "01", "02")], driver="usbhid",
               product="USB Receiver", manufacturer="Mouser", bMaxPower="98mA", removable="removable", power__runtime_status="active")
    usb_device(root, "1-5", "138a:0001", "ff", speed="12", version=" 1.10", faces=[("ff", "00", "00")], removable="fixed")
    usb_device(root, "1-6", "05e3:0608", "09", faces=[("09", "00", "00")], driver="hub", product="USB2.0 Hub")
    usb_device(root, "1-6.1", "1a86:7523", "ff", speed="12", version=" 1.10", faces=[("ff", "01", "02")], driver="ch341", product="USB Serial")
    if usb_stick:
        usb_device(root, "1-7", "0781:5581", "00", speed="5000", version=" 3.00", faces=[("08", "06", "50")], driver="usb-storage",
                   product="Ultra", manufacturer="FakeDisk", bMaxPower="224mA")
    write(root, "/usr/share/misc/usb.ids", "# made up\n138a  Fakeprint Sensors, Inc.\n\t0001  FP100\n")
    # the camera: two doors of one device, the second for its metadata
    for n in (0, 1):
        write(root, f"/sys/class/video4linux/video{n}/name", "Fake Cam [Fixed]: Fake Cam")
        write(root, f"/sys/class/video4linux/video{n}/index", str(n))
        link(root, f"/sys/class/video4linux/video{n}/device", "../../../devices/usb1/1-3/1-3:1.0")
    # the input devices, as the kernel lists them
    devices = [
        ("0019", "0000", "0005", "Lid Switch", "PNP0C0D/button/input0", 1, "B: PROP=0\nB: EV=21\nB: SW=1"),
        ("0019", "0000", "0001", "Power Button", "LNXPWRBN/button/input0", 2, "B: PROP=0\nB: EV=3\nB: KEY=8000 10000000000000 0"),
        ("0011", "0001", "0001", "AT Translated Set 2 keyboard", "isa0060/serio0/input0", 3,
         "B: PROP=0\nB: EV=120013\nB: KEY=402000000 3803078f800d001 feffffdfffefffff fffffffffffffffe"),
        ("0003", "046d", "1028", "Mouser M1", "usb-0000:00:1a.0-1.4/input2:1", 4, "B: PROP=0\nB: EV=17\nB: KEY=70000 0 0 0 0\nB: REL=903"),
        ("0011", "0002", "0007", "SynPS/2 Fake TouchPad", "isa0060/serio4/input0", 5,
         "B: PROP=5\nB: EV=b\nB: KEY=6420 10000 0 0 0 0\nB: ABS=260800011000003"),
        ("0003", "045e", "028e", "Fake Pad", "usb-0000:00:1a.0-1.9/input0", 6, "B: PROP=0\nB: EV=b\nB: KEY=7cdb000000000000 0 0 0 0\nB: ABS=3003f"),
        ("0000", "0000", "0000", "Fake Card Headphone", "ALSA", 7, "B: PROP=0\nB: EV=21\nB: SW=4"),
        ("0006", "0000", "0000", "A Program's Keyboard", "", 8, "B: PROP=0\nB: EV=3\nB: KEY=fffffffffffffffe"),
        ("0019", "0000", "0000", "Fake Motion Sensor", "lis3/input0", 9, "B: PROP=0\nB: EV=9\nB: ABS=7"),
    ]
    write(root, "/proc/bus/input/devices", "".join(INPUT.format(bus=b, vendor=v, product=p, name=name, phys=phys, n=n, bits=bits)
                                                 for b, v, p, name, phys, n, bits in devices))
    write(root, "/sys/class/leds/input3::capslock/brightness", "1" if caps_on else "0")
    write(root, "/sys/class/leds/input3::numlock/brightness", "1")
    write(root, "/proc/acpi/button/lid/LID/state", "state:      open")
    write(root, "/etc/default/keyboard", 'XKBMODEL="pc105"\nXKBLAYOUT="us,ua"\n')


def build(root, later=False, usb_disk=True, wifi_link=False, gpu_asleep=False, bluetooth_off=False, patches_off=False, sound_off=False, sound_muted=False,
          peripherals_off=False, camera_on=False, caps_on=False, usb_stick=False, gpu_untimed=False, helpers=False, scripts=False):
    # what the Bluetooth service tells of the radio and its devices
    write(root, "/bluez.ini", '[hci0]\nname=fake-laptop\naddress=AA:BB:CC:00:00:01\nversion=6\npairable=true\n\n[buds]\nadapter=hci0\nname=Fake Buds\naddress=11:22:33:44:55:66\nclass=0x240418\nicon=audio-headphones\nconnected=true\npaired=true\ntrusted=true\nbattery=80\nuuids=0000110b-0000-1000-8000-00805f9b34fb;0000110e-0000-1000-8000-00805f9b34fb;0000111e-0000-1000-8000-00805f9b34fb;00001200-0000-1000-8000-00805f9b34fb\ncodec=255\nconfiguration=d70000002400\nstate=active\nvolume=100\ntrack=Song · Artist\n\n[keys]\nadapter=hci0\nname=Fake Keys\naddress=11:22:33:44:55:77\nclass=0x000540\npaired=true\nuuids=00001124-0000-1000-8000-00805f9b34fb\n\n[band]\nadapter=hci0\nname=Fake Band\naddress=11:22:33:44:55:88\nappearance=0x00C1\nlow_energy=true\nconnected=true\npaired=true\nsignal=-60\nuuids=0000180d-0000-1000-8000-00805f9b34fb;0000180f-0000-1000-8000-00805f9b34fb;6e400001-b5a3-f393-e0a9-e50e24dcca9e\n\n[boom]\nadapter=hci0\nname=Fake Boom\naddress=11:22:33:44:55:99\nclass=0x240414\nconnected=true\npaired=true\nuuids=0000110b-0000-1000-8000-00805f9b34fb\ncodec=0\nconfiguration=21150235\nstate=idle\n\n[stranger]\nadapter=hci0\nname=Somebody Else\naddress=11:22:33:44:55:AA\nclass=0x5a020c\n')
    # what the card accelerates, as the helper keeps it
    write(root, "/cache/mystats/gpu-1002-1234.caps", "# 1|test|0\nOpenGL=4.6\nOpenGL ES=3.1\nVulkan=not supported\n"
          "Video decoding=H.264, MPEG-2, VC-1\nVideo encoding=not supported\nbroken line\n=no label\n")
    step = 1 if later else 0
    # two cores; between the samples: core 0 half busy, core 1 idle
    #                 user nice system idle iowait irq softirq steal
    cpu0 = (1000 + 80 * step, 0, 500 + 20 * step, 8000 + 100 * step, 100, 0, 0, 0)
    cpu1 = (1000, 0, 500, 8000 + 200 * step, 100, 0, 0, 0)
    total = tuple(a + b for a, b in zip(cpu0, cpu1))
    write(root, "/proc/stat", "\n".join(f"{name} " + " ".join(map(str, v))
                                         for name, v in (("cpu ", total), ("cpu0", cpu0), ("cpu1", cpu1))) + "\nintr 1 2 3\n")
    write(root, "/proc/loadavg", "1.50 1.00 0.50 2/300 4242")
    write(root, "/proc/uptime", "90000.00 100000.00")
    write(root, "/proc/cpuinfo", "processor\t: 0\ncpu family\t: 6\nmodel\t\t: 58\n"
                                 "model name\t: Intel(R) Core(TM) i5-0000U CPU @ 2.00GHz\nstepping\t: 9\nmicrocode\t: 0x21\n"
                                 "cpu cores\t: 1\nflags\t\t: fpu vmx sse4_2 aes avx\n"
                                 "address sizes\t: 36 bits physical, 48 bits virtual\n\nprocessor\t: 1\n")
    # the technical details: speed range, caches, the weaknesses of the processor and their patches
    write(root, "/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_min_freq", "800000")
    write(root, "/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", "schedutil")
    write(root, "/sys/devices/system/cpu/intel_pstate/no_turbo", "0")
    write(root, "/sys/devices/system/cpu/smt/control", "on")
    write(root, "/sys/devices/system/cpu/smt/active", "1")
    for index, (level, kind, size) in enumerate(((1, "Data", "32K"), (1, "Instruction", "32K"), (2, "Unified", "256K"), (3, "Unified", "8192K"))):
        for name, value in (("level", level), ("type", kind), ("size", size)):
            write(root, f"/sys/devices/system/cpu/cpu0/cache/index{index}/{name}", str(value))
    for name, state in (("meltdown", "Mitigation: PTI"), ("srbds", "Vulnerable: No microcode"), ("retbleed", "Not affected"),
                        ("itlb_multihit", "KVM: Mitigation: Split huge pages")):
        write(root, f"/sys/devices/system/cpu/vulnerabilities/{name}", state)
    write(root, "/proc/cmdline", "BOOT_IMAGE=/boot/vmlinuz ro quiet" + (" mitigations=off" if patches_off else ""))
    # the memory modules as udev read them from the board, and the swap places
    write(root, "/run/udev/data/+dmi:id", "\n".join([
        "E:MEMORY_ARRAY_MAX_CAPACITY=17179869184", "E:MEMORY_ARRAY_NUM_DEVICES=2", "E:MEMORY_DEVICE_0_SIZE=8589934592",
        "E:MEMORY_DEVICE_0_FORM_FACTOR=SODIMM", "E:MEMORY_DEVICE_0_LOCATOR=Slot A", "E:MEMORY_DEVICE_0_TYPE=DDR3",
        "E:MEMORY_DEVICE_0_SPEED_MTS=1600", "E:MEMORY_DEVICE_0_MANUFACTURER=Fakesung", "E:MEMORY_DEVICE_0_PART_NUMBER=FK-8G",
        "E:MEMORY_DEVICE_1_LOCATOR=Slot B"]))
    write(root, "/proc/swaps", "Filename\t\t\t\tType\t\tSize\t\tUsed\t\tPriority\n/swap.img file\t\t2000000\t\t500000\t\t-1\n")
    write(root, "/proc/sys/vm/swappiness", "60")
    write(root, "/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq", "3000000")
    for core in (0, 1):
        write(root, f"/sys/devices/system/cpu/cpu{core}/cpufreq/scaling_cur_freq", str(1500000 + core * 1000000))
    write(root, "/proc/meminfo", "\n".join([
        "MemTotal:        8000000 kB", "MemFree:         1000000 kB", "MemAvailable:    5000000 kB",
        "Buffers:          200000 kB", "Cached:          3000000 kB", "SwapCached:       999999 kB",
        "Shmem:            100000 kB", "SReclaimable:     300000 kB", "SwapTotal:       2000000 kB",
        "SwapFree:        1500000 kB"]))

    # disks: sda inside (rotating, SATA), sdb on USB with the label DATA, loop0 never shown
    def disk(name, sectors, model, where, rotational, removable, read, written):
        base = f"/sys/devices/{where}/block/{name}"
        write(root, f"{base}/size", str(sectors))
        write(root, f"{base}/removable", str(removable))
        write(root, f"{base}/queue/rotational", str(rotational))
        write(root, f"{base}/device/model", model)
        write(root, f"{base}/stat", f"100 0 {read} 50 200 0 {written} 70 0 {300 + 500 * step} 120")
        write(root, f"{base}/{name}1/size", str(sectors - 2048))
        link(root, f"/sys/block/{name}", f"../devices/{where}/block/{name}")
    disk("sda", 1000000000, "FAKE HDD 500", "pci0000:00/ata1/host0", 1, 0, 2048 * (1 + 4 * step), 4096 * (1 + step))
    # the speed the kernel settled with the disk on the first port, and what the disks tell of their health
    write(root, "/sys/class/ata_link/link1/sata_spd", "6.0 Gbps")
    write(root, "/smart.ini", "[sda]\nhours=30\nlife=97\nwritten_mb=765510\ncycles=8\ntest=success\n\n[sdb]\nhours=52665\nbad=2\n")
    if usb_disk:
        disk("sdb", 200000000, "FAKE STICK", "pci0000:00/usb1/1-1/host6", 0, 1, 1000, 2000)
        link(root, "/dev/disk/by-label/DATA", "../../sdb1")
        # what udev knows: the drive inside the USB box, by its own name (the kernel only has the box's)
        write(root, "/sys/devices/pci0000:00/usb1/1-1/host6/block/sdb/dev", "8:16")
        write(root, "/run/udev/data/b8:16", "S:disk/by-id/x\nE:ID_BUS=ata\nE:ID_MODEL=FAKE_DRIVE_200\nE:ID_USB_MODEL=FAKE_STICK\n"
              "E:ID_USB_VENDOR=BOXCO\nE:ID_USB_DRIVER=uas\nE:ID_ATA_ROTATION_RATE_RPM=7200\nE:ID_ATA_SATA_SIGNAL_RATE_GEN2=1\n"
              "E:ID_ATA_SATA_SIGNAL_RATE_GEN1=1\nE:ID_REVISION=02.01A02\nE:ID_SERIAL_SHORT=FK-123\nE:ID_PART_TABLE_TYPE=gpt\n")
        write(root, "/sys/devices/pci0000:00/usb1/1-1/host6/block/sdb/queue/logical_block_size", "512")
        write(root, "/sys/devices/pci0000:00/usb1/1-1/host6/block/sdb/queue/physical_block_size", "4096")
        os.makedirs(os.path.join(root, "mnt/data"), exist_ok=True)
    write(root, "/sys/block/loop0/size", "4096")
    write(root, "/sys/block/loop0/stat", "1 0 8 0 0 0 0 0 0 0 0")
    write(root, "/sys/block/sr0/size", "0")
    mounts = ["30 1 8:1 / / rw,relatime shared:1 - ext4 /dev/sda1 rw",
              "31 30 0:21 / /proc rw - proc proc rw",
              "32 30 7:0 / /snap/thing/1 ro - squashfs /dev/loop0 ro",
              "34 30 8:1 /home/sub /mnt/again rw - ext4 /dev/sda1 rw"]
    if usb_disk:
        mounts.append("33 30 8:17 / /mnt/data rw - vfat /dev/sdb1 rw")
    # three shares of a server, two of them on one disk there (the fixture folder stands in for both)
    mounts += ["40 30 0:50 / /mnt/nas/media rw - nfs4 nas.lan:/volume1/media rw",
               "41 30 0:51 / /mnt/nas/My\\040Backups rw - cifs //nas.lan/My\\040Backups rw",
               "42 30 0:52 / /mnt/gone rw - fuse.sshfs roman@far.example:/srv rw"]
    for folder in ("mnt/nas/media", "mnt/nas/My Backups"):
        os.makedirs(os.path.join(root, folder), exist_ok=True)
    write(root, "/proc/self/mountinfo", "\n".join(mounts))

    # networks: eth0 with a link, wlan0 (wireless) with or without one, lo never shown
    def net(name, kind, carrier, rx, tx):
        write(root, f"/sys/class/net/{name}/type", "1")
        if carrier is None:
            pass  # an interface that is down: reading its carrier fails
        else:
            write(root, f"/sys/class/net/{name}/carrier", str(carrier))
        write(root, f"/sys/class/net/{name}/operstate", "up" if carrier else "down")
        write(root, f"/sys/class/net/{name}/address", "02:00:00:00:00:01")
        write(root, f"/sys/class/net/{name}/mtu", "1500")
        if kind == "wifi":
            os.makedirs(os.path.join(root, f"sys/class/net/{name}/wireless"), exist_ok=True)
        else:
            write(root, f"/sys/class/net/{name}/speed", "1000")
            write(root, f"/sys/class/net/{name}/duplex", "full")
        return f"{name:>6}: {rx} 10 0 0 0 0 0 0 {tx} 10 0 0 0 0 0 0"
    lines = ["Inter-|   Receive                                                |  Transmit",
             " face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed",
             "    lo: 5000 10 0 0 0 0 0 0 5000 10 0 0 0 0 0 0",
             net("eth0", "ethernet", 1, 1000000 + 2 * MB * step, 500000 + MB * step),
             net("wlan0", "wifi", 1 if wifi_link else None, 100, 100),
             net("tun0", "vpn", 1, 4000 + 2000 * step, 3000)]
    write(root, "/sys/class/net/tun0/tun_flags", "0x1001")
    # the adapters as the hardware list names them: eth0 in full, wlan0 known only by what it calls itself
    write(root, "/sys/class/net/eth0/ifindex", "2")
    write(root, "/run/udev/data/n2", "E:ID_BUS=pci\nE:ID_VENDOR_FROM_DATABASE=Fakeware Semiconductor Co., Ltd.\n"
                                     "E:ID_MODEL_FROM_DATABASE=FK8111 PCI Express Gigabit Ethernet Controller\n")
    write(root, "/sys/class/net/wlan0/ifindex", "3")
    write(root, "/run/udev/data/n3", "E:ID_MODEL=Fake_Air_6000\n")
    for hardware in ("eth0", "wlan0"):  # a real card hangs on a bus
        os.makedirs(os.path.join(root, f"sys/devices/pci0000:00/{hardware}"), exist_ok=True)
        if not os.path.lexists(os.path.join(root, f"sys/class/net/{hardware}/device")):
            link(root, f"/sys/class/net/{hardware}/device", f"../../../devices/pci0000:00/{hardware}")
    write(root, "/proc/net/dev", "\n".join(lines))
    write(root, "/proc/net/wireless", "Inter-| sta-|   Quality        |   Discarded packets               | Missed | WE\n"
                                      " face | tus | link level noise |  nwid  crypt   frag  retry   misc | beacon | 22\n"
                                      " wlan0: 0000   35.  -75.  -256        0      0      0      0      0        0")

    # power: a battery that discharges at 10 W with 20 Wh left, mains unplugged, a mouse
    write(root, "/sys/class/power_supply/BAT0/uevent", "\n".join([
        "POWER_SUPPLY_NAME=BAT0", "POWER_SUPPLY_TYPE=Battery", "POWER_SUPPLY_STATUS=Discharging", "POWER_SUPPLY_PRESENT=1",
        "POWER_SUPPLY_CYCLE_COUNT=120", "POWER_SUPPLY_VOLTAGE_MIN_DESIGN=10000000", "POWER_SUPPLY_VOLTAGE_NOW=11000000",
        "POWER_SUPPLY_POWER_NOW=10000000", "POWER_SUPPLY_ENERGY_FULL_DESIGN=50000000", "POWER_SUPPLY_ENERGY_FULL=40000000",
        "POWER_SUPPLY_ENERGY_NOW=20000000", "POWER_SUPPLY_CAPACITY=50", "POWER_SUPPLY_MODEL_NAME=Primary",
        "POWER_SUPPLY_MANUFACTURER=Fake", "POWER_SUPPLY_TECHNOLOGY=Li-ion", "POWER_SUPPLY_SERIAL_NUMBER=00042 2024/01/02"]))
    write(root, "/sys/class/power_supply/AC/uevent", "POWER_SUPPLY_NAME=AC\nPOWER_SUPPLY_TYPE=Mains\nPOWER_SUPPLY_ONLINE=0")
    write(root, "/sys/class/power_supply/mouse/uevent", "\n".join([
        "POWER_SUPPLY_NAME=mouse", "POWER_SUPPLY_TYPE=Battery", "POWER_SUPPLY_SCOPE=Device", "POWER_SUPPLY_CAPACITY=20",
        "POWER_SUPPLY_MODEL_NAME=M1", "POWER_SUPPLY_MANUFACTURER=Mouser"]))

    # sensors: the processor, a zone with nothing behind it (127 °C), the disk's own, a fan
    write(root, "/sys/class/hwmon/hwmon0/name", "coretemp")
    write(root, "/sys/class/hwmon/hwmon0/temp1_input", "61000")
    write(root, "/sys/class/hwmon/hwmon0/temp1_label", "Package id 0")
    write(root, "/sys/class/hwmon/hwmon0/temp2_input", "59000")
    write(root, "/sys/class/hwmon/hwmon0/temp2_label", "Core 0")
    write(root, "/sys/class/hwmon/hwmon1/name", "acpitz")
    write(root, "/sys/class/hwmon/hwmon1/temp1_input", "127000")
    write(root, "/sys/class/hwmon/hwmon1/temp2_input", "80000")
    write(root, "/sys/class/hwmon/hwmon2/name", "drivetemp")
    write(root, "/sys/class/hwmon/hwmon2/temp1_input", "33000")
    os.makedirs(os.path.join(root, "sys/class/hwmon/hwmon2/device/block/sda"), exist_ok=True)
    write(root, "/sys/class/hwmon/hwmon3/name", "thinkpad")
    write(root, "/sys/class/hwmon/hwmon3/fan1_input", "2400")

    # graphics: one card that says how busy it is, awake or powered down
    write(root, "/sys/class/drm/card0/device/vendor", "0x1002")
    write(root, "/sys/class/drm/card0/device/device", "0x1234")
    write(root, "/sys/class/drm/card0/device/power/runtime_status", "suspended" if gpu_asleep else "active")
    write(root, "/sys/class/drm/card0/device/gpu_busy_percent", "42")
    write(root, "/sys/class/drm/card0/device/revision", "0x09")
    write(root, "/sys/class/drm/card0/device/uevent", "DRIVER=amdgpu\nPCI_SLOT_NAME=0000:01:00.0")
    write(root, "/sys/class/drm/card0/device/boot_vga", "1")
    write(root, "/sys/class/drm/card0/device/power_state", "D3cold" if gpu_asleep else "D0")
    write(root, "/sys/class/drm/card0/device/current_link_speed", "5.0 GT/s PCIe")
    write(root, "/sys/class/drm/card0/device/current_link_width", "16")
    write(root, "/sys/class/drm/card0-LVDS-1/status", "connected")
    write(root, "/sys/class/drm/card0-LVDS-1/enabled", "enabled")
    write(root, "/sys/class/drm/card0-LVDS-1/modes", "1366x768\n1024x768")
    # what the screen tells of itself: a 15.5 inch panel of 1366 x 768 at 60 Hz, made in 2011
    edid = bytes.fromhex("00ffffffffffff000dafa115000000002c150104902213780a00259e5752992915505400000001010101010101010101010101010101"
                         "d81d56df50002130432d480058c11000001ae41356df50002130432d480058c11000001a000000000000000000000000000000000000"
                         "00000002000c45ff0b3c6e15192d6e00000000b2")
    with open(os.path.join(root, "sys/class/drm/card0-LVDS-1/edid"), "wb") as f:
        f.write(edid)
    write(root, "/sys/class/drm/card0-LVDS-1/fake_backlight/brightness", "300")
    write(root, "/sys/class/drm/card0-LVDS-1/fake_backlight/max_brightness", "1000")
    write(root, "/sys/class/drm/card0-HDMI-A-1/status", "disconnected")
    write(root, "/sys/class/drm/card0/device/mem_info_vram_total", str(2048 * MB))
    write(root, "/sys/class/drm/card0/device/mem_info_vram_used", str(512 * MB))
    write(root, "/usr/share/misc/pci.ids", "# made up\n1002  Advanced Micro Devices, Inc. [AMD/ATI]\n\t1234  Thing [Radeon Fake 9000]\n8086  Intel\n")

    # sound: what the sound server would answer; two outputs (the one in use is listed second), a microphone, programs
    if not sound_off:
        write(root, "/sound.ini", "[server]\nname=FakeWire 1.0\n\n"
              "[output-speakers]\nname=Fake Speakers\nport=Speakers\nvolume=50\nrate=48000\nbits=16\nchannels=2\n\n"
              "[output-buds]\nname=Fake Buds\ndefault=true\nbluetooth=true\ncodec=aptx_hd\nvolume=65\nrunning=true\n"
              f"muted={'true' if sound_muted else 'false'}\nrate=48000\nbits=24\nchannels=2\n\n"
              "[input-mic]\nname=Fake Microphone\ndefault=true\nport=Internal Microphone\nvolume=16\nrate=44100\nbits=16\nchannels=1\n\n"
              "[playing-1]\napp=Fake Player\nprocess=player\nbluetooth=true\nmedia=Song · Artist\nvolume=80\n\n"
              "[playing-2]\napp=Browser\nprocess=browser\npaused=true\n\n"
              "[recording-1]\napp=Fake Call\nprocess=fakecall\n")

    # bluetooth: one radio with two links, switched on or off
    write(root, "/sys/class/bluetooth/hci0/rfkill1/soft", "1" if bluetooth_off else "0")
    write(root, "/sys/class/bluetooth/hci0/rfkill1/hard", "0")
    os.makedirs(os.path.join(root, "sys/devices/usb1/1-2/1-2:1.0"), exist_ok=True)
    link(root, "/sys/devices/usb1/1-2/1-2:1.0/driver", "../../../../bus/usb/drivers/btusb")
    link(root, "/sys/class/bluetooth/hci0/device", "../../../devices/usb1/1-2/1-2:1.0")
    write(root, "/sys/devices/usb1/1-2/dev", "189:5")
    write(root, "/sys/devices/usb1/1-2/idVendor", "8087")
    write(root, "/sys/devices/usb1/1-2/idProduct", "07da")
    write(root, "/run/udev/data/c189:5", "E:ID_MODEL=07da\nE:ID_VENDOR_FROM_DATABASE=Fakeware Corp.\nE:ID_MODEL_FROM_DATABASE=Blue Radio 4\n")
    write(root, "/sys/class/bluetooth/hci0/bytes", f"{50000 + 20000 * step} {9000 + 4000 * step}")  # 10000 and 2000 B/s
    for handle in (256, 257):
        os.makedirs(os.path.join(root, f"sys/class/bluetooth/hci0:{handle}"), exist_ok=True)

    if not peripherals_off:
        peripherals(root, camera_on, caps_on, usb_stick)

    # the processes that use the devices
    def process(pid, name, ticks=0, files=None, io=None, maps=None, cmdline=None, parent=1):
        write(root, f"/proc/{pid}/stat", f"{pid} ({name}) S {parent} 1 1 0 -1 0 0 0 0 0 {ticks} 0 0 0 20 0 1 0 100 1000000 0 "
                                         "18446744073709551615 0 0 0 0 0 0 0 0 0 0 0 0 17 0 0 0 0 0 0")
        for fd, (target, info) in (files or {}).items():
            link(root, f"/proc/{pid}/fd/{fd}", target)
            write(root, f"/proc/{pid}/fdinfo/{fd}", "pos:\t0\nflags:\t02\n" + info)
        if io:
            write(root, f"/proc/{pid}/io", f"rchar: 1\nwchar: 1\nsyscr: 1\nsyscw: 1\nread_bytes: {io[0]}\nwrite_bytes: {io[1]}\n"
                                           "cancelled_write_bytes: 0")
        if maps:
            write(root, f"/proc/{pid}/maps", maps)
        if cmdline:
            write(root, f"/proc/{pid}/cmdline", cmdline)
        write(root, f"/proc/{pid}/mountinfo", "\n".join(mounts))

    def door(client, kib, ns):  # what the graphics driver tells of an open door to the card
        return (f"mnt_id:\t25\ndrm-driver:\tamdgpu\ndrm-client-id:\t{client}\ndrm-pdev:\t0000:01:00.0\ndrm-total-vram:\t{kib} KiB\n"
                + ("" if gpu_untimed else f"drm-engine-gfx:\t{ns} ns\ndrm-engine-capacity-gfx:\t1\n"))
    # a player that decodes video on the card (15 % of its time, its door held twice) and a painter (5 %, more memory)
    playing = door(7, 2048, 10**9 + 3 * 10**8 * step)
    process(4300, "player", ticks=200 + 40 * step, files={5: ("/dev/dri/renderD128", playing), 6: ("/dev/dri/renderD128", playing)},
            maps="7f0000000000-7f0000001000 r-xp 00000000 08:01 1 /usr/lib/dri/radeonsi_drv_video.so")
    process(4301, "painter", files={5: ("/dev/dri/card0", door(8, 4096, 5 * 10**8 + 10**8 * step))})
    if helpers:  # the browser tells the desktop what it plays; another player is paused
        write(root, "/mpris.ini", "[firefox]\npid=4310\ntitle=A Film\nstatus=Playing\n\n[painter]\npid=4301\ntitle=A Paused Thing\nstatus=Paused")
    if helpers:  # a browser: itself (15 % of the card) and a helper that named itself and decodes video (5 %)
        process(4310, "firefox", files={5: ("/dev/dri/renderD128", door(9, 1024, 10**9 + 3 * 10**8 * step))}, cmdline="/opt/fox/firefox")
        process(4311, "RDD Process", ticks=10 + 10 * step, files={5: ("/dev/dri/renderD128", door(10, 512, 10**9 + 10**8 * step))},
                maps="7f0000000000-7f0000001000 r-xp 00000000 08:01 1 /usr/lib/dri/radeonsi_drv_video.so",
                cmdline="/opt/fox/firefox\0-contentproc\0-rdd")
    if scripts:  # a python that runs a module, its worker started with -c, and a shell that tells nothing, in a project's folder
        process(4320, "python3", ticks=300 + 300 * step, cmdline="/usr/bin/python3\0-m\0mediasync")
        process(4321, "python3", ticks=100 + 200 * step, cmdline="/usr/bin/python3\0-c\0from multiprocessing import main", parent=4320)
        process(4322, "bash", ticks=50 + 50 * step, cmdline="bash\0-c\0make")
        link(root, "/proc/4322/cwd", "/home/u/Projects/thing")
    # a copier on the USB disk (reads 1 MB/s, writes 2 MB/s) and an indexer on the disk inside (writes 0.5 MB/s)
    process(4302, "copier", files={3: ("/mnt/data/big.bin", "mnt_id:\t33\n")}, io=(MB + 2 * MB * step, 4 * MB * step))
    process(4303, "indexer", files={4: ("/home/u/index.db", "mnt_id:\t30\n")}, io=(0, MB * step))
    # a fetcher with two connections: one over eth0 (1 MB/s down, 0.25 MB/s up), one through the VPN (0.5 MB/s down)
    process(4304, "fetcher", files={7: ("socket:[9001]", ""), 8: ("socket:[9002]", "")})
    write(root, "/sockets", f"9001 eth0 {1000 + 2 * MB * step} {500 + MB // 2 * step}\n9002 tun0 {5000 + MB * step} 0")

    # one process, for the popup's lists
    stat = "4242 (worker) S 1 1 1 0 -1 0 0 0 0 0 {u} {s} 0 0 20 0 1 0 100 1000000 5000 18446744073709551615 0 0 0 0 0 0 0 0 0 0 0 0 17 0 0 0 0 0 0"
    write(root, "/proc/4242/stat", stat.format(u=100 + 100 * step, s=50))
    return root
