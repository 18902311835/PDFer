# Open-Source Release Procedure

[简体中文](RELEASE.md) · [Release record](RELEASE-RECORD.md) · [Validation](../RELEASE-VALIDATION.en.md)

The source tree supports a Windows x64 static build with MSVC and a compatible static Qt kit. Linux, macOS, and Kylin use shared MuPDF in the supported presets. Record native verification separately for each platform and CPU. A successful Linux build does not verify the Windows build.

## 1. Freeze the version and inputs

Choose the release version and tag. Set `PDFER_RELEASE_VERSION` consistently in CMake, filenames, and release notes. Set `PDFER_SOURCE_URL` to the actual public release page where the matching sources can be downloaded. Check the link in About and in the package's `SOURCE-INFO.txt`. Local builds may leave the URL blank.

Record the OS, architecture, compiler and SDK, CMake and Ninja versions, Qt and Qt PDF/PDFium revisions, translated resources, MuPDF version and patches, OCR options, and static/shared choices. Save the exact dependency source archive hashes and build instructions alongside the application source fingerprint. Pin applicable security updates before the final build.

## 2. Build and verify the Windows static edition

For example, in an MSVC x64 developer prompt, set `MUPDF_DIR` and configure an actual static Qt kit:

```bat
cmake --preset windows-msvc-x64 -DCMAKE_PREFIX_PATH=C:/Qt/static -DPDFER_RELEASE_VERSION=X.Y.Z -DPDFER_SOURCE_URL=https://example.invalid/replace-with-release-page
cmake --build --preset windows-msvc-x64 --parallel 2
ctest --preset windows-msvc-x64 --output-on-failure
tools\make-release.bat -WithSource
```

Replace the version and URL before issuing the commands. Qt must include LinguistTools so both catalogs can be built from source. An actual static build should record `qt_static=TRUE`. Check the imported dependencies of both executables and run the final package on a clean Windows host. System DLLs are expected. Verify the intended MuPDF and OCR functionality via native tests and an installed-package smoke test. See [validation](../RELEASE-VALIDATION.en.md) for both-language checks.

With static LGPL Qt, deliver Qt's corresponding source and suitable application source/build materials or object files used for relinking. Demonstrate that the delivered materials can rebuild or relink both executables with a compatible, modified Qt build. If using the object-file route, record the objects, resource files, link library list, non-Qt static libraries, compiler settings, and the matching application manifest. The existing relink script is a starting point for the Windows GUI executable. Record the process used for the CLI as well.

## 3. Assemble corresponding source and notices

| Item | Required release material |
| --- | --- |
| PDFer | Matching project source, translation sources, build and installation scripts, copyright, AGPL text, and dated change notices. |
| Qt and Qt PDF/PDFium | Exact source trees, any modifications, configure flags, module and third-party notices, and the translation sources and provenance for embedded catalogs. |
| MuPDF and OCR | Matching MuPDF source with the actual bundled third-party components and patches. Include the model license, notice, and hashes for the OCR languages that ship. |
| Rebuild/relink instructions | Exact commands or material sufficient to reproduce the linked program and to work with a compatible modified Qt build, as applicable. |

Use `tools/make-source.py --version X.Y.Z --build-fingerprint <build>/pdfer-source-sha256.txt` to verify the project archive. Windows `-WithSource` stages PDFer and MuPDF archives. Prepare Qt/PDFium source, notices, configuration, and relinking materials separately. Compare the archived dependency sources against the actual build inputs. Run `tools/collect-notices.py` against the exact Qt and MuPDF sources and review its results against the linked component inventory.

See [Third-party components](../THIRD_PARTY.en.md) and the editable [release record](RELEASE-RECORD.md).

## 4. Publish the verified assets together

Publish the runtime archive, matching project and dependency source archives or verified download locations, license and copyright notices, rebuild/relink instructions, and final SHA-256 values on the same release page. If signing, sign before hashing. Download the published package and sources through the public links, verify hashes, and repeat the final smoke check on the intended system.

Only list the packages and features with completed native evidence. If shipping the optional `--lossless-document` workflow, document Python/PyMuPDF requirements and that its outputs contain the original PDF. Record the actual status of code signing, macOS notarization, Kylin validation, and publication links.

## Verify the full Windows x64 static release

This procedure covers the Windows x64 build with MuPDF and OCR. The packager also supports local development candidates.

1. Collect original notices from the Qt and MuPDF source trees used for the build. Reconcile the notices with the actual link inventory, including Qt modules, PDFium, MuPDF bundled components, fonts and OCR models. If signing, sign both executables before packaging.
2. Pass the notice directory to the Windows packager, then create the final ZIP from its runtime folder. Preserve the exact Qt/PDFium and MuPDF source archives, along with patches and all build inputs required by the chosen rebuild procedure.
3. Extract the final ZIP on clean Windows x64. Run `tools/check-installed-windows.ps1` from the source tree against the extracted folder and keep the log. Record the actual DLL imports and dependency list of both programs. Verify both languages, Chinese OCR, continuous ink, group moves, undo and persistence. Build from the staged source and configuration, then make an observable change in the compatible static Qt build and demonstrate that both rebuilt or relinked executables run with it.
4. Copy the [asset record template](RELEASE-ASSETS.example.json) outside the source tree. Enter the release reviewer, actual version, planned public HTTPS release URL and the SHA-256 of each of the eight files. Include exact Qt/PDFium, MuPDF and third-party revisions, provenance and hashes, patches, commands, tools and link configuration in the build record. Review relevant security advisories for the actual dependencies and record updates or backports and matching regression tests. Distribute the build and relinking materials with the matching source. Review logs for local paths, account details and personal documents before archiving.
5. Run the asset check with Python 3.11+ and CMake. The reviewer must still verify the native evidence and the provenance of the dependency archives. Download both the program and the sources from the release page while signed out and verify the final hashes before opening distribution.

From PowerShell at the project root:

```powershell
python tools/collect-notices.py --qt-source $QtSources --mupdf-source $MuPdfSources --out $Notices
tools\make-release.bat -WithSource -MuPdfDir $MuPdfSources -NoticesDir $Notices
Compress-Archive -Path "dist/PDFer-$Version" -DestinationPath "$Stage/PDFer-$Version-windows-x64.zip"
python tools/verify-release.py $Stage $Record
```

Set `$QtSources`, `$MuPdfSources`, `$Notices`, `$Stage`, `$Record` and `$Version` for the actual build. Use a fresh notice output directory and staging directory. Place the project source, the Qt and MuPDF source archives, the build record and the validation evidence in the staging directory. The verifier checks the project fingerprint, PE headers, static build metadata, the recorded source URL, inner and outer hashes, and completeness of the staged notice inventory. Build provenance, the original archives and the native rebuild establish which third-party sources were actually compiled.
