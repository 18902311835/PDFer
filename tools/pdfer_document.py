#!/usr/bin/env python3
"""PDFer document profile: native-text Markdown, vector pages and exact PNG references.

No OCR is used. Ordinary Markdown reflows native text; original formulas and
artwork remain in the page assets. This does not infer editable LaTeX from PDF.
"""
import argparse
from contextlib import ExitStack
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import struct
import sys
import tempfile
from urllib.parse import quote
import uuid
import zlib

import pymupdf

PROFILE = "pdfer.document/1"
MARKER = '<!-- PDFerDocument v1 manifest="{manifest}" -->'
ASSET_BLOCK_SIZE = 1024 * 1024


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def json_bytes(value):
    return (json.dumps(value, ensure_ascii=False, allow_nan=False, separators=(",", ":")) + "\n").encode("utf-8")


def png_bytes(pixmap):
    """Use a lossless grayscale PNG only when all RGB channels are identical."""
    pixels = pixmap.samples
    if pixmap.n != 3 or not (pixels[0::3] == pixels[1::3] == pixels[2::3]):
        return pixmap.tobytes("png")
    gray = pixels[0::3]
    rows = b"".join(b"\x00" + gray[y * pixmap.width:(y + 1) * pixmap.width]
                    for y in range(pixmap.height))
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xffffffff)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", pixmap.width, pixmap.height, 8, 0, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b""))


def portable_links(page):
    def native_value(value):
        if isinstance(value, (pymupdf.Rect, pymupdf.Point, pymupdf.Matrix)):
            return list(value)
        return value
    result = []
    for item in page.get_links():
        rect = item.get("from")
        if not rect:
            continue
        link = {"bbox": list(rect * page.rotation_matrix),
                "native": {key: native_value(value) for key, value in item.items()}}
        if item.get("kind") == pymupdf.LINK_GOTO and item.get("page", -1) >= 0:
            link["page"] = item["page"] + 1
        elif item.get("kind") == pymupdf.LINK_URI:
            link["uri"] = item.get("uri", "")
        else:
            link["kind"] = item.get("kind")
            link["name"] = item.get("nameddest", item.get("name", ""))
        result.append(link)
    return result


def markdown_text(text):
    # Preserve the extracted Unicode. Do not reinterpret PDF math fragments as TeX.
    # Keep unidentified control mappings visible rather than putting NULs in MD.
    # Their exact original codes remain in the native-text JSON, next to geometry.
    text = "".join(f"⟦U+{ord(c):04X}⟧" if ord(c) < 32 and c not in "\t\r\n" else c for c in text)
    return re.sub(r"([\\`*_\[\]<>#$|!+\-.])", r"\\\1", text)


def svg_bytes(page):
    # Some PDF fonts map a visible glyph to an XML-forbidden control code.
    # MuPDF puts that code in data-text, although the glyph is an outline.
    # Remove only this redundant metadata; keep every painted path/image.
    import xml.etree.ElementTree as ET
    svg = re.sub(r'\sdata-text="[^"]*"', "", page.get_svg_image(text_as_path=True))
    ET.fromstring(svg)
    return svg.encode("utf-8")


def markdown_toc(toc):
    lines = ["## Document contents", ""]
    for depth, title, page in toc:
        if page > 0:
            lines.append("  " * min(5, max(0, depth - 1)) + "- [" + markdown_text(title) + f"](#page-{page})")
    return lines + [""]


