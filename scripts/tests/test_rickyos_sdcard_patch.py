"""Apply the volume accessor to the pinned SDK through the real build hook."""
import importlib.util
from pathlib import Path
import runpy
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / 'scripts/patch_rickyos_sdcard.py'
HEADER = Path('freeink-sdk/libs/hardware/SDCardManager/include/SDCardManager.h')
spec = importlib.util.spec_from_file_location('ricky_sdcard_patch', SCRIPT)
patch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(patch)


class RickySdcardPatchTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        relative = HEADER.relative_to('freeink-sdk')
        cls.source = subprocess.check_output(
            ['git', '-C', str(ROOT / 'freeink-sdk'), 'show', f'HEAD:{relative}'], text=True)

    def test_pinned_header_receives_only_the_volume_accessor_and_is_idempotent(self):
        updated = patch.patch_text(self.source, patch.OLD_DECL, patch.NEW_DECL)
        self.assertEqual(updated.count('FsVolume& mountedVolume() { return vol(); }'), 1)
        self.assertEqual(updated.replace(patch.NEW_DECL, patch.OLD_DECL), self.source)
        self.assertEqual(patch.patch_text(updated, patch.OLD_DECL, patch.NEW_DECL), updated)

    def test_real_build_hook_patches_only_the_two_product_hardware_environments(self):
        for target in ('rickyos_readpico', 'rickyos_waveshare_epaper_397',
                       'waveshare_epaper_397', 'readpico', 'default', 'rickyos_unknown'):
            with self.subTest(target=target), tempfile.TemporaryDirectory() as directory:
                header = Path(directory) / HEADER
                header.parent.mkdir(parents=True)
                header.write_text(self.source)

                class BuildEnv:
                    def subst(self, value):
                        return {'$PIOENV': target, '$PROJECT_DIR': directory}[value]

                for _ in range(2):
                    runpy.run_path(str(SCRIPT), init_globals={'Import': lambda _: None, 'env': BuildEnv()})
                eligible = target in ('rickyos_readpico', 'rickyos_waveshare_epaper_397')
                expected = patch.patch_text(self.source, patch.OLD_DECL, patch.NEW_DECL) if eligible else self.source
                self.assertEqual(header.read_text(), expected)

    def test_missing_or_duplicate_sdk_anchor_fails_closed(self):
        for source in (self.source.replace(patch.OLD_DECL, ''), self.source + patch.OLD_DECL):
            with self.subTest(source=source[-80:]), self.assertRaises(RuntimeError):
                patch.patch_text(source, patch.OLD_DECL, patch.NEW_DECL)


if __name__ == '__main__':
    unittest.main()
