"""Exercise source packaging without a compiler or installed runtime."""
import hashlib
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest.mock import patch
from zipfile import ZipFile


TOOL = Path(__file__).resolve().parents[1] / "tools" / "make-source.py"
CMAKE = shutil.which("cmake")
SPEC = importlib.util.spec_from_file_location("make_source", TOOL)
tool = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(tool)


class SourceArchiveTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name) / "project"
        self.output = Path(work.name) / "archive"
        self.installer = self.write("resources/linux/install-user.sh", b"#!/bin/sh\nexit 0\n")
        self.write("tools/deb/postinst", b"#!/bin/sh\nexit 0\n")
        self.write("README.md", b"PDFer\n")
        self.write(".github/workflows/build.yml", b"workflow\n")
        self.write("tests/data/中文 样例.pdf", b"%PDF-1.7\n")

    def write(self, name, data):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        return path

    def package(self, **options):
        return tool.make_source_archive(self.root, "1.0.1-rc14", self.output, **options)

    def verify_fixture(self):
        module = "cmake/pdfer-source-fingerprint.cmake"
        script = self.write(module, b"# fingerprint module fixture\n")
        fingerprint = self.root.parent / "pdfer-source-sha256.txt"
        expected = "1" * 64
        fingerprint.write_text(expected + "\n", encoding="ascii")

        def cmake_result(command, *, check, timeout):
            self.assertEqual(command[0], "cmake")
            self.assertTrue(check)
            self.assertGreater(timeout, 0)
            extracted = Path(command[1].split("=", 1)[1])
            self.assertNotEqual(extracted, self.root)
            self.assertEqual((extracted / module).read_bytes(), script.read_bytes())
            self.assertEqual(Path(command[-1]), extracted / module)
            self.assertEqual((extracted / "README.md").read_text(encoding="utf-8"), "PDFer\n")
            output = Path(command[2].split("=", 1)[1])
            output.write_text(expected + "\n", encoding="ascii")

        return fingerprint, cmake_result

    def test_fingerprint_check_uses_the_staged_zip_contents(self):
        fingerprint, cmake_result = self.verify_fixture()
        with patch.object(tool.subprocess, "run", side_effect=cmake_result) as runner:
            self.assertTrue(self.package(build_fingerprint=fingerprint).exists())
        runner.assert_called_once()

    def test_fingerprint_mismatch_preserves_published_archive_and_checksum(self):
        fingerprint, cmake_result = self.verify_fixture()
        archive = self.package()
        checksum = archive.with_suffix(".zip.sha256")
        initial = (archive.read_bytes(), checksum.read_bytes())
        fingerprint.write_text("2" * 64 + "\n", encoding="ascii")
        with patch.object(tool.subprocess, "run", side_effect=cmake_result):
            with self.assertRaisesRegex(ValueError, "does not match the build fingerprint"):
                self.package(build_fingerprint=fingerprint)
        self.assertEqual((archive.read_bytes(), checksum.read_bytes()), initial)

    @unittest.skipUnless(CMAKE, "requires CMake to compare real build and archive fingerprints")
    def test_archive_and_build_select_the_same_source_inputs(self):
        module = self.write("cmake/pdfer-source-fingerprint.cmake",
                            (TOOL.parent.parent / "cmake/pdfer-source-fingerprint.cmake").read_bytes())
        self.write("RELEASE-NOTES.md", b"candidate changes\n")
        self.write("tests/build-debug/autogen/generated.cpp", b"local build\n")
        self.write("tools/__pycache__/helper.pyc", b"local cache")
        self.write("tools/diagnostics.LOG", b"local log")
        self.write("tests/CMakeCache.txt", b"local configuration")
        fingerprint = self.root.parent / "pdfer-source-sha256.txt"
        subprocess.run([CMAKE, f"-DPDFER_DIGEST_SOURCE_DIR={self.root}",
                        f"-DPDFER_DIGEST_OUTPUT={fingerprint}", "-P", str(module)],
                       check=True, timeout=30)
        self.assertTrue(self.package(build_fingerprint=fingerprint, cmake=CMAKE).is_file())

    def test_reproducible_checksum_modes_and_exclusions(self):
        self.write("tests/build-debug/local.dll", b"local executable")
        self.write("tools/__pycache__/helper.pyc", b"local cache")
        self.write("tools/scratch.log", b"local log")
        self.write("CMakeUserPresets.json", b"local configuration")
        archive = self.package()
        before = archive.read_bytes()
        os.utime(self.installer, (1234567890, 1234567890))
        self.assertEqual(self.package().read_bytes(), before)
        checksum = archive.with_suffix(".zip.sha256").read_text(encoding="ascii").split()[0]
        self.assertEqual(checksum, hashlib.sha256(before).hexdigest())
        with ZipFile(archive) as package:
            self.assertIsNone(package.testzip())
            self.assertEqual(set(package.namelist()), {
                "PDFer/resources/linux/install-user.sh", "PDFer/tools/deb/postinst",
                "PDFer/README.md", "PDFer/.github/workflows/build.yml", "PDFer/tests/data/中文 样例.pdf",
            })
            for name in ("resources/linux/install-user.sh", "tools/deb/postinst"):
                item = package.getinfo("PDFer/" + name)
                self.assertEqual(item.create_system, 3)
                self.assertEqual((item.external_attr >> 16) & 0o777, 0o755)

    def test_failed_staging_preserves_the_previous_zip_and_checksum(self):
        archive = self.package()
        checksum = archive.with_suffix(".zip.sha256")
        initial = (archive.read_bytes(), checksum.read_bytes())
        with patch.object(tool, "write_member", side_effect=OSError("simulated input failure")):
            with self.assertRaisesRegex(OSError, "simulated input failure"):
                self.package()
        self.assertEqual((archive.read_bytes(), checksum.read_bytes()), initial)
        self.assertEqual(set(self.output.iterdir()), {archive, checksum})

    def test_rejects_a_symbolic_link_in_the_source_tree(self):
        foreign = self.root.parent / "outside.txt"
        foreign.write_bytes(b"outside project")
        try:
            (self.root / "tests" / "alias.txt").symlink_to(foreign)
        except (OSError, NotImplementedError):
            self.skipTest("requires permission to create a symbolic link")
        with self.assertRaisesRegex(ValueError, "Expected a regular source file"):
            self.package()
        self.assertEqual(list(self.output.iterdir()), [])


if __name__ == "__main__":
    unittest.main()