def convert(input_path, markdown_path, dpi=144, password="", progress=None):
    source = Path(input_path).resolve(strict=True)
    output = Path(markdown_path).resolve()
    if source == output or output.suffix.lower() != ".md":
        raise ValueError("Output must be a different .md file")
    if dpi < 72 or dpi > 300:
        raise ValueError("Reference DPI must be between 72 and 300")
    output.parent.mkdir(parents=True, exist_ok=True)
    source_bytes = source.read_bytes()
    source_hash = sha256(source_bytes)
    assets_name = output.stem + "_pdfer_" + source_hash[:12] + "_" + uuid.uuid4().hex[:8]
    assets_final = output.parent / assets_name
    published = False
    with tempfile.TemporaryDirectory(prefix=".pdfer-stage-", dir=output.parent) as temp:
        stage = Path(temp)
        assets = stage / assets_name
        (assets / "pages").mkdir(parents=True)
        records = {}
        def write(relative, data):
            (assets / relative).write_bytes(data)
            records[relative] = {"sha256": sha256(data), "bytes": len(data)}
            return relative
        # Open exactly the bytes preserved in the archive, even if the live input changes.
        with pymupdf.open(stream=source_bytes, filetype="pdf") as document, \
                pymupdf.open(stream=source_bytes, filetype="pdf") as vector_document:
            needs_password = document.needs_pass
            # An empty user password can auto-open an encrypted PDF while its
            # copy permission remains denied. Authenticate even in that case so
            # a supplied owner password can authorize the export independently.
            authenticated = document.authenticate(password)
            if needs_password and not authenticated:
                raise ValueError("PDF password is required or incorrect")
            if not (authenticated & 4) and not document.permissions & pymupdf.PDF_PERM_COPY:
                raise ValueError("This PDF does not permit content copying")
            vector_document.authenticate(password)
            write("original.pdf", source_bytes)
            title = document.metadata.get("title") or next(
                (line.strip() for line in document[0].get_text().splitlines() if line.strip()), source.stem)
            title = title[:160]
            toc = document.get_toc()
            pages = []
            markdown = [MARKER.format(manifest=quote(assets_name + "/document.json", safe="/")),
                        "# " + markdown_text(title), "",
                        "[Original PDF](" + quote(assets_name + "/original.pdf", safe="/") + ")", ""]
            if toc:
                markdown += markdown_toc(toc)
            glyphs = 0
            replacements = 0
            control_characters = 0
            link_count = 0
            for index, page in enumerate(document, 1):
                prefix = f"pages/page-{index:04d}"
                text = page.get_text("text", sort=False)
                raw = page.get_text("rawdict", flags=pymupdf.TEXTFLAGS_RAWDICT & ~pymupdf.TEXT_PRESERVE_IMAGES)
                count = sum(len(span["chars"]) for block in raw["blocks"] for line in block.get("lines", [])
                            for span in line["spans"])
                glyphs += count
                replacements += text.count("\ufffd")
                control_characters += sum(ord(c) < 32 and c not in "\t\r\n" for c in text)
                # SVG extraction can change an image's cached decode/color path in
                # MuPDF. Keep that cache separate from reference raster rendering.
                svg = write(prefix + ".svg", svg_bytes(vector_document[index - 1]))
                pixmap = page.get_pixmap(dpi=dpi, colorspace=pymupdf.csRGB, alpha=False)
                pixels = write(prefix + ".png", png_bytes(pixmap))
                page_links = portable_links(page)
                link_count += len(page_links)
                layer = write(prefix + ".json", json_bytes({"text": text, "raw": raw, "links": page_links}))
                label = page.get_label() or str(index)
                pages.append({"index": index, "label": label, "width_pt": page.rect.width,
                              "height_pt": page.rect.height, "rotation": page.rotation,
                              "rotation_matrix": list(page.rotation_matrix),
                              "svg": svg, "pixels": pixels, "layer": layer,
                              "pixel_width": pixmap.width, "pixel_height": pixmap.height,
                              "text_content": text, "text_sha256": sha256(text.encode("utf-8")),
                              "glyph_count": count})
                markdown += [f"## Page {index}", "",
                             f"[Original page {index}](" + quote(assets_name + "/" + svg, safe="/") + ")", ""]
                for block in page.get_text("blocks", flags=pymupdf.TEXTFLAGS_BLOCKS & ~pymupdf.TEXT_PRESERVE_IMAGES):
                    if len(block) > 6 and block[6] == 0:
                        markdown += [markdown_text(block[4].rstrip("\n")), ""]
                if progress:
                    progress(index, len(document))
            markdown_bytes = ("\n".join(markdown) + "\n").encode("utf-8")
            manifest = {"profile": PROFILE, "version": 1, "title": title, "ocr": False,
                        "reference_dpi": dpi, "source": {"file": "original.pdf", **records["original.pdf"]},
                        "markdown": {"file": output.name, "sha256": sha256(markdown_bytes), "bytes": len(markdown_bytes)},
                        "page_count": len(document), "toc": toc, "pages": pages, "assets": records,
                        "statistics": {"pages": len(document), "glyphs": glyphs, "links": link_count, "replacement_characters": replacements,
                                       "native_control_characters": control_characters, "ocr_pages": 0},
                        "generator": {"name": "PDFer document exporter", "pymupdf": pymupdf.VersionBind},
                        "fidelity": {"source": "byte-identical", "reference_png": f"exact RGB samples at {dpi} DPI",
                                     "svg": "native glyph outlines and artwork; renderer differences must be measured",
                                     "markdown": "native Unicode extraction; control mappings use visible U+XXXX labels; mathematical structure is not inferred"}}
            (assets / "document.json").write_bytes(json_bytes(manifest))
            staged_markdown = stage / output.name
            staged_markdown.write_bytes(markdown_bytes)
        try:
            os.replace(assets, assets_final)
            published = True
            os.replace(staged_markdown, output)
        except BaseException:
            if published:
                shutil.rmtree(assets_final)
            raise
    return output, assets_final, manifest


