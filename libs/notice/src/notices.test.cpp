#include "ghost/notice/notices.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/db/error.hpp"
#include "ghost/http/sha256.hpp"

namespace ghost::notice {
namespace {

using std::chrono::milliseconds;
using Ids = std::vector<std::int64_t>;

// 決めた行を返すか、決めた例外を投げる接続。
class FakeConnection final : public db::Connection {
 public:
  explicit FakeConnection(std::vector<db::Row> rows) : rows_(std::move(rows)) {}
  explicit FakeConnection(db::Error error) : error_(std::move(error)) {}

  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    return std::make_unique<FakeTransaction>(*this);
  }

 private:
  class FakeTransaction final : public db::Transaction {
   public:
    explicit FakeTransaction(const FakeConnection& connection)
        : connection_(connection) {}

    db::Result execute(const std::string& /*sql*/,
                       const std::vector<db::Value>& /*params*/) override {
      if (connection_.error_) {
        throw db::Error(*connection_.error_);
      }
      return {.rows = connection_.rows_};
    }
    void commit() override {}

   private:
    const FakeConnection& connection_;
  };

  std::vector<db::Row> rows_;
  std::optional<db::Error> error_;
};

// 決めた時刻を返す時計。
class FakeClock final : public sim::Clock {
 public:
  explicit FakeClock(TimePoint now) : now_(now) {}

  [[nodiscard]] TimePoint now() const override { return now_; }
  void set(TimePoint now) { now_ = now; }

