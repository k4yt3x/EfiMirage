#!/usr/bin/env python3
"""Release-build regression for optional winload patch section checks."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class WinloadSectionsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        scratch = ROOT / ".local"
        scratch.mkdir(exist_ok=True)
        temporary = tempfile.TemporaryDirectory(prefix="winload-sections-", dir=scratch)
        cls.addClassCleanup(temporary.cleanup)
        cls.work = Path(temporary.name)
        source = Path(os.environ.get("WINLOAD_TEST_SOURCE", ROOT / "EfiMirageDxe/PatchWinload.c"))
        shutil.copyfile(source, cls.work / "PatchWinload.c")
        shutil.copyfile(ROOT / "scripts/test/winload-sections-regression.c", cls.work / "winload-sections-regression.c")
        includes = [ROOT / "Include", ROOT / "EfiMirageDxe",
                    ROOT / "deps/edk2/MdePkg/Include", ROOT / "deps/edk2/MdePkg/Include/X64",
                    ROOT / "EfiMirageDxe/Zydis/include",
                    ROOT / "EfiMirageDxe/Zydis/dependencies/zycore/include"]
        binary = cls.work / "winload-sections-regression"
        command = ["gcc", "-std=c11", "-fshort-wchar", "-ffunction-sections", "-fdata-sections",
                   "-DMDEPKG_NDEBUG", "-DNO_MSABI_VA_FUNCS", "-DZYDIS_DISABLE_FORMATTER",
                   "-Wall", "-Wextra", "-Werror", *[f"-I{path}" for path in includes],
                   "winload-sections-regression.c", "-Wl,--gc-sections", "-o", str(binary)]
        result = subprocess.run(command, cwd=cls.work, capture_output=True, text=True, timeout=60)
        if result.returncode:
            raise RuntimeError(f"Native winload build failed:\n{result.stdout}{result.stderr}")
        cls.binary = binary

    def test_missing_sections_are_nonfatal(self):
        result = subprocess.run([str(self.binary)], cwd=self.work,
                                capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
