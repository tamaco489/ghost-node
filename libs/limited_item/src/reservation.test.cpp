#include "ghost/limited_item/reservation.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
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

constexpr std::int64_t kReservationId = 9'000'000'000;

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

// 予約の処理が読む値。
struct State {
  sim::Clock::TimePoint token_expires_at = kEnd;
  bool has_item = true;
  std::int32_t reserved_count = 9;
  bool has_reservation = false;
  // 予約の行を足すときに、一意の制約とぶつかる
  bool has_conflict = false;
};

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

    db::Result execute(
      const std::string& sql,
      const std::vector<db::Value>& /*params*/
    ) override {
      if (sql.find("access_token_expires_at") != std::string::npos) {
        events_.emplace_back("authenticate");
        return {.rows = {{state_.token_expires_at}}};
      }
      if (sql.find("FOR UPDATE") != std::string::npos) {
        events_.emplace_back("lock");
        if (!state_.has_item) {
          return {};
        }
        return {.rows = {{10, state_.reserved_count, kStart, kEnd}}};
      }
      if (sql.starts_with("SELECT")) {
        events_.emplace_back("find");
        return state_.has_reservation ? db::Result{.rows = {{kReservationId}}}
                                      : db::Result{};
      }
      if (sql.starts_with("INSERT")) {
        events_.emplace_back("insert");
        return state_.has_conflict ? db::Result{}
                                   : db::Result{.rows = {{kReservationId}}};
      }
      events_.emplace_back("update");
      return {};
    }
    void commit() override { events_.emplace_back("commit"); }

   private:
    Events& events_;
    const State& state_;
  };

  Events& events_;
  State state_;
};

struct ReserveResult {
  // 予約できたときは空
  std::string code;
  Events events;
};

ReserveResult run_reserve(const State& state, sim::Clock::TimePoint now) {
  Events events;
  const RecordingClock clock(events, now);
  FakeConnection connection(events, state);
  const std::unique_ptr<db::Transaction> transaction = connection.begin();
  const std::variant<Reservation, http::Error> result = reserve(
    *transaction, 1, 2, clock, [&events] { events.emplace_back("wait"); }
  );
  const auto* error = std::get_if<http::Error>(&result);
  return {
    .code = error == nullptr ? "" : error->code, .events = std::move(events)
  };
}

TEST(Reserve, WaitsAndReadsClockAfterLock) {
  const ReserveResult result = run_reserve({}, kStart);
  EXPECT_EQ(result.code, "");
  EXPECT_EQ(
    result.events, Events({"lock", "wait", "clock", "find", "insert", "update"})
  );
}

TEST(Reserve, WaitsBeforeEveryConflict) {
  ReserveResult result =
    run_reserve({.reserved_count = 10, .has_reservation = true}, kEnd);
  EXPECT_EQ(result.code, "not_on_sale");
  EXPECT_EQ(result.events, Events({"lock", "wait", "clock"}));

  result = run_reserve({.reserved_count = 10, .has_reservation = true}, kStart);
  EXPECT_EQ(result.code, "already_reserved");
  EXPECT_EQ(result.events, Events({"lock", "wait", "clock", "find"}));

  result = run_reserve({.reserved_count = 10}, kStart);
  EXPECT_EQ(result.code, "out_of_stock");
  EXPECT_EQ(result.events, Events({"lock", "wait", "clock", "find"}));

  result = run_reserve({.has_conflict = true}, kStart);
  EXPECT_EQ(result.code, "already_reserved");
  EXPECT_EQ(result.events, Events({"lock", "wait", "clock", "find", "insert"}));
}

TEST(Reserve, DoesNotWaitForUnknownItem) {
  const ReserveResult result = run_reserve({.has_item = false}, kStart);
  EXPECT_EQ(result.code, "limited_item_not_found");
  EXPECT_EQ(result.events, Events({"lock"}));
}

struct HandlerResult {
  http::Response response;
  Events events;
};

