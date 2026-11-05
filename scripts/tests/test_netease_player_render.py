"""Run the actual NetEase player drawing with the existing bitmap-font harness."""
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import test_music_player_render as base
from test_reading_ui_regressions import method

class NeteasePlayerRenderTest(base.MusicPlayerRenderTest):
    @classmethod
    def setUpClass(cls):
        source=(base.ROOT/'src/activities/apps/netease/NeteaseActivity.cpp').read_text()
        drawing=method(source,'namespace {')+method(source,'void NeteaseActivity::renderPlayer(').replace(
            'void NeteaseActivity::renderPlayer()', 'void MusicPlayerActivity::render(RenderLock&&)')
        cls.source_directory=tempfile.TemporaryDirectory(prefix='netease-render-source-')
        path=Path(cls.source_directory.name)/'render.cpp'
        path.write_text(drawing)
        with patch.object(base,'SOURCE',path):
            cls.harness=base.MusicRenderHarness()

    @classmethod
    def tearDownClass(cls):
        cls.harness.close()
        cls.source_directory.cleanup()

    def test_netease_title_and_source_in_both_orientations(self):
        for w,h,o in ((480,800,0),(800,480,1),(480,800,2),(800,480,3)):
            frame=self.harness.render(w,h,o)
            strings=[c['text'] for c in frame['commands'] if c['kind']=='text']
            self.assertIn('网易云音乐',strings)
            self.assertTrue(any('网易云' in t for t in strings))

if __name__=='__main__':
    unittest.main()
