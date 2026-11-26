#if defined(CROSSMUX_EXPERIMENTAL_FANQIE)

#include "FanqieSource.h"

#include <ArduinoJson.h>
#include <Utf8.h>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <utility>

#include "FanqieTextTables.h"

namespace fanqie {
namespace {

constexpr size_t kMaxBooks = 20;
constexpr size_t kMaxChapters = 1600;
constexpr size_t kMaxRankCategories = 64;

bool maleRank(RankGroup group) {
  return group == RankGroup::MaleReading || group == RankGroup::MaleNew;
}

bool validCategoryId(std::string_view id) {
  return !id.empty() && id.size() <= 10 &&
         std::all_of(id.begin(), id.end(), [](char digit) { return digit >= '0' && digit <= '9'; });
}

std::string_view pageState(std::string_view html) {
  constexpr std::string_view marker = "window.__INITIAL_STATE__";
  const size_t start = html.find(marker);
  if (start == html.npos) return {};
  html.remove_prefix(start + marker.size());
  const size_t separator = html.find_first_not_of(" \t\r\n");
  if (separator == html.npos || html[separator] != '=') return {};
  html.remove_prefix(separator + 1);
  const size_t object = html.find_first_not_of(" \t\r\n");
  if (object == html.npos || html[object] != '{') return {};
  return html.substr(object);
}

bool parse(JsonDocument& document, std::string_view json, const JsonDocument& filter) {
  return !json.empty() && !deserializeJson(document, json.data(), json.size(), DeserializationOption::Filter(filter),
                                           DeserializationOption::NestingLimit(32));
}

std::string stringValue(JsonVariantConst value) {
  if (const char* str = value.as<const char*>()) return str;
  if (value.is<uint64_t>()) return std::to_string(value.as<uint64_t>());
  return {};
}

bool publicFlag(JsonVariantConst flag) {
  if (flag.is<bool>()) return !flag.as<bool>();
  return (flag.is<int>() && flag.as<int>() == 0) || (flag.is<const char*>() && flag.as<std::string_view>() == "0");
}

bool decodedPoint(uint32_t& cp) {
  if (cp >= 0xE000 && cp <= 0xF8FF) {
    if (cp < kFirstFanqieCharacter || cp - kFirstFanqieCharacter >= kFanqieCharacters.size()) return false;
    cp = kFanqieCharacters[cp - kFirstFanqieCharacter];
    if (cp == '?') return false;
  }
  return cp != REPLACEMENT_GLYPH && (cp >= 32 || cp == '\n' || cp == '\t' || cp == '\r');
}

std::string decodeLabel(JsonVariantConst value) {
  const char* text = value.as<const char*>();
  if (!text) return {};
  auto bytes = reinterpret_cast<const unsigned char*>(text);
  std::string label;
  while (*bytes && label.size() < 300) {
    uint32_t cp = utf8NextCodepoint(&bytes);
    if (!decodedPoint(cp) || cp < 32) cp = REPLACEMENT_GLYPH;
    utf8AppendCodepoint(cp, label);
  }
  return label;
}

ParseResult readBooks(JsonArrayConst rows, const char* idKey, const char* titleKey, std::vector<Book>& books) {
  if (rows.isNull()) return ParseResult::Invalid;
  books.reserve(std::min(rows.size(), kMaxBooks));
  for (JsonObjectConst row : rows) {
    auto id = stringValue(row[idKey]);
    auto title = decodeLabel(row[titleKey]);
    if (!isId(id) || title.empty() ||
        std::any_of(books.begin(), books.end(), [&](const Book& book) { return book.id == id; })) {
      continue;
    }
    books.push_back({std::move(id), std::move(title), decodeLabel(row["author"])});
    if (books.size() == kMaxBooks) break;
  }
  return rows.size() && books.empty() ? ParseResult::Invalid : ParseResult::Ok;
}

bool asciiAlnum(unsigned char ch) {
  return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z');
}

std::string initials(const std::string& value) {
  std::string result;
  auto bytes = reinterpret_cast<const unsigned char*>(value.c_str());
  while (*bytes) {
    const uint32_t cp = utf8NextCodepoint(&bytes);
    if (cp >= 0x4E00 && cp <= 0x9FFF) {
      const char initial = kPinyinInitials[cp - 0x4E00];
      if (initial != '.') result.push_back(initial);
    } else if (cp < 128 && asciiAlnum(static_cast<unsigned char>(cp))) {
      result.push_back(cp >= 'A' && cp <= 'Z' ? cp + ('a' - 'A') : cp);
    }
  }
  return result;
}

bool entity(std::string_view token, uint32_t& cp) {
  if (token == "amp") cp = '&';
  else if (token == "lt") cp = '<';
  else if (token == "gt") cp = '>';
  else if (token == "quot") cp = '"';
  else if (token == "apos") cp = 39;
  else if (token == "nbsp") cp = 160;
  else if (!token.empty() && token.front() == '#') {
    token.remove_prefix(1);
    const bool hex = !token.empty() && (token.front() == 'x' || token.front() == 'X');
    if (hex) token.remove_prefix(1);
    const auto number = std::from_chars(token.data(), token.data() + token.size(), cp, hex ? 16 : 10);
    if (number.ec != std::errc{} || number.ptr != token.data() + token.size() ||
        cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
  } else return false;
  return decodedPoint(cp);
}

// Public chapter fragments currently use paragraphs and line breaks. Reject
// unexpected markup before persisting it as a readable chapter.
bool renderText(const char* content, std::string& output, size_t& visible) {
  auto bytes = reinterpret_cast<const unsigned char*>(content);
  while (*bytes) {
    if (*bytes == '<') {
      std::string_view rest(reinterpret_cast<const char*>(bytes), 1);
      size_t length = 1;
      while (length <= 5 && bytes[length] && bytes[length] != '>') ++length;
      if (length > 5 || bytes[length] != '>') return false;
      rest = {reinterpret_cast<const char*>(bytes), length + 1};
      if (rest == "</p>" || rest == "<br>" || rest == "<br/>" || rest == "<br />") output += '\n';
      else if (rest != "<p>") return false;
      bytes += rest.size();
      continue;
    }

    uint32_t cp;
    if (*bytes == '&') {
      size_t length = 1;
      while (length <= 12 && bytes[length] && bytes[length] != ';' && bytes[length] != ' ' &&
             bytes[length] != '<' && bytes[length] != '&') ++length;
      const bool candidate = length <= 12 && bytes[length] == ';';
      if (candidate) {
        if (!entity({reinterpret_cast<const char*>(bytes + 1), length - 1}, cp)) return false;
        bytes += length + 1;
      } else {
        cp = *bytes++;
      }
    } else {
      cp = utf8NextCodepoint(&bytes);
      if (!decodedPoint(cp)) return false;
    }
    if (cp > 32 && cp != 160 && cp != 0x3000) ++visible;
    utf8AppendCodepoint(cp, output);
  }
  return true;
}

}  // namespace

bool isId(std::string_view value) {
  return value.size() >= 15 && value.size() <= 20 &&
         std::all_of(value.begin(), value.end(), [](char ch) { return ch >= '0' && ch <= '9'; });
}

std::string searchPath(std::string_view query) {
  constexpr char hex[] = "0123456789ABCDEF";
  if (query.empty() || query.size() > 120) return {};
  std::string path = "/api/author/search/search_book/v1?filter=127%2C127%2C127%2C127&page_count=10&page_index=0"
                     "&query_type=0&query_word=";
  for (const unsigned char ch : query) {
    if (ch < 32 || ch == 127) return {};
    if (asciiAlnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') path += ch;
    else {
      path += '%';
      path += hex[ch >> 4];
      path += hex[ch & 15];
    }
  }
  return path;
}

ParseResult parseSearch(std::string_view json, std::vector<Book>& books) {
  JsonDocument filter, document;
  filter["code"] = true;
  auto row = filter["data"]["search_book_data_list"][0];
  row["book_id"] = row["book_name"] = row["author"] = true;
  if (!parse(document, json, filter)) return ParseResult::Invalid;
  const auto code = stringValue(document["code"]);
  if (code == "-5" || document["code"] == -5) return ParseResult::Restricted;
  if (code != "0") return ParseResult::Invalid;
  return readBooks(document["data"]["search_book_data_list"].as<JsonArrayConst>(), "book_id", "book_name", books);
}

std::string rankPath(RankGroup group, std::string_view category) {
  if (!category.empty() && !validCategoryId(category)) return {};
  const bool newBooks = group == RankGroup::MaleNew || group == RankGroup::FemaleNew;
  std::string path = maleRank(group) ? "/rank/1_" : "/rank/0_";
  path += newBooks ? '1' : '2';
  if (!category.empty()) {
    path += '_';
    path += category;
  }
  return path;
}

ParseResult parseRankCategories(std::string_view html, RankGroup group, std::vector<RankCategory>& categories) {
  JsonDocument filter, document;
  const char* audience = maleRank(group) ? "male" : "female";
  auto fields = filter["rank"]["rankCategoryTypeList"][audience][0];
  fields["id"] = fields["name"] = true;
  if (!parse(document, pageState(html), filter)) return ParseResult::Invalid;
  const auto rows = document["rank"]["rankCategoryTypeList"][audience].as<JsonArrayConst>();
  if (rows.isNull()) return ParseResult::Invalid;
  categories.reserve(std::min(rows.size(), kMaxRankCategories));
  for (JsonObjectConst row : rows) {
    auto id = stringValue(row["id"]);
    auto name = decodeLabel(row["name"]);
    if (!validCategoryId(id) || name.empty() ||
        std::any_of(categories.begin(), categories.end(), [&](const RankCategory& item) { return item.id == id; })) {
      continue;
    }
    categories.push_back({std::move(id), std::move(name)});
    if (categories.size() == kMaxRankCategories) break;
  }
  return categories.empty() ? ParseResult::Invalid : ParseResult::Ok;
}

ParseResult parseRank(std::string_view html, std::vector<Book>& books) {
  JsonDocument filter, document;
  auto row = filter["rank"]["book_list"][0];
  row["bookId"] = row["bookName"] = row["author"] = true;
  if (!parse(document, pageState(html), filter)) return ParseResult::Invalid;
  return readBooks(document["rank"]["book_list"].as<JsonArrayConst>(), "bookId", "bookName", books);
}

ParseResult parseDirectory(std::string_view json, std::vector<Chapter>& chapters) {
  JsonDocument filter, document;
  filter["code"] = true;
  auto row = filter["data"]["chapterListWithVolume"][0][0];
  row["itemId"] = row["title"] = row["needPay"] = row["isChapterLock"] = true;
  if (!parse(document, json, filter) || stringValue(document["code"]) != "0") return ParseResult::Invalid;
  const auto volumes = document["data"]["chapterListWithVolume"].as<JsonArrayConst>();
  if (volumes.isNull()) return ParseResult::Invalid;
  size_t count = 0;
  for (JsonArrayConst volume : volumes) {
    count += std::min(volume.size(), kMaxChapters - count);
    if (count == kMaxChapters) break;
  }
  chapters.reserve(count);  // Bounded directory allocation, never grows per chapter.
  for (JsonArrayConst volume : volumes) {
    if (volume.isNull()) return ParseResult::Invalid;
    for (JsonObjectConst entry : volume) {
      if (!publicFlag(entry["needPay"]) || !publicFlag(entry["isChapterLock"])) continue;
      auto id = stringValue(entry["itemId"]);
      if (!isId(id)) continue;
      auto title = decodeLabel(entry["title"]);
      if (title.empty()) title = id;
      chapters.push_back({std::move(id), std::move(title)});
      if (chapters.size() == kMaxChapters) return ParseResult::Ok;
    }
  }
  return ParseResult::Ok;
}

ParseResult parseChapter(std::string_view html, std::string_view bookId, std::string_view chapterId, std::string& text) {
  JsonDocument filter, document;
  auto fields = filter["reader"]["chapterData"];
  fields["bookId"] = fields["itemId"] = fields["needPay"] = fields["isChapterLock"] = true;
  fields["content"] = fields["chapterWordNumber"] = fields["title"] = true;
  if (!parse(document, pageState(html), filter)) return ParseResult::Invalid;
  const auto chapter = document["reader"]["chapterData"].as<JsonObjectConst>();
  if (stringValue(chapter["bookId"]) != bookId || stringValue(chapter["itemId"]) != chapterId) {
    return ParseResult::Invalid;
  }
  if (!publicFlag(chapter["needPay"]) || !publicFlag(chapter["isChapterLock"])) return ParseResult::Restricted;

  const char* content = chapter["content"].as<const char*>();
  if (!content || !*content) return ParseResult::Restricted;
  std::string body = decodeLabel(chapter["title"]);
  if (!body.empty()) body += "\n\n";
  size_t visible = 0;
  if (!renderText(content, body, visible)) return ParseResult::Invalid;

  const auto count = stringValue(chapter["chapterWordNumber"]);
  unsigned int declared = 0;
  const auto number = std::from_chars(count.data(), count.data() + count.size(), declared);
  if (number.ec != std::errc{} || number.ptr != count.data() + count.size() || declared > 1000000) {
    return ParseResult::Invalid;
  }
  if (visible < 500 || visible * 100 < static_cast<size_t>(declared) * 45) return ParseResult::Restricted;
  text = std::move(body);
  return ParseResult::Ok;
}

bool matches(const Book& book, const std::string& query) {
  if (query.empty() || book.title.find(query) != std::string::npos || book.author.find(query) != std::string::npos) {
    return true;
  }
  if (std::any_of(query.begin(), query.end(), [](unsigned char ch) { return ch >= 128; })) return false;
  const auto key = initials(query);
  return !key.empty() &&
         (initials(book.title).find(key) != std::string::npos || initials(book.author).find(key) != std::string::npos);
}

}  // namespace fanqie

#endif
