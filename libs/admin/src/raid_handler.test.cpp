#include "ghost/admin/raid_handler.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <variant>

#include "test_request.hpp"
#include "test_worker.hpp"

namespace ghost::admin {
namespace {

class FixedClock final : public sim::Clock {
 public:
  [[nodiscard]] TimePoint now() const override {
    return std::chrono::sys_days{std::chrono::year{2026} / 1 / 1};
  }
};

const FixedClock kClock;

server::Step first_step(const std::string& id, const std::string& body) {
  return change_raid(kClock)(make_exchange(body, {{"raid_id", id}}));
}

// DB を使わずに 400 を返すかを確かめ、エラーの文章を返す。
std::string rejected_message(const std::string& id, const std::string& body) {
  const server::Step step = first_step(id, body);
  const auto* response = std::get_if<http::Response>(&step.action);
  if (response == nullptr) {
    ADD_FAILURE() << "応答ではなく、待ちを返した";
    return "";
  }
  EXPECT_EQ(response->status, 400);
  EXPECT_EQ(error_code(*response), "invalid_parameter");
  return error_message(*response);
}

TEST(RaidHandler, RejectsInvalidId) {
  for (const std::string id : {"0", "-1", "01", "a", "9223372036854775808"}) {
    SCOPED_TRACE(id);
    EXPECT_EQ(rejected_message(id, R"({"max_hp":1,"current_hp":1})"),
              "raid_id must be an integer greater than or equal to 1");
  }
}

TEST(RaidHandler, RejectsInvalidBody) {
  for (const std::string body :
       {"", "[]", "{}", R"({"max_hp":10})", R"({"current_hp":1})",
        R"({"max_hp":0,"current_hp":0})",
        R"({"max_hp":1000000000000001,"current_hp":0})",
        R"({"max_hp":10,"current_hp":-1})", R"({"max_hp":10,"current_hp":11})",
        R"({"max_hp":10.0,"current_hp":1})",
        R"({"max_hp":10,"current_hp":null})",
        R"({"max_hp":"10","current_hp":1})",
        R"({"max_hp":10,"current_hp":1,"status":"active"})",
        R"({"max_hp":10,"max_hp":10,"current_hp":1})"}) {
    SCOPED_TRACE(body);
    EXPECT_NE(rejected_message("1", body), "");
  }
  EXPECT_EQ(rejected_message("1", R"({"max_hp":10,"current_hp":11})"),
            "current_hp must be at most max_hp");
}

TEST(RaidHandler, AcceptsBothEndsOfRange) {
  for (const std::string body :
       {R"({"max_hp":1,"current_hp":0})", R"({"max_hp":1,"current_hp":1})",
        R"({"max_hp":1000000000000000,"current_hp":1000000000000000})"}) {
    SCOPED_TRACE(body);
    const server::Step step = first_step("9223372036854775807", body);
    ASSERT_TRUE(std::holds_alternative<server::Offload>(step.action));
    EXPECT_EQ(std::get<server::Offload>(step.action).group,
              server::WorkerGroup::kAdmin);
  }
}

}  // namespace
}  // namespace ghost::admin
