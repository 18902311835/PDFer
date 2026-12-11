"""Behavioral checks for the native-text document profile; no OCR dependency."""
import importlib.util
import json
from pathlib import Path
import tempfile
import shutil
import unittest
import subprocess
import sys
import os
from unittest.mock import patch

try:
    import pymupdf
except ImportError:
    pymupdf = None

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("pdfer_document", ROOT / "tools/pdfer_document.py")
tool = importlib.util.module_from_spec(spec)
if pymupdf:
    spec.loader.exec_module(tool)


@unittest.skipUnless(pymupdf, "requires PyMuPDF")
class DocumentProfileTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.directory = Path(self.temp.name)
        self.pdf = self.directory / "input.pdf"
        self.md = self.directory / "示例 文档.md"
        with pymupdf.open() as d:
            p = d.new_page(width=300, height=400)
            p.insert_text((30, 45), "Native text, math x^2 and $literal$.")
            p.draw_rect((30, 80, 200, 130), fill=(0.2, 0.5, 0.7))
            p.insert_link({"kind":pymupdf.LINK_URI,"from":pymupdf.Rect(30,30,100,50),"uri":"https://example.com/"})
            p = d.new_page(width=200, height=300)
            p.insert_text((30, 50), "Rotated native page.")
            p.set_rotation(90)
            d.new_page(width=300,height=400)
            d.save(self.pdf)

    def convert(self):
        return tool.convert(self.pdf, self.md, dpi=144)

    def test_all_layers_and_source_bytes_survive_without_ocr(self):
        with patch.object(pymupdf.Page, "get_textpage_ocr", side_effect=AssertionError("OCR forbidden")):
            _, assets, manifest = self.convert()
        self.assertEqual((assets/"original.pdf").read_bytes(), self.pdf.read_bytes())
        self.assertEqual(manifest["statistics"]["ocr_pages"],0)
        report=tool.verify(self.md)
        for key in ("native_text_pages_equal","native_geometry_pages_equal","reference_pixel_pages_equal"):
            self.assertEqual(report[key],3)

    def test_unicode_paths_and_markdown_escaping(self):
        self.convert()
        text=self.md.read_text(encoding="utf-8")
        self.assertIn(r"\$literal\$",text)
        self.assertIn("Native text",text)
        self.assertEqual(tool.verify(self.md)["pages"],3)
        self.assertEqual(tool.markdown_text("unknown \x17"), "unknown ⟦U\\+0017⟧")

    def test_editing_markdown_invalidates_original_layout(self):
        self.convert()
        self.md.write_text(self.md.read_text()+"Edited\n")
        with self.assertRaisesRegex(ValueError,"Markdown changed"):
            tool.verify(self.md)

    def test_changed_image_is_rejected(self):
        _,assets,manifest=self.convert()
        (assets/manifest['pages'][0]['pixels']).write_bytes(b"corrupt")
        with self.assertRaisesRegex(ValueError,"Changed asset"):
            tool.verify(self.md)

    def test_svg_comparison_detects_changed_artwork_with_matching_asset_hash(self):
        _, assets, manifest = self.convert()
        self.assertEqual(tool.verify(self.md, compare_svg=True)["svg_pages_equal"], 3)
        first = manifest["pages"][0]["svg"]
        replacement = b'<svg xmlns="http://www.w3.org/2000/svg" width="300" height="400"/>'
        (assets / first).write_bytes(replacement)
        manifest["assets"][first] = {"bytes": len(replacement), "sha256": tool.sha256(replacement)}
        (assets / "document.json").write_bytes(tool.json_bytes(manifest))

        self.assertEqual(tool.verify(self.md)["reference_pixel_pages_equal"], 3)
        with self.assertRaisesRegex(ValueError, "Vector SVG changed: page 1"):
            tool.verify(self.md, compare_svg=True)

    def test_svg_comparison_reports_incompatible_generator_version(self):
        _, assets, manifest = self.convert()
        manifest["generator"]["pymupdf"] = "different-version"
        (assets / "document.json").write_bytes(tool.json_bytes(manifest))
        self.assertEqual(tool.verify(self.md)["native_text_pages_equal"], 3)
        with self.assertRaisesRegex(ValueError, "recorded PyMuPDF version: different-version"):
            tool.verify(self.md, compare_svg=True)

    def test_full_verification_uses_original_bytes_matching_the_manifest(self):
        _, assets, _ = self.convert()
        source = assets / "original.pdf"
        original = source.read_bytes()
        verified_bundle = tool.verified_bundle

        def verify_then_edit(path):
            result = verified_bundle(path)
            source.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
            return result

        with patch.object(tool, "verified_bundle", side_effect=verify_then_edit):
            with self.assertRaisesRegex(ValueError, "Changed asset: original.pdf"):
                tool.verify(self.md)

    def test_path_traversal_is_rejected(self):
        _,assets,manifest=self.convert()
        with self.assertRaises(ValueError):
            tool.checked_asset(assets,"../input.pdf",manifest['source'])

    def test_cancel_preserves_previous_markdown_and_assets(self):
        self.convert()
        original=self.md.read_bytes()
        before={p.name for p in self.directory.iterdir()}
        def cancel(done,total):
            raise RuntimeError("cancelled")
        with self.assertRaisesRegex(RuntimeError,"cancelled"):
            tool.convert(self.pdf,self.md,progress=cancel)
        self.assertEqual(self.md.read_bytes(),original)
        self.assertEqual({p.name for p in self.directory.iterdir()},before)

    def test_output_cannot_replace_the_input(self):
        before=self.pdf.read_bytes()
        with self.assertRaises(ValueError):
            tool.convert(self.pdf,self.pdf)
        self.assertEqual(self.pdf.read_bytes(),before)

    def test_rotation_and_links_remain_available(self):
        _,assets,manifest=self.convert()
        page=manifest['pages'][1]
        self.assertEqual(page['rotation'],90)
        self.assertEqual((page['width_pt'],page['height_pt']),(300,200))
        self.assertEqual(page['rotation_matrix'],[0,1,-1,0,300,0])
        layer=json.loads((assets/manifest['pages'][0]['layer']).read_bytes())
        self.assertEqual(layer['links'][0]['uri'],'https://example.com/')

    def test_source_restore_is_exact_and_never_overwrites(self):
        self.convert()
        restored=self.directory/'restored.pdf'
        self.assertEqual(tool.restore(self.md,restored),tool.sha256(self.pdf.read_bytes()))
        self.assertEqual(restored.read_bytes(),self.pdf.read_bytes())
        with self.assertRaises(FileExistsError):
            tool.restore(self.md,restored)

    def test_restore_rejects_source_changed_after_bundle_verification(self):
        _, assets, _ = self.convert()
        source = assets / "original.pdf"
        target = self.directory / "restored.pdf"
        original = source.read_bytes()
        verified_bundle = tool.verified_bundle

        def verify_then_change(path):
            result = verified_bundle(path)
            source.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
            return result

        with patch.object(tool, "verified_bundle", side_effect=verify_then_change):
            with self.assertRaisesRegex(ValueError, "changed during restore"):
                tool.restore(self.md, target)
        self.assertFalse(target.exists())

        source.write_bytes(original)
        self.assertEqual(tool.restore(self.md, target), tool.sha256(original))
        self.assertEqual(target.read_bytes(), original)

    def test_invalid_svg_text_metadata_is_removed_without_changing_paths(self):
        class Page:
            def get_svg_image(self,**options):
                return '<svg xmlns="http://www.w3.org/2000/svg"><path id="glyph" d="M0 0L1 1"/><use data-text="&#x0017;" href="#glyph"/></svg>'
        result=tool.svg_bytes(Page()).decode()
        self.assertNotIn('data-text',result)
        self.assertIn('d="M0 0L1 1"',result)

    def test_bundle_can_be_moved_with_its_markdown(self):
        _,assets,_=self.convert()
        moved=self.directory/'移动后的书籍'
        moved.mkdir()
        shutil.copytree(assets,moved/assets.name)
        shutil.copyfile(self.md,moved/self.md.name)
        self.assertEqual(tool.verify(moved/self.md.name)['reference_pixel_pages_equal'],3)

    def test_copy_restriction_is_enforced(self):
        encrypted=self.directory/'restricted.pdf'
        with pymupdf.open(self.pdf) as doc:
            doc.save(encrypted,encryption=pymupdf.PDF_ENCRYPT_AES_256,
                     user_pw='review',owner_pw='owner',permissions=0)
        with self.assertRaisesRegex(ValueError,'does not permit'):
            tool.convert(encrypted,self.md,password='review')
        self.assertFalse(self.md.exists())

    def test_permission_matrix_including_automatically_opened_pdfs(self):
        for user, supplied, permissions, allowed in (
            ('', '', 0, False), ('', 'owner', 0, True),
            ('reader', 'reader', 0, False), ('reader', 'owner', 0, True),
            ('reader', 'bad', 0, False),
            ('', '', pymupdf.PDF_PERM_COPY, True),
            ('reader', 'reader', pymupdf.PDF_PERM_COPY, True),
        ):
            with self.subTest(user=user, supplied=supplied, permissions=permissions):
                encrypted=self.directory/'permission-matrix.pdf'
                encrypted.unlink(missing_ok=True)
                with pymupdf.open(self.pdf) as doc:
                    doc.save(encrypted,encryption=pymupdf.PDF_ENCRYPT_AES_256,
                             user_pw=user,owner_pw='owner',permissions=permissions)
                target=self.directory/'matrix.md'
                if allowed:
                    tool.convert(encrypted,target,password=supplied)
                    self.assertEqual(tool.verify(target,password=supplied)['pages'],3)
                    target.unlink()
                else:
                    with self.assertRaises(ValueError):
                        tool.convert(encrypted,target,password=supplied)
                    self.assertFalse(target.exists())

    def test_page_references_must_be_registered_and_contained_in_both_modes(self):
        _,assets,manifest=self.convert()
        first=manifest['pages'][0]
        for key in ('svg','pixels','layer'):
            original=first[key]
            outside=self.directory/('outside'+Path(original).suffix)
            shutil.copyfile(assets/original,outside)
            for bad in ('pages/missing'+Path(original).suffix, '../'+outside.name, str(outside)):
                for compare in (True,False):
                    with self.subTest(key=key,bad=bad,compare=compare):
                        first[key]=bad
                        (assets/'document.json').write_bytes(tool.json_bytes(manifest))
                        with self.assertRaises((ValueError,FileNotFoundError)):
                            tool.verify(self.md,compare_pages=compare)
            first[key]=original
        (assets/'document.json').write_bytes(tool.json_bytes(manifest))
        self.assertEqual(tool.verify(self.md)['reference_pixel_pages_equal'],3)

    def test_registered_symlink_cannot_escape_assets(self):
        _,assets,manifest=self.convert()
        original=manifest['pages'][0]['layer']
        outside=self.directory/'outside.json'
        shutil.copyfile(assets/original,outside)
        alias=assets/'pages/alias.json'
        try:
            alias.symlink_to(outside)
        except (OSError,NotImplementedError):
            self.skipTest('host does not support creating symlinks')
        manifest['assets']['pages/alias.json']=manifest['assets'][original]
        manifest['pages'][0]['layer']='pages/alias.json'
        (assets/'document.json').write_bytes(tool.json_bytes(manifest))
        with self.assertRaisesRegex(ValueError,'outside'):
            tool.verify(self.md,compare_pages=False)

    def test_existing_but_unregistered_page_asset_is_rejected(self):
        _,assets,manifest=self.convert()
        for key in ('layer','pixels','svg'):
            original=manifest['pages'][0][key]
            relative='pages/unregistered'+Path(original).suffix
            shutil.copyfile(assets/original,assets/relative)
            manifest['pages'][0][key]=relative
            (assets/'document.json').write_bytes(tool.json_bytes(manifest))
            for compare in (True,False):
                with self.subTest(key=key,compare=compare):
                    with self.assertRaisesRegex(ValueError,'Unregistered'):
                        tool.verify(self.md,compare_pages=compare)
            manifest['pages'][0][key]=original

    def test_asset_only_verification_requires_complete_page_structure(self):
        _,assets,manifest=self.convert()
        for key in ('svg','pixels','layer','rotation_matrix','text_content'):
            with self.subTest(key=key):
                value=manifest['pages'][0].pop(key)
                (assets/'document.json').write_bytes(tool.json_bytes(manifest))
                with self.assertRaises(ValueError):
                    tool.verify(self.md,compare_pages=False)
                manifest['pages'][0][key]=value

    def test_report_cannot_overwrite_document_or_assets(self):
        _,assets,manifest=self.convert()
        protected=[self.md,assets/'document.json',assets/'original.pdf',assets/manifest['pages'][0]['svg']]
        for target in protected:
            with self.subTest(target=target):
                before=target.read_bytes()
                result=subprocess.run([sys.executable,str(ROOT/'tools/pdfer_document.py'),
                    '--verify',str(self.md),'--report',str(target)],capture_output=True)
                self.assertNotEqual(result.returncode,0)
                self.assertEqual(target.read_bytes(),before)
        self.assertEqual(tool.verify(self.md)['pages'],3)

    def test_report_alias_is_rejected_and_unrelated_report_can_be_updated(self):
        _,assets,_=self.convert()
        alias=self.directory/'report.json'
        try:
            alias.hardlink_to(assets/'original.pdf')
        except (OSError,NotImplementedError):
            self.skipTest('host does not support hardlinks')
        original=alias.read_bytes()
        with self.assertRaises(ValueError):
            tool.write_report(self.md,alias,{'ok':True})
        self.assertEqual(alias.read_bytes(),original)
        alias.unlink()
        alias.write_text('old report')
        tool.write_report(self.md,alias,{'ok':True})
        self.assertEqual(json.loads(alias.read_bytes()),{'ok':True})

    def test_failed_restore_leaves_no_partial_file_and_can_retry(self):
        self.convert()
        target=self.directory/'restored.pdf'
        before={p.name for p in self.directory.iterdir()}
        def fail(handle,data):
            handle.write(data[:32])
            raise OSError('simulated ENOSPC')
        with patch.object(tool,'_write_staged_bytes',side_effect=fail):
            with self.assertRaises(OSError):
                tool.restore(self.md,target)
        self.assertFalse(target.exists())
        self.assertEqual({p.name for p in self.directory.iterdir()},before)
        tool.restore(self.md,target)
        self.assertEqual(target.read_bytes(),self.pdf.read_bytes())

    def test_failed_report_preserves_previous_report(self):
        self.convert()
        target=self.directory/'report.json'
        target.write_bytes(b'previous')
        before={p.name for p in self.directory.iterdir()}
        with patch.object(tool,'_write_staged_bytes',side_effect=OSError('simulated ENOSPC')):
            with self.assertRaises(OSError):
                tool.write_report(self.md,target,{'ok':True})
        self.assertEqual(target.read_bytes(),b'previous')
        self.assertEqual({p.name for p in self.directory.iterdir()},before)

    def test_exclusive_publish_race_preserves_existing_destination(self):
        self.convert()
        target=self.directory/'restored.pdf'
        before={p.name for p in self.directory.iterdir()}
        publish=tool.os.rename if os.name=='nt' else tool.os.link
        def raced(source,destination):
            Path(destination).write_bytes(b'existing user file')
            return publish(source,destination)
        with patch.object(tool.os,'rename' if os.name=='nt' else 'link',side_effect=raced):
            with self.assertRaises(FileExistsError):
                tool.restore(self.md,target)
        self.assertEqual(target.read_bytes(),b'existing user file')
        self.assertEqual({p.name for p in self.directory.iterdir()},before|{'restored.pdf'})

    def test_rotation_metadata_and_text_hash_are_verified(self):
        _,assets,manifest=self.convert()
        for key,bad in (('rotation',180),('rotation_matrix',[1,0,0,1,0,0]),('text_sha256','0'*64)):
            with self.subTest(key=key):
                original=manifest['pages'][1][key]
                manifest['pages'][1][key]=bad
                (assets/'document.json').write_bytes(tool.json_bytes(manifest))
                with self.assertRaises(ValueError):
                    tool.verify(self.md)
                manifest['pages'][1][key]=original


if __name__=="__main__":
    unittest.main()
