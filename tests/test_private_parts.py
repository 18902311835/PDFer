"""Renaming the product must not prevent exact restore of earlier DOCX files."""
import hashlib
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(importlib.util.find_spec("docx"), "requires python-docx")
class PrivatePartCompatibilityTests(unittest.TestCase):
    def test_restore_with_an_earlier_private_namespace(self):
        from docx import Document
        spec = importlib.util.spec_from_file_location("pdfer_roundtrip", ROOT / "tools/pdf_roundtrip.py")
        tool = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(tool)
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            base, current, previous = (work / name for name in ("base.docx", "current.docx", "previous.docx"))
            source = ROOT / "tests/data/sample.pdf"
            Document().save(base)
            tool.add_word_parts(base, current, source, {
                "source": source.name, "source_name": source.name,
                "files": {source.name: tool.file_record(source)},
            })
            with ZipFile(current) as package:
                contents = {name: package.read(name) for name in package.namelist()}
            original_root = tool.WORD_MANIFEST.split("/")[0]
            def rename(name):
                return name.replace(original_root + "/", "earlierDocumentParts/")
            manifest = json.loads(contents.pop(tool.WORD_MANIFEST))
            rewritten = {}
            for name, content in contents.items():
                if name in (tool.CONTENTS, tool.RELATIONSHIPS):
                    content = content.replace((original_root + "/").encode(), b"earlierDocumentParts/")
                    content = content.replace(b"urn:pdfer:roundtrip:", b"urn:earlier:roundtrip:")
                rewritten[rename(name)] = content
            manifest["word_parts"] = {rename(name): hashlib.sha256(rewritten[rename(name)]).hexdigest()
                                      for name in manifest["word_parts"]}
            rewritten[rename(tool.WORD_MANIFEST)] = tool.json_bytes(manifest)
            with ZipFile(previous, "w") as package:
                for name, content in rewritten.items():
                    package.writestr(name, content)
            restored = work / "restored.pdf"
            tool.restore_pdf(previous, restored)
            self.assertEqual(restored.read_bytes(), source.read_bytes())


if __name__ == "__main__":
    unittest.main()
