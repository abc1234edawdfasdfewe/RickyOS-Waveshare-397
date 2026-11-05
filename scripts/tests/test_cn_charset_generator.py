"""Full Chinese UI coverage regenerates with stdlib only; subsets keep ranking."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SCRIPTS = ROOT / 'lib/EpdFont/scripts'


class CnCharsetGeneratorTest(unittest.TestCase):
    def test_full_real_pool_regenerates_both_committed_sets_without_wordfreq(self):
        with tempfile.TemporaryDirectory(prefix='cn-full-charset-') as directory:
            work = Path(directory)
            shutil.copy(SCRIPTS / 'build_cn_charset.py', work)
            shutil.copy(SCRIPTS / 'chars_3500_common.txt', work)
            # -S intentionally disables installed packages, including wordfreq.
            subprocess.run([sys.executable, '-S', str(work / 'build_cn_charset.py'), '--top', '3500',
                            '--require-from', str(ROOT / 'lib/I18n/translations/chinese.yaml'),
                            '--require-from', str(SCRIPTS / 'cn_almanac_chars.txt'), '--review', '0'],
                           check=True, capture_output=True)
            for name in ('cn_common_chars.txt', 'cn_i18n_chars.txt'):
                self.assertEqual((work / name).read_bytes(), (SCRIPTS / name).read_bytes(), name)

    def test_smaller_pool_still_uses_zipf_and_preserves_required_additions(self):
        with tempfile.TemporaryDirectory(prefix='cn-ranked-charset-') as directory:
            work = Path(directory)
            shutil.copy(SCRIPTS / 'build_cn_charset.py', work)
            (work / 'chars_3500_common.txt').write_text('一二三')
            (work / 'required.txt').write_text('四')
            (work / 'wordfreq.py').write_text("def zipf_frequency(char, lang):\n"
                                            "    assert lang == 'zh'\n"
                                            "    return {'一': 1, '二': 3, '三': 2}[char]\n")
            subprocess.run([sys.executable, '-S', str(work / 'build_cn_charset.py'), '--top', '2',
                            '--require-from', str(work / 'required.txt'), '--review', '0'],
                           check=True, capture_output=True)
            self.assertEqual(set((work / 'cn_common_chars.txt').read_text()), set('二三四'))
            self.assertEqual((work / 'cn_i18n_chars.txt').read_text(), '四')

    def test_smaller_subset_reports_missing_ranking_dependency(self):
        with tempfile.TemporaryDirectory(prefix='cn-missing-ranker-') as directory:
            work = Path(directory)
            shutil.copy(SCRIPTS / 'build_cn_charset.py', work)
            (work / 'chars_3500_common.txt').write_text('一二三')
            result = subprocess.run([sys.executable, '-S', str(work / 'build_cn_charset.py'), '--top', '2'],
                                    capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('wordfreq not installed', result.stderr)


if __name__ == '__main__':
    unittest.main()
