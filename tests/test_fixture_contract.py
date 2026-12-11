#!/usr/bin/env python3
"""Parse PDF fixture semantics so a project rename cannot leave stale binary inputs."""
import json
import hashlib
import importlib.util
import tempfile
from pathlib import Path
import shutil
import subprocess
import unittest

try:
    import pymupdf as pdf
except ImportError:
    pdf = None

ROOT = Path(__file__).resolve().parents[1]
DATA = ROOT / "tests/data"


@unittest.skipUnless(pdf, "requires PyMuPDF")
class FixtureContract(unittest.TestCase):
    def test_encrypted_password(self):
        for password in ("", "wrong-password"):
            with pdf.open(DATA / "sample-encrypted.pdf") as document:
                self.assertTrue(document.needs_pass)
                self.assertFalse(document.authenticate(password), password)
        for password in ("pdfer", "owner"):
            with pdf.open(DATA / "sample-encrypted.pdf") as document:
                self.assertTrue(document.authenticate(password), password)
                self.assertEqual(len(document), 2)
                self.assertIn("PDF reader", document[0].get_text())
                self.assertTrue(document.permissions & pdf.PDF_PERM_COPY)
                self.assertTrue(document.permissions & pdf.PDF_PERM_MODIFY)

    def test_encrypted_content_matches_plain(self):
        plain = DATA / "sample.pdf"
        with pdf.open(plain) as source, pdf.open(DATA / "sample-encrypted.pdf") as encrypted:
            self.assertTrue(encrypted.authenticate("pdfer"))
            self.assertEqual(len(source), len(encrypted))
            for a, b in zip(source, encrypted):
                self.assertEqual(a.get_text(), b.get_text())
                self.assertEqual(tuple(a.rect), tuple(b.rect))
                self.assertEqual(a.rotation, b.rotation)
                self.assertEqual(a.get_pixmap().samples, b.get_pixmap().samples)

    def test_rich_titles_and_styles(self):
        for name in ("sample-rich.pdf", "sample-rich-highlight.pdf", "sample-rich-批注.pdf"):
            with self.subTest(name=name), pdf.open(DATA / name) as document:
                self.assertEqual(len(document), 2)
                text = "".join(page.get_text() for page in document)
                self.assertIn("PDFer 转换测试", text)
                self.assertIn("第二页用来验证跨页处理", text)
                spans = [span for block in document[0].get_text("dict")["blocks"]
                         for line in block.get("lines", []) for span in line["spans"]]
                self.assertTrue(any("PDFer" in s["text"] and s["size"] >= 23 and s["flags"] & 16
                                    for s in spans), "Title must remain bold and heading sized")
                self.assertTrue(document[0].get_images())

    def test_annotations_preserved(self):
        contract = json.loads((DATA / "annotation-contract.json").read_text(encoding="utf-8"))
        for name, expected in contract.items():
            with self.subTest(name=name), pdf.open(DATA / name) as document:
                actual = []
                for page in document:
                    for a in page.annots() or []:
                        actual.append({"page": page.number, "type": a.type[0], "rect": list(a.rect),
                            "vertices": a.vertices, "info": {k: v for k, v in a.info.items() if k != "id"},
                            "colors": a.colors, "flags": a.flags, "opacity": a.opacity,
                            "appearance_sha256": hashlib.sha256(document.xref_stream(
                                int(document.xref_get_key(a.xref, "AP/N")[1].split()[0]))).hexdigest()})
                # JSON normalizes tuple vertices to lists before exact comparison.
                self.assertEqual(json.loads(json.dumps(actual)), expected)

    def test_metadata_navigation_permissions(self):
        for name, password in (("sample-navigation.pdf", ""),
                               ("sample-restricted.pdf", "review"),
                               ("sample-review-encrypted.pdf", "review"),
                               ("sample-signature-field.pdf", "")):
            with self.subTest(name=name), pdf.open(DATA / name) as document:
                if password:
                    self.assertTrue(document.authenticate(password))
                    self.assertFalse(document.permissions & pdf.PDF_PERM_MODIFY)
                    self.assertFalse(document.permissions & pdf.PDF_PERM_COPY)
                    self.assertEqual(bool(document.permissions & pdf.PDF_PERM_ANNOTATE),
                                     name == "sample-review-encrypted.pdf")
                self.assertEqual(document.metadata["title"], "PDFer QA")
                self.assertEqual(len(document), 3)
                self.assertEqual(document[1].rotation, 90)
                self.assertEqual(len(document.get_toc()), 3)
                self.assertEqual(document[0].get_label(), "QC-1")
                if "signature" in name:
                    self.assertTrue(any(w.field_type == pdf.PDF_WIDGET_TYPE_SIGNATURE
                                        for w in document[0].widgets() or []))

    def test_scans_keep_image_only_structure(self):
        for name, count in (("sample-scanned.pdf", 1), ("sample-ocr-mixed.pdf", 4)):
            with self.subTest(name=name), pdf.open(DATA / name) as document:
                self.assertEqual(len(document), count)
                page = document[0 if count == 1 else 2]
                self.assertEqual(page.get_text().strip(), "")
                self.assertTrue(page.get_images())

    @unittest.skipUnless(shutil.which("tesseract"), "tesseract is unavailable")
    def test_scan_visible_brand_via_ocr(self):
        for name, page_number in (("sample-scanned.pdf", 0), ("sample-ocr-mixed.pdf", 2)):
            with self.subTest(name=name), pdf.open(DATA / name) as document:
                image = document[page_number].get_pixmap(dpi=150).tobytes("png")
                result = subprocess.run(["tesseract", "stdin", "stdout", "-l", "eng"],
                                        input=image, capture_output=True, check=True)
                text = result.stdout.decode("utf-8")
                self.assertIn("pdfer", text.lower())
                self.assertIn("Hello scanned world 12345", text)

    def test_all_pdfs_render_without_repair(self):
        for path in sorted(DATA.glob("*.pdf")):
            with self.subTest(name=path.name), pdf.open(path) as document:
                if document.needs_pass:
                    self.assertTrue(document.authenticate("pdfer" if path.name == "sample-encrypted.pdf" else "review"))
                self.assertFalse(document.is_repaired)
                for page in document:
                    pixels = page.get_pixmap(matrix=pdf.Matrix(0.25, 0.25))
                    self.assertGreater(pixels.width, 0)
                    self.assertGreater(pixels.height, 0)


    def test_regenerator_keeps_titles_encryption_and_annotations(self):
        spec = importlib.util.spec_from_file_location("pdfer_regenerate", ROOT / "tools/regenerate-fixtures.py")
        tool = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(tool)
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp)
            tool.rebuild(ROOT, output)
            with pdf.open(output / "sample-encrypted.pdf") as document:
                self.assertTrue(document.authenticate("pdfer"))
                self.assertEqual(len(document), 2)
            for name in tool.ANNOTATED:
                with pdf.open(DATA / name) as original, pdf.open(output / name) as regenerated:
                    self.assertIn("PDFer 转换测试", regenerated[0].get_text())
                    for old_page, new_page in zip(original, regenerated):
                        old_annotations = [(a.type, list(a.rect), a.info, a.vertices) for a in old_page.annots() or []]
                        new_annotations = [(a.type, list(a.rect), a.info, a.vertices) for a in new_page.annots() or []]
                        self.assertEqual(new_annotations, old_annotations)


if __name__ == "__main__":
    unittest.main()
