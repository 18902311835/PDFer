"""Wrong-architecture release presets must fail before dependency discovery."""
import os
from pathlib import Path
import platform
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CMAKE = os.environ.get("PDFER_CMAKE") or shutil.which("cmake")


@unittest.skipUnless(CMAKE and shutil.which("c++") and shutil.which("make") and os.name == "posix",
                     "requires native CMake and a POSIX C++ toolchain")
class ArchitectureGateTests(unittest.TestCase):
    def test_wrong_architecture_is_rejected(self):
        actual = platform.machine().lower()
        if actual not in ("x86_64", "amd64", "arm64", "aarch64"):
            self.skipTest("unsupported host for this test")
        wrong = "arm64" if actual in ("x86_64", "amd64") else "x86_64"
        with tempfile.TemporaryDirectory() as directory:
            result = subprocess.run([CMAKE, "-S", str(ROOT), "-B", directory,
                                     "-G", "Unix Makefiles", f"-DPDFER_EXPECT_ARCH={wrong}"],
                                    capture_output=True, text=True, timeout=30)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(f"Expected {wrong} target", result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
