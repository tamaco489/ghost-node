#pragma once

#include <libpq-fe.h>

#include <cstdint>
#include <memory>
#include <string>

namespace ghost::scenario {

// サーバーと同じ DB への接続。
// 応答だけでは分からない値を確かめるときと、
// 行のロックを持って、サーバーを待たせるときに使う。
//
// 接続先は scripts/test-scenario.sh が渡す。
// 失敗したら、例外を投げてテストを失敗にする。
// BEGIN のあと COMMIT せずに壊すと、変更を取り消し、ロックを放す。
// 1 つのオブジェクトを複数のスレッドで使わない。
class Database {
 public:
  Database();

  void execute(const std::string& sql);
  // 1 行 1 列の整数を返す SQL を流し、その値を返す。
  [[nodiscard]] std::int64_t integer(const std::string& sql);

 private:
  struct Finish {
    void operator()(PGconn* connection) const { PQfinish(connection); }
  };

  std::unique_ptr<PGconn, Finish> connection_;
};

}  // namespace ghost::scenario
