#!/usr/bin/env python3
"""MyStats: what a graphics card accelerates, asked from its drivers once and kept in a small file.

    mystats_gpu_caps.py SLOT VENDOR DEVICE DRIVER FILE

SLOT is the card's place on the PCI bus (0000:00:02.0), VENDOR and DEVICE its hardware numbers in hex (8086 0166),
DRIVER its kernel driver (i915, radeon, amdgpu, nouveau), FILE where the answer is kept. The plugin starts this when
the graphics card's popup opens and then only reads FILE: one `Label=value` row a line, shown as they are.

The kernel does not tell what a card accelerates; its drivers do, through three small tools when they are installed:
glxinfo (OpenGL), vulkaninfo (Vulkan), vainfo (video decoding and encoding). A tool that is missing leaves its rows
out. Asking wakes a sleeping second card for a moment, so it is done once: FILE starts with a stamp (kernel, driver
folders), and while the stamp still fits nothing is asked again.
"""
import glob
import os
import re
import shutil
import subprocess
import sys

VERSION = 1
TIMEOUT_S = 12
NONE = "not supported"
# VA-API profile name -> the codec as people call it, in the order it is listed
CODECS = (("H264", "H.264"), ("HEVC", "HEVC"), ("VP9", "VP9"), ("AV1", "AV1"), ("VVC", "VVC"), ("VP8", "VP8"),
          ("MPEG2", "MPEG-2"), ("MPEG4", "MPEG-4"), ("H263", "H.263"), ("VC1", "VC-1"), ("JPEG", "JPEG"))
# the VA-API driver that goes with a kernel driver; None = whatever the session is set to
VA_DRIVERS = {"i915": (None, "iHD", "i965"), "xe": (None, "iHD"), "radeon": ("r600", "radeonsi"),
              "amdgpu": ("radeonsi",), "nouveau": ("nouveau",), "nvidia": ("nvidia",)}


def stamp():
    """Changes when the kernel or the graphics drivers do."""
    folders = glob.glob("/usr/lib/*/dri") + ["/usr/lib64/dri", "/usr/lib/dri", "/usr/share/vulkan/icd.d"]
    newest = max([int(os.stat(f).st_mtime) for f in folders if os.path.isdir(f)] or [0])
    return f"{VERSION}|{os.uname().release}|{newest}"


def run(argv, env):
    """The tool's output, or None when it is not installed, fails to start or does not end in time."""
    if not shutil.which(argv[0], path=env.get("PATH")):
        return None
    try:
        r = subprocess.run(argv, env=env, capture_output=True, text=True, timeout=TIMEOUT_S, errors="replace")
    except (OSError, subprocess.TimeoutExpired):
        return None
    return r.stdout + "\n" + r.stderr


def short(version):
    m = re.match(r"\s*(?:OpenGL ES\s+)?(\d+\.\d+)", version)
    return m.group(1) if m else ""


def opengl(slot, device, env):
    """OpenGL and OpenGL ES versions of this very card (the answer names the card it came from)."""
    out = run(["glxinfo", "-B"], dict(env, DRI_PRIME="pci-" + slot.replace(":", "_").replace(".", "_")))
    if out is None:
        return []
    m = re.search(r"^\s*Device:.*\(0x([0-9a-fA-F]+)\)\s*$", out, re.M)
    if not m or int(m.group(1), 16) != int(device, 16):
        return []                       # another card answered (or none): say nothing rather than the wrong thing
    rows = []
    for label, key in (("OpenGL", "OpenGL core profile version string"), ("OpenGL", "OpenGL version string"),
                       ("OpenGL ES", "OpenGL ES profile version string")):
        m = re.search(rf"^{re.escape(key)}:(.*)$", out, re.M)
        if m and short(m.group(1)) and label not in [r[0] for r in rows]:
            rows.append((label, short(m.group(1))))
    return rows


def vulkan(vendor, device, env):
    out = run(["vulkaninfo", "--summary"], env)
    if out is None or "GPU" not in out:
        return []
    for block in re.split(r"^GPU\d+:\s*$", out, flags=re.M)[1:]:
        ids = {k: v for k, v in re.findall(r"^\s*(vendorID|deviceID|apiVersion)\s*=\s*(\S+)", block, re.M)}
        try:
            same = int(ids["vendorID"], 16) == int(vendor, 16) and int(ids["deviceID"], 16) == int(device, 16)
        except (KeyError, ValueError):
            continue
        if same and short(ids.get("apiVersion", "")):
            return [("Vulkan", short(ids["apiVersion"]))]
    return [("Vulkan", NONE)]


def video(slot, driver, env):
    """What the card decodes and encodes by itself (VA-API)."""
    env = {k: v for k, v in env.items() if k != "LIBVA_DRM_DEVICE"}
    node = f"/dev/dri/by-path/pci-{slot}-render"
    out = None
    for name in VA_DRIVERS.get(driver, (None,)):
        tried = run(["vainfo", "--display", "drm", "--device", node], env if name is None else dict(env, LIBVA_DRIVER_NAME=name))
        if tried is None:
            return []                   # vainfo is not installed
        if "Supported profile" in tried:
            out = tried
            break
    decode, encode = set(), set()
    for profile, entry in re.findall(r"^\s*VAProfile(\w+)\s*:\s*VAEntrypoint(\w+)", out or "", re.M):
        for key, name in CODECS:
            if profile.startswith(key):
                if entry == "VLD":
                    decode.add(name)
                elif entry.startswith("EncSlice"):
                    encode.add(name)
    listed = lambda found: ", ".join(name for _, name in CODECS if name in found) or NONE   # noqa: E731
    return [("Video decoding", listed(decode)), ("Video encoding", listed(encode))]


def main(argv):
    if len(argv) != 6:
        print(__doc__)
        return 2
    slot, vendor, device, driver, path = argv[1:]
    mark = "# " + stamp()
    try:
        with open(path) as f:
            if f.readline().rstrip("\n") == mark:
                return 0                # asked already, and nothing has changed since
    except OSError:
        pass
    env = dict(os.environ)
    if not env.get("DISPLAY") and not env.get("WAYLAND_DISPLAY"):
        return 0                        # no desktop to ask OpenGL through: half an answer is not kept
    rows = opengl(slot, device, env) + vulkan(vendor, device, env) + video(slot, driver, env)
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path + ".new", "w") as f:
        f.write(mark + "\n" + "".join(f"{label}={value}\n" for label, value in rows))
    os.replace(path + ".new", path)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
