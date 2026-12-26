#pragma once

#include <gtest/gtest.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/db/value.hpp"

namespace ghost::test_support {

// scripts/test-db.sh が渡す環境変数を読む。
// なければ、名前を入れた std::runtime_error を投げる。
[[nodiscard]] std::string environment(const char* name);

// db/schema/ の表がある DB (GHOST_TEST_SCHEMA_DB_NAME) につなぐ。
[[nodiscard]] std::unique_ptr<db::Connection> connect();

// 1 つの SQL だけのトランザクションを確定し、結果を返す。
db::Result run(db::Connection& connection, const std::string& sql,
               const std::vector<db::Value>& params = {});

// wait_until_blocked に渡す、接続の番号を返す。
// 接続は同時に使えないので、別のスレッドに渡す前に呼ぶ。
[[nodiscard]] std::int32_t backend_pid(db::Transaction& transaction);

// pid の接続が、ほかの接続のロックを待ち始めるまで待つ。
// 期限までに待ち始めなければ、理由を付けた失敗を返す。
// EXPECT_TRUE で受ける。
[[nodiscard]] ::testing::AssertionResult wait_until_blocked(std::int32_t pid);

// 別の接続のスレッドで action を動かす。
// ロックを待ち始めたら release を呼び、action を確定するまで待つ。
// 待ち始めたかを返す。EXPECT_TRUE で受ける。
// 待ち始めなくても、release は呼ぶ。
// action が例外を投げたら、テストを失敗にする。
[[nodiscard]] ::testing::AssertionResult blocks_until(
    const std::function<void(db::Transaction&)>& action,
    const std::function<void()>& release);

}  // namespace ghost::test_support
