#!/usr/bin/env python3
"""Check staged assets for a Windows x64 static PDFer release."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import stat
import struct
import subprocess
import tarfile
import tempfile
from urllib.parse import urlsplit
from zipfile import BadZipFile, ZipFile


SOURCE_DIGEST_MODULE = Path(__file__).resolve().parents[1] / "cmake/pdfer-source-fingerprint.cmake"
SHA256 = r"[0-9a-f]{64}"
ASSETS = {"runtime", "project_source", "qt_source", "mupdf_source", "build_record",
          "native_validation", "modified_qt_validation", "security_review"}
REQUIRED_RUNTIME_FILES = {
    "PDFer.exe", "pdfer_pdf2md.exe", "pdfer-features.txt", "pdfer-version.txt",
    "pdfer-source-sha256.txt", "SOURCE-INFO.txt", "LICENSE.txt", "COPYRIGHT.md",
    "COPYRIGHT.en.md", "THIRD_PARTY.md", "THIRD_PARTY.en.md",
    "user-guide.zh_CN.html", "user-guide.en.html", "licenses/LGPL-3.0.txt",
    "licenses/GPL-3.0.txt", "licenses/Apache-2.0.txt",
    "tessdata/NOTICE.txt", "tessdata/SHA256SUMS", "tessdata/eng.traineddata",
    "tessdata/chi_sim.traineddata", "THIRD-PARTY-NOTICES/NOTICE-MANIFEST.json",
}


def digest(file):
    return hashlib.file_digest(file, "sha256").hexdigest()


def zip_files(archive):
    members = {}
    for item in archive.infolist():
        name = item.filename.rstrip("/")
        mode = (item.external_attr >> 16) & 0o170000
        if (not name or any(not part or part.endswith((".", " ")) for part in name.split("/"))
                or re.search(r'[\\:<>"|?*\x00-\x1f]', name)
                or mode not in (0, stat.S_IFREG, stat.S_IFDIR)):
            raise ValueError(f"Unsafe ZIP member: {item.filename!r}")
        folded = name.casefold()
        if folded in members:
            raise ValueError(f"Duplicate ZIP member: {name}")
        members[folded] = item
    return {item.filename for item in members.values() if not item.is_dir()}


def verify_checksums(archive, prefix, manifest, expected):
    rows = {}
    manifest_lines = archive.read(prefix + manifest).decode("utf-8-sig").splitlines()
    for row in manifest_lines:
        match = re.fullmatch(SHA256 + r"  (.+)", row)
        if not match or match[1] in rows:
            raise ValueError(f"Invalid or duplicate entry in {manifest}: {row!r}")
        rows[match[1]] = row[:64]
    if rows.keys() != expected:
        raise ValueError(f"{manifest} members differ from package contents")
    for name, expected_digest in rows.items():
        with archive.open(prefix + name) as stream:
            if digest(stream) != expected_digest:
                raise ValueError(f"Package checksum mismatch: {name}")
    return sorted(manifest_lines)


def verify_notices(archive, prefix, names):
    base = "THIRD-PARTY-NOTICES/"
    manifest = json.loads(archive.read(prefix + base + "NOTICE-MANIFEST.json"))
    registered = set()
    components = set()
    for row in manifest["notices"]:
        component = row["component"]
        name = base + component + "/" + row["path"]
        if component not in {"qt", "mupdf"} or name not in names or name in registered:
            raise ValueError(f"Invalid dependency notice: {name}")
        data = archive.read(prefix + name)
        if not data or len(data) != row["bytes"] or hashlib.sha256(data).hexdigest() != row["sha256"]:
            raise ValueError(f"Dependency notice checksum mismatch: {name}")
        registered.add(name)
        components.add(component)
    expected = {name for name in names if name.startswith(base)} - {base + "NOTICE-MANIFEST.json"}
    if components != {"qt", "mupdf"} or registered != expected:
        raise ValueError("The dependency notice manifest must cover Qt and MuPDF notice files")


def verify_executable(archive, name):
    with archive.open(name) as stream:
        header = stream.read(64)
        if len(header) == 64 and header.startswith(b"MZ"):
            offset = struct.unpack_from("<I", header, 60)[0]
            if 64 <= offset <= 1024 * 1024:
                stream.seek(offset)
                pe = stream.read(26)
                if (len(pe) == 26 and pe.startswith(b"PE\0\0\x64\x86")
                        and pe[24:26] == b"\x0b\x02"):
                    return
    raise ValueError(f"Expected an x64 Windows executable: {name}")


def verify_runtime(path, version, release_url):
    with ZipFile(path) as archive:
        files = zip_files(archive)
        prefix = f"PDFer-{version}/" if f"PDFer-{version}/SHA256SUMS.txt" in files else ""
        if any(not name.startswith(prefix) for name in files):
            raise ValueError("The runtime ZIP must contain a single release folder")
        names = {name.removeprefix(prefix) for name in files}
        missing = (REQUIRED_RUNTIME_FILES | {"SHA256SUMS.txt"}) - names
        if missing:
            raise ValueError(f"Missing runtime files: {', '.join(sorted(missing))}")
        verify_checksums(archive, prefix, "SHA256SUMS.txt", names - {"SHA256SUMS.txt"})
        model_sums = verify_checksums(archive, prefix + "tessdata/", "SHA256SUMS",
                                      {"eng.traineddata", "chi_sim.traineddata"})
        verify_notices(archive, prefix, names)
        verify_executable(archive, prefix + "PDFer.exe")
        verify_executable(archive, prefix + "pdfer_pdf2md.exe")
        if archive.read(prefix + "pdfer-version.txt").decode("utf-8-sig").strip() != version:
            raise ValueError("Runtime version differs from release record")
        features = dict(row.split("=", 1) for row in
                        archive.read(prefix + "pdfer-features.txt").decode("utf-8-sig").splitlines())
        required = {"platform": "Windows", "arch": "x86_64", "qt_static": "TRUE",
                    "mupdf": "ON", "ocr": "TRUE"}
        if any(features.get(key) != value for key, value in required.items()):
            raise ValueError("Runtime metadata must describe Windows x64 with static Qt, MuPDF and OCR")
        if any(re.fullmatch(r"(?:qt6.*|mupdf.*|qwindows)\.dll", name.rsplit("/", 1)[-1].lower())
               for name in names):
            raise ValueError("The static runtime contains a Qt or MuPDF DLL")
        info = archive.read(prefix + "SOURCE-INFO.txt").decode("utf-8-sig")
        source_urls = [line.removeprefix("Source URL: ") for line in info.splitlines()
                       if line.startswith("Source URL: ")]
        if source_urls != [release_url]:
            raise ValueError("SOURCE-INFO.txt does not point to the recorded public release URL")
        fingerprint = archive.read(prefix + "pdfer-source-sha256.txt").decode("utf-8-sig").strip()
        if not re.fullmatch(SHA256, fingerprint):
            raise ValueError("Invalid project source fingerprint")
        return fingerprint, model_sums


def verify_project_source(path, fingerprint, model_sums, cmake):
    with tempfile.TemporaryDirectory(prefix="pdfer-release-") as temp, ZipFile(path) as archive:
        work = Path(temp)
        files = zip_files(archive)
        if "PDFer/CMakeLists.txt" not in files or not all(name.startswith("PDFer/") for name in files):
            raise ValueError("Project source ZIP must contain the PDFer source root")
        source_model_sums = archive.read("PDFer/resources/tessdata/SHA256SUMS").decode("utf-8-sig")
        if sorted(source_model_sums.splitlines()) != model_sums:
            raise ValueError("Runtime OCR models differ from the project source checksums")
        archive.extractall(work)
        actual = work / "actual.txt"
        subprocess.run([cmake, f"-DPDFER_DIGEST_SOURCE_DIR={work / 'PDFer'}",
                        f"-DPDFER_DIGEST_OUTPUT={actual}", "-P", str(SOURCE_DIGEST_MODULE)],
                       check=True, timeout=120)
        if actual.read_text(encoding="ascii").strip() != fingerprint:
            raise ValueError("Project source ZIP and runtime fingerprint differ")


def verify_release(stage, record, cmake):
    version = record["version"]
    if not isinstance(version, str) or not re.fullmatch(r"\d+\.\d+\.\d+(?:-rc\d+)?", version):
        raise ValueError("Record version must be X.Y.Z or X.Y.Z-rcN")
    release_url = record["release_url"]
    url = urlsplit(release_url)
    host = url.hostname or ""
    if (url.scheme != "https" or "." not in host or url.username or url.password
            or host == "example.com" or host.endswith((".example", ".invalid", ".localhost"))
            or re.search(r'\s', release_url)):
        raise ValueError("Record must contain an actual public HTTPS release URL")
    if not isinstance(record["reviewed_by"], str) or not record["reviewed_by"].strip():
        raise ValueError("Record must identify the release reviewer")
    fields = record["assets"]
    if fields.keys() != ASSETS:
        raise ValueError(f"Release record requires these asset roles: {', '.join(sorted(ASSETS))}")
    paths = {}
    used = set()
    for role, entry in fields.items():
        name = entry["file"]
        if (not isinstance(name, str) or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]*", name)
                or name.casefold() in used):
            raise ValueError(f"Invalid or duplicate release filename for {role}: {name!r}")
        used.add(name.casefold())
        path = stage / name
        if path.is_symlink() or not path.is_file() or not path.stat().st_size:
            raise ValueError(f"Missing or empty release asset: {name}")
        with path.open("rb") as stream:
            if digest(stream) != entry["sha256"]:
                raise ValueError(f"Release asset checksum mismatch: {name}")
        paths[role] = path
    for role in ("qt_source", "mupdf_source"):
        path = paths[role]
        if path.suffix == ".zip":
            with ZipFile(path) as archive:
                if archive.namelist():
                    continue
        elif path.name.endswith((".tar.gz", ".tar.xz", ".tar.bz2")):
            with tarfile.open(path, "r:*") as archive:
                if archive.next() is not None:
                    continue
        raise ValueError(f"{role} must be a nonempty ZIP or compressed tar source archive")
    if paths["project_source"].name != f"PDFer-{version}-source.zip":
        raise ValueError("Project source ZIP filename differs from release version")
    fingerprint, model_sums = verify_runtime(paths["runtime"], version, release_url)
    verify_project_source(paths["project_source"], fingerprint, model_sums, cmake)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("stage", type=Path, help="directory containing the final release assets")
    parser.add_argument("record", type=Path, help="filled JSON release record")
    parser.add_argument("--cmake", default="cmake", help="CMake executable")
    args = parser.parse_args()
    try:
        record = json.loads(args.record.read_text(encoding="utf-8-sig"))
        verify_release(args.stage, record, args.cmake)
    except (OSError, ValueError, KeyError, TypeError, AttributeError, BadZipFile, tarfile.TarError,
            subprocess.SubprocessError) as exc:
        parser.exit(1, f"Release asset verification failed: {exc}\n")
    print("PASS: staged release assets match the record. Native evidence and public URLs require reviewer verification.")


if __name__ == "__main__":
    main()