 private:
  TimePoint now_;
};

sim::Clock::TimePoint at(const std::string& text) {
  const auto time = sim::parse_rfc3339(text);
  if (!time) {
    throw std::invalid_argument(text);
  }
  return *time;
}

db::Row row(std::int64_t id, const std::string& published_at) {
  return {id, "題名", "本文", at(published_at)};
}

Notices make_notices(std::vector<db::Row> rows) {
  FakeConnection connection(std::move(rows));
  return Notices(connection);
}

std::string load_failure(FakeConnection connection) {
  try {
    const Notices notices(connection);
  } catch (const std::exception& error) {
    return error.what();
  }
  return "";
}

http::Response run(const server::Handler& handler,
                   const std::vector<http::Header>& headers = {}) {
  auto exchange = std::make_shared<server::Exchange>();
  exchange->request.headers = headers;
  const server::Step step = handler(exchange);
  const auto* wait = std::get_if<server::Wait>(&step.action);
  EXPECT_NE(wait, nullptr);
  if (wait == nullptr) {
    return {};
  }
  EXPECT_EQ(wait->delay, milliseconds{0});
  const server::Step last = wait->next();
  const auto* response = std::get_if<http::Response>(&last.action);
  EXPECT_NE(response, nullptr);
  return response == nullptr ? http::Response{} : *response;
}

// ETag が 1 つだけ付いていれば、その値。
std::string etag_of(const http::Response& response) {
  if (response.headers.size() != 1 || response.headers.at(0).name != "ETag") {
    return "";
  }
  return response.headers.at(0).value;
}

// 応答の `data` の ID を、並んだ順に返す。
Ids ids_of(const http::Response& response) {
  Ids ids;
  const nlohmann::json body = nlohmann::json::parse(response.body);
  for (const nlohmann::json& element : body.at("data")) {
    ids.push_back(element.at("id").get<std::int64_t>());
  }
  return ids;
}

TEST(NoticeList, AppearsExactlyAtPublishedTime) {
  const Notices notices = make_notices({row(1, "2026-01-01T00:00:00Z")});
  FakeClock clock(at("2025-12-31T23:59:59.999Z"));
  const server::Handler handler = notice_list_handler(notices, clock);
  const http::Response before = run(handler);
  EXPECT_EQ(before.status, 200);
  // 1 件もなくても、null ではなく空の配列にする
  EXPECT_EQ(before.body, R"({"data":[]})");

  for (const std::string now :
       {"2026-01-01T00:00:00Z", "2026-01-01T00:00:00.001Z"}) {
    SCOPED_TRACE(now);
    clock.set(at(now));
    const http::Response response = run(handler);
    EXPECT_EQ(ids_of(response), Ids{1});
    EXPECT_NE(etag_of(response), etag_of(before));
  }
}

TEST(NoticeList, ReturnsAllFields) {
  FakeConnection connection(std::vector<db::Row>{
      {std::int64_t{9'000'000'000}, "お知らせ \"1\"", "1 行目\n2 行目",
       db::Timestamp(at("2026-01-01T09:00:00.001+09:00")) +
           std::chrono::microseconds{999}}});
  const Notices notices(connection);
  const FakeClock clock(at("2026-06-01T00:00:00Z"));
  const http::Response response = run(notice_list_handler(notices, clock));
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.content_type, "application/json");
  EXPECT_EQ(
      nlohmann::json::parse(response.body),
      nlohmann::json({{"data",
                       {{{"id", 9'000'000'000},
                         {"title", "お知らせ \"1\""},
                         {"body", "1 行目\n2 行目"},
                         {"published_at", "2026-01-01T00:00:00.001Z"}}}}}));
}

TEST(NoticeList, SortsByNewestThenLargestId) {
  const Notices notices = make_notices(
      {row(2, "2026-01-02T00:00:00Z"), row(4, "2026-01-01T00:00:00Z"),
       row(3, "2026-01-02T00:00:00Z"), row(1, "2026-01-03T00:00:00Z")});
  const FakeClock clock(at("2026-06-01T00:00:00Z"));
  EXPECT_EQ(ids_of(run(notice_list_handler(notices, clock))),
            (Ids{1, 3, 2, 4}));
}

TEST(NoticeList, TagsBodyWithItsHash) {
  const Notices notices = make_notices({row(1, "2026-01-01T00:00:00Z")});
  const FakeClock clock(at("2026-06-01T00:00:00Z"));
  const server::Handler handler = notice_list_handler(notices, clock);
  const http::Response response = run(handler);
  EXPECT_EQ(etag_of(response),
            "\"" + http::sha256_hex(response.body).substr(0, 12) + "\"");
  // 内容が同じなら、何度読んでも変わらない
  EXPECT_EQ(etag_of(run(handler)), etag_of(response));
}

TEST(NoticeList, ReturnsNotModifiedWhenEtagMatches) {
  const Notices notices = make_notices({row(1, "2026-01-01T00:00:00Z")});
  const FakeClock clock(at("2026-06-01T00:00:00Z"));
  const server::Handler handler = notice_list_handler(notices, clock);
  const std::string etag = etag_of(run(handler));
  for (const std::string& condition :
       {etag, "W/" + etag, "\"other\", " + etag, std::string("*")}) {
    SCOPED_TRACE(condition);
    const http::Response response =
        run(handler, {{.name = "if-none-match", .value = condition}});
    EXPECT_EQ(response.status, 304);
    EXPECT_TRUE(response.body.empty());
    EXPECT_EQ(etag_of(response), etag);
  }
}

TEST(NoticeList, ReturnsBodyWhenEtagIsOld) {
  const Notices notices = make_notices(
      {row(1, "2026-01-01T00:00:00Z"), row(2, "2026-02-01T00:00:00Z")});
  FakeClock clock(at("2026-01-15T00:00:00Z"));
  const server::Handler handler = notice_list_handler(notices, clock);
  const std::string old_etag = etag_of(run(handler));
  clock.set(at("2026-02-01T00:00:00Z"));
  const http::Response response =
      run(handler, {{.name = "If-None-Match", .value = old_etag}});
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(ids_of(response), (Ids{2, 1}));
  EXPECT_NE(etag_of(response), old_etag);
}

TEST(NoticeList, UsesTimeBeforeDelay) {
  const Notices notices = make_notices({row(1, "2026-01-01T00:00:00Z")});
  FakeClock clock(at("2026-01-15T00:00:00Z"));
  const server::Step step = notice_list_handler(
      notices, clock)(std::make_shared<const server::Exchange>());
  const auto* wait = std::get_if<server::Wait>(&step.action);
  ASSERT_NE(wait, nullptr);
  clock.set(at("2025-01-01T00:00:00Z"));
  const server::Step last = wait->next();
  const auto* response = std::get_if<http::Response>(&last.action);
  ASSERT_NE(response, nullptr);
  EXPECT_EQ(ids_of(*response), Ids{1});
}

TEST(NoticeList, GuidesToLoadDataWhenNothingIsLoaded) {
  EXPECT_EQ(load_failure(FakeConnection(std::vector<db::Row>{})),
            "お知らせ (notices) が 1 件もない。"
            "just db-load all でデータを入れてから、もう一度起動する");
  EXPECT_EQ(load_failure(FakeConnection(db::Error("failed", "42P01", false))),
            "お知らせの表 (notices) がない。"
            "just db-load all でデータを入れてから、もう一度起動する");
}

TEST(NoticeList, PassesOtherDatabaseErrorThrough) {
  FakeConnection connection(db::Error("failed", "57014", false));
  EXPECT_THROW(Notices{connection}, db::Error);
}

}  // namespace
}  // namespace ghost::notice
