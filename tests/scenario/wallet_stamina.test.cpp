#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>

#include "support/error_response.hpp"
#include "support/http_client.hpp"
#include "support/request.hpp"
#include "support/scenario_test.hpp"
#include "support/users.hpp"

namespace ghost::scenario {
namespace {

constexpr std::int64_t kUser = 161;
static_assert(
  kWalletStaminaUsers.first <= kUser && kUser <= kWalletStaminaUsers.last
);

const std::string kWallet = "/v1/users/me/wallet";
const std::string kStamina = "/v1/users/me/stamina";

class WalletStamina : public ScenarioTest {
 protected:
  // 時刻を止め、その時刻では切れない期限を、使うユーザーに付ける
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(ScenarioTest::SetUp());
    ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-01T00:00:00Z"));
    ASSERT_NO_FATAL_FAILURE(
      change_user(kUser, {{"access_token_expires_at", "2099-12-31T23:59:59Z"}})
    );
  }

  HttpResponse get(const std::string& path) {
    return load_.send(authorized_request(kUser, "GET", path));
  }

  void expect_stamina(
    std::int32_t current,
    const nlohmann::json& next_recover_at
  ) {
    const HttpResponse response = get(kStamina);
    EXPECT_EQ(response.status, 200);
    EXPECT_EQ(response.header("content-type"), "application/json");
    EXPECT_EQ(
      response.json(), nlohmann::json(
                         {{"current", current},
                          {"max", 100},
                          {"recover_interval_seconds", 300},
                          {"next_recover_at", next_recover_at}}
                       )
    );
  }

  HttpClient load_ = load_client();
};

TEST_F(WalletStamina, ReturnsWalletChangedByAdmin) {
  ASSERT_NO_FATAL_FAILURE(change_user(
    kUser, {{"wallet", {{"paid_gems", 0}, {"free_gems", 20}, {"coins", 30}}}}
  ));
  ASSERT_NO_FATAL_FAILURE(
    change_user(kUser, {{"wallet", {{"coins", 1'000'000'000'000'000}}}})
  );
  const HttpResponse response = get(kWallet);
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.header("content-type"), "application/json");
  EXPECT_EQ(
    response.json(),
    nlohmann::json(
      {{"paid_gems", 0}, {"free_gems", 20}, {"coins", 1'000'000'000'000'000}}
    )
  );
}

TEST_F(WalletStamina, RecoversStaminaAsTimePasses) {
  ASSERT_NO_FATAL_FAILURE(change_user(
    kUser,
    {{"stamina", {{"current", 98}, {"updated_at", "2030-01-01T00:00:00Z"}}}}
  ));
  expect_stamina(98, "2030-01-01T00:05:00.000Z");
  ASSERT_NO_FATAL_FAILURE(set_clock("2030-01-01T00:05:00Z"));
  expect_stamina(99, "2030-01-01T00:10:00.000Z");
}

TEST_F(WalletStamina, RejectsUnauthenticatedRequest) {
  for (const std::string& path : {kWallet, kStamina}) {
    SCOPED_TRACE(path);
    const HttpResponse response = load_.get(path);
    EXPECT_TRUE(is_error(response, 401, "unauthorized"));
    EXPECT_EQ(response.header("www-authenticate"), "Bearer");
  }
  ASSERT_NO_FATAL_FAILURE(
    change_user(kUser, {{"access_token_expires_at", "2030-01-01T00:00:00Z"}})
  );
  for (const std::string& path : {kWallet, kStamina}) {
    SCOPED_TRACE(path);
    const HttpResponse response = get(path);
    EXPECT_TRUE(is_error(response, 401, "token_expired"));
    EXPECT_EQ(response.header("www-authenticate"), "Bearer");
  }
}

TEST_F(WalletStamina, WaitsForInjectedDelay) {
  constexpr std::chrono::milliseconds kDelay{100};
  for (const std::string& path : {kWallet, kStamina}) {
    SCOPED_TRACE(path);
    ASSERT_NO_FATAL_FAILURE(set_latency("GET " + path, kDelay));
    const std::chrono::steady_clock::time_point start =
      std::chrono::steady_clock::now();
    EXPECT_EQ(get(path).status, 200);
    EXPECT_GE(std::chrono::steady_clock::now() - start, kDelay);
  }
}

}  // namespace
}  // namespace ghost::scenario
