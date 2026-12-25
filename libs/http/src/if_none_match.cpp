#include "ghost/http/if_none_match.hpp"

#include <string_view>

namespace ghost::http {
namespace {

constexpr std::string_view kWhitespace = " \t";

std::string_view trim(std::string_view text) {
  const auto begin = text.find_first_not_of(kWhitespace);
  if (begin == std::string_view::npos) {
    return {};
  }
  const auto end = text.find_last_not_of(kWhitespace);
  return text.substr(begin, end - begin + 1);
}

std::string_view strip_weak_prefix(std::string_view tag) {
  return tag.starts_with("W/") ? tag.substr(2) : tag;
}

// 引用符で囲んだ、1 文字以上の ETag か。中の引用符は認めない
bool is_entity_tag(std::string_view tag) {
  return tag.size() >= 2 && tag.front() == '"' && tag.back() == '"' &&
         tag.substr(1, tag.size() - 2).find('"') == std::string_view::npos;
}

}  // namespace

// 呼ぶ側が渡す順番は、名前と単体テストで確かめる
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool if_none_match_matches(std::string_view header_value,
                           std::string_view etag) {
  const std::string_view target = strip_weak_prefix(etag);
  while (true) {
    const auto comma = header_value.find(',');
    const std::string_view element = trim(header_value.substr(0, comma));
    if (element == "*") {
      return true;
    }
    const std::string_view tag = strip_weak_prefix(element);
    if (is_entity_tag(tag) && tag == target) {
      return true;
    }
    if (comma == std::string_view::npos) {
      return false;
    }
    header_value.remove_prefix(comma + 1);
  }
}

}  // namespace ghost::http
