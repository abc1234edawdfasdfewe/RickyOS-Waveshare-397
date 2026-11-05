"""Exercise production shelf keyboard routing, including empty filtered shelves."""
from pathlib import Path
import unittest

from test_reading_ui_regressions import method, run_cpp

ROOT = Path(__file__).resolve().parents[2]


class RickyButtonShelfTest(unittest.TestCase):
    def test_physical_controls_filters_sort_and_stock_touch_parity(self):
        source = (ROOT / 'src/activities/library/LibraryListActivity.cpp').read_text()
        header = (ROOT / 'src/activities/library/LibraryListActivity.h').read_text()
        program = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <functional>
#include <iterator>
#include <string>
#include <vector>
constexpr unsigned long LONG_PRESS_MS = 1000;
constexpr int RECENT_TAB = 0;
enum class StrId { STR_RICKY_BOOKS_ALL, STR_RICKY_BOOKS_READING, STR_RICKY_BOOKS_UNREAD,
  STR_RICKY_SORT_RECENT_DESC, STR_RICKY_SORT_RECENT_ASC, STR_RICKY_SORT_TITLE_ASC,
  STR_RICKY_SORT_TITLE_DESC, STR_RICKY_SORT_AUTHOR_ASC, STR_RICKY_SORT_AUTHOR_DESC,
  STR_LIBRARY_REBUILD, STR_RICKY_LIBRARY_TOOLS };
struct MappedInputManager {
  enum class Button { Confirm, Back, NavNext, NavPrevious };
  bool touch=false, confirm=false, heldConfirm=false, next=false, previous=false;
  bool hasTouch() const {return touch;}
  bool wasLongPressed(Button button, unsigned long) {return button==Button::Confirm && heldConfirm;}
  bool wasReleased(Button button) const {return button==Button::Confirm && confirm;}
  bool wasPressed(Button button) const {
    return button==Button::NavNext ? next : button==Button::NavPrevious && previous;
  }
};
struct Nav { int selected=0; void reset() {selected=0;} int pageRows() const {return 4;} };
struct Popup {
  std::vector<StrId> options; std::function<void(int)> callback; bool active=false; int selected=-1;
  void show(StrId,const StrId* values,int size,int current,std::function<void(int)> action) {
    options.assign(values,values+size); selected=current; callback=action; active=true;
  }
  bool isActive() const {return active;}
  void select(int choice) {active=false; callback(choice);}
};
struct ButtonNavigator {
  MappedInputManager* input;
  template<class F> void onNextPress(F action) {if(input->next) action();}
  template<class F> void onPreviousPress(F action) {if(input->previous) action();}
  template<class F> void onNextContinuous(F) {}
  template<class F> void onPreviousContinuous(F) {}
  template<class F> void onPreviousRelease(F) {}
  static int nextIndex(int i,int count) {return count>0?(i+1)%count:0;}
  static int previousIndex(int i,int count) {return count>0?(i+count-1)%count:0;}
  static int nextPageIndex(int,int,int) {return 0;}
  static int previousPageIndex(int,int,int) {return 0;}
};
struct RenderLock {template<class T> explicit RenderLock(T&) {}};
struct LibraryListActivity {
  MappedInputManager mappedInput; Nav nav; ButtonNavigator buttonNavigator{&mappedInput}; Popup optionPopup;
  struct {void clearTapFlash() {}} app;
  int count=5, activeTabIndex=0, sortOrder=0, updates=0, applied=0, rebuilds=0, steps=0, toggles=0;
  int opened=0, rowOptions=0, deleted=0, searches=0;
  uint8_t readingFilter=0, descendingTabs=1;
  bool degraded=false, groupsCollapsed=false, navigationStartedOnTabs=false;
  std::string query;
  int listCount() const {return count;}
  Nav& activeNav() {return nav;}
  int ringPos() const {return nav.selected;}
  int selectedEntry() const {return std::max(0,nav.selected-1);}
  bool tabsFocused() const {return ringPos()==0;}
  void requestUpdate() {++updates;}
  void applyFilter() {++applied; count=readingFilter==1?0:5;}
  void promptRebuildIndex() {++rebuilds;}
  void selectTab(int tab,bool) {activeTabIndex=tab; nav.selected=0;}
  void stepTab(int) {++steps;}
  void toggleSortDirection() {++toggles;}
  bool deleteEligible() const {return false;}
  bool groupable() const {return false;}
  void promptDeleteBook(int) {++deleted;}
  void collapseGroups(int) {}
  void activateIndex(int) {++opened;}
  void handleBackAction() {}
  void showRecentBookOptions(int) {++rowOptions;}
  void openSearch() {++searches;}
  void moveRingTo(int i) {nav.selected=i;}
  bool handleButtons(); void navigateButtons();
  void applyRickyShelfSort(int); void showRickyShelfControls();
  MODAL_BACK
};
bool isRecentSort(int) {return true;}
'''.replace('MODAL_BACK', method(header, 'bool mainTabBackReturnsToTabs(').replace(' override', ''))
        for name in ('void LibraryListActivity::applyRickyShelfSort(',
                     'void LibraryListActivity::showRickyShelfControls(',
                     'bool LibraryListActivity::handleButtons(',
                     'void LibraryListActivity::navigateButtons('):
            program += method(source, name) + '\n'
        program += r'''
