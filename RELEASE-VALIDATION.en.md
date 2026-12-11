# Release Validation

[简体中文](RELEASE-VALIDATION.md) · [Release procedure](docs/RELEASE.en.md)

1. Rebuild from the exact source archive and dependency sources to be published. Check the configuration, platform and architecture, version, source fingerprint, and binary imports against the release record.
2. Run CTest on the intended platform with the intended link configuration. Verify that OCR tests run with the models if OCR is advertised. Review skip reasons and rerun Markdown export and OCR separately on Windows if they time out.
3. Unpack the final release on a clean target system. Run the relevant platform check script under `tools`. Exercise open and save under a path containing Chinese characters and spaces. Check the packaged OCR models.
4. In both languages, check the welcome screen, menus, toolbars, file dialog, password prompt, errors, Help, and About. Add Chinese text and several freehand strokes, move them as a group, undo and redo, then save and reopen. Test encrypted, permission-restricted, and signed PDFs.
5. For static LGPL Qt, use the delivered material to rebuild or relink against a compatible, modified Qt build. Launch the rebuilt reader and converter from a fresh directory and record the results.
6. For the optional document profile and PDF/Word workflows, run the corresponding Python tests and sample round trips. Record the packaged Python/PyMuPDF requirements.
7. If signing is enabled, verify signatures. Recompute hashes from the final signed bytes. Verify a fresh download of the binary and matching source materials.

Repository test commands and historical limitations are documented in [RELEASE-VALIDATION.md](RELEASE-VALIDATION.md). Track release-specific evidence in [RELEASE-RECORD.md](docs/RELEASE-RECORD.md).
