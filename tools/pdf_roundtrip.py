#!/usr/bin/env python3
"""Editable Markdown/Word conversion with a verified, optional exact PDF restore."""
import argparse
from contextlib import contextmanager
import hashlib
import json
import math
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import subprocess
import sys
import tempfile
from urllib.parse import quote
import xml.etree.ElementTree as ET
from zipfile import ZIP_DEFLATED, BadZipFile, ZipFile

BLOCK_SIZE = 1024 * 1024
MANIFEST = "roundtrip.json"
CONTENTS = "[Content_Types].xml"
RELATIONSHIPS = "_rels/.rels"
WORD_MANIFEST = "pdferRoundTrip/manifest.json"
WORD_SOURCE = "pdferRoundTrip/original.pdf"
WORD_LAYOUT = "pdferRoundTrip/layout.json"
WORD_VECTOR = "pdferRoundTrip/vector-layout.pdf"
WORD_EXCLUDED = {WORD_MANIFEST, WORD_SOURCE}
CT_NS = "http://schemas.openxmlformats.org/package/2006/content-types"
REL_NS = "http://schemas.openxmlformats.org/package/2006/relationships"
PAGE_ANCHOR = re.compile(r'^<a id="(page-\d+)"></a>\s*$', re.MULTILINE)


def digest(stream):
    result = hashlib.sha256()
    for block in iter(lambda: stream.read(BLOCK_SIZE), b""):
        result.update(block)
    return result.hexdigest()


def digest_file(path):
    with path.open("rb") as stream:
        return digest(stream)


def json_bytes(value):
    return (json.dumps(value, ensure_ascii=False, indent=2, sort_keys=True) + "\n").encode("utf-8")


def file_record(path):
    return {"bytes": path.stat().st_size, "sha256": digest_file(path)}


def checked_path(root, name):
    parts = PurePosixPath(name)
    if parts.is_absolute() or not parts.parts or ".." in parts.parts or "\\" in name or ":" in name:
        raise ValueError(f"Invalid bundle member: {name}")
    path = root.joinpath(*parts.parts).resolve(strict=True)
    if not path.is_relative_to(root) or not path.is_file():
        raise ValueError(f"Invalid bundle member: {name}")
    return path


def ensure_different(source, output):
    if output.resolve() == source.resolve() or (output.exists() and source.samefile(output)):
        raise ValueError("Output must differ from input.")


@contextmanager
def atomic_output(output, *, exclusive=False):
    if exclusive and (output.exists() or output.is_symlink()):
        raise FileExistsError(f"Choose a new PDF output; the file already exists: {output}")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".roundtrip-", dir=output.parent) as work:
        staged = Path(work) / output.name
        yield staged
        if not exclusive:
            staged.replace(output)
        elif os.name == "nt":
            staged.rename(output)
        else:
            # POSIX rename can overwrite an existing target; linking is exclusive.
            os.link(staged, output)


def verify_vector_pages(original, vector, dpi, count):
    try:
        import pymupdf
    except ImportError as exc:
        raise ValueError("--vector-pages requires PyMuPDF for page verification.") from exc

    scale = pymupdf.Matrix(dpi / 72, dpi / 72)
    with pymupdf.open(original) as source, pymupdf.open(vector) as copy:
        if len(source) != count or len(copy) != count:
            raise ValueError("Vector layout and source page counts do not match.")
        for number, (before, after) in enumerate(zip(source, copy), 1):
            if before.rect != after.rect:
                raise ValueError(f"Vector layout changed the dimensions of page {number}.")
            original_text = before.get_text()
            if original_text != after.get_text():
                raise ValueError(f"Vector layout changed searchable text on page {number}.")
            original_pixmap = before.get_pixmap(matrix=scale, alpha=False)
            target_pixmap = after.get_pixmap(matrix=scale, alpha=False)
            if ((original_pixmap.width, original_pixmap.height)
                    != (target_pixmap.width, target_pixmap.height)
                    or original_pixmap.samples != target_pixmap.samples):
                raise ValueError(f"Vector layout changed visible content on page {number}; "
                                 "use the PNG layout or the original-PDF restore path.")