def checked_asset(root, relative, record):
    if (not isinstance(relative, str) or not relative or "\\" in relative or ":" in relative
            or any(part in ("", ".", "..") for part in relative.split("/"))):
        raise ValueError("Invalid asset path")
    if (not isinstance(record, dict) or type(record.get("bytes")) is not int or record["bytes"] < 0
            or not isinstance(record.get("sha256"), str) or not re.fullmatch(r"[0-9a-f]{64}", record["sha256"])):
        raise ValueError("Invalid asset record")
    candidate = (root / relative).resolve(strict=True)
    if Path(relative).is_absolute() or not candidate.is_relative_to(root.resolve()):
        raise ValueError("Asset is outside the document directory")
    digest = hashlib.sha256()
    length = 0
    with candidate.open("rb") as stream:
        for block in iter(lambda: stream.read(ASSET_BLOCK_SIZE), b""):
            digest.update(block)
            length += len(block)
    if digest.hexdigest() != record["sha256"] or length != record["bytes"]:
        raise ValueError(f"Changed asset: {relative}")
    return candidate


def read_verified_asset(path, record):
    data = path.read_bytes()
    if len(data) != record["bytes"] or sha256(data) != record["sha256"]:
        raise ValueError(f"Changed asset: {path.name}")
    return data


def load_bundle(markdown_path):
    markdown = Path(markdown_path).resolve(strict=True)
    data = markdown.read_bytes()
    match = re.match(rb'<!-- PDFerDocument v1 manifest="([^"]+)" -->\r?\n', data)
    if not match:
        raise ValueError("No PDFer document profile marker")
    from urllib.parse import unquote
    manifest_path = (markdown.parent / unquote(match[1].decode("utf-8"))).resolve(strict=True)
    if not manifest_path.is_relative_to(markdown.parent):
        raise ValueError("Manifest is outside the Markdown directory")
    manifest = json.loads(manifest_path.read_bytes())
    if (not isinstance(manifest, dict) or manifest.get("profile") != PROFILE
            or type(manifest.get("version")) is not int or manifest["version"] != 1 or manifest.get("ocr") is not False):
        raise ValueError("Unsupported profile or OCR state")
    md_record = manifest.get("markdown", {})
    if (not isinstance(md_record, dict) or sha256(data) != md_record.get("sha256")
            or len(data) != md_record.get("bytes")):
        raise ValueError("Markdown changed; original-layout view must be disabled")
    return markdown, manifest_path, manifest


def verified_bundle(markdown_path):
    markdown, manifest_path, manifest = load_bundle(markdown_path)
    root = manifest_path.parent
    records = manifest.get("assets")
    pages = manifest.get("pages")
    count = manifest.get("page_count")
    if (not isinstance(records, dict) or not isinstance(pages, list)
            or type(count) is not int or not 0 < count <= 10000 or len(pages) != count
            or type(manifest.get("reference_dpi")) is not int or not 72 <= manifest["reference_dpi"] <= 300):
        raise ValueError("Invalid document structure")
    files = {relative: checked_asset(root, relative, record) for relative, record in records.items()}
    source_record = manifest.get("source")
    if (not isinstance(source_record, dict) or not isinstance(source_record.get("file"), str)
            or source_record["file"] not in records
            or any(source_record.get(key) != records[source_record["file"]].get(key) for key in ("sha256", "bytes"))):
        raise ValueError("Original PDF must be a registered asset")
    for index, item in enumerate(pages, 1):
        if (not isinstance(item, dict) or type(item.get("index")) is not int or item["index"] != index
                or any(type(item.get(key)) not in (int, float) or not math.isfinite(item[key]) or item[key] <= 0
                       for key in ("width_pt", "height_pt"))
                or item.get("rotation") not in (0, 90, 180, 270)
                or not isinstance(item.get("rotation_matrix"), list) or len(item["rotation_matrix"]) != 6
                or any(type(v) not in (int, float) or not math.isfinite(v) for v in item["rotation_matrix"])
                or any(type(item.get(key)) is not int or item[key] <= 0 for key in ("pixel_width", "pixel_height"))
                or not isinstance(item.get("text_content"), str)
                or sha256(item["text_content"].encode("utf-8")) != item.get("text_sha256")):
            raise ValueError(f"Invalid page metadata: {index}")
        for key in ("svg", "pixels", "layer"):
            relative = item.get(key)
            if not isinstance(relative, str) or relative not in files:
                raise ValueError(f"Unregistered page {key}: {index}")
        layer = json.loads(read_verified_asset(files[item["layer"]], records[item["layer"]]))
        if (not isinstance(layer, dict) or layer.get("text") != item["text_content"]
                or not isinstance(layer.get("raw"), dict) or not isinstance(layer.get("links"), list)):
            raise ValueError(f"Invalid native layer: {index}")
    toc = manifest.get("toc")
    if (not isinstance(toc, list) or any(not isinstance(entry, list) or len(entry) != 3
            or type(entry[0]) is not int or entry[0] < 1 or not isinstance(entry[1], str)
            or type(entry[2]) is not int or not -1 <= entry[2] <= count for entry in toc)):
        raise ValueError("Invalid document contents")
    return markdown, manifest_path, manifest, files


