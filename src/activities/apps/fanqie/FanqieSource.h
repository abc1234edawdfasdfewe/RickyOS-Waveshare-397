#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace fanqie {

struct Book {
  std::string id;
  std::string title;
  std::string author;
};

struct Chapter {
  std::string id;
  std::string title;
};

struct RankCategory {
  std::string id;
  std::string name;
};

enum class RankGroup { MaleReading, MaleNew, FemaleReading, FemaleNew };

enum class ParseResult { Ok, Invalid, Restricted };

constexpr size_t kCatalogLimit = 768 * 1024;
constexpr size_t kChapterLimit = 160 * 1024;

bool isId(std::string_view value);
std::string searchPath(std::string_view query);
ParseResult parseSearch(std::string_view json, std::vector<Book>& books);
std::string rankPath(RankGroup group, std::string_view category = {});
ParseResult parseRankCategories(std::string_view html, RankGroup group, std::vector<RankCategory>& categories);
ParseResult parseRank(std::string_view html, std::vector<Book>& books);
ParseResult parseDirectory(std::string_view json, std::vector<Chapter>& chapters);
ParseResult parseChapter(std::string_view html, std::string_view bookId, std::string_view chapterId, std::string& text);
bool matches(const Book& book, const std::string& query);

}  // namespace fanqie