// 処理を最後まで進める。ワーカーのあとに、もう一度待てば失敗にする。
// injection を渡すと、DB の障害を掛ける。
HandlerResult run_handler(
  const State& state,
  const std::string& id,
  sim::Injection* injection = nullptr
) {
  Events events;
  const RecordingClock clock(events, kStart);
  FakeConnection connection(events, state);
  auto exchange = std::make_shared<server::Exchange>();
  exchange->request.headers = {{"Authorization", "Bearer user-2"}};
  exchange->parameters = {{"limited_item_id", id}};
  if (injection != nullptr) {
    exchange->injection =
      std::make_shared<server::EndpointInjection>(*injection, "reservations");
  }
  const server::Step first = reservation_handler(clock)(exchange);
  const auto& offload = std::get<server::Offload>(first.action);
  EXPECT_EQ(offload.group, server::WorkerGroup::kContention);
  const server::Step last = offload.work(connection)();
  return {
    .response = std::get<http::Response>(last.action),
    .events = std::move(events)
  };
}

TEST(ReservationHandler, RespondsRightAfterCommit) {
  const HandlerResult result = run_handler({}, "1");
  EXPECT_EQ(result.response.status, 201);
  EXPECT_EQ(
    nlohmann::json::parse(result.response.body),
    nlohmann::json(
      {{"reservation_id", kReservationId},
       {"limited_item_id", 1},
       {"reserved_at", "2026-01-01T00:00:00.000Z"}}
    )
  );
  EXPECT_EQ(
    result.events, Events(
                     {"clock", "authenticate", "lock", "clock", "find",
                      "insert", "update", "commit"}
                   )
  );
}

TEST(ReservationHandler, ChecksTokenThenIdThenItemThenConflict) {
  const auto expect_error = [](
                              const HandlerResult& result, int status,
                              const std::string& code,
                              const std::string& message
                            ) {
    SCOPED_TRACE(code);
    EXPECT_EQ(result.response.status, status);
    EXPECT_EQ(
      nlohmann::json::parse(result.response.body),
      nlohmann::json({{"error", {{"code", code}, {"message", message}}}})
    );
  };
  const HandlerResult expired =
    run_handler({.token_expires_at = kStart, .has_item = false}, "0");
  EXPECT_EQ(expired.response.status, 401);
  EXPECT_EQ(expired.events, Events({"clock", "authenticate"}));

  const HandlerResult invalid_id = run_handler({.has_item = false}, "0");
  EXPECT_EQ(invalid_id.response.status, 400);
  EXPECT_EQ(
    nlohmann::json::parse(invalid_id.response.body)["error"]["code"],
    "invalid_parameter"
  );
  EXPECT_EQ(invalid_id.events, Events({"clock", "authenticate"}));
  expect_error(
    run_handler({.has_item = false}, "7"), 404, "limited_item_not_found",
    "limited item 7 was not found"
  );
  const HandlerResult out_of_stock = run_handler({.reserved_count = 10}, "1");
  expect_error(
    out_of_stock, 409, "out_of_stock", "limited item 1 is out of stock"
  );
  EXPECT_EQ(
    out_of_stock.events,
    Events({"clock", "authenticate", "lock", "clock", "find"})
  );
}

TEST(ReservationHandler, FailsBeforeLockOnlyForValidRequests) {
  sim::Random random;
  sim::Injection injection(
    random, {{"reservations", {}}}, {{std::string(server::kDatabaseTarget), {}}}
  );
  ASSERT_EQ(
    injection.change_target(server::kDatabaseTarget, {.fail_next = 1}),
    sim::ChangeResult::kChanged
  );
  EXPECT_EQ(run_handler({}, "0", &injection).response.status, 400);
  EXPECT_EQ(injection.fail_next(server::kDatabaseTarget), 1);
  const HandlerResult failed = run_handler({}, "1", &injection);
  EXPECT_EQ(failed.response.status, 500);
  EXPECT_EQ(failed.events, Events({"clock", "authenticate"}));
  EXPECT_EQ(run_handler({}, "1", &injection).response.status, 201);
}

}  // namespace
}  // namespace ghost::limited_item
