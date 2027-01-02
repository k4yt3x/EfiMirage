#!/usr/bin/env python3
"""Exercise the driver PE parser with malformed mapped images."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class PeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        scratch = ROOT / ".local"
        scratch.mkdir(exist_ok=True)
        temporary = tempfile.TemporaryDirectory(prefix="pe-test-", dir=scratch)
        cls.addClassCleanup(temporary.cleanup)
        cls.work = Path(temporary.name)
        source = Path(os.environ.get("PE_TEST_SOURCE", ROOT / "EfiMirageDxe/pe.c"))
        shutil.copyfile(source, cls.work / "pe.c")
        shutil.copyfile(ROOT / "scripts/test/pe-regression.c", cls.work / "pe-regression.c")
        includes = [ROOT / "Include", ROOT / "EfiMirageDxe",
                    ROOT / "deps/edk2/MdePkg/Include", ROOT / "deps/edk2/MdePkg/Include/X64",
                    ROOT / "EfiMirageDxe/Zydis/include",
                    ROOT / "EfiMirageDxe/Zydis/dependencies/zycore/include"]
        binary = cls.work / "pe-regression"
        command = ["gcc", "-std=c11", "-fshort-wchar", "-ffunction-sections", "-fdata-sections",
                   "-DMDEPKG_NDEBUG", "-DNO_MSABI_VA_FUNCS", "-DZYDIS_DISABLE_FORMATTER",
                   "-Wall", "-Wextra", "-Werror", *[f"-I{path}" for path in includes],
                   "pe-regression.c", "-Wl,--gc-sections", "-o", str(binary)]
        result = subprocess.run(command, cwd=cls.work, capture_output=True, text=True, timeout=60)
        if result.returncode:
            raise RuntimeError(f"Native PE parser build failed:\n{result.stdout}{result.stderr}")
        cls.binary = binary

    def test_pe_boundaries(self):
        result = subprocess.run([str(self.binary)], cwd=self.work,
                                capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_available_windows_images(self):
        paths = os.environ.get("PE_TEST_IMAGES", "").split(os.pathsep)
        for path in filter(None, paths):
            with self.subTest(path=path):
                result = subprocess.run([str(self.binary), str(Path(path).resolve())],
                                        cwd=self.work, capture_output=True, text=True, timeout=10)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
