"""Run production settings regrouping for touch and physical-button devices."""
from pathlib import Path
import re
import unittest

from test_reading_ui_regressions import method, run_cpp

ROOT = Path(__file__).resolve().parents[2]


class RickyButtonProfileTest(unittest.TestCase):
    def test_profile_row_is_button_accessible_and_absent_on_touch_devices(self):
        source = (ROOT / 'src/activities/settings/SettingsActivity.cpp').read_text()
        regroup = method(source, 'void SettingsActivity::reorganizeRickySettings(')
        fields = sorted(set(re.findall(r'&CrossPointSettings::(\w+)', regroup)))
        actions = sorted(set(re.findall(r'SettingAction::(\w+)', regroup)) | {'None', 'About'})
        labels = sorted(set(re.findall(r'StrId::(\w+)', regroup)) | {'STR_ABOUT'})
        profile_case = re.search(
            r'case SettingAction::RickyProfile:\s*.*?break;', source, re.S).group()
        program = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <type_traits>
#include <vector>
namespace BoardConfig {
  bool touch = false;
  bool hasTouch() { return touch; }
}
struct CrossPointSettings {
''' + '\n'.join(f'  uint8_t {field} = 0;' for field in fields) + r'''
};
enum class SettingAction { ''' + ','.join(actions) + r''' };
enum class StrId { ''' + ','.join(labels) + r''' };
struct SettingInfo {
  StrId nameId = StrId::STR_ABOUT;
  SettingAction action = SettingAction::None;
  uint8_t CrossPointSettings::* valuePtr = nullptr;
  static SettingInfo Action(StrId label, SettingAction action) { return {label, action, nullptr}; }
};
struct RickyProfileActivity {};
struct SettingsActivity {
  std::vector<SettingInfo> displaySettings, readerSettings, controlsSettings, systemSettings;
  std::vector<SettingInfo> librarySettings, connectionSettings, fontSettings;
  int profilesOpened = 0;
  template <class T, class Callback> void startActivityForResultWith(Callback) {
    static_assert(std::is_same_v<T, RickyProfileActivity>);
    ++profilesOpened;
  }
  void reorganizeRickySettings();
  void selectSystemRow(int index) {
    const auto resultHandler = [] {};
    switch (systemSettings.at(index).action) {
''' + profile_case + r'''
      default: break;
    }
  }
};
''' + regroup + r'''
int main() {
  for (bool touch : {false, true}) {
    BoardConfig::touch = touch;
    SettingsActivity activity;
    for (int rebuild = 0; rebuild < 3; ++rebuild) {
      activity.displaySettings.clear();
      activity.readerSettings.clear();
      activity.controlsSettings.clear();
      activity.systemSettings.clear();
      activity.librarySettings.clear();
      activity.connectionSettings.clear();
      activity.fontSettings.clear();
      activity.systemSettings.push_back(SettingInfo::Action(StrId::STR_ABOUT, SettingAction::About));
      activity.reorganizeRickySettings();
      const auto count = std::count_if(activity.systemSettings.begin(), activity.systemSettings.end(),
        [](const SettingInfo& row) { return row.action == SettingAction::RickyProfile; });
      assert(count == (touch ? 0 : 1));
      if (!touch) {
        const auto& row = activity.systemSettings.front();
        assert(row.nameId == StrId::STR_RICKY_PROFILE && row.action == SettingAction::RickyProfile);
        activity.selectSystemRow(0);
        assert(activity.profilesOpened == rebuild + 1);
      } else {
        assert(activity.systemSettings.front().action == SettingAction::RickyGestures);
        assert(activity.profilesOpened == 0);
      }
      assert(activity.systemSettings.back().action == SettingAction::About);
      assert(activity.systemSettings.size() == (touch ? 3 : 4));
    }
  }
}
'''
        run_cpp(program, defines=('RICKYOS_PRODUCT=1',))


if __name__ == '__main__':
    unittest.main()
