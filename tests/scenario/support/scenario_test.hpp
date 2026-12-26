#pragma once

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "support/http_client.hpp"

namespace ghost::scenario {

// PUT /admin/faults の、すべての対象。足したら、ここにも足す。
// admin_settings.test.cpp が、GET /admin/state の一覧と同じかを確かめる
inline constexpr std::array<std::string_view, 4> kFaultTargets = {
    "payment", "store", "room_allocator", "database"};

// PUT /admin/faults の、全対象の既定値。
// GET /admin/state の faults と同じで、target の昇順
[[nodiscard]] nlohmann::json default_faults();

// すべてのシナリオテストの土台。
// TEST ではなく、これを継いだクラスか別名と TEST_F で書く。
//
//   using Health = ScenarioTest;
//   TEST_F(Health, ReturnsOk) { ... }
//
// テストごとに、始める前に POST /admin/reset を呼ぶ。
// 始める前には、負荷用のすべてのエンドポイントの遅延と接続を切る率、
// 外部呼び出しと DB の障害も 0 にする。
// ほかのテストが変えた設定と共有の状態は残らないので、終わりに戻さなくてよい。
//
// ランキングのスコアは、1 万件を超える行を書くので戻さない。
// 使うテストが、始めに targets に rankings を指定して戻す。
// ユーザーごとの状態は戻らない (support/users.hpp)。
class ScenarioTest : public ::testing::Test {
 protected:
  // 継いだクラスで書き換えるときは、始めに、
  // ASSERT_NO_FATAL_FAILURE で囲んで呼ぶ
  void SetUp() override;

  // 共有の状態のうち、targets に書いたものだけを初期化する。
  // 1 つのテストの中で繰り返すときに、
  // 回の始めに ASSERT_NO_FATAL_FAILURE で囲んで呼ぶ。
  // ユーザーごとの状態は戻らないので、続けて設定し直す
  static void reset_state(const std::vector<std::string>& targets);

  // 次の 4 つは、設定に失敗したら、テストを失敗にする。
  // そこでテストを止めるときは、ASSERT_NO_FATAL_FAILURE で囲んで呼ぶ。
  // 囲まなければ、続きも進む

  // サーバーの時刻を now で止める。
  void set_clock(const std::string& now);

  // endpoint の遅延を、min_delay から max_delay の間にする。
  void set_latency(const std::string& endpoint,
                   std::chrono::milliseconds min_delay,
                   std::chrono::milliseconds max_delay);
  void set_latency(const std::string& endpoint,
                   std::chrono::milliseconds delay) {
    set_latency(endpoint, delay, delay);
  }

  // 次の DB の処理を 1 回だけ失敗させる。
  void fail_next_database();

  // user_id のユーザーの状態を、change に書いた項目だけ変える。
  // changed を渡すと、変えたあとの状態を入れる
  void change_user(std::int64_t user_id, const nlohmann::json& change,
                   nlohmann::json* changed = nullptr);

  // 管理用のポートにつなぐ
  HttpClient admin_ = admin_client();
};

}  // namespace ghost::scenario
