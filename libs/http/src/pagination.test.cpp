#include "ghost/http/pagination.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

namespace ghost::http {
namespace {

constexpr PageLimits kDefaultLimits{.default_page_size = 20,
                                    .max_page_size = 100};
constexpr PageLimits kTokenLimits{.default_page_size = 1000,
                                  .max_page_size = 10000};

std::variant<PageRequest, Error> parse(std::string_view query,
                                       const PageLimits& limits) {
  auto parameters = parse_query(query);
  EXPECT_TRUE(std::holds_alternative<QueryParameters>(parameters));
  return parse_page_request(std::get<QueryParameters>(parameters), limits);
}

TEST(ParsePageRequestTest, UsesDefaults) {
  const auto result = parse("", kDefaultLimits);
  ASSERT_TRUE(std::holds_alternative<PageRequest>(result));
  const auto& request = std::get<PageRequest>(result);
  EXPECT_EQ(request.page, 1);
  EXPECT_EQ(request.page_size, 20);
  EXPECT_EQ(request.offset, 0);

  const auto tokens = parse("", kTokenLimits);
  ASSERT_TRUE(std::holds_alternative<PageRequest>(tokens));
  EXPECT_EQ(std::get<PageRequest>(tokens).page_size, 1000);
}

TEST(ParsePageRequestTest, ReadsValuesAndComputesOffset) {
  const auto result = parse("page=3&page_size=50", kDefaultLimits);
  ASSERT_TRUE(std::holds_alternative<PageRequest>(result));
  const auto& request = std::get<PageRequest>(result);
  EXPECT_EQ(request.page, 3);
  EXPECT_EQ(request.page_size, 50);
  EXPECT_EQ(request.offset, 100);
}

TEST(ParsePageRequestTest, AcceptsLimitsOfPageSize) {
  for (const auto& [query, limits, expected] : {
           std::tuple{"page_size=1", kDefaultLimits, std::int64_t{1}},
           std::tuple{"page_size=100", kDefaultLimits, std::int64_t{100}},
           std::tuple{"page_size=10000", kTokenLimits, std::int64_t{10000}},
       }) {
    SCOPED_TRACE(query);
    const auto result = parse(query, limits);
    ASSERT_TRUE(std::holds_alternative<PageRequest>(result));
    EXPECT_EQ(std::get<PageRequest>(result).page_size, expected);
  }
}

TEST(ParsePageRequestTest, RejectsInvalidValues) {
  for (const std::string_view query : {
           "page=0",
           "page=-1",
           "page=%2B1",
           "page=",
           "page",
           "page=abc",
           "page=1x",
           "page=1.5",
           "page=%201",
           "page=9223372036854775808",
           "page=99999999999999999999",
           "page_size=0",
           "page_size=101",
           "page_size=-5",
           "page_size=",
           "page_size=ten",
           "page_size=99999999999999999999",
       }) {
    SCOPED_TRACE(query);
    const auto result = parse(query, kDefaultLimits);
    ASSERT_TRUE(std::holds_alternative<Error>(result));
    EXPECT_EQ(std::get<Error>(result).status, 400);
    EXPECT_EQ(std::get<Error>(result).code, "invalid_parameter");
  }
  const auto over = parse("page_size=10001", kTokenLimits);
  ASSERT_TRUE(std::holds_alternative<Error>(over));
  EXPECT_EQ(std::get<Error>(over).code, "invalid_parameter");
}

TEST(ParsePageRequestTest, RejectsDuplicateParameters) {
  const auto parameters = parse_query("page=1&page=2");
  ASSERT_TRUE(std::holds_alternative<Error>(parameters));
  EXPECT_EQ(std::get<Error>(parameters).code, "invalid_parameter");
}

TEST(ParsePageRequestTest, ReturnsNoOffsetWhenItOverflows) {
  const auto result = parse("page=9223372036854775807&page_size=100",
                            kDefaultLimits);
  ASSERT_TRUE(std::holds_alternative<PageRequest>(result));
  const auto& request = std::get<PageRequest>(result);
  EXPECT_EQ(request.page, 9223372036854775807);
  EXPECT_FALSE(request.offset.has_value());
}

TEST(ParsePageRequestTest, KeepsLargestOffset) {
  // (page - 1) * 1 が最大の値になる境界
  const auto result = parse("page=9223372036854775807&page_size=1",
                            kDefaultLimits);
  ASSERT_TRUE(std::holds_alternative<PageRequest>(result));
  EXPECT_EQ(std::get<PageRequest>(result).offset, 9223372036854775806);
}

TEST(MakePageBodyTest, BuildsDataAndPagination) {
  const PageRequest request{.page = 2, .page_size = 3, .offset = 3};
  const auto body = make_page_body(nlohmann::json::array({1, 2}), request, 5);
  const auto expected = nlohmann::json::parse(
      R"({"data":[1,2],"pagination":{"page":2,"page_size":3,"total_count":5}})");
  EXPECT_EQ(body, expected);
}

TEST(MakePageBodyTest, KeepsEmptyDataAsArray) {
  const PageRequest request{.page = 1, .page_size = 20, .offset = 0};
  const auto body = make_page_body(nlohmann::json::array(), request, 0);
  EXPECT_TRUE(body.at("data").is_array());
  EXPECT_TRUE(body.at("data").empty());
  EXPECT_EQ(body.at("pagination").at("total_count"), 0);
}

// 固定の行を、LIMIT と OFFSET と同じ読み方で返すテスト用の処理。
nlohmann::json fetch_page(const std::vector<int>& rows,
                          const PageRequest& request) {
  auto data = nlohmann::json::array();
  if (request.offset) {
    const auto offset = static_cast<std::size_t>(*request.offset);
    const auto limit = static_cast<std::size_t>(request.page_size);
    for (std::size_t i = offset; i < rows.size() && i < offset + limit; ++i) {
      data.push_back(rows[i]);
    }
  }
  return make_page_body(std::move(data), request,
                        static_cast<std::int64_t>(rows.size()));
}

TEST(PaginationTest, ReadsEveryRowOnceAcrossAllPages) {
  for (const std::size_t count : {0U, 1U, 6U, 7U, 8U, 50U}) {
    SCOPED_TRACE(count);
    std::vector<int> rows(count);
    for (std::size_t i = 0; i < count; ++i) {
      rows[i] = static_cast<int>(i);
    }
    const PageLimits limits{.default_page_size = 7, .max_page_size = 7};

    std::vector<int> collected;
    std::int64_t total = 0;
    for (std::int64_t page = 1; page <= 100; ++page) {
      const auto result = parse("page=" + std::to_string(page), limits);
      ASSERT_TRUE(std::holds_alternative<PageRequest>(result));
      const auto body = fetch_page(rows, std::get<PageRequest>(result));
      total = body.at("pagination").at("total_count").get<std::int64_t>();
      const auto& data = body.at("data");
      if (data.empty()) {
        break;
      }
      for (const auto& row : data) {
        collected.push_back(row.get<int>());
      }
    }
    EXPECT_EQ(total, static_cast<std::int64_t>(count));
    EXPECT_EQ(collected, rows);
  }
}

TEST(PaginationTest, ReturnsEmptyDataBeyondLastPage) {
  const std::vector<int> rows{1, 2, 3};
  for (const std::string_view query : {
           "page=2",
           "page=1000000",
           "page=9223372036854775807",
           "page=9223372036854775807&page_size=100",
       }) {
    SCOPED_TRACE(query);
    const auto result = parse(query, kDefaultLimits);
    ASSERT_TRUE(std::holds_alternative<PageRequest>(result));
    const auto body = fetch_page(rows, std::get<PageRequest>(result));
    EXPECT_TRUE(body.at("data").is_array());
    EXPECT_TRUE(body.at("data").empty());
    EXPECT_EQ(body.at("pagination").at("total_count"), 3);
  }
}

}  // namespace
}  // namespace ghost::http
