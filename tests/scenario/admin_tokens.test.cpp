#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>

#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"

namespace ghost::scenario {
namespace {

constexpr std::int64_t kUser = 141;
static_assert(kAdminTokensUsers.first <= kUser &&
              kUser <= kAdminTokensUsers.last);

const std::string kUserPath = "/admin/users/" + std::to_string(kUser);

class AdminTokens : public ScenarioTest {
 protected:
  nlohmann::json list(const std::string& query) {
    const HttpResponse response = admin_.get("/admin/tokens?" + query);
    EXPECT_EQ(response.status, 200) << query;
    EXPECT_EQ(response.header("content-type"), "application/json");
    return response.json();
  }

  // status の全ページを順に読み、ユーザーの番号を返す
  nlohmann::json read_all(const std::string& status) {
    nlohmann::json ids = nlohmann::json::array();
    for (std::int64_t page = 1;; ++page) {
      const auto body = list("status=" + status +
                             "&page_size=10000&page=" + std::to_string(page));
      for (const auto& token : body.at("data")) {
        ids.push_back(token.at("user_id"));
      }
      if (body.at("data").empty() ||
          static_cast<std::int64_t>(ids.size()) >=
              body.at("pagination").at("total_count").get<std::int64_t>()) {
        EXPECT_EQ(static_cast<std::int64_t>(ids.size()),
                  body.at("pagination").at("total_count").get<std::int64_t>());
        return ids;
      }
    }
  }

  static bool contains(const nlohmann::json& ids, std::int64_t id) {
    for (const auto& value : ids) {
      if (value.get<std::int64_t>() == id) {
        return true;
      }
    }
    return false;
  }

  void set_access_expiry(const std::string& time) {
    ASSERT_EQ(put(admin_, kUserPath,
                  R"({"access_token_expires_at":")" + time + R"("})")
                  .status,
              200);
  }

  void set_clock(const std::string& time) {
    ASSERT_EQ(put(admin_, "/admin/clock",
                  R"({"mode":"fixed","now":")" + time + R"("})")
                  .status,
              200);
  }

  HttpResponse profile() {
    return load_client().send(
        {.path = "/v1/users/me",
         .headers = {
             {"Authorization", "Bearer user-" + std::to_string(kUser)}}});
  }

  HttpClient admin_ = admin_client();
};

TEST_F(AdminTokens, ReturnsTokensInOrder) {
  const auto body = list("page_size=3");
  ASSERT_EQ(body.at("data").size(), 3U);
  for (std::int64_t i = 0; i < 3; ++i) {
    const auto& token = body.at("data").at(static_cast<std::size_t>(i));
    const std::string id = std::to_string(i + 1);
    EXPECT_EQ(token.at("user_id"), i + 1);
    EXPECT_EQ(token.at("access_token"), "user-" + id);
    EXPECT_EQ(token.at("refresh_token"), "refresh-" + id);
    EXPECT_TRUE(
        token.at("access_token_expires_at").get<std::string>().ends_with("Z"));
    EXPECT_TRUE(
        token.at("refresh_token_expires_at").get<std::string>().ends_with("Z"));
  }
  EXPECT_EQ(body.at("pagination").at("page"), 1);
  EXPECT_EQ(body.at("pagination").at("page_size"), 3);
}

TEST_F(AdminTokens, ReadsEveryUserOnceAcrossPages) {
  const auto ids = read_all("all");
  ASSERT_FALSE(ids.empty());
  for (std::size_t i = 0; i < ids.size(); ++i) {
    ASSERT_EQ(ids.at(i).get<std::int64_t>(), static_cast<std::int64_t>(i) + 1);
  }
}

TEST_F(AdminTokens, ReturnsEmptyDataBeyondLastPage) {
  const auto total = list("page_size=1").at("pagination").at("total_count");
  const auto body = list(
      "page=" + std::to_string(total.get<std::int64_t>() + 1) + "&page_size=1");
  EXPECT_TRUE(body.at("data").empty());
  EXPECT_EQ(body.at("pagination").at("total_count"), total);
}

TEST_F(AdminTokens, SplitsValidAndExpiredByAccessTokenExpiry) {
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-01T00:00:00Z"));
  ASSERT_NO_FATAL_FAILURE(set_access_expiry("2030-01-01T00:00:00Z"));
  // 今が期限と同じなら、期限切れ
  EXPECT_TRUE(contains(read_all("expired"), kUser));
  EXPECT_FALSE(contains(read_all("valid"), kUser));
  EXPECT_TRUE(is_error(profile(), 401, "token_expired"));

  ASSERT_NO_FATAL_FAILURE(set_access_expiry("2030-01-01T00:00:00.001Z"));
  EXPECT_FALSE(contains(read_all("expired"), kUser));
  EXPECT_TRUE(contains(read_all("valid"), kUser));
  EXPECT_EQ(profile().status, 200);
}

TEST_F(AdminTokens, FollowsClockChange) {
  ASSERT_NO_FATAL_FAILURE(set_access_expiry("2030-01-01T00:00:00Z"));
  ASSERT_NO_FATAL_FAILURE(set_clock("2029-12-31T23:59:59Z"));
  EXPECT_TRUE(contains(read_all("valid"), kUser));
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-01T00:00:01Z"));
  EXPECT_TRUE(contains(read_all("expired"), kUser));
  EXPECT_FALSE(contains(read_all("valid"), kUser));
}

TEST_F(AdminTokens, RejectsInvalidQuery) {
  for (const std::string query :
       {"status=other", "page=0", "page=x", "page_size=0", "page_size=10001",
        "page=1&page=2", "status=all&status=valid"}) {
    SCOPED_TRACE(query);
    EXPECT_TRUE(is_error(admin_.get("/admin/tokens?" + query), 400,
                         "invalid_parameter"));
  }
}

TEST_F(AdminTokens, IsNotAvailableOnLoadPort) {
  HttpClient load = load_client();
  EXPECT_TRUE(is_error(load.get("/admin/tokens"), 404, "route_not_found"));
}

}  // namespace
}  // namespace ghost::scenario
