"""Test PowerShell package gates with fake native commands on POSIX.

These checks validate the gates; they do not replace Windows/Qt/OCR smoke tests.
"""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PWSH = os.environ.get("PDFER_PWSH") or shutil.which("pwsh")
FINGERPRINT = "1" * 64
MOCK = '''#!/usr/bin/env python3
import os, pathlib, sys
args = sys.argv[1:]
if args == ["--version"]:
    print(("PDFer" if pathlib.Path(sys.argv[0]).name == "PDFer.exe" else "pdfer_pdf2md") + " 1.0.1-rc10")
elif args == ["--source-sha256"]:
    print("FINGERPRINT")
elif args[0] == "--smoke-test":
    print("rendered 2 page(s)")
else:
    if os.environ.get("PDFER_TESSDATA") or os.environ.get("TESSDATA_PREFIX"):
        sys.exit(9)
    path = pathlib.Path(args[args.index("--out") + 1])
    path.write_text("Hello scanned world 12345" if "--ocr-lang" in args else "Text content")
'''.replace("FINGERPRINT", FINGERPRINT)


@unittest.skipUnless(PWSH and os.name == "posix", "requires PowerShell on POSIX for command doubles")
class WindowsPackageGateTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.package = Path(self.tmp.name) / "package with spaces"
        self.package.mkdir()
        for name in ("PDFer.exe", "pdfer_pdf2md.exe"):
            path = self.package / name
            path.write_text(MOCK)
            path.chmod(0o755)
        (self.package / "pdfer-version.txt").write_text("1.0.1-rc10\n")
        (self.package / "pdfer-source-sha256.txt").write_text(FINGERPRINT + "\n")
        (self.package / "pdfer-features.txt").write_text("mupdf=ON\nocr=TRUE\nqt_static=TRUE\n")
        data = self.package / "tessdata"
        data.mkdir()
        sums = []
        for name in ("eng", "chi_sim"):
            content = ("test model " + name).encode()
            (data / f"{name}.traineddata").write_bytes(content)
            sums.append(f"{hashlib.sha256(content).hexdigest()}  {name}.traineddata\n")
        (data / "SHA256SUMS").write_text("".join(sums))
        self.write_manifest()

    def write_manifest(self):
        rows = []
        for path in sorted(self.package.rglob("*")):
            if path.is_file() and path.name != "SHA256SUMS.txt":
                rows.append(f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.relative_to(self.package).as_posix()}\n")
        (self.package / "SHA256SUMS.txt").write_text("".join(rows))

    def check_package(self, expected_error=None):
        env = dict(os.environ, PDFER_TESSDATA="must-be-cleared", TESSDATA_PREFIX="must-be-cleared")
        result = subprocess.run([PWSH, "-NoLogo", "-NoProfile", "-File",
                                 str(ROOT / "tools/check-installed-windows.ps1"),
                                 "-PackageDir", str(self.package), "-ExpectedVersion", "1.0.1-rc10"],
                                env=env, capture_output=True, text=True, timeout=30)
        output = result.stdout + result.stderr
        if expected_error:
            self.assertNotEqual(result.returncode, 0, output)
            self.assertIn(expected_error, output)
        else:
            self.assertEqual(result.returncode, 0, output)
            self.assertIn("[PASS]", output)

    def test_complete_ocr_package_and_cleared_environment(self):
        self.check_package()

    def test_missing_model_is_rejected(self):
        (self.package / "tessdata/eng.traineddata").unlink()
        self.write_manifest()
        self.check_package("eng.traineddata")

    def test_model_corruption_is_rejected_even_with_updated_outer_manifest(self):
        (self.package / "tessdata/eng.traineddata").write_text("corrupt")
        self.write_manifest()
        self.check_package("OCR model checksum failed")

    def test_unlisted_file_is_rejected(self):
        (self.package / "surprise.dll").write_text("unexpected")
        self.check_package("Unlisted package member")

    def test_unrebuilt_binary_is_rejected(self):
        (self.package / "pdfer-source-sha256.txt").write_text("2" * 64)
        self.write_manifest()
        self.check_package("Reader was not rebuilt")

    def test_wrong_converter_version_is_rejected(self):
        path = self.package / "pdfer_pdf2md.exe"
        path.write_text(MOCK.replace("1.0.1-rc10", "1.0.0"))
        self.write_manifest()
        self.check_package("Converter binary version differs")

    def test_success_exit_with_empty_ocr_result_is_rejected(self):
        path = self.package / "pdfer_pdf2md.exe"
        path.write_text(MOCK.replace("Hello scanned world 12345", ""))
        self.write_manifest()
        self.check_package("Packaged OCR did not recognize")

    def test_lean_reader_package_needs_no_converter_or_models(self):
        (self.package / "pdfer_pdf2md.exe").unlink()
        shutil.rmtree(self.package / "tessdata")
        (self.package / "pdfer-features.txt").write_text("mupdf=OFF\nocr=FALSE\nqt_static=TRUE\n")
        self.write_manifest()
        self.check_package()


if __name__ == "__main__":
    unittest.main()
