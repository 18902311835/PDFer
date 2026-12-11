# Building PDFer

[简体中文](BUILDING.md)

Install CMake 3.21+, Ninja, a C++17 compiler, Qt 6.8+ with Core, Gui, Widgets, Network, PDF, PDF Widgets, PrintSupport, Test, and **LinguistTools**, plus the complete MuPDF 1.27.2 sources with third-party directories. Test is needed when project tests are enabled. LinguistTools builds the translation catalogs with `lrelease`.

Use `python tools/fetch-mupdf.py --out _deps` with Python 3.12 to download and verify MuPDF, or supply the same official archive via `--archive`. Set `MUPDF_DIR` to the unpacked source. Build each architecture in its own directory.

| Target | Build route |
| --- | --- |
| Windows x64 | MSVC 2022. Set `QT_PREFIX`, `MUPDF_DIR`, and tool paths, then use `bld.bat`. For a static package, use the approved static Qt kit with static Qt PDF and platform plugins. |
| macOS arm64 or x64 | Build shared MuPDF with `tools/build-mupdf-macos.sh` and build PDFer with `tools/build-macos.sh`. Validate each architecture separately. |
| Linux x64 / Kylin x64 or ARM64 | Build shared MuPDF with `tools/build-mupdf-ocr-linux.sh`. Use `tools/build-linux.sh` with the Qt kit for that distribution and architecture. Use `PDFER_PLATFORM=kylin` for the Kylin build. |

For a lean build, set `PDFER_ENABLE_OCR=OFF` and use a matching MuPDF build. `PDFER_WITH_MUPDF=OFF` builds the Qt-only reader. Use `cmake --list-presets` for platform preset names. See [the detailed build notes](BUILDING.md) for platform environment variables and build directories.

PDFer defaults to Simplified Chinese. Choose English from **Help → Language** and reopen it. Set `PDFER_LANGUAGE=en` or `PDFER_LANGUAGE=zh_CN` to override the saved preference for a process, including `pdfer_pdf2md`.
