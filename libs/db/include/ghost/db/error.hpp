#pragma once

#include <array>
#include <stdexcept>
#include <string>
#include <string_view>

namespace ghost::db {

// PostgreSQL への接続か、SQL の失敗。
//
// what() は、何に失敗したかと SQLSTATE だけを持つ。
// サーバーと libpq の文章には、引数の値が入ることがあるので、含めない。
class Error : public std::runtime_error {
 public:
  // sqlstate は 5 文字か、空。それ以外は空として扱う。
  Error(
    const std::string& message,
    std::string_view sqlstate,
    bool connection_lost
  );

  // サーバーが返したコード。サーバーから届いていなければ、空。
  // 接続が切れたときは、サーバーが理由を送っていても空になることがある。
  // DOC: https://www.postgresql.org/docs/18/errcodes-appendix.html
  [[nodiscard]] std::string_view sqlstate() const;

  // 接続が切れた、または開けなかった。
  [[nodiscard]] bool connection_lost() const { return connection_lost_; }

 private:
  // std::string にすると、例外のコピーが失敗しうる
  std::array<char, 5> sqlstate_{};
  bool connection_lost_;
};

// 値を読むときの型が合わない、NULL を値として読んだ、または扱えない型の値。
class ValueError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

}  // namespace ghost::db
