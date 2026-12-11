"""Exercise the macOS package gates on POSIX with native-command doubles."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test_windows_package import MOCK, FINGERPRINT

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(os.name == "posix" and shutil.which("shasum"), "requires POSIX and shasum")
class MacPackageGateTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.work = Path(self.tmp.name)
        self.package = self.work / "PDFer package with spaces"
        executable = self.package / "PDFer.app/Contents/MacOS/PDFer"
        executable.parent.mkdir(parents=True)
        self.mock = MOCK.replace('== "PDFer.exe"', 'in ("PDFer.exe", "PDFer")')
        for program in (executable, self.package / "pdfer_pdf2md"):
            program.write_text(self.mock)
            program.chmod(0o755)
        (self.package / "pdfer-features.txt").write_text("mupdf=ON\nocr=TRUE\nqt_static=TRUE\n")
        (self.package / "pdfer-version.txt").write_text("1.0.1-rc10\n")
        (self.package / "pdfer-source-sha256.txt").write_text(FINGERPRINT + "\n")
        models = self.package / "PDFer.app/Contents/Resources/tessdata"
        models.mkdir(parents=True)
        for language in ("eng", "chi_sim"):
            shutil.copyfile(ROOT / f"resources/tessdata/{language}.traineddata", models / f"{language}.traineddata")
        self.commands = self.work / "commands"
        self.commands.mkdir()
        self.command("codesign", "#!/bin/sh\nexit 0\n")
        self.command("otool", "#!/bin/sh\nprintf 'binary:\\n\\t/usr/lib/libSystem.B.dylib (compatibility version 1.0.0)\\n'\n")

    def command(self, name, content):
        path = self.commands / name
        path.write_text(content)
        path.chmod(0o755)

    def check_package(self, error=None):
        env = dict(os.environ, PATH=str(self.commands) + os.pathsep + os.environ["PATH"],
                   PDFER_TESSDATA="must-be-cleared", TESSDATA_PREFIX="must-be-cleared", TMPDIR=str(self.work))
        result = subprocess.run(["bash", str(ROOT / "tools/check-installed-macos.sh"),
                                 str(self.package), "1.0.1-rc10"], env=env,
                                capture_output=True, text=True, timeout=30)
        output = result.stdout + result.stderr
        if error is None:
            self.assertEqual(result.returncode, 0, output)
            self.assertIn("PDFer macOS package passed", output)
        else:
            self.assertNotEqual(result.returncode, 0, output)
            if error:
                self.assertIn(error, output)

    def test_complete_package(self):
        self.check_package()

    def test_old_reader_fingerprint_is_rejected(self):
        (self.package / "pdfer-source-sha256.txt").write_text("2" * 64)
        self.check_package("Reader source fingerprint mismatch")

    def test_absolute_developer_dependency_is_rejected(self):
        self.command("otool", "#!/bin/sh\nprintf 'binary:\\n\\t/opt/developer/libmupdf.dylib (compatibility version 1.0.0)\\n'\n")
        self.check_package("non-system absolute dependency")

    def test_empty_ocr_is_rejected(self):
        (self.package / "pdfer_pdf2md").write_text(self.mock.replace("Hello scanned world 12345", ""))
        self.check_package("Packaged OCR did not recognize")


if __name__ == "__main__":
    unittest.main()
