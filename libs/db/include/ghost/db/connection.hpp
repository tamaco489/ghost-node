#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "ghost/db/value.hpp"

namespace ghost::db {

// 1 つのトランザクション。確定せずに壊すと、すべて取り消す。
//
// execute が例外を投げたら、もう続けられない。
// そのあとの execute と commit は、
// サーバーに何も送らずに std::logic_error を投げる。
class Transaction {
 public:
  Transaction() = default;
  virtual ~Transaction() = default;

  Transaction(const Transaction&) = delete;
  Transaction& operator=(const Transaction&) = delete;
  Transaction(Transaction&&) = delete;
  Transaction& operator=(Transaction&&) = delete;

  // SQL を 1 つ流し、結果をすべて受け取るまで待つ。
  // 値は $1、$2 で参照し、params で渡す。引数がなければ {} を渡す。
  //
  // 同じ接続で最初に使う SQL と引数の型の組は、
  // 先にプリペアドステートメントとして用意し、接続を閉じるまで消さない。
  // SQL は決まった文字列だけにし、値を埋め込まない。
  //
  // 設定を変えるなら SET LOCAL を使う。
  // SET で変えて確定すると、同じ接続の次のトランザクションにも残る。
  // lock_timeout などの上限が、変わったままになる。
  //
  // 失敗すると Error、扱えない型の列か値があると ValueError を投げる。
  //
  // トランザクションを終わらせる SQL を流すと std::logic_error を投げる。
  // COMMIT だったときは、そこまでの変更がすでに確定している。
  // ROLLBACK TO SAVEPOINT も、ROLLBACK と見分けられないので使えない。
  virtual Result execute(const std::string& sql,
                         const std::vector<Value>& params) = 0;

  // 確定する。戻ったときだけ、確定している。
  // 成功しても失敗しても、このトランザクションは終わる。
  //
  // Error を投げたとき、connection_lost() が false なら、
  // すべて取り消されている。true なら、確定したかどうかは分からない。
  // サーバーが確定したあと、返事が届く前に切れることがあるため。
  // もう一度流すと、二重に反映するおそれがある。
  virtual void commit() = 0;
};

// PostgreSQL への 1 つの接続。同時に 1 つのスレッドだけが使う。
class Connection {
 public:
  Connection() = default;
  virtual ~Connection() = default;

  Connection(const Connection&) = delete;
  Connection& operator=(const Connection&) = delete;
  Connection(Connection&&) = delete;
  Connection& operator=(Connection&&) = delete;

  // READ COMMITTED のトランザクションを始める。
  // 前のトランザクションが終わっていなければ std::logic_error を投げる。
  //
  // 前に接続が切れたことが分かっていれば、先につなぎ直す。
  // 使っていない間に切れたことは、始めるときに初めて分かる。
  // そのときは再試行せずに Error を投げ、次の begin でつなぎ直す。
  //
  // 返したものより先にこの Connection を壊すと、
  // 接続は、返したものを壊すまで閉じない。
  [[nodiscard]] virtual std::unique_ptr<Transaction> begin() = 0;
};

// 接続先。どの文字列も空にできない。
struct ConnectionOptions {
  std::string host;
  std::uint16_t port = 5432;
  std::string user;
  std::string password;
  std::string database;
  // 接続を待つ時間の上限。
  // host が複数のアドレスに解決されると、アドレスごとに数える。
  // 名前の解決にかかる時間は含まない
  std::chrono::seconds connect_timeout{5};
};

// 接続を開く。つなぎ直すときも、同じ接続先と設定を使う。
// 接続先の誤りは std::invalid_argument、接続の失敗は Error を投げる。
[[nodiscard]] std::unique_ptr<Connection> connect(
    const ConnectionOptions& options);

}  // namespace ghost::db
