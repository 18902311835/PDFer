# PDFer

[简体中文](README.md) · [English user guide](resources/help/user-guide.en.html)

PDFer is a desktop PDF reader, editor, and Markdown exporter distributed under GNU AGPL v3. Choose **Language** on the welcome screen or **Help → Language** in a PDF tab. Save your work and reopen PDFer to switch between Simplified Chinese and English. PDF content stays in its original language. System dialogs provided by the operating system follow system preferences.

## Using PDFer

- Open PDFs in tabs and navigate with bookmarks, thumbnails, search, view history, or page numbers.
- With MuPDF enabled, organize pages, insert images, add text or annotations, draw freehand, and print. In **Review → Select / Move**, drag a rectangle from a blank area around strokes or text, then drag inside the selection to move the group. One Undo reverses one group move.
- Press **Ctrl+S** to save edits to a copy. PDFer checks document permissions and signature restrictions.
- Compare two document revisions visually and export a PDF or JSON report.
- Export PDF text, images, and tables to Markdown. OCR builds include English and Simplified Chinese models. The optional CLI original-layout mode requires Python and PyMuPDF and includes the original PDF in its output bundle.

## Build and release

Use CMake 3.21+, Ninja, a C++17 toolchain, Qt 6.8+ with PDF Widgets and LinguistTools, and matching MuPDF 1.27.2 sources. The build compiles the translation catalogs from source.

[Build instructions](docs/BUILDING.en.md) · [Release instructions](docs/RELEASE.en.md) · [Release record](docs/RELEASE-RECORD.md) · [Release validation](RELEASE-VALIDATION.en.md)

Build and validate each package on its target platform. The Windows x64 static configuration uses MSVC 2022 and a compatible static Qt kit. The Linux, macOS, and Kylin configurations currently use shared MuPDF. Platform availability depends on the release's verification record.

## Licensing and contributions

See [LICENSE.txt](LICENSE.txt), [Copyright](COPYRIGHT.en.md), [Third-party components](THIRD_PARTY.en.md), [Contributing](CONTRIBUTING.en.md), and [Security reports](SECURITY.en.md).
