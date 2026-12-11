"""Tests the archive path using Pandoc and a small deterministic extractor."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from types import SimpleNamespace
from unittest.mock import patch
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parent.parent
TOOL = ROOT / "tools" / "pdf_roundtrip.py"
EXAMPLE = ROOT / "tests" / "data" / "sample.pdf"


class PdfRoundTripTests(unittest.TestCase):
    def run_tool(self, *args, ok=True):
        result = subprocess.run([sys.executable, str(TOOL), *map(str, args)],
                                capture_output=True, text=True, encoding="utf-8")
        if ok:
            self.assertEqual(result.returncode, 0, result.stderr)
        else:
            self.assertNotEqual(result.returncode, 0, result.stdout)
        return result

    def test_exact_output_race_preserves_the_existing_pdf(self):
        spec = importlib.util.spec_from_file_location("roundtrip", TOOL)
        roundtrip = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(roundtrip)
        operation = "rename" if os.name == "nt" else "link"
        publish = getattr(os, operation)
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            output = directory / "restored.pdf"

            def publish_after_another_writer(staged, path):
                Path(path).write_bytes(b"user PDF")
                return publish(staged, path)

            with patch.object(roundtrip.os, operation, side_effect=publish_after_another_writer):
                with self.assertRaises(FileExistsError):
                    with roundtrip.atomic_output(output, exclusive=True) as staged:
                        staged.write_bytes(b"archived PDF")
            self.assertEqual(output.read_bytes(), b"user PDF")
            self.assertEqual(list(directory.iterdir()), [output])

    @unittest.skipUnless(shutil.which("pandoc"), "requires pandoc")
    def test_round_trip_and_modified_content(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            extractor = directory / "extractor.py"
            extractor.write_text(
                "from pathlib import Path\nimport sys\n"
                "Path(sys.argv[sys.argv.index('--out') + 1]).write_text("
                "'<a id=\"page-1\"></a>\\n\\n# Example heading\\n\\n[Page 1](#page-1)\\n',"
                "encoding='utf-8')\n",
                encoding="utf-8")
            bundle = directory / "Markdown bundle"
            self.run_tool("pdf-to-md", EXAMPLE, "--out", bundle, "--reference-script", extractor)
            markdown = bundle / "sample.md"
            word = directory / "editable.docx"
            restored = directory / "restored.pdf"
            self.run_tool("md-to-docx", markdown, "--out", word)
            self.run_tool("docx-to-pdf", word, "--out", restored)
            self.assertEqual(restored.read_bytes(), EXAMPLE.read_bytes())
            result = self.run_tool("docx-to-pdf", word, "--out", restored, ok=False)
            self.assertIn("Choose a new PDF output", result.stderr)
            self.assertEqual(restored.read_bytes(), EXAMPLE.read_bytes())

            changed = directory / "changed.docx"
            with ZipFile(word) as original, ZipFile(changed, "w") as modified:
                for name in original.namelist():
                    data = original.read(name)
                    if name == "word/document.xml":
                        self.assertIn(b'Example heading', data)
                        self.assertIn(b'w:name="page-1"', data)
                        data = data.replace(b"Example heading", b"Edited heading")
                    modified.writestr(name, data)
            result = self.run_tool("docx-to-pdf", changed, "--out", restored, ok=False)
            self.assertIn("DOCX package changed", result.stderr)
            self.assertEqual(restored.read_bytes(), EXAMPLE.read_bytes())

            markdown.write_text("# Changed Markdown\n", encoding="utf-8")
            self.assertIn("Bundle member changed", self.run_tool(
                "md-to-docx", markdown, "--out", word, ok=False).stderr)
            self.run_tool("md-to-docx", markdown, "--out", changed, "--editable-only")
            with ZipFile(changed) as docx:
                self.assertIn(b"Changed Markdown", docx.read("word/document.xml"))
                self.assertNotIn("pdferRoundTrip/original.pdf", docx.namelist())

            if shutil.which("soffice"):
                rendered = directory / "normal.pdf"
                self.run_tool("docx-to-pdf", word, "--out", rendered, "--reflow")
                self.assertTrue(rendered.read_bytes().startswith(b"%PDF-"))
                self.assertNotEqual(restored.read_bytes(), rendered.read_bytes())


    @unittest.skipUnless(importlib.util.find_spec("docx") and importlib.util.find_spec("pymupdf"),
                         "requires python-docx and PyMuPDF")
    def test_fixed_layout_matches_native_images(self):
        import pymupdf
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            bundle = directory / "bundle"
            bundle.mkdir()
            original = bundle / "original.pdf"
            markdown = bundle / "book.md"
            markdown.write_text("# Editable text\n", encoding="utf-8")
            visual = bundle / "book-layout.md"
            pages = []
            with pymupdf.open() as source:
                for i, (width, height) in enumerate(((400, 600), (600, 400)), 1):
                    page = source.new_page(width=width, height=height)
                    page.insert_text((40, 100), f"Equation and figure on page {i}")
                    page.draw_rect((55, 115, 140, 180), color=(0, 0, 0), fill=(0.2, 0.6, 0.3))
                    name = f"layout-page-{i}.png"
                    page.get_pixmap(matrix=pymupdf.Matrix(2, 2), alpha=False).save(bundle / name)
                    pages.append({"index": i, "image": name, "width_pt": width, "height_pt": height})
                source.save(original)
                vector = bundle / "vector-layout.pdf"
                with pymupdf.open() as copy:
                    copy.insert_pdf(source)
                    copy.save(vector)
            visual.write_text("\n\n".join(f"![Page {p['index']}]({p['image']})" for p in pages),
                              encoding="utf-8")
            files = {p.name: {"bytes": p.stat().st_size,
                              "sha256": hashlib.sha256(p.read_bytes()).hexdigest()}
                     for p in bundle.iterdir()}
            manifest = {"version": 1, "markdown": markdown.name, "source": original.name,
                        "source_name": original.name, "files": files,
                        "layout": {"markdown": visual.name, "dpi": 144, "pages": pages,
                                   "vector_pdf": vector.name}}
            (bundle / "roundtrip.json").write_text(json.dumps(manifest), encoding="utf-8")
            word = directory / "layout.docx"
            layout_pdf = directory / "layout.pdf"
            restored = directory / "restored.pdf"
            self.run_tool("md-to-docx", visual, "--out", word, "--fixed-layout")
            self.run_tool("docx-to-pdf", word, "--out", layout_pdf, "--layout-pdf")
            self.run_tool("docx-to-pdf", word, "--out", restored)
            vector_output = directory / "vector-output.pdf"
            self.run_tool("docx-to-pdf", word, "--out", vector_output, "--vector-pdf")
            self.assertEqual(vector_output.read_bytes(), vector.read_bytes())
            with pymupdf.open(vector_output) as pdf:
                self.assertIn("Equation and figure", pdf[0].get_text())
                self.assertTrue(pdf[0].get_drawings())
            self.assertEqual(restored.read_bytes(), original.read_bytes())
            self.assertNotEqual(layout_pdf.read_bytes(), original.read_bytes())
            with pymupdf.open(layout_pdf) as pdf:
                self.assertEqual(len(pdf), len(pages))
                for page, item in zip(pdf, pages):
                    self.assertEqual(tuple(page.rect), (0, 0, item["width_pt"], item["height_pt"]))
                    rendered = page.get_pixmap(matrix=pymupdf.Matrix(2, 2), alpha=False)
                    native = pymupdf.Pixmap(bundle / item["image"])
                    self.assertEqual(rendered.samples, native.samples)

            changed = directory / "changed-layout.docx"
            with ZipFile(word) as package, ZipFile(changed, "w") as rewritten:
                layout = json.loads(package.read("pdferRoundTrip/layout.json"))
                first_image = layout["pages"][0]["member"]
                for name in package.namelist():
                    content = package.read(name)
                    rewritten.writestr(name, content + b"tampered" if name == first_image else content)
            self.assertIn("DOCX package changed at", self.run_tool(
                "docx-to-pdf", changed, "--out", layout_pdf, "--layout-pdf", ok=False).stderr)

            if shutil.which("soffice"):
                word_pdf = directory / "word.pdf"
                self.run_tool("docx-to-pdf", word, "--out", word_pdf, "--reflow")
                with pymupdf.open(word_pdf) as pdf:
                    self.assertEqual(len(pdf), len(pages))
                    for page, item in zip(pdf, pages):
                        # The Writer exporter rounds paper sizes internally.
                        self.assertAlmostEqual(page.rect.width, item["width_pt"], delta=0.03)
                        self.assertAlmostEqual(page.rect.height, item["height_pt"], delta=0.03)
                        self.assertTrue(page.get_images())


    @unittest.skipUnless(os.environ.get("PDFER_NATIVE_CONVERTER") and importlib.util.find_spec("pymupdf"),
                         "requires PDFER_NATIVE_CONVERTER and PyMuPDF")
    def test_native_clipped_image_uses_visible_composite(self):
        import pymupdf
        converter = Path(os.environ["PDFER_NATIVE_CONVERTER"]).resolve(strict=True)
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            source = work / "crop.pdf"
            with pymupdf.open() as pdf:
                page = pdf.new_page(width=240, height=240)
                page.insert_text((80, 60), "Caption")
                tile = pymupdf.Pixmap(pymupdf.csRGB, (0, 0, 20, 20), False)
                tile.set_rect(tile.irect, (255, 25, 0))
                page.insert_image((20, 90, 120, 200), pixmap=tile)
                page.set_cropbox(pymupdf.Rect(70, 0, 240, 240))
                pdf.save(source)

            md = work / "crop.md"
            subprocess.run([str(converter), str(source), "--out", str(md)], check=True, capture_output=True)
            assets = md.with_name("crop_images")
            manifest = json.loads((assets / "_manifest.json").read_text(encoding="utf-8"))
            self.assertTrue(manifest["pages"][0]["image_composite"])
            self.assertNotIn("Caption", md.read_text(encoding="utf-8"))
            self.assertIn("composite-page-1.png", md.read_text(encoding="utf-8"))
            self.assertIn("Caption", manifest["pages"][0]["extracted_markdown"])
            self.assertEqual(sorted(path.name for path in assets.iterdir()),
                             ["_manifest.json", "composite-page-1.png"])
            with pymupdf.open(source) as pdf:
                original = pdf[0].get_pixmap(dpi=144)
                exported = pymupdf.Pixmap(assets / "composite-page-1.png")
                self.assertEqual(original.samples, exported.samples)

    @unittest.skipUnless(importlib.util.find_spec("pymupdf"), "requires PyMuPDF")
    def test_vector_validation_detects_lost_annotation(self):
        import pymupdf
        spec = importlib.util.spec_from_file_location("roundtrip", TOOL)
        roundtrip = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(roundtrip)
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "source.pdf"
            vector = Path(tmp) / "vector.pdf"
            with pymupdf.open() as pdf:
                page = pdf.new_page(width=300, height=400)
                page.insert_text((40, 50), "Content")
                annot = page.add_rect_annot(pymupdf.Rect(50, 120, 90, 180))
                annot.set_colors(stroke=(1, 0, 0))
                annot.update()
                pdf.save(source)
                with pymupdf.open() as copy:
                    copy.insert_pdf(pdf, annots=False)
                    copy.save(vector)
            with self.assertRaisesRegex(ValueError, "changed visible content on page 1"):
                roundtrip.verify_vector_pages(source, vector, 144, 1)

    @unittest.skipUnless(shutil.which("pandoc"), "requires pandoc")
    def test_docx_uses_verified_snapshot_when_live_bundle_changes(self):
        spec = importlib.util.spec_from_file_location("roundtrip", TOOL)
        roundtrip = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(roundtrip)
        with tempfile.TemporaryDirectory() as tmp:
            bundle = Path(tmp) / "result"
            bundle.mkdir()
            markdown = bundle / "book.md"
            source = bundle / "book.pdf"
            image = bundle / "picture.png"
            original_image = (ROOT / "resources" / "app.png").read_bytes()
            original_pdf = EXAMPLE.read_bytes()
            markdown.write_text("# Verified body\n\n![Picture](picture.png)\n", encoding="utf-8")
            source.write_bytes(original_pdf)
            image.write_bytes(original_image)
            members = {path.name: roundtrip.file_record(path) for path in (markdown, source, image)}
            (bundle / roundtrip.MANIFEST).write_bytes(roundtrip.json_bytes({
                "version": 1, "markdown": markdown.name, "source": source.name,
                "source_name": source.name, "files": members,
            }))
            file_record = roundtrip.file_record

            def record_then_edit_live_bundle(path):
                record = file_record(path)
                if path.name == image.name:
                    markdown.write_text("# Unverified body\n\n![Picture](picture.png)\n", encoding="utf-8")
                    image.write_bytes((ROOT / "resources" / "linux" / "icons" / "pdfer-16.png").read_bytes())
                    source.write_bytes(original_pdf + b"\nmodified concurrently\n")
                return record

            output = Path(tmp) / "output.docx"
            with patch.object(roundtrip, "file_record", side_effect=record_then_edit_live_bundle):
                roundtrip.md_to_docx(SimpleNamespace(input=markdown, out=output, editable_only=False,
                                                     fixed_layout=False, pandoc="pandoc"))
            with ZipFile(output) as word:
                document = word.read("word/document.xml")
                self.assertIn(b"Verified body", document)
                self.assertNotIn(b"Unverified body", document)
                self.assertEqual(word.read(roundtrip.WORD_SOURCE), original_pdf)
                self.assertIn(original_image, [word.read(name) for name in word.namelist()
                                               if name.startswith("word/media/")])


if __name__ == "__main__":
    unittest.main()
