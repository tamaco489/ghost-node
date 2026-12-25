#include "ghost/auth/token_refresh_handler.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "ghost/db/connection.hpp"

namespace ghost::auth {
namespace {

using namespace std::chrono_literals;
using TimePoint = sim::Clock::TimePoint;
using Events = std::vector<std::string>;

constexpr TimePoint kNow = std::chrono::sys_days{2026y / 1 / 2} + 3h + 4ms;

class FixedClock final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override { return kNow; }
};

// 起きたことを順に記録する接続。どの SQL にも、リフレッシュトークンの期限だけの
// 1 行を返し、値がなければ 1 行も返さない。
class RecordingConnection final : public db::Connection {
 public:
  explicit RecordingConnection(std::optional<TimePoint> expires_at)
      : expires_at_(expires_at) {}

  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    return std::make_unique<RecordingTransaction>(*this);
  }
  [[nodiscard]] const Events& events() const { return events_; }

 private:
  class RecordingTransaction final : public db::Transaction {
   public:
    explicit RecordingTransaction(RecordingConnection& connection)
        : connection_(connection) {}
    ~RecordingTransaction() override {
      connection_.events_.emplace_back("end");
    }

    RecordingTransaction(const RecordingTransaction&) = delete;
    RecordingTransaction& operator=(const RecordingTransaction&) = delete;
    RecordingTransaction(RecordingTransaction&&) = delete;
    RecordingTransaction& operator=(RecordingTransaction&&) = delete;

    db::Result execute(const std::string& /*sql*/,
                       const std::vector<db::Value>& /*params*/) override {
      connection_.events_.emplace_back("sql");
      if (!connection_.expires_at_) {
        return {};
      }
      return {.rows = {{*connection_.expires_at_}}};
    }
    void commit() override { connection_.events_.emplace_back("commit"); }

   private:
    RecordingConnection& connection_;
  };

  std::optional<TimePoint> expires_at_;
  Events events_;
};

void expect_error(const http::Response& response, int status,
                  const std::string& code) {
  EXPECT_EQ(response.status, status);
  EXPECT_EQ(nlohmann::json::parse(response.body)["error"]["code"], code);
  if (status == 401) {
    ASSERT_EQ(response.headers.size(), 1);
    EXPECT_EQ(response.headers.at(0).name, "WWW-Authenticate");
    EXPECT_EQ(response.headers.at(0).value, "Bearer");
  }
}

class TokenRefreshHandlerTest : public ::testing::Test {
 protected:
  server::Step start(const std::string& body) {
    auto exchange = std::make_shared<server::Exchange>();
    exchange->request.body = body;
    return token_refresh_handler(clock_)(exchange);
  }

  // ワーカーの処理と待ちを経た応答を返す。どちらかを経ていなければ、例外で
  // テストが失敗する。
  http::Response respond_after_wait(RecordingConnection& connection) {
    const server::Step first = start(R"({"refresh_token":"refresh-123"})");
    const auto& offload = std::get<server::Offload>(first.action);
    EXPECT_EQ(offload.group, server::WorkerGroup::kGeneral);
    const server::Step second = offload.work(connection)();
    const server::Step last = std::get<server::Wait>(second.action).next();
    return std::get<http::Response>(last.action);
  }

  const FixedClock clock_;
};

TEST_F(TokenRefreshHandlerTest, RejectsInvalidBodyWithoutWorker) {
  for (const std::string body :
       {"", "refresh-1", "[]", "{}", R"({"refresh_token":null})",
        R"({"refresh_token":1})", R"({"refresh_token":["refresh-1"]})",
        R"({"Refresh_token":"refresh-1"})",
        R"({"refresh_token":"refresh-1","refresh_token":"refresh-1"})"}) {
    SCOPED_TRACE(body);
    const server::Step step = start(body);
    const auto* response = std::get_if<http::Response>(&step.action);
    ASSERT_NE(response, nullptr);
    expect_error(*response, 400, "invalid_parameter");
  }
}

TEST_F(TokenRefreshHandlerTest, RejectsMalformedTokenWithoutWorker) {
  for (const std::string token :
       {"", "refresh-", "refresh-0", "refresh-01", "refresh-abc", "refresh-1 ",
        "user-1", "Bearer refresh-1"}) {
    SCOPED_TRACE(token);
    const server::Step step =
        start(nlohmann::json({{"refresh_token", token}}).dump());
    const auto* response = std::get_if<http::Response>(&step.action);
    ASSERT_NE(response, nullptr);
    ASSERT_NO_FATAL_FAILURE(expect_error(*response, 401, "unauthorized"));
  }
}

TEST_F(TokenRefreshHandlerTest, WaitsAfterCommit) {
  RecordingConnection connection(kNow + 1ms);
  const http::Response response = respond_after_wait(connection);
  EXPECT_EQ(connection.events(), Events({"sql", "sql", "commit", "end"}));
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.content_type, "application/json");
  EXPECT_EQ(nlohmann::json::parse(response.body),
            nlohmann::json({{"access_token", "user-123"},
                            {"expires_at", "2026-01-03T03:00:00.004Z"}}));
}

TEST_F(TokenRefreshHandlerTest, WaitsBeforeErrorsFoundInDatabase) {
  RecordingConnection expired(kNow);
  const http::Response expired_response = respond_after_wait(expired);
  EXPECT_EQ(expired.events(), Events({"sql", "end"}));
  ASSERT_NO_FATAL_FAILURE(
      expect_error(expired_response, 401, "refresh_token_expired"));

  RecordingConnection missing(std::nullopt);
  const http::Response missing_response = respond_after_wait(missing);
  EXPECT_EQ(missing.events(), Events({"sql", "end"}));
  ASSERT_NO_FATAL_FAILURE(expect_error(missing_response, 401, "unauthorized"));
}

}  // namespace
}  // namespace ghost::auth
