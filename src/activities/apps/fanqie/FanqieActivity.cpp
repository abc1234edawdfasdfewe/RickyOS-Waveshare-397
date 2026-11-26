#if defined(CROSSMUX_EXPERIMENTAL_FANQIE)

#include "FanqieActivity.h"
#include <Memory.h>
#include <Logging.h>
#include <NeteaseTlsMemory.h>
#include "activities/util/KeyboardEntryActivity.h"

#include <FontCacheManager.h>
#include <HalStorage.h>
#include <I18n.h>
#include <TrustedTime.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string_view>

#include "FanqieTrust.h"
#include "activities/reader/ReaderActivity.h"
#include "components/UITheme.h"

namespace {

constexpr char kSite[] = "https://fanqienovel.com";
constexpr char kRoot[] = "/Fanqie";

struct RankMenuItem {
  fanqie::RankGroup group;
  StrId label;
};

constexpr std::array kRankMenu = {
    RankMenuItem{fanqie::RankGroup::MaleReading, StrId::STR_FANQIE_MALE_READING},
    RankMenuItem{fanqie::RankGroup::MaleNew, StrId::STR_FANQIE_MALE_NEW},
    RankMenuItem{fanqie::RankGroup::FemaleReading, StrId::STR_FANQIE_FEMALE_READING},
    RankMenuItem{fanqie::RankGroup::FemaleNew, StrId::STR_FANQIE_FEMALE_NEW},
};

const char* rankGroupTitle(fanqie::RankGroup group) {
  for (const auto& item : kRankMenu) {
    if (item.group == group) return I18N.get(item.label);
  }
  return tr(STR_FANQIE_RANK);
}

struct Response {
  std::unique_ptr<char, decltype(&std::free)> bytes{nullptr, &std::free};
  size_t limit = 0;
  size_t received = 0;