def source_layout(bundle, markdown, dpi):
    assets = markdown.with_name(markdown.stem + "_images")
    data = json.loads((assets / "_manifest.json").read_text(encoding="utf-8"))
    pages = []
    previews = {a["file"] for a in data["assets"] if a["kind"] == "fixed-page"}
    lines = []
    for number, record in enumerate(data["pages"], 1):
        preview = record.get("page_preview")
        if record["index"] != number or not preview or preview["dpi"] != dpi or preview["file"] not in previews:
            raise ValueError(f"Missing native page preview for page {number}.")
        relative = (assets / preview["file"]).relative_to(bundle).as_posix()
        checked_path(bundle, relative)
        pages.append({"index": number, "image": relative, "width_pt": preview["width_pt"],
                      "height_pt": preview["height_pt"]})
        lines.extend([f'<a id="page-{number}"></a>', "",
                      f"![Page {number}]({quote(relative, safe='/')})", ""])
    if not pages or len(pages) != data["page_count"]:
        raise ValueError("Page previews do not match the PDF page count.")
    layout = markdown.with_name(markdown.stem + "-layout.md")
    layout.write_text("\n".join(lines), encoding="utf-8")
    return {"markdown": layout.name, "dpi": dpi, "pages": pages}


def pdf_to_md(args):
    source = args.input.resolve(strict=True)
    destination = args.out.absolute()
    if not source.is_file() or source.suffix.lower() != ".pdf":
        raise ValueError("Input must be a PDF file.")
    if destination.exists() or destination.is_symlink():
        raise ValueError("Choose a new directory for the Markdown bundle.")
    destination.parent.mkdir(parents=True, exist_ok=True)

    command = ([str(args.converter.resolve(strict=True))] if args.converter else
               [sys.executable, str(args.reference_script.resolve(strict=True))])
    if args.vector_pages:
        if not args.converter or args.visual_dpi is None:
            raise ValueError("--vector-pages requires the PDFer converter and --visual-dpi.")
        command.append("--vector-pages")
    if args.visual_dpi is not None:
        if not args.converter or args.visual_dpi <= 0:
            raise ValueError("--visual-dpi requires a positive integer and the PDFer converter.")
        command.extend(["--visual-dpi", str(args.visual_dpi)])
    with tempfile.TemporaryDirectory(prefix=".roundtrip-", dir=destination.parent) as work:
        bundle = Path(work) / "bundle"
        bundle.mkdir()
        md = bundle / f"{source.stem}.md"
        payload = bundle / "roundtrip-source" / "original.pdf"
        payload.parent.mkdir()
        # Run the extractor on the same immutable snapshot used for verification.
        staged_source = Path(work) / source.name
        shutil.copyfile(source, staged_source)
        subprocess.run([*command, str(staged_source), "--out", str(md), "--keep-chrome"], check=True)
        with staged_source.open("rb") as pdf:
            if b"%PDF-" not in pdf.read(1024):
                raise ValueError("Input does not have a PDF header.")
        staged_source.replace(payload)
        layout = source_layout(bundle, md, args.visual_dpi) if args.visual_dpi is not None else None
        if args.vector_pages:
            assets = md.with_name(md.stem + "_images")
            native = json.loads((assets / "_manifest.json").read_text(encoding="utf-8"))
            relative = (assets / native["vector_layout"]).relative_to(bundle).as_posix()
            vector = checked_path(bundle, relative)
            verify_vector_pages(payload, vector, args.visual_dpi, len(layout["pages"]))
            layout["vector_pdf"] = relative
        files = {p.relative_to(bundle).as_posix(): file_record(p)
                 for p in sorted(bundle.rglob("*")) if p.is_file()}
        manifest = {"version": 1, "markdown": md.name,
                    "source": payload.relative_to(bundle).as_posix(), "source_name": source.name,
                    "files": files}
        if layout is not None:
            manifest["layout"] = layout
        (bundle / MANIFEST).write_bytes(json_bytes(manifest))
        # Rename the complete bundle only after extraction and hashing succeed.
        if destination.exists() or destination.is_symlink():
            raise ValueError("The output directory already exists.")
        bundle.rename(destination)
    print(f"MARKDOWN={destination / md.name}")
    if layout is not None:
        print(f"LAYOUT={destination / layout['markdown']}")
        if layout is not None and "vector_pdf" in layout:
            print(f"VECTOR={destination / layout['vector_pdf']}")
    print(f"SHA256={files[manifest['source']]['sha256']}")


