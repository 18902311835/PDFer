# Third-Party Components

PDFer uses GNU AGPL v3. Each dependency retains its own license, copyright, and notices. The actual build and distribution record determines what must accompany a release.

| Component | Use and license information |
| --- | --- |
| Qt 6.11.1 and Qt PDF | UI, document rendering, PDF widgets, and printing. Consult the licenses of the selected modules and build. Qt PDF is available under LGPL v3. |
| PDFium and bundled components | Qt PDF embeds a snapshot of PDFium. Record its exact snapshot and accompanying third-party notices, including those for bundled fonts and image libraries. |
| MuPDF 1.27.2 | PDF editing, annotations, printing, extraction, and Markdown export. This open-source configuration uses GNU AGPL v3. Preserve the notices and terms in the actual source tree. |
| Tesseract and Leptonica | Optional OCR. Use the patched sources bundled in the exact MuPDF tree. Tesseract uses Apache-2.0 and Leptonica uses BSD-style terms. |
| `eng` and `chi_sim` models | Apache-2.0. The hashes and model notice are under `resources/tessdata`. |
| OpenSSL | 3.6.3, Linux / Kylin static Qt only. Apache-2.0; notices under `THIRD-PARTY-NOTICES/openssl`. |
| PyMuPDF | Optional Python dependency for the CLI original-layout workflow. If distributed with a package, track its source and license separately. |

## Pinned sources

- MuPDF 1.27.2 complete upstream archive: <https://casper.mupdf.com/downloads/archive/mupdf-1.27.2-source.tar.gz>. SHA-256: `553867b135303dc4c25ab67c5f234d8e900a0e36e66e8484d99adc05fe1e8737`. The project includes a fetch-and-verify script.
- The embedded Qt Simplified Chinese widget catalog is built from `resources/i18n/qtbase_zh_CN.ts`, copied from the [Qt Translations v6.8.3 source](https://github.com/qt/qttranslations/blob/v6.8.3/translations/qtbase_zh_CN.ts). SHA-256: `21c2d863020a5fdd86ddf6c30d3875b37795efb7002b47d623e0e4b8dbea3ce8`. Use the upstream tag for its provenance and notices. The PDFer English catalog is maintained here.

Official references: [Qt PDF licensing](https://doc.qt.io/qt-6.8/qtpdf-licensing.html), [Qt third-party code](https://doc.qt.io/qt-6.8/licenses-used-in-qt.html), and [MuPDF licensing](https://mupdf.readthedocs.io/en/1.27.2/license.html).

Before publishing, record the linked components, source archive hashes, modifications, and build flags. Attach the applicable license texts and copyright notices. Provide a verified source rebuild or relinking route for a static LGPL Qt build. Follow the [release instructions](docs/RELEASE.en.md). For 1.0.0, the Qt 6.11.1 corresponding source and static build configuration are published on the same GitHub release, and complete third-party notices are bundled as `THIRD-PARTY-NOTICES/` (Windows) or `share/doc/pdfer/licenses/third-party/` (Linux).
