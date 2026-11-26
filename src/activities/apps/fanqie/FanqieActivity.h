#pragma once

#if defined(CROSSMUX_EXPERIMENTAL_FANQIE)

#include <optional>

#include "FanqieSource.h"
#include "activities/CatalogActivity.h"

class FanqieActivity final : public CatalogActivity {
 public:
  FanqieActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);
  void onEnter() override;

 private:
  enum class Page { Home, RankGroups, RankCategories, RankBooks, Search, Chapters };

  Page page = Page::Home;
  Page chapterParent = Page::Home;
  fanqie::RankGroup rankGroup = fanqie::RankGroup::MaleReading;
  int categorySelection = 0;
  int bookSelection = 0;

  std::vector<fanqie::RankCategory> categories;
  std::vector<fanqie::Book> books;
  std::vector<fanqie::Chapter> chapters;
  std::vector<freeink::ui::ListItem> rows;
  // Rows hold pointers to these entries and are replaced under RenderLock.
  fanqie::Book selectedBook;
  std::string query;
  std::optional<fanqie::Chapter> pendingChapter;
  bool searchUsedRank = false;

  int listCount() const override { return static_cast<int>(rows.size()); }
  bool hasSearch() const override { return false; }
  void launchFanqieSearch();
  void activateIndex(int index) override;
  void buildScreen(UiScreen& screen) override;
  void drawFooter() override;
  void onBackButton() override;
  void startBrowse() override;
  void retryBrowse() override { startBrowse(); }
  void performSearch(const std::string& input) override;
  void downloadFinished(bool) override {}

  const char* screenTitle() const;
  void showPage(Page next, int selection = 0);
  void loadRankCategories();
  void loadRankBooks();
  void loadSearch();
  void loadDirectory();
  void loadChapter();
  void publishBookRows(std::vector<fanqie::Book> entries, bool usedRank = false);
  void openBook(const fanqie::Book& book, int index);
  void openChapter(const fanqie::Chapter& chapter);
  void openReader(const std::string& path);
  void rebuildRows(int selection = 0);
};

#endif
