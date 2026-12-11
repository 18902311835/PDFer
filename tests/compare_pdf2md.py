#!/usr/bin/env python3
"""Compare the no-OCR executable with a supplied copy of qtnp_pdf2md.py."""
import argparse
import difflib
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

import pymupdf


def run(command):
    process = subprocess.run(command, check=True, capture_output=True, encoding="utf-8")
    return json.loads(next(line[6:] for line in process.stdout.splitlines()
                           if line.startswith("STATS=")))


def manifest(output):
    directory = output.with_name(output.stem + "_images")
    path = directory / "_manifest.json"
    if not path.exists():
        return None
    data = json.loads(path.read_text(encoding="utf-8"))
    for asset in data["assets"]:
        blob = (directory / asset["file"]).read_bytes()
        if asset["bytes"] != len(blob) or asset["sha256"] != hashlib.sha256(blob).hexdigest():
            raise ValueError(f"{path}: invalid asset digest for {asset['file']}")
        if asset["file"].endswith(".png"):
            # MuPDF releases and zlib builds can encode the same pixels differently.
            pix = pymupdf.Pixmap(str(directory / asset["file"]))
            asset["sha256"] = hashlib.sha256(pix.samples).hexdigest()
            asset.pop("bytes")
    return data


def extra_fixture(path):
    doc = pymupdf.open()
    pix = pymupdf.Pixmap(pymupdf.csRGB, pymupdf.IRect(0, 0, 10, 10), False)
    pix.set_rect(pix.irect, (45, 110, 160))
    image = pix.tobytes("png")
    for index in range(3):
        page = doc.new_page(width=400, height=500)
        page.insert_text((40, 25), f"Manual · revision {index + 1}", fontsize=9)
        page.insert_text((40, 85), "Reading order and image reuse in a digital PDF.")
        page.insert_text((40, 475), f"Page {index + 1}", fontsize=9)
        page.insert_image(pymupdf.Rect(50, 110, 60, 120), stream=image)
        if index == 1:
            # The raw image extends outside the visible PDF page.
            page.insert_image(pymupdf.Rect(-5, 145, 5, 155), stream=image)
    page = doc.new_page(width=400, height=500)
    page.insert_image(page.rect, stream=image)
    page.set_rotation(90)
    doc.new_page(width=400, height=500)
    page = doc[0]
    page.insert_link({"kind": pymupdf.LINK_GOTO,
                      "from": page.search_for("Reading order")[0], "page": 2})
    doc.set_toc([[1, "Document", 1], [2, "Scanned page", 4]])
    doc.save(path)
    doc.close()


def compare(native, reference, pdf, flags, scratch):
    cpp = scratch / "cpp" / "result.md"
    py = scratch / "py" / "result.md"
    expected = run([sys.executable, str(reference), str(pdf), "--out", str(py), *flags])
    actual = run([str(native), str(pdf), "--out", str(cpp), *flags])
    expected_md, actual_md = (path.read_text(encoding="utf-8").splitlines(keepends=True)
                              for path in (py, cpp))
    label = f"{pdf.name} {' '.join(flags)}".strip()
    passed = True
    if expected_md != actual_md:
        print("".join(difflib.unified_diff(expected_md, actual_md, "Python", "C++")), end="")
        passed = False
    if expected != actual:
        print(f"Python stats: {expected}\nC++ stats:   {actual}")
        passed = False
    expected_manifest, actual_manifest = manifest(py), manifest(cpp)
    if expected_manifest != actual_manifest:
        expected_json = json.dumps(expected_manifest, ensure_ascii=False, indent=2, sort_keys=True)
        actual_json = json.dumps(actual_manifest, ensure_ascii=False, indent=2, sort_keys=True)
        print("\n".join(difflib.unified_diff(expected_json.splitlines(), actual_json.splitlines(),
                                            "Python manifest", "C++ manifest", lineterm="")))
        passed = False
    print(f"{'PASS' if passed else 'FAIL'} {label}")
    return passed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("native", type=Path, help="pdfer_pdf2md executable")
    parser.add_argument("reference", type=Path, help="qtnp_pdf2md.py")
    args = parser.parse_args()
    native, reference = args.native.resolve(strict=True), args.reference.resolve(strict=True)
    fixtures = Path(__file__).resolve().parent / "data"
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        extra = root / "sample-chrome-and-images.pdf"
        extra_fixture(extra)
        cases = [(fixtures / f"sample{stem}.pdf", []) for stem in
                 ("", "-rich", "-enhanced", "-inline", "-navigation", "-word-table", "-scanned")]
        cases.extend([
            (fixtures / "sample-encrypted.pdf", ["--password", "pdfer"]),
            (fixtures / "sample-enhanced.pdf", ["--no-tables", "--no-toc", "--page-breaks"]),
            (fixtures / "sample-scanned.pdf", ["--no-images", "--render-empty-pages"]),
            (fixtures / "sample-scanned.pdf", ["--no-images", "--no-manifest"]),
            (fixtures / "sample-enhanced.pdf", ["--no-manifest"]),
            (extra, []),
            (extra, ["--keep-chrome", "--render-empty-pages", "--page-breaks"]),
        ])
        success = True
        for index, (pdf, flags) in enumerate(cases):
            success = compare(native, reference, pdf, flags, root / str(index)) and success
        return 0 if success else 1


if __name__ == "__main__":
    raise SystemExit(main())
