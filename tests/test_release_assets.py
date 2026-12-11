"""Exercise the Windows release asset gate without claiming native execution."""
import hashlib
import importlib.util
import json
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("verify_release", ROOT / "tools/verify-release.py")
GATE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(GATE)


@unittest.skipUnless(shutil.which("cmake"), "requires CMake for the real source fingerprint")
class ReleaseAssetTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.work = Path(temp.name)
        self.stage = self.work / "stage"
        self.stage.mkdir()
        source = self.work / "PDFer"
        source.mkdir()
        (source / "CMakeLists.txt").write_text("project(PDFer)\n", encoding="ascii")
        stamp = self.work / "fingerprint.txt"
        self.record = {"version": "1.0.0", "release_url": "https://releases.pdfer.test/1.0.0",
                       "reviewed_by": "Fixture reviewer", "assets": {}}
        self.files = {name: b"Fixture content\n" for name in GATE.REQUIRED_RUNTIME_FILES}
        pe = bytearray(90)
        pe[:2] = b"MZ"
        struct.pack_into("<I", pe, 60, 64)
        pe[64:70] = b"PE\0\0\x64\x86"
        pe[88:90] = b"\x0b\x02"
        self.files["PDFer.exe"] = self.files["pdfer_pdf2md.exe"] = bytes(pe)
        self.files["pdfer-version.txt"] = b"1.0.0\r\n"
        self.files["pdfer-features.txt"] = b"mupdf=ON\nocr=TRUE\nqt_static=TRUE\nplatform=Windows\narch=x86_64\n"
        self.files["SOURCE-INFO.txt"] = ("\ufeffRuntime\r\nSource URL: " + self.record["release_url"]
                                         + "\r\nLicense: AGPL v3\r\n").encode("utf-8")
        self.files["tessdata/SHA256SUMS"] = self.sums({
            name.removeprefix("tessdata/"): data for name, data in self.files.items()
            if name.endswith(".traineddata")
        })
        (source / "resources/tessdata").mkdir(parents=True)
        (source / "resources/tessdata/SHA256SUMS").write_bytes(self.files["tessdata/SHA256SUMS"])
        subprocess.run(["cmake", f"-DPDFER_DIGEST_SOURCE_DIR={source}",
                        f"-DPDFER_DIGEST_OUTPUT={stamp}", "-P", str(GATE.SOURCE_DIGEST_MODULE)],
                       check=True)
        self.files["pdfer-source-sha256.txt"] = stamp.read_bytes()
        notices = []
        for component in ("qt", "mupdf"):
            body = b"Fixture LICENSE\n"
            self.files[f"THIRD-PARTY-NOTICES/{component}/LICENSE"] = body
            notices.append({"component": component, "path": "LICENSE", "bytes": len(body),
                            "sha256": hashlib.sha256(body).hexdigest()})
        self.files["THIRD-PARTY-NOTICES/NOTICE-MANIFEST.json"] = json.dumps({"notices": notices}).encode()
        self.project_files = {
            "PDFer/CMakeLists.txt": (source / "CMakeLists.txt").read_bytes(),
            "PDFer/resources/tessdata/SHA256SUMS": self.files["tessdata/SHA256SUMS"],
        }
        self.write_zip("project_source", "PDFer-1.0.0-source.zip", self.project_files)
        for role in ("qt_source", "mupdf_source"):
            self.write_zip(role, role + ".zip", {"LICENSE": b"Fixture license"})
        for role in ("build_record", "native_validation", "modified_qt_validation", "security_review"):
            path = self.stage / (role + ".txt")
            path.write_text("Fixture evidence", encoding="ascii")
            self.record_asset(role, path)
        self.write_runtime()

    @staticmethod
    def sums(files):
        return "".join(f"{hashlib.sha256(data).hexdigest()}  {name}\r\n"
                       for name, data in sorted(files.items())).encode("ascii")

    def record_asset(self, role, path):
        self.record["assets"][role] = {"file": path.name,
                                       "sha256": hashlib.sha256(path.read_bytes()).hexdigest()}

    def write_zip(self, role, name, files):
        path = self.stage / name
        with ZipFile(path, "w") as archive:
            for filename, data in files.items():
                archive.writestr(filename, data)
        self.record_asset(role, path)

    def write_runtime(self):
        files = dict(self.files, **{"SHA256SUMS.txt": self.sums(self.files)})
        self.write_zip("runtime", "PDFer-1.0.0-windows-x64.zip",
                       {"PDFer-1.0.0/" + name: data for name, data in files.items()})

    def verify(self):
        GATE.verify_release(self.stage, self.record, "cmake")

    def test_matching_release_assets(self):
        self.verify()

    def test_missing_native_validation(self):
        (self.stage / "native_validation.txt").unlink()
        with self.assertRaisesRegex(ValueError, "Missing or empty release asset"):
            self.verify()

    def test_dynamic_runtime_rejected(self):
        self.files["Qt6Core.dll"] = b"Unexpected dependency"
        self.write_runtime()
        with self.assertRaisesRegex(ValueError, "contains a Qt or MuPDF DLL"):
            self.verify()

    def test_changed_dependency_notices(self):
        self.files["THIRD-PARTY-NOTICES/qt/LICENSE"] = b"Changed notice"
        self.write_runtime()
        with self.assertRaisesRegex(ValueError, "Dependency notice checksum mismatch"):
            self.verify()

    def test_changed_project_source(self):
        self.project_files["PDFer/CMakeLists.txt"] = b"project(Changed)\n"
        self.write_zip("project_source", "PDFer-1.0.0-source.zip", self.project_files)
        with self.assertRaisesRegex(ValueError, "runtime fingerprint differ"):
            self.verify()

    def test_wrong_runtime_source_url(self):
        self.files["SOURCE-INFO.txt"] = b"Source URL: https://releases.pdfer.test/other\r\n"
        self.write_runtime()
        with self.assertRaisesRegex(ValueError, "recorded public release URL"):
            self.verify()

    def test_missing_qt_source(self):
        del self.record["assets"]["qt_source"]
        with self.assertRaisesRegex(ValueError, "requires these asset roles"):
            self.verify()

    def test_zip_path_traversal(self):
        self.files["../unexpected.txt"] = b"Unexpected path"
        self.write_runtime()
        with self.assertRaisesRegex(ValueError, "Unsafe ZIP member"):
            self.verify()

    def test_rehashed_non_executable(self):
        self.files["PDFer.exe"] = b"Not a Windows executable"
        self.write_runtime()
        with self.assertRaisesRegex(ValueError, "Expected an x64 Windows executable"):
            self.verify()

    def test_rehashed_replacement_ocr_model(self):
        self.files["tessdata/eng.traineddata"] = b"Replacement model"
        self.files["tessdata/SHA256SUMS"] = self.sums({
            name.removeprefix("tessdata/"): data for name, data in self.files.items()
            if name.endswith(".traineddata")
        })
        self.write_runtime()
        with self.assertRaisesRegex(ValueError, "Runtime OCR models differ from the project"):
            self.verify()
