#!/usr/bin/env python3
"""Build and run kernel query patch regressions without bundling Windows binaries."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class KernelQueryTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        scratch = ROOT / ".local"
        scratch.mkdir(exist_ok=True)
        temporary = tempfile.TemporaryDirectory(prefix="kernel-query-", dir=scratch)
        cls.addClassCleanup(temporary.cleanup)
        cls.work = Path(temporary.name)
        cls.binary = cls.work / "kernel-query-regression"
        source = Path(os.environ.get("KERNEL_QUERY_TEST_SOURCE",
                                     ROOT / "EfiMirageDxe/PatchNtoskrnl.c"))
        shutil.copyfile(source, cls.work / "PatchNtoskrnl.c")
        shutil.copyfile(ROOT / "scripts/test/kernel-query-regression.c",
                        cls.work / "kernel-query-regression.c")
        includes = [ROOT / "Include", ROOT / "EfiMirageDxe",
                    ROOT / "deps/edk2/MdePkg/Include", ROOT / "deps/edk2/MdePkg/Include/X64",
                    ROOT / "EfiMirageDxe/Zydis/include",
                    ROOT / "EfiMirageDxe/Zydis/dependencies/zycore/include"]
        command = ["gcc", "-std=c11", "-fshort-wchar", "-ffunction-sections", "-fdata-sections",
                   "-DMDEPKG_NDEBUG", "-Wall", "-Wextra", "-Werror",
                   *[f"-I{path}" for path in includes], "kernel-query-regression.c",
                   "-Wl,--gc-sections", "-o", str(cls.binary)]
        result = subprocess.run(command, cwd=cls.work, capture_output=True, text=True, timeout=60)
        if result.returncode:
            raise RuntimeError(f"Native kernel query build failed:\n{result.stdout}{result.stderr}")

    def test_query_patches_and_fail_closed_inputs(self):
        result = subprocess.run([str(self.binary)], cwd=self.work, capture_output=True,
                                text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_available_windows_kernels(self):
        paths = os.environ.get("KERNEL_QUERY_IMAGES", "").split(os.pathsep)
        for path in filter(None, paths):
            with self.subTest(path=path):
                result = subprocess.run([str(self.binary), str(Path(path).resolve())], cwd=self.work,
                                        capture_output=True, text=True, timeout=10)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
