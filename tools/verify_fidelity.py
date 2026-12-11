#!/usr/bin/env python3
"""Verify a PDFer native PDF -> Markdown -> DOCX -> PDF conversion."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
from zipfile import ZipFile

import pymupdf

from pdf_roundtrip import word_part_names, checked_path, digest_file, json_bytes, verify_word_parts


def samples_match(a, b):
    return (a.width, a.height, a.n, a.samples_mv) == (b.width, b.height, b.n, b.samples_mv)


def poppler_digest(executable, pdf, page, target):
    subprocess.run([executable, "-r", "288", "-f", str(page), "-l", str(page),
                    "-singlefile", str(pdf), str(target)], check=True)
    return digest_file(target.with_suffix(".ppm"))


def verify(args):
    bundle = args.bundle.resolve(strict=True)
    manifest = json.loads((bundle / "roundtrip.json").read_text(encoding="utf-8"))
    layout = manifest["layout"]
    pages = layout["pages"]
    dpi = layout["dpi"]
    native_vector = checked_path(bundle, layout["vector_pdf"])
    expected = digest_file(args.original)
    for pdf in (native_vector, args.vector_pdf, args.restored_pdf):
        if digest_file(pdf) != expected:
            raise ValueError(f"Original PDF SHA-256 differs from {pdf}.")
    report = {"pages": len(pages), "dpi": dpi, "source_sha256": expected,
              "native_vector_and_restored_match_source": True,
              "native_preview_pixels_equal": 0, "docx_png_bytes_equal": 0,
              "focus_288_dpi": [], "pymupdf": pymupdf.VersionBind}
    focus = set(args.focus_pages)
    if any(page < 1 or page > len(pages) for page in focus):
        raise ValueError("A focus page is outside the source PDF.")
    if args.writer_pdf:
        report["writer_pdf"] = {"focus_pages": []}
    with ZipFile(args.docx) as docx, pymupdf.open(args.original) as original:
        verify_word_parts(docx)
        stored = json.loads(docx.read(word_part_names(docx)["layout"]))
        if stored["dpi"] != dpi or len(original) != len(pages) or len(stored["pages"]) != len(pages):
            raise ValueError("Page count or preview DPI differs.")
        for number, (page, item, word_item) in enumerate(zip(original, pages, stored["pages"]), 1):
            if (item["index"] != number or word_item["index"] != number
                    or item["width_pt"] != word_item["width_pt"]
                    or item["height_pt"] != word_item["height_pt"]):
                raise ValueError(f"Document page metadata differs at page {number}.")
            preview = checked_path(bundle, item["image"])
            word_png = docx.read(word_item["member"])
            if hashlib.sha256(word_png).hexdigest() != digest_file(preview):
                raise ValueError(f"DOCX PNG differs from the native preview on page {number}.")
            report["docx_png_bytes_equal"] += 1
            native = pymupdf.Pixmap(preview)
            expected_pixels = page.get_pixmap(matrix=pymupdf.Matrix(dpi / 72, dpi / 72), alpha=False)
            if not samples_match(native, expected_pixels):
                raise ValueError(f"Native preview pixels differ from the source PDF on page {number}.")
            report["native_preview_pixels_equal"] += 1

    poppler = shutil.which("pdftoppm")
    with tempfile.TemporaryDirectory() as tmp, pymupdf.open(args.original) as original, pymupdf.open(args.vector_pdf) as vector:
        for number in sorted(focus):
            before, after = original[number - 1], vector[number - 1]
            before_pixels = before.get_pixmap(dpi=288, alpha=False)
            after_pixels = after.get_pixmap(dpi=288, alpha=False)
            if not samples_match(before_pixels, after_pixels) or before.get_text("rawdict") != after.get_text("rawdict"):
                raise ValueError(f"Glyphs, images or pixels differ on focus page {number}.")
            item = {"page": number, "mupdf_pixels_equal": True, "text_and_image_geometry_equal": True}
            if poppler:
                left = poppler_digest(poppler, args.original, number, Path(tmp) / "before")
                right = poppler_digest(poppler, args.vector_pdf, number, Path(tmp) / "after")
                if left != right:
                    raise ValueError(f"Poppler pixels differ on focus page {number}.")
                item["poppler_pixels_equal"] = True
            report["focus_288_dpi"].append(item)

    if args.writer_pdf:
        with pymupdf.open(args.writer_pdf) as writer, pymupdf.open(args.original) as original:
            report["writer_pdf"]["pages"] = len(writer)
            if len(writer) != len(pages):
                raise ValueError("LibreOffice fixed-layout PDF page count differs.")
            for number in sorted(focus):
                page = writer[number - 1]
                preview = pymupdf.Pixmap(checked_path(bundle, pages[number - 1]["image"]))
                expected_image = (preview.width, preview.height, preview.n, preview.digest)
                # Writer may place a shared resource dictionary on every page.
                # Image info hashes only the images drawn on the current page.
                placements = [image["bbox"] for image in page.get_image_info(hashes=True)
                              if (image["width"], image["height"], image["colorspace"], image["digest"])
                              == expected_image]
                placement_error = max((abs(a - b) for box in placements for a, b in zip(box, page.rect)),
                                      default=None)
                bounds = [round(abs(a - b), 6) for a, b in zip(page.rect, original[number - 1].rect)]
                writer_pixels = page.get_pixmap(matrix=pymupdf.Matrix(dpi / 72, dpi / 72), alpha=False)
                report["writer_pdf"]["focus_pages"].append(
                    {"page": number, "image_samples_equal": bool(placements),
                     "image_placement_max_delta_pt": placement_error,
                     "page_bounds_max_delta_pt": max(bounds),
                     "rendered_pixels_equal": samples_match(preview, writer_pixels)})
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("original", "bundle", "docx", "vector-pdf", "restored-pdf", "out"):
        parser.add_argument("--" + flag, type=Path, required=True)
    parser.add_argument("--writer-pdf", type=Path)
    parser.add_argument("--focus-pages", nargs="*", type=int, default=[])
    args = parser.parse_args()
    report = verify(args)
    with args.out.open("xb") as output:
        output.write(json_bytes(report))


if __name__ == "__main__":
    main()
