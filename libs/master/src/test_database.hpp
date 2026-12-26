#pragma once

#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>

#include "ghost/db/connection.hpp"

// マスターの結合テストで使う、DB への接続と SQL の実行。
namespace ghost::master {

inline std::string environment(const char* name) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): 環境変数を書き換える処理がない
  const char* value = std::getenv(name);
  if (value == nullptr) {
    throw std::runtime_error(std::string(name) +
                             " がない。just test-db で動かす");
  }
  return value;
}

inline std::unique_ptr<db::Connection> connect() {
  return db::connect({.host = environment("GHOST_TEST_DB_HOST"),
                      .user = environment("GHOST_TEST_DB_USER"),
                      .password = environment("GHOST_TEST_DB_PASSWORD"),
                      .database = environment("GHOST_TEST_SCHEMA_DB_NAME")});
}

// 1 つの SQL だけのトランザクションを確定する。
inline void run(db::Connection& connection, const std::string& sql) {
  const auto transaction = connection.begin();
  transaction->execute(sql, {});
  transaction->commit();
}

}  // namespace ghost::master
