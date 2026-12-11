"""Exercise timestamp-preserving source replacement with a real CMake build."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CMAKE = os.environ.get("PDFER_CMAKE") or shutil.which("cmake")


@unittest.skipUnless(CMAKE and shutil.which("c++") and shutil.which("make"),
                     "requires CMake, a C++ compiler and make")
class SourceReplacementTests(unittest.TestCase):
    def run_command(self, *command):
        result = subprocess.run(command, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout.strip()

    def test_preserved_mtime_rebuilds_app_but_reuses_library(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source, build = root / "source", root / "build"
            (source / "READER").mkdir(parents=True)
            (source / "cmake").mkdir()
            module = source / "cmake/pdfer-source-fingerprint.cmake"
            shutil.copyfile(ROOT / "cmake/pdfer-source-fingerprint.cmake", module)
            app = source / "READER/main.cpp"
            app.write_text('#include <cstdio>\nint main() { std::puts("old " PDFER_SOURCE_SHA256); }\n')
            (source / "library.cpp").write_text("int library() { return 7; }\n")
            (source / "CMakeLists.txt").write_text('''cmake_minimum_required(VERSION 3.16)
project(FingerprintProbe LANGUAGES CXX)
add_library(mupdf_core STATIC library.cpp)
add_executable(PDFer READER/main.cpp)
target_link_libraries(PDFer PRIVATE mupdf_core)
include(cmake/pdfer-source-fingerprint.cmake)
pdfer_guard_source_replacement()
''')
            def configure():
                self.run_command(CMAKE, "-S", str(source), "-B", str(build), "-G", "Unix Makefiles")

            configure()
            self.run_command(CMAKE, "--build", str(build))
            before = self.run_command(str(build / "PDFer"))
            library = build / "libmupdf_core.a"
            library_mtime = library.stat().st_mtime_ns
            original_time = app.stat()
            app.write_text(app.read_text().replace('"old ', '"new '))
            os.utime(app, ns=(original_time.st_atime_ns, original_time.st_mtime_ns))
            autogen = build / "PDFer_autogen"
            autogen.mkdir()
            (autogen / "stale.cpp").write_text("old generated code")
            configure()
            self.assertFalse(autogen.exists())
            self.run_command(CMAKE, "--build", str(build))
            after = self.run_command(str(build / "PDFer"))
            self.assertTrue(before.startswith("old "))
            self.assertTrue(after.startswith("new "))
            self.assertNotEqual(before[4:], after[4:])
            self.assertEqual(library.stat().st_mtime_ns, library_mtime)

            # Metadata alone cannot make the older executable claim the new hash.
            app.write_text(app.read_text().replace('"new ', '"end '))
            os.utime(app, ns=(original_time.st_atime_ns, original_time.st_mtime_ns))
            configure()
            configured = (build / "pdfer-source-sha256.txt").read_text().strip()
            self.assertNotEqual(self.run_command(str(build / "PDFer"))[4:], configured)
            self.run_command(CMAKE, "--build", str(build))
            self.assertEqual(self.run_command(str(build / "PDFer")), "end " + configured)

            # Reconfiguration with identical inputs does not erase generated files.
            autogen.mkdir()
            marker = autogen / "current.cpp"
            marker.write_text("keep generated code")
            stamp_time = (build / "pdfer-source-sha256.txt").stat().st_mtime_ns
            configure()
            self.assertTrue(marker.exists())
            self.assertEqual((build / "pdfer-source-sha256.txt").stat().st_mtime_ns, stamp_time)

            # The standalone packager digest must agree with the build digest.
            output = root / "digest.txt"
            self.run_command(CMAKE, f"-DPDFER_DIGEST_SOURCE_DIR={source}",
                             f"-DPDFER_DIGEST_OUTPUT={output}", "-P", str(module))
            self.assertEqual(output.read_text().strip(), configured)


if __name__ == "__main__":
    unittest.main()
