#!/usr/bin/env python3
"""Create a reproducible PDFer project source ZIP and SHA-256 sidecar."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import tempfile
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

ROOT = Path(__file__).resolve().parents[1]
SOURCE_DIRS = {"READER", "OCR", "EDIT", "cmake", "resources", "tests", "tools", "licenses", "docs", ".github"}
ROOT_FILES = {"CMakeLists.txt", "CMakePresets.json", ".gitignore", ".gitattributes", "bld.bat", "LICENSE.txt"}
EXCLUDED = {".git", "build", "dist", "_deps", "__pycache__", ".pytest_cache"}
LOCAL_SUFFIXES = {".pyc", ".pyo", ".user", ".log", ".obj", ".pdb", ".exe", ".dll", ".ilk"}
BLOCK_SIZE = 1024 * 1024


def project_files(root, output):
    selected = []
    for path in root.iterdir():
        if path.name in SOURCE_DIRS:
            if path.is_symlink() or not path.is_dir():
                raise ValueError(f"Expected a project directory: {path.name}")
            for directory, folders, files in os.walk(path):
                folder = Path(directory)
                folders[:] = [name for name in folders if name not in EXCLUDED
                              and not name.startswith(("build-", "cmake-build-"))
                              and not (folder / name).is_relative_to(output)]
                for name in folders:
                    if (folder / name).is_symlink():
                        raise ValueError(f"Source directory is a symbolic link: {folder / name}")
                for name in files:
                    candidate = folder / name
                    if (name not in {"CMakeUserPresets.json", "CMakeCache.txt"}
                            and candidate.suffix.lower() not in LOCAL_SUFFIXES
                            and not candidate.is_relative_to(output)):
                        selected.append(candidate)
        elif path.name in ROOT_FILES or path.suffix == ".md":
            selected.append(path)
    for path in sorted(selected, key=lambda item: item.relative_to(root).as_posix()):
        if not stat.S_ISREG(path.lstat().st_mode) or not path.resolve().is_relative_to(root):
            raise ValueError(f"Expected a regular source file: {path.relative_to(root)}")
        yield path


def write_member(package, path, relative):
    name = relative.as_posix()
    item = ZipInfo(f"PDFer/{name}")
    item.compress_type = ZIP_DEFLATED
    item.create_system = 3
    mode = 0o755 if relative.suffix == ".sh" or name in {"tools/deb/postinst", "tools/deb/postrm"} else 0o644
    item.external_attr = (stat.S_IFREG | mode) << 16
    item.file_size = path.stat().st_size
    with path.open("rb") as source, package.open(item, "w") as target:
        shutil.copyfileobj(source, target, BLOCK_SIZE)


def verify_build_fingerprint(package, expected, work, cmake):
    fingerprint = expected.read_text(encoding="ascii").strip()
    if re.fullmatch(r"[0-9a-f]{64}", fingerprint) is None:
        raise ValueError(f"Invalid build fingerprint: {expected}")
    extracted = work / "extracted"
    package.extractall(extracted)
    source = extracted / "PDFer"
    module = source / "cmake/pdfer-source-fingerprint.cmake"
    if not module.is_file():
        raise ValueError("The source archive lacks the build fingerprint module.")
    actual = work / "archived-source-sha256.txt"
    if Path(cmake).name != cmake:
        cmake = str(Path(cmake).resolve(strict=True))
    subprocess.run([cmake, f"-DPDFER_DIGEST_SOURCE_DIR={source}",
                    f"-DPDFER_DIGEST_OUTPUT={actual}", "-P", str(module)],
                   check=True, timeout=120)
    archived = actual.read_text(encoding="ascii").strip()
    if archived != fingerprint:
        raise ValueError("Archived source does not match the build fingerprint. "
                         f"Build: {fingerprint}. Archive: {archived}.")


def make_source_archive(root, version, output, *, build_fingerprint=None, cmake="cmake"):
    root, output = root.resolve(), output.resolve()
    if root.is_relative_to(output):
        raise ValueError("Output directory must not be an ancestor of the project.")
    output.mkdir(parents=True, exist_ok=True)
    archive = output / f"PDFer-{version}-source.zip"
    checksum = archive.with_suffix(".zip.sha256")
    with tempfile.TemporaryDirectory(prefix=".pdfer-source-", dir=output) as work:
        staged_archive = Path(work) / archive.name
        staged_checksum = Path(work) / checksum.name
        with ZipFile(staged_archive, "w", ZIP_DEFLATED) as package:
            for path in project_files(root, output):
                write_member(package, path, path.relative_to(root))
        with ZipFile(staged_archive) as package:
            if (broken := package.testzip()) is not None:
                raise ValueError(f"Source ZIP verification failed: {broken}")
            if build_fingerprint is not None:
                verify_build_fingerprint(package, build_fingerprint, Path(work), cmake)
        digest = hashlib.sha256()
        with staged_archive.open("rb") as stream:
            for block in iter(lambda: stream.read(BLOCK_SIZE), b""):
                digest.update(block)
        staged_checksum.write_bytes(f"{digest.hexdigest()}  {archive.name}\n".encode("ascii"))
        publication_lock = output / ("." + archive.name + ".publish")
        publication_lock.mkdir()
        try:
            if checksum.is_dir():
                raise IsADirectoryError(checksum)
            staged_archive.replace(archive)
            try:
                staged_checksum.replace(checksum)
            except OSError:
                # Do not leave an older checksum alongside a newly published ZIP.
                checksum.unlink(missing_ok=True)
                raise
        finally:
            publication_lock.rmdir()
    return archive


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    base = re.search(r"project\(PDFer VERSION ([0-9.]+)", cmake).group(1)
    default = re.search(r'set\(PDFER_RELEASE_VERSION "([^"]+)"', cmake).group(1).replace("${PROJECT_VERSION}", base)
    parser.add_argument("--version", default=default)
    parser.add_argument("--out", type=Path, default=ROOT / "dist")
    parser.add_argument("--build-fingerprint", type=Path, metavar="FILE",
                        help="Compare the staged source ZIP with pdfer-source-sha256.txt from the build")
    parser.add_argument("--cmake", default="cmake", help="CMake executable for fingerprint verification")
    args = parser.parse_args()
    if not re.fullmatch(r"\d+\.\d+\.\d+(?:-rc\d+)?", args.version):
        parser.error("version must be X.Y.Z or X.Y.Z-rcN")
    try:
        print(make_source_archive(ROOT, args.version, args.out,
                                  build_fingerprint=args.build_fingerprint, cmake=args.cmake))
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        parser.exit(1, f"Source archive failed: {exc}\n")


if __name__ == "__main__":
    main()
