#include "FanqieSource.h"

#include <cassert>
#include <fstream>
#include <iostream>
#include <iterator>

using fanqie::ParseResult;
using fanqie::RankGroup;

int main(int argc, char** argv) {
  assert(fanqie::isId("7069948840148732967"));
  assert(!fanqie::isId("../7069948840148732967"));
  assert(fanqie::searchPath("番茄 &").ends_with("%E7%95%AA%E8%8C%84%20%26"));
  assert(fanqie::searchPath("a\nb").empty());
  assert(fanqie::matches({"", "部族荣光", "丧狐"}, "BZRG"));
  assert(fanqie::matches({"", "部族荣光", "丧狐"}, "荣光"));
  assert(!fanqie::matches({"", "部族荣光", "丧狐"}, "abcd"));

  assert(fanqie::rankPath(RankGroup::MaleReading, "258") == "/rank/1_2_258");
  assert(fanqie::rankPath(RankGroup::MaleNew) == "/rank/1_1");
  assert(fanqie::rankPath(RankGroup::FemaleReading) == "/rank/0_2");
  assert(fanqie::rankPath(RankGroup::FemaleNew, "747") == "/rank/0_1_747");
  assert(fanqie::rankPath(RankGroup::FemaleNew, "../747").empty());
  std::vector<fanqie::RankCategory> categories;
  assert(fanqie::parseRankCategories("", RankGroup::FemaleNew, categories) == ParseResult::Invalid);
  assert(fanqie::parseRankCategories(
      R"(<script>window.__INITIAL_STATE__={"rank":{"rankCategoryTypeList":{"male":[{"id":258,"name":"传统玄幻"},{"id":"258","name":"重复"},{"id":"../","name":"非法"}],"female":[{"id":"747","name":"女频悬疑"}]}}})",
      RankGroup::MaleReading, categories) == ParseResult::Ok);
  assert(categories.size() == 1 && categories[0].id == "258" && categories[0].name == "传统玄幻");
  categories.clear();

  std::vector<fanqie::Book> books;
  assert(fanqie::parseSearch(R"({"code":-5})", books) == ParseResult::Restricted);
  assert(fanqie::parseSearch("", books) == ParseResult::Invalid);
  assert(fanqie::parseSearch(
             R"({"code":0,"data":{"search_book_data_list":[{"book_id":"7069948840148732967","book_name":"测试","author":"作者"}]}})",
             books) == ParseResult::Ok);
  assert(books.size() == 1 && books[0].title == "测试");
  books.clear();

  std::vector<fanqie::Chapter> chapters;
  assert(fanqie::parseDirectory(
             R"({"code":0,"data":{"chapterListWithVolume":[[{"itemId":"7069952706521236001","title":"公开","needPay":0,"isChapterLock":false},{"itemId":"7535344092251685400","title":"锁定","needPay":0,"isChapterLock":true}]]}})",
             chapters) == ParseResult::Ok);
  assert(chapters.size() == 1 && chapters[0].title == "公开");
  chapters.clear();

  auto chapterPage = [](const std::string& flags, const std::string& content) {
    return "<script>window.__INITIAL_STATE__ = {\"reader\":{\"chapterData\":{\"bookId\":\"7069948840148732967\","
           "\"itemId\":\"7069952706521236001\",\"title\":\"测试章\",\"chapterWordNumber\":\"700\"," + flags +
           ",\"content\":\"" + content + "\"}}};</script>";
  };
  constexpr auto bookId = "7069948840148732967";
  constexpr auto chapterId = "7069952706521236001";
  const auto full = "<p>公开正文 &amp; &#x60;&#x4E2D;" + std::string(690, 'x') + "</p>";
  const std::string publicFlags = R"("needPay":0,"isChapterLock":false)";
  std::string text;
  assert(fanqie::parseChapter(chapterPage(publicFlags, full), bookId, chapterId, text) == ParseResult::Ok);
  assert(text.starts_with("测试章\n\n公开正文 & `中") && text.ends_with("\n"));
  assert(fanqie::parseChapter(chapterPage(publicFlags, "<p>短预览</p>"), bookId, chapterId, text) ==
         ParseResult::Restricted);
  assert(fanqie::parseChapter(chapterPage(R"("needPay":0,"isChapterLock":true)", full), bookId, chapterId, text) ==
         ParseResult::Restricted);
  assert(fanqie::parseChapter(chapterPage(R"("needPay":0)", full), bookId, chapterId, text) ==
         ParseResult::Restricted);
  assert(fanqie::parseChapter(chapterPage(publicFlags, full), chapterId, chapterId, text) == ParseResult::Invalid);
  assert(fanqie::parseChapter(chapterPage(publicFlags, "<p>&#xE000;" + std::string(700, 'x') + "</p>"), bookId,
                             chapterId, text) == ParseResult::Invalid);
  std::cout << "Synthetic search, catalog, Pinyin, public chapter and access cases passed.\n";

  if (argc == 2) {
    auto read = [&](const char* name) {
      std::ifstream stream(std::string(argv[1]) + "/" + name, std::ios::binary);
      assert(stream.is_open());
      return std::string(std::istreambuf_iterator<char>(stream), {});
    };
    assert(fanqie::parseRank(read("rank.html"), books) == ParseResult::Ok);
    assert(!books.empty());
    assert(fanqie::parseRankCategories(read("rank.html"), RankGroup::MaleReading, categories) == ParseResult::Ok);
    assert(categories.size() >= 10);
    bool fantasy = false;
    for (const auto& category : categories) {
      if (category.id == "258" && category.name == "传统玄幻") fantasy = true;
    }
    assert(fantasy);
    categories.clear();
    assert(fanqie::parseRankCategories(read("rank.html"), RankGroup::FemaleNew, categories) == ParseResult::Ok);
    assert(categories.size() >= 10);
    bool mystery = false;
    for (const auto& category : categories) {
      if (category.id == "747" && category.name == "女频悬疑") mystery = true;
    }
    assert(mystery);
    for (const auto* filename : {"male-read.html", "male-new.html", "female-read.html", "female-new.html",
                                 "male-fantasy.html", "female-mystery.html"}) {
      std::vector<fanqie::Book> ranked;
      assert(fanqie::parseRank(read(filename), ranked) == ParseResult::Ok);
      assert(ranked.size() == 10);
      assert(ranked[0].id != ranked[1].id);
    }
    std::cout << "Official category data and six rankings passed.\n";
    assert(fanqie::parseDirectory(read("catalog.json"), chapters) == ParseResult::Ok);
    assert(!chapters.empty() && chapters[0].id == chapterId);
    assert(fanqie::parseChapter(read("public.html"), bookId, chapterId, text) == ParseResult::Ok);
    assert(fanqie::parseChapter(read("locked.html"), bookId, "7535344092251685400", text) == ParseResult::Restricted);
    std::cout << "Live response fixtures passed: " << books.size() << " ranked books, " << chapters.size()
              << " public-listed chapters, one public body and one locked body.\n";
  }
}