def snapshot_bundle(markdown, destination, fixed_layout=False):
    root = markdown.parent
    manifest = json.loads((root / MANIFEST).read_text(encoding="utf-8"))
    names = {manifest.get("markdown")}
    if fixed_layout:
        if "layout" not in manifest:
            raise ValueError("Generate the Markdown bundle with --visual-dpi before using --fixed-layout.")
        names.add(manifest["layout"]["markdown"])
    if manifest.get("version") != 1 or markdown.name not in names:
        raise ValueError("This Markdown file does not match its round-trip manifest.")
    files = manifest["files"]
    if markdown.name not in files or manifest["source"] not in files:
        raise ValueError("Round-trip manifest is missing a required file record.")
    for name, expected in files.items():
        original = checked_path(root, name)
        snapshot = destination.joinpath(*PurePosixPath(name).parts)
        snapshot.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(original, snapshot)
        if file_record(snapshot) != expected:
            raise ValueError(f"Bundle member changed: {name}. Use --editable-only for changed Markdown.")
    return manifest, destination / markdown.name, checked_path(destination, manifest["source"])


def add_word_parts(word, out, source, manifest, layout=None, vector=None):
    with ZipFile(word) as original, ZipFile(out, "w", ZIP_DEFLATED, allowZip64=True) as target:
        names = original.namelist()
        if len(names) != len(set(names)) or set(names) & (WORD_EXCLUDED | {WORD_LAYOUT, WORD_VECTOR}):
            raise ValueError("DOCX contains duplicate or reserved package parts.")
        types = ET.fromstring(original.read(CONTENTS))
        parts = {"manifest": (WORD_MANIFEST, "application/json"),
                 "source": (WORD_SOURCE, "application/pdf")}
        if layout is not None:
            parts["layout"] = (WORD_LAYOUT, "application/json")
        if vector is not None:
            parts["vector"] = (WORD_VECTOR, "application/pdf")
        for name, media_type in parts.values():
            ET.SubElement(types, f"{{{CT_NS}}}Override", PartName="/" + name, ContentType=media_type)
        rels = ET.fromstring(original.read(RELATIONSHIPS))
        used = {item.get("Id") for item in rels}
        number = 1
        for kind, (name, _) in parts.items():
            while f"rId{number}" in used:
                number += 1
            used.add(f"rId{number}")
            ET.SubElement(rels, f"{{{REL_NS}}}Relationship", Id=f"rId{number}",
                          Type=f"urn:pdfer:roundtrip:{kind}:1", Target=name)

        ET.register_namespace("", CT_NS)
        types_xml = ET.tostring(types, encoding="utf-8", xml_declaration=True)
        ET.register_namespace("", REL_NS)
        rels_xml = ET.tostring(rels, encoding="utf-8", xml_declaration=True)
        updated = {CONTENTS: types_xml, RELATIONSHIPS: rels_xml}
        hashes = {}
        for name in names:
            data = updated[name] if name in updated else original.read(name)
            target.writestr(name, data)
            hashes[name] = hashlib.sha256(data).hexdigest()
        if layout is not None:
            data = json_bytes(layout)
            target.writestr(WORD_LAYOUT, data)
            hashes[WORD_LAYOUT] = hashlib.sha256(data).hexdigest()
        if vector is not None:
            target.write(vector, WORD_VECTOR)
            with target.open(WORD_VECTOR) as stream:
                hashes[WORD_VECTOR] = digest(stream)
            if hashes[WORD_VECTOR] != manifest["files"][manifest["layout"]["vector_pdf"]]["sha256"]:
                raise ValueError("Vector page resource changed during DOCX creation.")
        source_record = manifest["files"][manifest["source"]]
        target.write(source, WORD_SOURCE)
        with target.open(WORD_SOURCE) as stream:
            if (target.getinfo(WORD_SOURCE).file_size != source_record["bytes"]
                    or digest(stream) != source_record["sha256"]):
                raise ValueError("Original PDF changed during DOCX creation.")
        target.writestr(WORD_MANIFEST, json_bytes({
            "version": 1, "source_name": manifest["source_name"],
            "source": source_record, "word_parts": hashes}))


def layout_page_size(record):
    width, height = float(record["width_pt"]), float(record["height_pt"])
    if not (math.isfinite(width) and width > 0 and math.isfinite(height) and height > 0):
        raise ValueError("Invalid page dimensions.")
    return width, height