  std::string_view view() const { return bytes ? std::string_view(bytes.get(), received) : std::string_view{}; }
};

esp_err_t receive(esp_http_client_event_t* event) {
  if (event->event_id != HTTP_EVENT_ON_DATA || event->data_len <= 0) return ESP_OK;
  auto& response = *static_cast<Response*>(event->user_data);
  const auto count = static_cast<size_t>(event->data_len);
  if (count > response.limit - response.received) {
    response.bytes.reset();
    return ESP_FAIL;
  }
  if (!response.bytes) return ESP_FAIL;
  std::memcpy(response.bytes.get() + response.received, event->data, count);
  response.received += count;
  return ESP_OK;
}

Response fetch(const std::string& path, size_t limit, const char* accept) {
  // The foreground activity and NetEase worker cannot run concurrently.
  // Reuse the task-scoped allocator while the client is created AND destroyed.
  struct TlsScope {
    TlsScope() { neteaseTlsMemory::enter(); }
    ~TlsScope() { neteaseTlsMemory::leave(); }
  } tlsScope;
  LOG_INF("FANQIE", "GET %s internal=%zu largest=%zu psram=%zu", path.c_str(),
          heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
          heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
          heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
  if (trustedtime::trustedNow() == 0 && !trustedtime::syncNow(8000)) return {};
  Response response;
  // Use PSRAM for the bounded body and leave internal RAM available for TLS.
  response.bytes.reset(static_cast<char*>(heap_caps_malloc(limit, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
  if (!response.bytes) { LOG_ERR("FANQIE", "OOM: response buffer %zu", limit); return {}; }
  response.limit = limit;

  // The general catalog downloader does not check server identity. This
  // source uses the ESP-IDF client with the site's CA and hostname checks.
  const auto url = kSite + path;
  esp_http_client_config_t config{};
  config.url = url.c_str();
  config.cert_pem = kFanqieRootCa;
  config.timeout_ms = 12000;
  config.disable_auto_redirect = true;
  config.event_handler = receive;
  config.user_data = &response;
  const auto client = esp_http_client_init(&config);
  if (!client) return {};
  const bool headers = esp_http_client_set_header(client, "Accept", accept) == ESP_OK &&
                       esp_http_client_set_header(client, "Accept-Encoding", "identity") == ESP_OK;
  const esp_err_t error = headers ? esp_http_client_perform(client) : ESP_FAIL;
  const int status = esp_http_client_get_status_code(client);
  const bool complete = esp_http_client_is_complete_data_received(client);
  const bool ok = error == ESP_OK && response.bytes && status == 200 && complete;
  LOG_INF("FANQIE", "GET result=%s status=%d bytes=%zu complete=%d PSRAM-TLS=%u/%zu",
          esp_err_to_name(error), status, response.received, complete,
          static_cast<unsigned>(neteaseTlsMemory::allocations()), neteaseTlsMemory::bytes());
  esp_http_client_cleanup(client);
  return ok ? std::move(response) : Response{};
}

bool storeChapter(const std::string& folder, const std::string& path, const std::string& text) {
  if (!Storage.ensureDirectoryExists(kRoot) || !Storage.ensureDirectoryExists(folder.c_str())) return false;
  const auto temporary = path + ".part";
  if (Storage.exists(temporary.c_str()) && !Storage.remove(temporary.c_str())) return false;
  bool complete;
  {
    HalFile output;
    if (!Storage.openFileForWrite("FANQIE", temporary, output)) return false;
    const size_t written = output.write(text.data(), text.size());
    complete = output.close() && written == text.size();
  }
  if (complete && Storage.replaceFile(temporary.c_str(), path.c_str())) return true;
  Storage.remove(temporary.c_str());
  return false;
}

}  // namespace

FanqieActivity::FanqieActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : CatalogActivity("Fanqie", renderer, mappedInput) {}

void FanqieActivity::onEnter() {
  CatalogActivity::onEnter();
  showPage(Page::Home);
}

void FanqieActivity::showPage(Page next, int selection) {
  {
    RenderLock lock;
    page = next;
    rebuildRows(selection);
    state = State::BROWSING;
  }
  requestUpdate();
}

void FanqieActivity::startBrowse() {
  if (pendingChapter) {
    loadChapter();
    return;
  }
  switch (page) {
    case Page::RankCategories: loadRankCategories(); break;
    case Page::RankBooks: loadRankBooks(); break;
    case Page::Search: loadSearch(); break;
    case Page::Chapters: loadDirectory(); break;
    default: showPage(page); break;
  }
}

void FanqieActivity::loadRankCategories() {
  beginLoading();
  if (auto* fonts = renderer.getFontCacheManager()) fonts->releaseSdFontCaches();
  const auto response = fetch("/rank", fanqie::kChapterLimit, "text/html");
  std::vector<fanqie::RankCategory> entries;
  if (fanqie::parseRankCategories(response.view(), rankGroup, entries) != fanqie::ParseResult::Ok) {
    fail(StrId::STR_FANQIE_SOURCE_ERROR);
    return;
  }
  {
    RenderLock lock;
    categories = std::move(entries);
    rebuildRows();
    state = State::BROWSING;
  }
  requestUpdate();
}

void FanqieActivity::loadRankBooks() {
  beginLoading();
  if (auto* fonts = renderer.getFontCacheManager()) fonts->releaseSdFontCaches();
  const std::string_view category = categorySelection ? std::string_view(categories[categorySelection - 1].id)
                                                      : std::string_view{};
  const auto response = fetch(fanqie::rankPath(rankGroup, category), fanqie::kChapterLimit, "text/html");
  std::vector<fanqie::Book> entries;
  if (fanqie::parseRank(response.view(), entries) != fanqie::ParseResult::Ok) {
    fail(StrId::STR_FANQIE_SOURCE_ERROR);
    return;
  }
  publishBookRows(std::move(entries));
}

void FanqieActivity::performSearch(const std::string& input) {
  const auto first = input.find_first_not_of(' ');
  if (first == input.npos) {
    requestUpdate();
    return;
  }
  query = input.substr(first, input.find_last_not_of(' ') - first + 1);
  {
    RenderLock lock;
    page = Page::Search;
    books.clear();
    searchUsedRank = false;
    rebuildRows();
    state = State::CHECK_WIFI;
  }
  if (fanqie::isId(query)) {
    openBook({query, query, {}}, 0);
  } else {
    checkAndConnectWifi();
  }
}

void FanqieActivity::loadSearch() {
  beginLoading();
  if (auto* fonts = renderer.getFontCacheManager()) fonts->releaseSdFontCaches();
  std::vector<fanqie::Book> entries;
  const auto path = fanqie::searchPath(query);
  if (!path.empty()) {
    const auto response = fetch(path, fanqie::kChapterLimit, "application/json");
    if (fanqie::parseSearch(response.view(), entries) == fanqie::ParseResult::Ok && !entries.empty()) {
      publishBookRows(std::move(entries));
      return;
    }
  }
  entries.clear();
  const auto response = fetch("/rank", fanqie::kChapterLimit, "text/html");
  if (fanqie::parseRank(response.view(), entries) != fanqie::ParseResult::Ok) {
    fail(StrId::STR_FANQIE_SOURCE_ERROR);
    return;
  }
  std::erase_if(entries, [this](const auto& book) { return !fanqie::matches(book, query); });
  publishBookRows(std::move(entries), true);
}

void FanqieActivity::publishBookRows(std::vector<fanqie::Book> entries, bool usedRank) {
  {
    RenderLock lock;
    books = std::move(entries);
    searchUsedRank = usedRank;
    rebuildRows();
    state = State::BROWSING;
  }
  requestUpdate();
}

void FanqieActivity::openBook(const fanqie::Book& book, int index) {
  if (!fanqie::isId(book.id)) return;
  {
    RenderLock lock;
    selectedBook = book;
    chapterParent = page;
    bookSelection = index;
    page = Page::Chapters;
    chapters.clear();
    rebuildRows();
    state = State::CHECK_WIFI;
  }
  checkAndConnectWifi();
}

void FanqieActivity::loadDirectory() {
  beginLoading();
  if (auto* fonts = renderer.getFontCacheManager()) fonts->releaseSdFontCaches();
  const auto response = fetch("/api/reader/directory/detail?bookId=" + selectedBook.id, fanqie::kCatalogLimit,
                              "application/json");
  std::vector<fanqie::Chapter> entries;
  if (!response.bytes) { fail(StrId::STR_DOWNLOAD_FAILED); return; }
  if (fanqie::parseDirectory(response.view(), entries) != fanqie::ParseResult::Ok) {
    fail(StrId::STR_FANQIE_SOURCE_ERROR);
    return;
  }
  {
    RenderLock lock;
    chapters = std::move(entries);
    rebuildRows();
    state = State::BROWSING;
  }
  requestUpdate();
}

void FanqieActivity::openChapter(const fanqie::Chapter& chapter) {
  pendingChapter = chapter;
  const auto path = std::string(kRoot) + "/" + selectedBook.id + "/" + chapter.id + ".txt";
  if (Storage.exists(path.c_str())) {
    openReader(path);
  } else {
    checkAndConnectWifi();
  }
}

void FanqieActivity::loadChapter() {
  const auto& chapter = *pendingChapter;
  const auto folder = std::string(kRoot) + "/" + selectedBook.id;
  const auto path = folder + "/" + chapter.id + ".txt";
  beginLoading();
  if (auto* fonts = renderer.getFontCacheManager()) fonts->releaseSdFontCaches();
  std::string body;
  {
    const auto response = fetch("/reader/" + chapter.id, fanqie::kChapterLimit, "text/html");
    if (!response.bytes) { fail(StrId::STR_DOWNLOAD_FAILED); return; }
    const auto result = fanqie::parseChapter(response.view(), selectedBook.id, chapter.id, body);
    if (result != fanqie::ParseResult::Ok) {
      fail(result == fanqie::ParseResult::Restricted ? StrId::STR_FANQIE_NOT_PUBLIC : StrId::STR_FANQIE_SOURCE_ERROR);
      return;
    }
  }
  if (!storeChapter(folder, path, body)) {
    fail(StrId::STR_WEREAD_STORAGE_ERROR);
    return;
  }
  openReader(path);
}

void FanqieActivity::openReader(const std::string& path) {
  auto reader = ReaderActivity::create(renderer, mappedInput, path, false);
  if (!reader) {
    fail(StrId::STR_FILE_OPEN_FAILED);
    return;
  }
  {
    RenderLock lock;
    state = State::BROWSING;
  }
  pendingChapter.reset();
  startActivityForResult(std::move(reader), [](const ActivityResult&) {});
}

void FanqieActivity::rebuildRows(int selection) {
  closeRouting();
  rows.clear();
  rows.reserve(4);  // Fixed home/rank menu capacity; data pages reserve their bounded row counts.
  nav.reset();
  auto add = [&](const char* title, const char* subtitle = nullptr) {
    freeink::ui::ListItem row;
    row.label = title;
    if (subtitle) row.subtitle = subtitle;
    row.actionValue = static_cast<int16_t>(rows.size());
    rows.push_back(row);
  };
  switch (page) {
    case Page::Home:
      add(tr(STR_FANQIE_SEARCH), tr(STR_FANQIE_SEARCH_HINT));
      add(tr(STR_FANQIE_RANK));
      break;
    case Page::RankGroups:
      for (const auto& item : kRankMenu) add(I18N.get(item.label));
      break;
    case Page::RankCategories:
      rows.reserve(1 + categories.size());
      add(tr(STR_FANQIE_RANK_ALL));
      for (const auto& category : categories) add(category.name.c_str());
      break;
    case Page::Search: {
      rows.reserve(1 + books.size());
      const char* notice = nullptr;
      if (searchUsedRank) notice = books.empty() ? tr(STR_FANQIE_NO_RANK_MATCH) : tr(STR_FANQIE_RANK_FALLBACK);
      add(tr(STR_FANQIE_SEARCH_AGAIN), notice);
      for (const auto& book : books) add(book.title.c_str(), book.author.c_str());
      break;
    }
    case Page::RankBooks:
      rows.reserve(books.size());
      for (const auto& book : books) add(book.title.c_str(), book.author.c_str());
      break;
    case Page::Chapters:
      rows.reserve(chapters.size());
      for (const auto& chapter : chapters) add(chapter.title.c_str());
      break;
  }
  if (selection > 0 && selection < listCount()) {
    nav.selected = selection;
    nav.followOnBuild = true;
  }
}

void FanqieActivity::launchFanqieSearch() {
  auto keyboard = makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_FANQIE_SEARCH), query, 96);
  if (!keyboard) { LOG_ERR("FANQIE", "OOM: search keyboard"); fail(StrId::STR_MEMORY_ERROR); return; }
  state = State::SEARCH_INPUT;
  requestUpdate();
  startActivityForResult(std::move(keyboard), [this](const ActivityResult& result) {
    state = State::BROWSING;
    if (!result.isCancelled) performSearch(std::get<KeyboardResult>(result.data).text);
    else requestUpdate();
  });
}

void FanqieActivity::activateIndex(int index) {
  app.clearTapFlash();
  if (index < 0 || index >= listCount()) return;
  switch (page) {
    case Page::Home:
      if (index == 0) launchFanqieSearch();
      else showPage(Page::RankGroups);
      break;
    case Page::RankGroups: {
      {
        RenderLock lock;
        rankGroup = kRankMenu[index].group;
        categorySelection = 0;
        categories.clear();
        page = Page::RankCategories;
        rebuildRows();
        state = State::CHECK_WIFI;
      }
      checkAndConnectWifi();
      break;
    }
    case Page::RankCategories: {
      {
        RenderLock lock;
        categorySelection = index;
        books.clear();
        page = Page::RankBooks;
        rebuildRows();
        state = State::CHECK_WIFI;
      }
      checkAndConnectWifi();
      break;
    }
    case Page::Search:
      if (index == 0) launchFanqieSearch();
      else openBook(books[index - 1], index);
      break;
    case Page::RankBooks:
      openBook(books[index], index);
      break;
    case Page::Chapters:
      openChapter(chapters[index]);
      break;
  }
}

const char* FanqieActivity::screenTitle() const {
  switch (page) {
    case Page::RankGroups: return tr(STR_FANQIE_RANK);
    case Page::RankCategories: return rankGroupTitle(rankGroup);
    case Page::RankBooks:
      return categorySelection ? categories[categorySelection - 1].name.c_str() : rankGroupTitle(rankGroup);
    case Page::Search: return tr(STR_FANQIE_SEARCH_RESULTS);
    case Page::Chapters: return selectedBook.title.c_str();
    default: return tr(STR_FANQIE_TITLE);
  }
}

void FanqieActivity::buildScreen(UiScreen& screen) {
  screenHeader(screen, screenTitle());
  if (buildStatusScreen(screen)) return;
  if (rows.empty()) {
    screen.centeredText(page == Page::Chapters ? tr(STR_NO_CHAPTERS) : tr(STR_NO_ENTRIES), screen.theme().bodyText);
    return;
  }
  freeink::ui::ListProps props;
  props.items = rows.data();
  props.count = static_cast<uint16_t>(rows.size());
  props.action = ACTION_ROW;
  props.inputMask = freeink::ui::InputTouch;
  syncListViewport(screen, props);
  screen.list(props);
}

void FanqieActivity::drawFooter() {
  const auto labels =
      state == State::ERROR
          ? mappedInput.mapLabels(tr(STR_BACK), tr(STR_RETRY), "", "")
          : mappedInput.mapLabels(tr(STR_BACK), page == Page::Chapters ? tr(STR_DOWNLOAD) : tr(STR_OPEN),
                                 tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

void FanqieActivity::onBackButton() {
  if (pendingChapter && state == State::ERROR) {
    pendingChapter.reset();
    {
      RenderLock lock;
      state = State::BROWSING;
    }
    requestUpdate();
    return;
  }
  switch (page) {
    case Page::Home: activityManager.goToApps(); break;
    case Page::RankGroups: showPage(Page::Home, 1); break;
    case Page::RankCategories:
      showPage(Page::RankGroups, static_cast<int>(rankGroup));
      break;
    case Page::RankBooks: showPage(Page::RankCategories, categorySelection); break;
    case Page::Search: showPage(Page::Home); break;
    case Page::Chapters:
      pendingChapter.reset();
      showPage(chapterParent, bookSelection);
      break;
  }
}

#endif
