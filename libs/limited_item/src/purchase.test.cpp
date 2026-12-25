#include "ghost/limited_item/purchase.hpp"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/server/endpoint_injection.hpp"
#include "ghost/sim/injection.hpp"
#include "ghost/sim/random.hpp"

namespace ghost::limited_item {
namespace {

using namespace std::chrono_literals;
using Events = std::vector<std::string>;

constexpr sim::Clock::TimePoint kStart = std::chrono::sys_days{2026y / 1 / 1};
constexpr sim::Clock::TimePoint kEnd = std::chrono::sys_days{2027y / 1 / 1};

constexpr std::int64_t kItemUid = 9'000'000'000;
constexpr std::int64_t kItemId = 1001;
constexpr std::int64_t kPrice = 100;

class RecordingClock final : public sim::Clock {
 public:
  RecordingClock(Events& events, TimePoint now) : events_(events), now_(now) {}

  [[nodiscard]] TimePoint now() const override {
    events_.emplace_back("clock");
    return now_;
  }

 private:
  Events& events_;
  TimePoint now_;
};

// 購入の処理が読む値。
struct State {
  sim::Clock::TimePoint token_expires_at = kEnd;
  bool has_item = true;
  bool has_reservation = true;
  bool is_purchased = false;
  bool has_user = true;
  std::int64_t paid_gems = 150;
  std::int64_t item_id = kItemId;
};

// SQL の一部と、流れたときに記録する名前。
constexpr std::array<std::pair<std::string_view, std::string_view>, 13>
    kSqlEvents{{
        {"SELECT access_token_expires_at", "authenticate"},
        {"FROM limited_item_stocks", "lock stock"},
        {"FROM limited_item_reservations", "find"},
        {"FROM users", "lock user"},
        {"FROM wallets", "read wallet"},
        {"UPDATE wallets", "pay"},
        {"INSERT INTO inventories", "grant"},
        {"UPDATE limited_item_reservations", "mark"},
        {"UPDATE limited_item_stocks", "count"},
        {"INSERT INTO histories", "history"},
        {"INSERT INTO idempotency_keys", "register"},
        {"UPDATE idempotency_keys", "complete"},
        {"DELETE FROM idempotency_keys", "release"},
    }};

// 起きたことを順に記録し、state の値を返す接続。
class FakeConnection final : public db::Connection {
 public:
  FakeConnection(Events& events, const State& state)
      : events_(events), state_(state) {}

  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    return std::make_unique<FakeTransaction>(*this);
  }

 private:
  class FakeTransaction final : public db::Transaction {
   public:
    explicit FakeTransaction(FakeConnection& connection)
        : events_(connection.events_), state_(connection.state_) {}

    db::Result execute(const std::string& sql,
                       const std::vector<db::Value>& /*params*/) override {
      for (const auto& [part, event] : kSqlEvents) {
        if (sql.find(part) != std::string::npos) {
          events_.emplace_back(event);
          return result_of(event);
        }
      }
      throw std::logic_error("知らない SQL: " + sql);
    }
    void commit() override { events_.emplace_back("commit"); }

   private:
    db::Result result_of(std::string_view event) {
      if (event == "authenticate") {
        return {.rows = {{state_.token_expires_at}}};
      }
      if (event == "lock stock" && state_.has_item) {
        return {.rows = {{kPrice, kStart, kEnd}}};
      }
      if (event == "find" && state_.has_reservation) {
        return {
            .rows = {{state_.is_purchased ? std::optional<db::Timestamp>(kStart)
                                          : std::nullopt,
                      state_.item_id}}};
      }
      if (event == "lock user" && state_.has_user) {
        return {.rows = {{std::int64_t{2}}}};
      }
      if (event == "read wallet") {
        return {.rows = {{state_.paid_gems, std::int64_t{5}, std::int64_t{7}}}};
      }
      if (event == "grant") {
        return {.rows = {{kItemUid, kItemId, 1, kStart}}};
      }
      if (event == "register") {
        return {.rows = {{std::int64_t{1}}}};
      }
      return {.rows = {}, .affected_rows = 1};
    }

    Events& events_;
    const State& state_;
  };

  Events& events_;
  State state_;
};

// 1 個ずつ別の枠になる kItemId だけのマスター。
class ItemsConnection final : public db::Connection {
 public:
  [[nodiscard]] std::unique_ptr<db::Transaction> begin() override {
    return std::make_unique<ItemsTransaction>();
  }

