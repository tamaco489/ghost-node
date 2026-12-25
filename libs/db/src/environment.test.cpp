#include "ghost/db/environment.hpp"

#include <gtest/gtest.h>

#include <map>
#include <stdexcept>
#include <string>

namespace ghost::db {
namespace {

using Variables = std::map<std::string, std::string>;

Variables make_variables() {
  return {{"GHOST_DB_HOST", "db.test"},
          {"GHOST_DB_PORT", "15432"},
          {"GHOST_DB_USER", "test-user"},
          {"GHOST_DB_PASSWORD", "secret-password"},
          {"GHOST_DB_NAME", "test-database"}};
}

ConnectionOptions read(const Variables& variables) {
  return connection_options_from([&](const char* name) -> const char* {
    const auto found = variables.find(name);
    return found == variables.end() ? nullptr : found->second.c_str();
  });
}

// 読むのに失敗したときの文章。失敗しなければ、テストを失敗にする。
std::string read_failure(const Variables& variables) {
  try {
    static_cast<void>(read(variables));
  } catch (const std::invalid_argument& error) {
    return error.what();
  }
  ADD_FAILURE() << "例外が投げられない";
  return "";
}

TEST(ConnectionOptionsFrom, ReadsAllVariables) {
  const ConnectionOptions options = read(make_variables());
  EXPECT_EQ(options.host, "db.test");
  EXPECT_EQ(options.port, 15432);
  EXPECT_EQ(options.user, "test-user");
  EXPECT_EQ(options.password, "secret-password");
  EXPECT_EQ(options.database, "test-database");
}

TEST(ConnectionOptionsFrom, NamesAllMissingVariables) {
  EXPECT_EQ(read_failure({}),
            "環境変数が足りない: GHOST_DB_HOST, GHOST_DB_PORT, GHOST_DB_USER, "
            "GHOST_DB_PASSWORD, GHOST_DB_NAME");

  // 空も、足りないとみなす。ある変数の値は出さない
  Variables variables = make_variables();
  variables["GHOST_DB_USER"] = "";
  variables.erase("GHOST_DB_NAME");
  EXPECT_EQ(read_failure(variables),
            "環境変数が足りない: GHOST_DB_USER, GHOST_DB_NAME");
}

TEST(ConnectionOptionsFrom, RejectsInvalidPortWithoutShowingIt) {
  Variables variables = make_variables();
  for (const auto* port :
       {"0", "65536", "-1", "+5432", " 5432", "5432 ", "54x", "port"}) {
    SCOPED_TRACE(port);
    variables["GHOST_DB_PORT"] = port;
    EXPECT_EQ(read_failure(variables),
              "GHOST_DB_PORT は 1 から 65535 の整数にする");
  }
}

}  // namespace
}  // namespace ghost::db