int main() {
  LibraryListActivity a;
  a.mappedInput.confirm=true;
  assert(a.handleButtons());
#ifdef RICKYOS_PRODUCT
  assert(a.optionPopup.options.size()==10 && a.steps==0);
  assert(a.optionPopup.options[0]==StrId::STR_RICKY_BOOKS_ALL);
  assert(a.optionPopup.options[1]==StrId::STR_RICKY_BOOKS_READING);
  assert(a.optionPopup.options[2]==StrId::STR_RICKY_BOOKS_UNREAD);
  assert(a.optionPopup.options[9]==StrId::STR_LIBRARY_REBUILD);
  assert(!a.mainTabBackReturnsToTabs()); // Back belongs to the modal, not the main tabs.
  a.optionPopup.select(1);
  assert(a.readingFilter==1 && a.applied==1 && a.count==0 && a.nav.selected==0);
  assert(a.mainTabBackReturnsToTabs());
  assert(a.handleButtons()); // Empty filtered shelf can still reopen all controls.
  assert(a.optionPopup.selected==1);
  a.optionPopup.select(0);
  assert(a.readingFilter==0 && a.applied==2 && a.count==5 && a.nav.selected==0);
  a.showRickyShelfControls(); a.optionPopup.select(2);
  assert(a.readingFilter==2 && a.nav.selected==0);
  for(int choice=3;choice<9;++choice) {
    a.nav.selected=4;
    a.showRickyShelfControls(); a.optionPopup.select(choice);
    const int sort=choice-3,tab=sort/2;
    const bool descending=tab==0?sort%2==0:sort%2!=0;
    assert(a.activeTabIndex==tab && a.nav.selected==0);
    assert(bool(a.descendingTabs&(1u<<tab))==descending);
  }
  a.showRickyShelfControls(); a.optionPopup.select(9);
  assert(a.rebuilds==1);
  a.degraded=true;
  const int tab=a.activeTabIndex;
  a.applyRickyShelfSort(0); assert(a.activeTabIndex==tab);
  a.applyRickyShelfSort(6); assert(a.rebuilds==2); // Recovery remains available.
  for(int count: {0,1,5,20}) {
    a.count=count; a.nav.selected=0; a.mappedInput.next=true;
    for(int i=0;i<=count;++i) {a.navigateButtons(); assert(a.nav.selected==(i+1)%(count+1));}
    a.mappedInput.next=false; a.mappedInput.previous=true;
    for(int i=count;i>=0;--i) {a.navigateButtons(); assert(a.nav.selected==i);}
    a.mappedInput.previous=false;
  }
  assert(a.steps==0 && a.searches==0); // No invisible sort band or search action.
#else
  assert(a.steps==1 && a.optionPopup.options.empty());
#endif
  // Existing touch and stock keyboard gestures retain their sort/book behavior.
  LibraryListActivity touch; touch.mappedInput.touch=true; touch.mappedInput.confirm=true;
  assert(touch.handleButtons() && touch.steps==1 && touch.optionPopup.options.empty());
  touch.mappedInput.confirm=false; touch.mappedInput.heldConfirm=true;
  assert(touch.handleButtons() && touch.toggles==1);
  LibraryListActivity row; row.nav.selected=1; row.mappedInput.confirm=true;
  assert(row.handleButtons() && row.opened==1);
  row.mappedInput.confirm=false; row.mappedInput.heldConfirm=true;
  assert(row.handleButtons() && row.rowOptions==1);
#ifdef RICKYOS_PRODUCT
  LibraryListActivity hold; hold.mappedInput.heldConfirm=true;
  assert(hold.handleButtons() && hold.optionPopup.options.size()==10);
#endif
}
'''
        for defines in ((), ('RICKYOS_PRODUCT',)):
            with self.subTest(defines=defines):
                run_cpp(program, defines=defines)


if __name__ == '__main__':
    unittest.main()
