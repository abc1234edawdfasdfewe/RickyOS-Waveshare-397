"""Check the production update entry point without network or display hardware."""
from pathlib import Path
import unittest

from test_reading_ui_regressions import method, run_cpp

ROOT = Path(__file__).resolve().parents[2]


class RickyWaveshareOtaEntryTest(unittest.TestCase):
    def test_local_port_stays_offline_while_other_targets_keep_wifi_selection(self):
        source = (ROOT / 'src/activities/settings/OtaUpdateActivity.cpp').read_text()
        program = r'''
#include <cassert>
enum ReadyRow {
  CHECK_UPDATES_ROW,
#ifndef RICKYOS_PRODUCT
  NIGHTLY_ROW,
#endif
  READY_ROW_COUNT,
};
struct Settings {
  bool otaNightlyEnabled = false;
  void saveToFile() {}
} SETTINGS;
struct OtaUpdater { enum class Channel { Stable, Nightly }; };
struct OtaUpdateActivity {
  enum class State { Ready, NoUpdate };
  int selectedReadyRow = CHECK_UPDATES_ROW;
  State state = State::Ready;
  OtaUpdater::Channel selectedChannel = OtaUpdater::Channel::Stable;
  int wifiCalls = 0, updates = 0;
  void beginWifiSelection() { ++wifiCalls; }
  void requestUpdate() { ++updates; }
  void activateReadyRow();
};
struct RenderLock { explicit RenderLock(OtaUpdateActivity&) {} };
''' + method(source, 'void OtaUpdateActivity::activateReadyRow(') + r'''
int main() {
  OtaUpdateActivity activity;
  activity.activateReadyRow();
#if defined(RICKYOS_PRODUCT) && FREEINK_DEVICE_WAVESHARE_EPAPER_397
  assert(activity.state == OtaUpdateActivity::State::NoUpdate);
  assert(activity.wifiCalls == 0 && activity.updates == 1);
#else
  assert(activity.state == OtaUpdateActivity::State::Ready);
  assert(activity.wifiCalls == 1 && activity.updates == 0);
#endif
}
'''
        for defines in (
                ('RICKYOS_PRODUCT=1', 'FREEINK_DEVICE_WAVESHARE_EPAPER_397=1'),
                ('RICKYOS_PRODUCT=1', 'FREEINK_DEVICE_READPICO=1'),
                ('FREEINK_DEVICE_WAVESHARE_EPAPER_397=1',)):
            with self.subTest(defines=defines):
                run_cpp(program, defines=defines)


if __name__ == '__main__':
    unittest.main()