def anchor_at_page_origin(inline):
    # Replace the inline image with a page-relative anchor. A paragraph's line
    # height must not compete with a full-height image for vertical space.
    from docx.oxml import OxmlElement
    anchor = OxmlElement("wp:anchor")
    for key, value in {"distT": "0", "distB": "0", "distL": "0", "distR": "0",
                       "simplePos": "0", "relativeHeight": "0", "behindDoc": "0",
                       "locked": "0", "layoutInCell": "1", "allowOverlap": "1"}.items():
        anchor.set(key, value)
    origin = OxmlElement("wp:simplePos")
    origin.set("x", "0")
    origin.set("y", "0")
    anchor.append(origin)
    for axis in ("H", "V"):
        position = OxmlElement("wp:position" + axis)
        position.set("relativeFrom", "page")
        offset = OxmlElement("wp:posOffset")
        offset.text = "0"
        position.append(offset)
        anchor.append(position)
    for child in list(inline):
        if child.tag.endswith("}docPr"):
            anchor.append(OxmlElement("wp:wrapNone"))
        anchor.append(child)
    inline.getparent().replace(inline, anchor)


def build_layout_word(markdown, word, manifest):
    try:
        from docx import Document
        from docx.enum.section import WD_SECTION_START
        from docx.opc.constants import RELATIONSHIP_TYPE as RT
        from docx.opc.packuri import PackURI
        from docx.oxml.shape import CT_Inline
        from docx.parts.image import ImagePart
        from docx.shared import Pt
    except ImportError as exc:
        raise ValueError("--fixed-layout requires the python-docx package.") from exc

    spec = manifest["layout"]
    doc = Document()
    pages = []
    images = {}
    previous = None
    for number, item in enumerate(spec["pages"], 1):
        if item["index"] != number or item["image"] not in manifest["files"]:
            raise ValueError(f"Invalid layout record for page {number}.")
        width, height = layout_page_size(item)
        if max(width, height) > 1584:
            raise ValueError(f"Page {number} exceeds Word's maximum page size of 22 inches.")
        size = width, height
        if size != previous:
            section = doc.sections[0] if previous is None else doc.add_section(WD_SECTION_START.NEW_PAGE)
            section.page_width, section.page_height = Pt(width), Pt(height)
            section.top_margin = section.bottom_margin = Pt(0)
            section.left_margin = section.right_margin = Pt(0)
            section.header_distance = section.footer_distance = Pt(0)

        paragraph = doc.add_paragraph()
        paragraph.paragraph_format.page_break_before = previous == size
        paragraph.paragraph_format.space_before = Pt(0)
        paragraph.paragraph_format.space_after = Pt(0)
        paragraph.paragraph_format.line_spacing = Pt(1)
        image = checked_path(markdown.parent, item["image"])
        blob = image.read_bytes()
        fingerprint = hashlib.sha256(blob).hexdigest()
        if not blob.startswith(b"\x89PNG\r\n\x1a\n") or fingerprint != manifest["files"][item["image"]]["sha256"]:
            raise ValueError(f"Invalid or changed PNG for page {number}.")
        # Reuse ImageParts by known digest instead of comparing each new image
        # against all prior blobs through python-docx's add_picture path.
        if fingerprint not in images:
            partname = PackURI(f"/word/media/layout-{number}.png")
            part = ImagePart(partname, "image/png", blob)
            images[fingerprint] = (doc.part.relate_to(part, RT.IMAGE), str(partname).lstrip("/"))
        relationship, member = images[fingerprint]
        inline = CT_Inline.new_pic_inline(number, relationship, image.name, Pt(width), Pt(height))
        inline.docPr.set("descr", f"Source PDF page {number}")
        run = paragraph.add_run()
        run.font.size = Pt(1)
        run._r.add_drawing(inline)
        anchor_at_page_origin(inline)
        pages.append({"index": number, "member": member, "width_pt": width, "height_pt": height})
        previous = size
    if not pages:
        raise ValueError("The layout contains no pages.")
    doc.save(str(word))
    return {"version": 1, "dpi": spec["dpi"], "pages": pages}


