#pragma once

#include <gtest/gtest.h>

namespace ghost::scenario {

// すべてのシナリオテストの土台。TEST ではなく、これを継いだクラスか別名と
// TEST_F で書く。
//
//   using Health = ScenarioTest;
//   TEST_F(Health, ReturnsOk) { ... }
//
// テストごとに、始める前に POST /admin/reset を呼び、負荷用のすべての
// エンドポイントの遅延と接続を切る率、外部呼び出しと DB の障害を 0 にする。
// ほかのテストが変えた設定と共有の状態は残らないので、終わりに戻さなくてよい。
//
// ランキングのスコアは、1 万件を超える行を書くので戻さない。使うテストが、
// 始めに targets に rankings を指定して戻す。
// ユーザーごとの状態は戻らない (support/users.hpp)。
class ScenarioTest : public ::testing::Test {
 protected:
  // 継いだクラスで書き換えるときは、始めに、ASSERT_NO_FATAL_FAILURE で囲んで
  // 呼ぶ
  void SetUp() override;
};

}  // namespace ghost::scenario
