"""The helper that asks the graphics drivers what a card accelerates: made-up glxinfo, vulkaninfo and vainfo answer
it here, never this computer's cards."""
import importlib.util
import os
import stat
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("mystats_gpu_caps", os.path.join(HERE, "..", "settings", "mystats_gpu_caps.py"))
caps = importlib.util.module_from_spec(spec)
spec.loader.exec_module(caps)

GLX = """name of display: :0
display: :0  screen: 0
direct rendering: Yes
Extended renderer info (GLX_MESA_query_renderer):
    Vendor: Intel (0x8086)
    Device: Mesa Intel(R) HD Graphics 4000 (IVB GT2) (0x166)
    Video memory: 1536MB
OpenGL renderer string: Mesa Intel(R) HD Graphics 4000 (IVB GT2)
OpenGL core profile version string: 4.2 (Core Profile) Mesa 26.2.4
OpenGL version string: 4.1 (Compatibility Profile) Mesa 26.2.4
OpenGL ES profile version string: OpenGL ES 3.0 Mesa 26.2.4
"""
VULKAN = """Devices:
========
GPU0:
\tapiVersion         = 1.2.354
\tvendorID           = 0x8086
\tdeviceID           = 0x0166
\tdeviceName         = Intel(R) HD Graphics 4000 (IVB GT2)
GPU1:
\tapiVersion         = 1.4.354
\tvendorID           = 0x10005
\tdeviceID           = 0x0000
\tdeviceName         = llvmpipe
"""
VA = """Trying display: drm
vainfo: VA-API version: 1.23 (libva 2.22.0)
vainfo: Supported profile and entrypoints
      VAProfileMPEG2Simple            :\tVAEntrypointVLD
      VAProfileMPEG2Main              :\tVAEntrypointEncSlice
      VAProfileH264Main               :\tVAEntrypointVLD
      VAProfileH264High               :\tVAEntrypointEncSlice
      VAProfileVC1Advanced            :\tVAEntrypointVLD
      VAProfileNone                   :\tVAEntrypointVideoProc
      VAProfileJPEGBaseline           :\tVAEntrypointVLD
"""


class Caps(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.bin = os.path.join(self.tmp.name, "bin")
        os.mkdir(self.bin)
        self.file = os.path.join(self.tmp.name, "cache", "gpu-8086-0166.caps")
        self.calls = os.path.join(self.tmp.name, "calls")
        self.old = dict(os.environ)
        os.environ.update(PATH=self.bin, DISPLAY=":9", CALLS=self.calls)
        for name in ("WAYLAND_DISPLAY", "LIBVA_DRIVER_NAME", "LIBVA_DRM_DEVICE", "DRI_PRIME"):   # this computer's own
            os.environ.pop(name, None)

    def tearDown(self):
        os.environ.clear()
        os.environ.update(self.old)
        self.tmp.cleanup()

    def tool(self, name, text, need=""):
        """A made-up tool: it notes how it was called and prints `text` (only with `need` in its environment line)."""
        path = os.path.join(self.bin, name)
        body = os.path.join(self.tmp.name, name + ".out")
        with open(body, "w") as f:
            f.write(text)
        with open(path, "w") as f:
            f.write("#!/bin/sh\n"
                    f'/bin/echo "{name} $* prime=$DRI_PRIME va=$LIBVA_DRIVER_NAME dev=$LIBVA_DRM_DEVICE" >> "$CALLS"\n'
                    + (f'case "va=$LIBVA_DRIVER_NAME" in *{need}*) ;; *) /bin/echo "init failed"; exit 3;; esac\n' if need else "")
                    + f'/bin/cat "{body}"\n')
        os.chmod(path, os.stat(path).st_mode | stat.S_IXUSR)

    def ask(self, slot="0000:00:02.0", vendor="8086", device="0166", driver="i915"):
        self.assertEqual(caps.main(["x", slot, vendor, device, driver, self.file]), 0)
        if not os.path.exists(self.file):
            return None
        with open(self.file) as f:
            lines = f.read().splitlines()
        self.assertTrue(lines[0].startswith("# "))
        return lines[1:]

    def called(self):
        if not os.path.exists(self.calls):
            return []
        with open(self.calls) as f:
            return f.read().splitlines()

    def test_a_card_tells_its_opengl_vulkan_and_video(self):
        self.tool("glxinfo", GLX)
        self.tool("vulkaninfo", VULKAN)
        self.tool("vainfo", VA)
        self.assertEqual(self.ask(), ["OpenGL=4.2", "OpenGL ES=3.0", "Vulkan=1.2",
                                      "Video decoding=H.264, MPEG-2, VC-1, JPEG", "Video encoding=H.264, MPEG-2"])
        calls = self.called()
        self.assertIn("glxinfo -B prime=pci-0000_00_02_0 va= dev=", calls)          # this card, not the main one
        self.assertIn("vainfo --display drm --device /dev/dri/by-path/pci-0000:00:02.0-render prime= va= dev=", calls)

    def test_it_is_asked_once(self):
        for name, text in (("glxinfo", GLX), ("vulkaninfo", VULKAN), ("vainfo", VA)):
            self.tool(name, text)
        first = self.ask()
        asked = len(self.called())
        self.assertEqual(self.ask(), first)
        self.assertEqual(len(self.called()), asked)              # the stamp fits: no tool ran, no card was woken
        with open(self.file, "w") as f:
            f.write("# an older stamp\nOpenGL=1.0\n")
        self.assertEqual(self.ask(), first)                      # the drivers changed: asked again
        self.assertGreater(len(self.called()), asked)

    def test_a_missing_tool_leaves_its_rows_out(self):
        self.tool("glxinfo", GLX)
        self.assertEqual(self.ask(), ["OpenGL=4.2", "OpenGL ES=3.0"])

    def test_another_cards_answer_is_not_taken_for_this_one(self):
        self.tool("glxinfo", GLX)            # the Intel card answers, whatever card was asked
        self.tool("vulkaninfo", VULKAN)
        self.tool("vainfo", "libva error: init failed\n")
        self.assertEqual(self.ask(slot="0000:01:00.0", vendor="1002", device="6841", driver="radeon"),
                         ["Vulkan=not supported", "Video decoding=not supported", "Video encoding=not supported"])

    def test_the_video_driver_that_goes_with_the_card_is_tried(self):
        os.environ.update(LIBVA_DRIVER_NAME="i965", LIBVA_DRM_DEVICE="/dev/dri/renderD129")   # the session is set for Intel
        self.tool("vainfo", VA.replace("      VAProfileH264High               :\tVAEntrypointEncSlice\n", "")
                              .replace("      VAProfileMPEG2Main              :\tVAEntrypointEncSlice\n", ""), need="r600")
        self.assertEqual(self.ask(slot="0000:01:00.0", vendor="1002", device="6841", driver="radeon"),
                         ["Video decoding=H.264, MPEG-2, VC-1, JPEG", "Video encoding=not supported"])
        self.assertEqual(self.called(), ["vainfo --display drm --device /dev/dri/by-path/pci-0000:01:00.0-render prime= va=r600 dev="])

    def test_without_a_desktop_nothing_is_asked_or_kept(self):
        self.tool("glxinfo", GLX)
        del os.environ["DISPLAY"]
        self.assertIsNone(self.ask())
        self.assertEqual(self.called(), [])


if __name__ == "__main__":
    unittest.main()
