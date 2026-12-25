#include "ghost/notice/notices.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>

#include "ghost/db/connection.hpp"

namespace ghost::notice {
namespace {

std::string environment(const char* name) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): 環境変数を書き換える処理がない
  const char* value = std::getenv(name);
  if (value == nullptr) {
    throw std::runtime_error(std::string(name) +
                             " がない。just test-db で動かす");
  }
  return value;
}

std::unique_ptr<db::Connection> connect() {
  return db::connect({.host = environment("GHOST_TEST_DB_HOST"),
                      .user = environment("GHOST_TEST_DB_USER"),
                      .password = environment("GHOST_TEST_DB_PASSWORD"),
                      .database = environment("GHOST_TEST_SCHEMA_DB_NAME")});
}

// 1 つの SQL だけのトランザクションを確定する。
void run(db::Connection& connection, const std::string& sql) {
  const auto transaction = connection.begin();
  transaction->execute(sql, {});
  transaction->commit();
}

class NoticesDatabaseTest : public ::testing::Test {
 protected:
  void SetUp() override { run(*connection_, "TRUNCATE notices"); }

  std::unique_ptr<db::Connection> connection_ = connect();
};

TEST_F(NoticesDatabaseTest, ReadsAllNoticesOnce) {
  run(*connection_,
      "INSERT INTO notices (id, title, body, published_at) VALUES "
      "(1, '古い', '本文 1', '2026-01-01T00:00:00Z'), "
      "(9000000000, '新しい', '本文 2', '2026-01-02T09:00:00.123456+09:00')");
  const Notices notices(*connection_);
  // 読んだあとの変更は、見えない
  run(*connection_, "TRUNCATE notices");

  ASSERT_EQ(notices.notices().size(), 2U);
  const Notice& newest = notices.notices().at(0);
  EXPECT_EQ(newest.id, 9'000'000'000);
  EXPECT_EQ(newest.title, "新しい");
  EXPECT_EQ(newest.body, "本文 2");
  EXPECT_EQ(sim::to_utc_text(newest.published_at), "2026-01-02T00:00:00.123Z");
  EXPECT_EQ(notices.notices().at(1).id, 1);
}

TEST_F(NoticesDatabaseTest, GuidesToLoadDataWhenEmpty) {
  std::string failure;
  try {
    const Notices notices(*connection_);
  } catch (const std::runtime_error& error) {
    failure = error.what();
  }
  EXPECT_NE(failure.find("just db-load all"), std::string::npos) << failure;
}

}  // namespace
}  // namespace ghost::notice
