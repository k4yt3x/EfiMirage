#!/usr/bin/env python3
"""Verify that a returning Windows boot application does not consume the inline hook."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class BootManagerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        scratch = ROOT / ".local"
        scratch.mkdir(exist_ok=True)
        temporary = tempfile.TemporaryDirectory(prefix="bootmgr-test-", dir=scratch)
        cls.addClassCleanup(temporary.cleanup)
        cls.work = Path(temporary.name)
        source = Path(os.environ.get("BOOTMGR_TEST_SOURCE", ROOT / "EfiMirageDxe/PatchBootmgr.c"))
        shutil.copyfile(source, cls.work / "PatchBootmgr.c")
        shutil.copyfile(ROOT / "scripts/test/bootmgr-regression.c", cls.work / "bootmgr-regression.c")
        includes = [ROOT / "Include", ROOT / "EfiMirageDxe",
                    ROOT / "deps/edk2/MdePkg/Include", ROOT / "deps/edk2/MdePkg/Include/X64",
                    ROOT / "EfiMirageDxe/Zydis/include",
                    ROOT / "EfiMirageDxe/Zydis/dependencies/zycore/include"]
        binary = cls.work / "bootmgr-regression"
        command = ["gcc", "-std=c11", "-fshort-wchar", "-ffunction-sections", "-fdata-sections",
                   "-DMDEPKG_NDEBUG", "-DNO_MSABI_VA_FUNCS", "-DZYDIS_DISABLE_FORMATTER",
                   "-Wall", "-Wextra", "-Werror", *[f"-I{path}" for path in includes],
                   "bootmgr-regression.c", "-Wl,--gc-sections", "-o", str(binary)]
        result = subprocess.run(command, cwd=cls.work, capture_output=True, text=True, timeout=60)
        if result.returncode:
            raise RuntimeError(f"Native boot manager build failed:\n{result.stdout}{result.stderr}")
        cls.binary = binary

    def test_returned_image_reinstalls_hook(self):
        result = subprocess.run([str(self.binary)], cwd=self.work,
                                capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