def md_to_docx(args):
    markdown = args.input.resolve(strict=True)
    output = args.out.absolute()
    ensure_different(markdown, output)
    if output.suffix.lower() != ".docx":
        raise ValueError("Output must have a .docx extension.")
    with atomic_output(output) as staged:
        if not args.editable_only:
            manifest, markdown, source = snapshot_bundle(
                markdown, staged.parent / "bundle", args.fixed_layout)
        word = staged.parent / "intermediate" / "base.docx"
        word.parent.mkdir()
        layout = None
        if args.fixed_layout:
            layout = build_layout_word(markdown, word, manifest)
        else:
            # Pandoc's DOCX writer emits bookmarks for attributed spans.
            content = PAGE_ANCHOR.sub(r'[]{#\1}\n', markdown.read_text(encoding="utf-8"))
            pandoc_input = staged.parent / "book.md"
            pandoc_input.write_text(content, encoding="utf-8")
            pandoc = args.pandoc
            if Path(pandoc).name != pandoc:
                pandoc = str(Path(pandoc).resolve(strict=True))
            subprocess.run([pandoc, str(pandoc_input), "--from=markdown-smart", "--to=docx",
                            "--resource-path", str(markdown.parent), "--output", str(word)],
                           check=True, cwd=markdown.parent)
        if args.editable_only:
            word.replace(staged)
        else:
            vector = None
            if layout and "vector_pdf" in manifest["layout"]:
                relative = manifest["layout"]["vector_pdf"]
                if relative not in manifest["files"]:
                    raise ValueError("The DOCX vector resource is missing its integrity record.")
                vector = checked_path(markdown.parent, relative)
            add_word_parts(word, staged, source, manifest, layout, vector)
    print(f"DOCX={output}")


def word_part_names(docx):
    """Resolve private parts by their OPC roles, including older namespaces."""
    relationships = ET.fromstring(docx.read(RELATIONSHIPS))
    manifests = [item for item in relationships
                 if item.get("Type", "").endswith(":roundtrip:manifest:1")]
    if len(manifests) != 1:
        raise ValueError("DOCX is missing unique round-trip relationships. Use --reflow for normal PDF export.")
    marker = manifests[0].get("Type").removesuffix("manifest:1")
    result = {}
    for item in relationships:
        kind = next((kind for kind in ("manifest", "source", "layout", "vector")
                     if item.get("Type") == marker + kind + ":1"), None)
        if kind is None:
            continue
        name = item.get("Target", "")
        parts = PurePosixPath(name)
        if (kind in result or parts.is_absolute() or not name or ".." in parts.parts
                or "\\" in name or ":" in name or name not in docx.namelist()):
            raise ValueError("Invalid round-trip relationship target.")
        result[kind] = name
    if not {"manifest", "source"}.issubset(result):
        raise ValueError("DOCX is missing its round-trip source relationship.")
    return result


def verify_word_parts(docx):
    names = docx.namelist()
    parts = word_part_names(docx)
    excluded = {parts["manifest"], parts["source"]}
    if len(names) != len(set(names)) or not excluded.issubset(names):
        raise ValueError("DOCX is missing its round-trip parts. Use --reflow for normal PDF export.")
    manifest = json.loads(docx.read(parts["manifest"]))
    recorded = manifest["word_parts"]
    if manifest.get("version") != 1 or set(names) - excluded != set(recorded):
        raise ValueError("DOCX package changed. Use --reflow to reflect the current Word contents.")
    for name, expected in recorded.items():
        with docx.open(name) as stream:
            if digest(stream) != expected:
                raise ValueError(f"DOCX package changed at {name}. Use --reflow for edited content.")
    return manifest


def layout_pdf(word, output):
    try:
        import pymupdf
    except ImportError as exc:
        raise ValueError("--layout-pdf requires the PyMuPDF package.") from exc

    with ZipFile(word) as docx:
        parts = word_part_names(docx)
        if "layout" not in parts:
            raise ValueError("Use a DOCX generated with --fixed-layout.")
        manifest = verify_word_parts(docx)
        layout = json.loads(docx.read(parts["layout"]))
        if layout.get("version") != 1 or not layout["pages"]:
            raise ValueError("Invalid DOCX layout manifest.")
        images = {}
        with atomic_output(output) as staged, pymupdf.open() as pdf:
            for number, item in enumerate(layout["pages"], 1):
                member = item["member"]
                if item["index"] != number or not member.startswith("word/media/") or member not in manifest["word_parts"]:
                    raise ValueError(f"Invalid DOCX media record for page {number}.")
                width, height = layout_page_size(item)
                page = pdf.new_page(width=width, height=height)
                if member in images:
                    page.insert_image(page.rect, xref=images[member], keep_proportion=False)
                else:
                    xref = page.insert_image(page.rect, stream=docx.read(member), keep_proportion=False)
                    # Some MuPDF versions insert PNG samples without compression.
                    # Compress each page immediately instead of holding the entire
                    # document's decoded pixels until save().
                    if pdf.xref_get_key(xref, "Filter")[0] == "null":
                        pdf.update_stream(xref, pdf.xref_stream_raw(xref), compress=True)
                    images[member] = xref
            pdf.save(staged, deflate=True)
    print(f"LAYOUT_PAGES={len(layout['pages'])}")


