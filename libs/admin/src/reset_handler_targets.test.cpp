// reset_handler の、対象の名前と、表を戻す順を確かめる。
#include <gtest/gtest.h>

#include <cstddef>
#include <string>
#include <vector>

#include "ghost/admin/reset_handler.hpp"
#include "test_request.hpp"
#include "test_worker.hpp"

namespace ghost::admin {
namespace {

class ResetTargets : public ::testing::Test {
 protected:
  // 限定アイテムが 1 つもない DB
  FakeConnection connection_{
      [](const std::string& /*sql*/) { return db::Result{}; }};
  const sim::SystemClock real_;
  sim::AdjustableClock clock_{real_};
  sim::Random random_;
  sim::Injection injection_{random_, {}, {}};
  ranking::TopCache ranking_cache_;
  const server::Handler handler_ =
      reset_handler(clock_, random_, injection_, ranking_cache_);
};

TEST_F(ResetTargets, ListsAllNamesInErrorMessage) {
  const http::Response response =
      send_body(handler_, R"({"targets":["none"]})");
  EXPECT_EQ(response.status, 400);
  EXPECT_EQ(error_message(response),
            R"(targets must contain only "limited_items", "guilds", )"
            R"("friend_requests", "raids", "rankings", "rooms", "receipts", )"
            R"("idempotency", "clock", "random", "latency", and "faults")");
}

// 表を戻す順は、行をロックする順になる
TEST_F(ResetTargets, RestoresAllTablesInOrder) {
  static_cast<void>(run_to_end(handler_(make_exchange("")), connection_));
  const std::vector<std::string> changes = {
      "limited_item_stocks",  "UPDATE raids",
      "UPDATE guilds",        "DELETE FROM rooms",
      "ranking_scores",       "friend_requests",
      "DELETE FROM receipts", "DELETE FROM idempotency_keys"};
  std::size_t next = 0;
  for (const std::string& change : changes) {
    SCOPED_TRACE(change);
    while (next < connection_.statements.size() &&
           connection_.statements.at(next).find(change) == std::string::npos) {
      ++next;
    }
    ASSERT_LT(next, connection_.statements.size());
  }
}

}  // namespace
}  // namespace ghost::admin