def verify(markdown_path, compare_pages=True, password="", compare_svg=False):
    if compare_svg and not compare_pages:
        raise ValueError("SVG comparison requires verification against the original PDF")
    _, _, manifest, files = verified_bundle(markdown_path)
    records = manifest["assets"]
    source = manifest["source"]
    report = {"profile": PROFILE, "pages": manifest["page_count"], "ocr_pages": 0,
              "native_control_characters": manifest.get("statistics", {}).get("native_control_characters", 0),
              "source_sha256": source["sha256"], "asset_hashes_verified": len(records),
              "native_text_pages_equal": 0, "native_geometry_pages_equal": 0,
              "native_link_pages_equal": 0, "reference_pixel_pages_equal": 0}
    if compare_pages:
        source_data = read_verified_asset(files[source["file"]], source)
        with ExitStack() as stack:
            document = stack.enter_context(pymupdf.open(stream=source_data, filetype="pdf"))
            if document.needs_pass and not document.authenticate(password):
                raise ValueError("Password required to verify the preserved original")
            if len(document) != manifest["page_count"] or len(manifest["pages"]) != len(document):
                raise ValueError("Page count changed")
            if compare_svg:
                generator = manifest.get("generator")
                recorded_version = generator.get("pymupdf") if isinstance(generator, dict) else None
                if recorded_version != pymupdf.VersionBind:
                    raise ValueError("SVG comparison requires the recorded PyMuPDF version: "
                                     f"{recorded_version or 'unknown'} (running {pymupdf.VersionBind})")
                # SVG extraction can change the decoder cache used by raster rendering.
                vector = stack.enter_context(pymupdf.open(stream=source_data, filetype="pdf"))
                vector.authenticate(password)
                report["svg_pages_equal"] = 0
            for index, (page, item) in enumerate(zip(document, manifest["pages"]), 1):
                if ([item["width_pt"], item["height_pt"]] != [page.rect.width, page.rect.height]
                        or item["rotation"] != page.rotation or item["rotation_matrix"] != list(page.rotation_matrix)):
                    raise ValueError(f"Page metadata changed: {index}")
                layer = json.loads(read_verified_asset(files[item["layer"]], records[item["layer"]]))
                if layer["text"] != page.get_text("text", sort=False) or item["text_content"] != layer["text"]:
                    raise ValueError(f"Native text changed: {index}")
                report["native_text_pages_equal"] += 1
                raw = page.get_text("rawdict", flags=pymupdf.TEXTFLAGS_RAWDICT & ~pymupdf.TEXT_PRESERVE_IMAGES)
                if layer["raw"] != raw:
                    # JSON stores coordinate tuples as arrays.
                    if layer["raw"] != json.loads(json.dumps(raw)):
                        raise ValueError(f"Native geometry changed: {index}")
                report["native_geometry_pages_equal"] += 1
                if layer["links"] != portable_links(page):
                    raise ValueError(f"Native links changed: {index}")
                report["native_link_pages_equal"] += 1
                expected = page.get_pixmap(dpi=manifest["reference_dpi"], colorspace=pymupdf.csRGB, alpha=False)
                actual = pymupdf.Pixmap(read_verified_asset(files[item["pixels"]], records[item["pixels"]]))
                if actual.n == 1:
                    actual = pymupdf.Pixmap(pymupdf.csRGB, actual)
                if ((actual.width, actual.height) != (item["pixel_width"], item["pixel_height"])
                        or (actual.width, actual.height, actual.samples_mv)
                        != (expected.width, expected.height, expected.samples_mv)):
                    raise ValueError(f"Reference pixels changed: {index}")
                report["reference_pixel_pages_equal"] += 1
                if compare_svg:
                    actual_svg = read_verified_asset(files[item["svg"]], records[item["svg"]])
                    if actual_svg != svg_bytes(vector[index - 1]):
                        raise ValueError(f"Vector SVG changed: page {index}")
                    report["svg_pages_equal"] += 1
            if manifest["toc"] != document.get_toc():
                raise ValueError("Document contents changed")
    return report