def export_vector_pdf(word, output):
    with ZipFile(word) as docx:
        parts = word_part_names(docx)
        if "layout" not in parts or "vector" not in parts:
            raise ValueError("Generate the input bundle with --vector-pages, then use --fixed-layout.")
        verify_word_parts(docx)
        with atomic_output(output) as staged, docx.open(parts["vector"]) as payload:
            with staged.open("wb") as stream:
                shutil.copyfileobj(payload, stream, BLOCK_SIZE)


def restore_pdf(word, output):
    with ZipFile(word) as docx:
        manifest = verify_word_parts(docx)
        source = manifest["source"]
        parts = word_part_names(docx)
        if docx.getinfo(parts["source"]).file_size != source["bytes"]:
            raise ValueError("Embedded PDF has an incorrect size.")
        with atomic_output(output, exclusive=True) as staged, docx.open(parts["source"]) as payload:
            with staged.open("wb") as stream:
                shutil.copyfileobj(payload, stream, BLOCK_SIZE)
                stream.flush()
                os.fsync(stream.fileno())
            if digest_file(staged) != source["sha256"]:
                raise ValueError("Embedded PDF did not pass its SHA-256 check.")
    print(f"SHA256={source['sha256']}")


def reflow_pdf(args, word, output):
    with atomic_output(output) as staged:
        rendered = staged.parent / "rendered"
        rendered.mkdir()
        profile = (staged.parent / "profile").as_uri()
        image_options = {
            "UseLosslessCompression": {"type": "boolean", "value": "true"},
            "ReduceImageResolution": {"type": "boolean", "value": "false"},
        }
        export_filter = "pdf:writer_pdf_Export:" + json.dumps(image_options, separators=(",", ":"))
        subprocess.run([args.soffice, f"-env:UserInstallation={profile}", "--headless",
                        "--convert-to", export_filter, "--outdir", str(rendered), str(word)],
                       check=True)
        (rendered / (word.stem + ".pdf")).replace(staged)


def docx_to_pdf(args):
    word = args.input.resolve(strict=True)
    output = args.out.absolute()
    ensure_different(word, output)
    if output.suffix.lower() != ".pdf":
        raise ValueError("Output must have a .pdf extension.")
    if args.vector_pdf:
        export_vector_pdf(word, output)
    elif args.layout_pdf:
        layout_pdf(word, output)
    elif args.reflow:
        reflow_pdf(args, word, output)
    else:
        restore_pdf(word, output)
    print(f"PDF={output}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    pdf = commands.add_parser("pdf-to-md", help="extract without OCR and preserve the original PDF")
    md = commands.add_parser("md-to-docx", help="convert editable Markdown to Word")
    docx = commands.add_parser("docx-to-pdf", help="restore the original into a new file or render Word content")
    for command in (pdf, md, docx):
        command.add_argument("input", type=Path)
        command.add_argument("--out", type=Path, required=True)
    extractor = pdf.add_mutually_exclusive_group(required=True)
    extractor.add_argument("--converter", type=Path, help="PDFer's pdfer_pdf2md executable")
    extractor.add_argument("--reference-script", type=Path, help="qtnp_pdf2md.py compatibility extractor")
    pdf.add_argument("--visual-dpi", type=int, help="export fixed page images with the native converter")
    pdf.add_argument("--vector-pages", action="store_true", help="verify and keep the original page graphics and text")
    word_mode = md.add_mutually_exclusive_group()
    word_mode.add_argument("--editable-only", action="store_true", help="allow edited Markdown and omit exact restoration")
    word_mode.add_argument("--fixed-layout", action="store_true", help="create a Word page for each original page image")
    md.add_argument("--pandoc", default="pandoc")
    pdf_mode = docx.add_mutually_exclusive_group()
    pdf_mode.add_argument("--reflow", action="store_true", help="render edited Word content with LibreOffice")
    pdf_mode.add_argument("--layout-pdf", action="store_true", help="make PDF pages from the embedded Word page images")
    pdf_mode.add_argument("--vector-pdf", action="store_true", help="export the verified native vector pages in the Word file")
    docx.add_argument("--soffice", default="soffice")
    args = parser.parse_args()
    actions = {"pdf-to-md": pdf_to_md, "md-to-docx": md_to_docx, "docx-to-pdf": docx_to_pdf}
    try:
        actions[args.command](args)
    except (OSError, ValueError, KeyError, TypeError, BadZipFile, ET.ParseError,
            subprocess.CalledProcessError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
