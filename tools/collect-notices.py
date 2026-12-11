#!/usr/bin/env python3
"""Copy complete notices from the exact Qt/MuPDF source trees used to build."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil


def is_notice(path):
    name = path.name.lower()
    return (name.startswith(("license", "licence", "copying", "notice", "copyright"))
            or name in {"ftl.txt", "leptonica-license.txt"}) and path.suffix.lower() not in {".c", ".cpp", ".h", ".py"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qt-source", type=Path, required=True)
    parser.add_argument("--mupdf-source", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    sources = {"qt": args.qt_source.resolve(strict=True), "mupdf": args.mupdf_source.resolve(strict=True)}
    if not (sources["qt"] / "qtbase").is_dir() or not (sources["qt"] / "qtwebengine").is_dir():
        parser.error("Qt source must contain qtbase and qtwebengine, including PDFium")
    if not (sources["mupdf"] / "include/mupdf/fitz/version.h").is_file():
        parser.error("MuPDF source tree is incomplete")
    if args.out.exists():
        parser.error("output must be a new directory")
    for source in sources.values():
        if args.out.resolve().is_relative_to(source):
            parser.error("output must be outside the dependency source trees")
    records = []
    for component, source in sources.items():
        count = 0
        for original in sorted(source.rglob("*")):
            relative = original.relative_to(source)
            if set(relative.parts) & {".git", "build", "__pycache__"}:
                continue
            if not original.is_file() or original.is_symlink() or not is_notice(original):
                continue
            target = args.out / component / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(original, target)
            records.append({"component": component, "path": relative.as_posix(),
                            "bytes": target.stat().st_size,
                            "sha256": hashlib.sha256(target.read_bytes()).hexdigest()})
            count += 1
        if count == 0:
            raise SystemExit(f"No notices found for {component}; source tree is incomplete")
    (args.out / "NOTICE-MANIFEST.json").write_text(json.dumps({
        "scope": "Notices found in selected dependency sources; compare with the actual linked-component inventory.",
        "notices": records,
    }, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"Collected {len(records)} complete notice files under {args.out}")


if __name__ == "__main__":
    main()
