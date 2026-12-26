#pragma once

#include <cstdint>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <variant>

#include "ghost/http/error.hpp"
#include "ghost/http/query.hpp"

namespace ghost::http {

// API ごとに渡す、page_size の既定と上限。
struct PageLimits {
  std::int64_t default_page_size = 20;
  std::int64_t max_page_size = 100;
};

// 読み取った page と page_size。LIMIT と OFFSET で読むときに使う。
struct PageRequest {
  // 1 以上
  std::int64_t page = 1;
  // 1 以上、PageLimits::max_page_size 以下
  std::int64_t page_size = 1;
  // (page - 1) * page_size。
  // 64 ビットの整数を超えるときは、空 (DB に送らず、空の data を返す)
  std::optional<std::int64_t> offset = 0;
};

// クエリの page と page_size を読む。
//
// - 指定がなければ、page は 1、page_size は limits.default_page_size
// - 数字だけの値を読む。
//   空、符号、数字以外、64 ビットの整数を超える値、範囲の外は、
//   400 の invalid_parameter にする
// - 同じ引数の重複は、parse_query が 400 にする
[[nodiscard]] std::variant<PageRequest, Error> parse_page_request(
    const QueryParameters& parameters, const PageLimits& limits);

// 次の形の本文を作る。data は配列で渡す。
// {"data":[...],"pagination":{"page":...,"page_size":...,"total_count":...}}
[[nodiscard]] nlohmann::json make_page_body(nlohmann::json data,
                                            const PageRequest& request,
                                            std::int64_t total_count);

}  // namespace ghost::http