 private:
  class ItemsTransaction final : public db::Transaction {
   public:
    db::Result execute(const std::string& /*sql*/,
                       const std::vector<db::Value>& /*params*/) override {
      return {.rows = {{kItemId, "鉄の剣", "weapon", 3, 1,
                        std::optional<std::int32_t>()}}};
    }
    void commit() override {}
  };
};

master::Items make_items() {
  ItemsConnection connection;
  return master::Items(connection);
}

struct PurchaseResult {
  // 購入できたときは空
  std::string code;
  Events events;
};

PurchaseResult run_purchase(const State& state, sim::Clock::TimePoint now) {
  const master::Items items = make_items();
  Events events;
  const RecordingClock clock(events, now);
  FakeConnection connection(events, state);
  const auto transaction = connection.begin();
  const auto result = purchase(*transaction, items, 1, 2, clock,
                               [&events] { events.emplace_back("wait"); });
  const auto* error = std::get_if<http::Error>(&result);
  return {.code = error == nullptr ? "" : error->code,
          .events = std::move(events)};
}

TEST(Purchase, WaitsWithStockLockBeforeLockingUser) {
  const auto result = run_purchase({}, kStart);
  EXPECT_EQ(result.code, "");
  EXPECT_EQ(result.events, Events({"lock stock", "wait", "clock", "find",
                                   "lock user", "read wallet", "pay", "grant",
                                   "mark", "count", "history"}));
}

TEST(Purchase, WaitsBeforeEveryRejection) {
  // 重なったら、先に確かめるものを返す
  State state{.is_purchased = true, .paid_gems = kPrice - 1};
  auto result = run_purchase(state, kEnd);
  EXPECT_EQ(result.code, "not_on_sale");
  EXPECT_EQ(result.events, Events({"lock stock", "wait", "clock"}));

  result = run_purchase(state, kStart);
  EXPECT_EQ(result.code, "already_purchased");
  EXPECT_EQ(result.events, Events({"lock stock", "wait", "clock", "find"}));

  state.is_purchased = false;
  result = run_purchase(state, kStart);
  EXPECT_EQ(result.code, "insufficient_gems");
  EXPECT_EQ(result.events, Events({"lock stock", "wait", "clock", "find",
                                   "lock user", "read wallet"}));

  state.has_reservation = false;
  result = run_purchase(state, kStart);
  EXPECT_EQ(result.code, "not_reserved");
  EXPECT_EQ(result.events, Events({"lock stock", "wait", "clock", "find"}));
}

TEST(Purchase, DoesNotWaitForUnknownItem) {
  const auto result = run_purchase({.has_item = false}, kStart);
  EXPECT_EQ(result.code, "limited_item_not_found");
  EXPECT_EQ(result.events, Events({"lock stock"}));
}

TEST(Purchase, FailsWithoutUserOrMasterItem) {
  EXPECT_THROW(run_purchase({.has_user = false}, kStart), std::runtime_error);
  EXPECT_THROW(run_purchase({.item_id = kItemId + 1}, kStart),
               std::runtime_error);
}

struct HandlerRequest {
  std::string id = "1";
  std::optional<std::string> key = std::nullopt;
};

struct HandlerResult {
  http::Response response;
  Events events;
};

// 処理を最後まで進める。ワーカーに渡したことと、待ったことも記録する。
// injection を渡すと、DB の障害を掛ける。
HandlerResult run_handler(const State& state, const HandlerRequest& request,
                          sim::Injection* injection = nullptr) {
  const master::Items items = make_items();
  Events events;
  const RecordingClock clock(events, kStart);
  FakeConnection connection(events, state);
  auto exchange = std::make_shared<server::Exchange>();
  exchange->request.method = "POST";
  exchange->request.path = "/v1/limited-items/" + request.id + "/purchases";
  exchange->request.headers = {{"Authorization", "Bearer user-2"}};
  if (request.key) {
    exchange->request.headers.push_back({"Idempotency-Key", *request.key});
  }
  exchange->parameters = {{"limited_item_id", request.id}};
  if (injection != nullptr) {
    exchange->injection =
        std::make_shared<server::EndpointInjection>(*injection, "purchases");
  }
  server::Step step = purchase_handler(items, clock)(exchange);
  while (!std::holds_alternative<http::Response>(step.action)) {
    if (const auto* offload = std::get_if<server::Offload>(&step.action)) {
      events.emplace_back(offload->group == server::WorkerGroup::kContention
                              ? "contention"
                              : "general");
      server::Step next = offload->work(connection)();
      step = std::move(next);
    } else {
      events.emplace_back("timer");
      server::Step next = std::get<server::Wait>(step.action).next();
      step = std::move(next);
    }
  }
  return {.response = std::get<http::Response>(step.action),
          .events = std::move(events)};
}

nlohmann::json purchased_body() {
  return {{"limited_item_id", 1},
          {"item",
           {{"item_uid", kItemUid},
            {"item_id", kItemId},
            {"quantity", 1},
            {"acquired_at", "2026-01-01T00:00:00.000Z"}}},
          {"wallet", {{"paid_gems", 50}, {"free_gems", 5}, {"coins", 7}}}};
}

std::string code_of(const HandlerResult& result) {
  return nlohmann::json::parse(result.response.body)
      .at("error")
      .at("code")
      .get<std::string>();
}

TEST(PurchaseHandler, RespondsRightAfterCommitWithoutKey) {
  const auto result = run_handler({}, {});
  EXPECT_EQ(result.response.status, 200);
  EXPECT_EQ(nlohmann::json::parse(result.response.body), purchased_body());
  EXPECT_EQ(result.events,
            Events({"contention", "clock", "authenticate", "lock stock",
                    "clock", "find", "lock user", "read wallet", "pay", "grant",
                    "mark", "count", "history", "commit"}));
}

TEST(PurchaseHandler, RegistersKeyBeforeWaitingForStock) {
  const auto result = run_handler({}, {.key = "k"});
  EXPECT_EQ(result.response.status, 200);
  EXPECT_EQ(nlohmann::json::parse(result.response.body), purchased_body());
  EXPECT_EQ(result.events,
            Events({"general", "clock", "authenticate", "register", "commit",
                    "timer", "contention", "lock stock", "clock", "find",
                    "lock user", "read wallet", "pay", "grant", "mark", "count",
                    "history", "complete", "commit"}));
}

TEST(PurchaseHandler, ReleasesKeyWhenRejected) {
  const auto result = run_handler({.has_reservation = false}, {.key = "k"});
  EXPECT_EQ(result.response.status, 409);
  EXPECT_EQ(
      nlohmann::json::parse(result.response.body),
      nlohmann::json(
          {{"error",
            {{"code", "not_reserved"},
             {"message", "limited item 1 is not reserved by this user"}}}}));
  EXPECT_EQ(result.events,
            Events({"general", "clock", "authenticate", "register", "commit",
                    "timer", "contention", "lock stock", "clock", "find",
                    "release", "commit"}));
}

TEST(PurchaseHandler, ChecksTokenThenIdThenKey) {
  const State expired{.token_expires_at = kStart};
  for (const std::optional<std::string>& key :
       {std::optional<std::string>(), std::optional<std::string>("k")}) {
    SCOPED_TRACE(key.value_or("キーなし"));
    const std::string group = key ? "general" : "contention";
    const auto unauthorized = run_handler(expired, {.id = "0", .key = key});
    EXPECT_EQ(unauthorized.response.status, 401);
    EXPECT_EQ(unauthorized.events, Events({group, "clock", "authenticate"}));

    for (const std::string id : {"0", "01", "x", "9223372036854775808"}) {
      SCOPED_TRACE(id);
      const auto invalid = run_handler({}, {.id = id, .key = key});
      EXPECT_EQ(invalid.response.status, 400);
      EXPECT_EQ(code_of(invalid), "invalid_parameter");
      EXPECT_EQ(invalid.events, Events({group, "clock", "authenticate"}));
    }
  }
  // 空のキーは、キーがないものとして扱わない
  for (const std::string key : {"", "a b"}) {
    SCOPED_TRACE(key);
    const auto invalid = run_handler({}, {.key = key});
    EXPECT_EQ(invalid.response.status, 400);
    EXPECT_EQ(code_of(invalid), "invalid_parameter");
    EXPECT_EQ(invalid.events, Events({"general", "clock", "authenticate"}));
  }
}

TEST(PurchaseHandler, FailsBeforeLockOnlyForValidRequests) {
  sim::Random random;
  sim::Injection injection(random, {{"purchases", {}}},
                           {{std::string(server::kDatabaseTarget), {}}});
  ASSERT_EQ(injection.change_target(server::kDatabaseTarget, {.fail_next = 2}),
            sim::ChangeResult::kChanged);
  EXPECT_EQ(run_handler({}, {.id = "0"}, &injection).response.status, 400);
  EXPECT_EQ(run_handler({}, {.key = ""}, &injection).response.status, 400);
  EXPECT_EQ(injection.fail_next(server::kDatabaseTarget), 2);

  const auto without_key = run_handler({}, {}, &injection);
  EXPECT_EQ(without_key.response.status, 500);
  EXPECT_EQ(without_key.events,
            Events({"contention", "clock", "authenticate"}));
  // キーを消すので、同じキーで再送できる
  const auto with_key = run_handler({}, {.key = "k"}, &injection);
  EXPECT_EQ(with_key.response.status, 500);
  EXPECT_EQ(with_key.events,
            Events({"general", "clock", "authenticate", "register", "commit",
                    "timer", "contention", "release", "commit"}));
  EXPECT_EQ(injection.fail_next(server::kDatabaseTarget), 0);
  EXPECT_EQ(run_handler({}, {.key = "k"}, &injection).response.status, 200);
}

}  // namespace
}  // namespace ghost::limited_item
