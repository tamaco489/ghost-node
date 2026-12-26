#include "ghost/http/if_none_match.hpp"

#include <cstddef>
#include <string_view>

#include "syntax.hpp"

namespace ghost::http {
namespace {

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
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
bool if_none_match_matches(
  std::string_view header_value,
  std::string_view etag
) {
  // NOLINTEND(bugprone-easily-swappable-parameters)
  const std::string_view target = strip_weak_prefix(etag);
  while (true) {
    const std::size_t comma = header_value.find(',');
    const std::string_view element =
      trim_whitespace(header_value.substr(0, comma));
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
