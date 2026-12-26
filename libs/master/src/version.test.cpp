#include "ghost/master/version.hpp"

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>
#include <vector>

#include "ghost/db/connection.hpp"
#include "ghost/db/error.hpp"
#include "ghost/http/response_writer.hpp"
#include "test_master.hpp"

namespace ghost::master {
namespace {

TEST(MasterVersion, ReturnsVersionAndUpdatedAt) {
  const Version version = make_version();
  EXPECT_EQ(version.version(), "0123456789ab");
  const http::Response response = run(version_handler(version));
  EXPECT_EQ(response.status, 200);
  EXPECT_EQ(response.content_type, "application/json");
  EXPECT_EQ(nlohmann::json::parse(response.body),
            nlohmann::json({{"version", "0123456789ab"},
                            {"updated_at", "2026-12-24T04:00:00.001Z"}}));
}

TEST(MasterVersion, GuidesToLoadDataWhenNothingIsLoaded) {
  EXPECT_EQ(load_failure<Version>(
                FakeConnection(std::vector<std::vector<db::Row>>{{}})),
            "マスターの情報 (master_meta) が 1 行もない。"
            "just db-load all でデータを入れてから、もう一度起動する");
  EXPECT_EQ(load_failure<Version>(
                FakeConnection(db::Error("failed", "42P01", false))),
            "マスターの情報の表 (master_meta) がない。"
            "just db-load all でデータを入れてから、もう一度起動する");
}

}  // namespace
}  // namespace ghost::master
