#!/usr/bin/env python3
"""Fetch the pinned, complete MuPDF source archive for a reproducible build."""
import argparse
import hashlib
from pathlib import Path
import tarfile
import tempfile
import urllib.request

VERSION = "1.27.2"
SHA256 = "553867b135303dc4c25ab67c5f234d8e900a0e36e66e8484d99adc05fe1e8737"
URL = f"https://casper.mupdf.com/downloads/archive/mupdf-{VERSION}-source.tar.gz"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True, help="new parent directory for the source tree")
    parser.add_argument("--archive", type=Path, help="use an already downloaded official archive")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    target = args.out / f"mupdf-{VERSION}-source"
    if target.exists():
        raise SystemExit(f"Refusing to overwrite an existing source tree: {target}")
    with tempfile.TemporaryDirectory(prefix=".pdfer-mupdf-", dir=args.out) as work:
        archive = args.archive or Path(work) / "source.tar.gz"
        if not args.archive:
            with urllib.request.urlopen(URL, timeout=60) as remote, archive.open("wb") as output:
                while block := remote.read(1024 * 1024):
                    output.write(block)
        digest = hashlib.sha256()
        with archive.open("rb") as stream:
            for block in iter(lambda: stream.read(1024 * 1024), b""):
                digest.update(block)
        if digest.hexdigest() != SHA256:
            raise SystemExit("MuPDF archive SHA-256 mismatch")
        extract = Path(work) / "extracted"
        extract.mkdir()
        with tarfile.open(archive) as source:
            source.extractall(extract, filter="data")
        trees = list(extract.iterdir())
        if len(trees) != 1 or not (trees[0] / "include/mupdf/fitz/version.h").is_file():
            raise SystemExit("Unexpected MuPDF archive structure")
        trees[0].rename(target)
    print(target.resolve())


if __name__ == "__main__":
    main()
