#!/usr/bin/env python3
"""Rebuild only branded QA fixtures; requires PyMuPDF 1.26.6 or newer."""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

import pymupdf

GENERATED = (
    "sample-rich.pdf", "sample-encrypted.pdf", "sample-navigation.pdf",
    "sample-restricted.pdf", "sample-review-encrypted.pdf",
    "sample-signature-field.pdf", "sample-scanned.pdf", "sample-scanned1.pdf",
    "sample-ocr-mixed.pdf",
)
ANNOTATED = ("sample-rich-highlight.pdf", "sample-rich-批注.pdf")


def rebuild(source, output):
    data = source / "tests/data"
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="pdfer-fixtures-") as tmp:
        tmp = Path(tmp)
        shutil.copyfile(data / "sample.pdf", tmp / "sample.pdf")
        (tmp / "generate_fixtures.py").write_text(
            (data / "generate_fixtures.py").read_text(encoding="utf-8"), encoding="utf-8")
        subprocess.run([sys.executable, str(tmp / "generate_fixtures.py")], check=True)
        for name in GENERATED:
            shutil.copyfile(tmp / name, output / name)
        # Keep the original annotation geometry, contents and presentation.
        for name in ANNOTATED:
            with pymupdf.open(stream=(data / name).read_bytes(), filetype="pdf") as old, pymupdf.open(tmp / "sample-rich.pdf") as new:
                for old_page, new_page in zip(old, new):
                    for a in old_page.annots() or []:
                        if a.type[0] == pymupdf.PDF_ANNOT_HIGHLIGHT:
                            quads = [pymupdf.Quad(a.vertices[i:i + 4]) for i in range(0, len(a.vertices), 4)]
                            b = new_page.add_highlight_annot(quads)
                        elif a.type[0] == pymupdf.PDF_ANNOT_TEXT:
                            b = new_page.add_text_annot(a.rect.tl, a.info.get("content", ""),
                                                      icon=a.info.get("name") or "Note")
                            b.set_rect(a.rect)
                        else:
                            raise ValueError(f"Unsupported annotation in {name}: {a.type}")
                        b.set_info(a.info)
                        b.set_flags(a.flags)
                        b.set_colors(a.colors)
                        if a.opacity >= 0:
                            b.set_opacity(a.opacity)
                        b.update()
                        # PyMuPDF normalizes sticky-note rectangles/icons on update.
                        # Restore their exact PDF values after the final update.
                        for key in ("Rect", "Name", "NM"):
                            new.xref_set_key(b.xref, key, old.xref_get_key(a.xref, key)[1])
                        old_ap = old.xref_get_key(a.xref, "AP/N")
                        if old_ap[0] == "xref":
                            source_xref = int(old_ap[1].split()[0])
                            appearance = old.xref_object(source_xref)
                            if re.search(r"\d+\s+\d+\s+R\b", appearance):
                                raise ValueError(f"Appearance has external resources: {name}")
                            appearance_xref = new.get_new_xref()
                            new.update_object(appearance_xref, appearance)
                            new.update_stream(appearance_xref, old.xref_stream(source_xref))
                            new.xref_set_key(b.xref, "AP/N", f"{appearance_xref} 0 R")
                new.save(output / name, garbage=4, deflate=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, help="Write the rebuilt fixtures to this directory")
    args = parser.parse_args()
    source = Path(__file__).resolve().parents[1]
    rebuild(source, (args.out or source / "tests/data").resolve())