def _write_staged_bytes(handle, data):
    if handle.write(data) != len(data):
        raise OSError("Incomplete output write")
    handle.flush()
    os.fsync(handle.fileno())


def atomic_write(destination, data, overwrite=False):
    """Publish complete bytes; never leave a partial final file on failure."""
    destination = Path(destination).absolute()
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(prefix=".pdfer-write-", dir=destination.parent, delete=False) as handle:
            temporary = Path(handle.name)
            _write_staged_bytes(handle, data)
        if overwrite:
            os.replace(temporary, destination)
        elif os.name == "nt":
            # Windows rename fails if the target exists (unlike POSIX rename).
            os.rename(temporary, destination)
        else:
            # Same-filesystem hard-link publication is atomic and exclusive.
            # Unsupported filesystems fail safely instead of overwriting.
            os.link(temporary, destination)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def write_report(markdown_path, destination, report):
    markdown, manifest_path, manifest = load_bundle(markdown_path)
    destination = Path(destination).resolve()
    root = manifest_path.parent
    if destination == markdown or destination.is_relative_to(root):
        raise ValueError("Report must not replace the Markdown or its document assets")
    if destination.exists():
        # Detect hard-link aliases, in addition to canonical/symlink aliases.
        protected = [markdown, manifest_path] + [root / name for name in manifest["assets"]]
        if any(destination.samefile(path) for path in protected):
            raise ValueError("Report aliases a protected document file")
    atomic_write(destination, json_bytes(report), overwrite=True)


def restore(markdown_path, destination):
    _, _, manifest, files = verified_bundle(markdown_path)
    if Path(destination).suffix.lower() != ".pdf":
        raise ValueError("Restored output must be a new .pdf file")
    source = manifest["source"]
    data = files[source["file"]].read_bytes()
    # The source may have been edited since verified_bundle read it.
    if len(data) != source["bytes"] or sha256(data) != source["sha256"]:
        raise ValueError("Preserved original PDF changed during restore")
    atomic_write(destination, data)
    return source["sha256"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pdf", type=Path, nargs="?")
    parser.add_argument("--out", type=Path)
    parser.add_argument("--dpi", type=int, default=144)
    parser.add_argument("--password", default="")
    parser.add_argument("--verify", type=Path)
    parser.add_argument("--verify-svg", action="store_true",
                        help="With --verify, regenerate and compare each SVG using the recorded PyMuPDF version")
    parser.add_argument("--restore", type=Path, help="Restore the exact original PDF into a new --out file")
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()
    if args.verify_svg and (not args.verify or args.restore):
        parser.error("--verify-svg requires --verify")
    if args.restore:
        if not args.out:
            parser.error("--restore requires --out")
        print("SOURCE_SHA256=" + restore(args.restore, args.out))
        return
    if args.verify:
        report = verify(args.verify, password=args.password, compare_svg=args.verify_svg)
        if args.report:
            write_report(args.verify, args.report, report)
        print(json.dumps(report, ensure_ascii=False))
        return
    if not args.pdf or not args.out:
        parser.error("PDF and --out are required")
    def progress(done, total):
        if done % 25 == 0 or done == total:
            print(f"PROGRESS={done}/{total}", file=sys.stderr, flush=True)
    output, assets, manifest = convert(args.pdf, args.out, args.dpi, args.password, progress)
    print(f"OUTPUT={output}\nASSETS={assets}\nPAGES={manifest['page_count']}\nOCR_PAGES=0")


if __name__ == "__main__":
    main()
