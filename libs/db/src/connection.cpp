#include "ghost/db/connection.hpp"

#include <libpq-fe.h>

#include <charconv>
#include <new>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "codec.hpp"
#include "ghost/db/error.hpp"

namespace ghost::db {
namespace {

struct ConnectionDeleter {
  void operator()(PGconn* connection) const noexcept { PQfinish(connection); }
};
struct ResultDeleter {
  void operator()(PGresult* result) const noexcept { PQclear(result); }
};
using ConnectionPtr = std::unique_ptr<PGconn, ConnectionDeleter>;
using ResultPtr = std::unique_ptr<PGresult, ResultDeleter>;

// 開始のメッセージに入れて送るので、つないだあとの往復が増えない。
// 単位を書かない時間はミリ秒になる
// DOC: https://www.postgresql.org/docs/18/libpq-connect.html#LIBPQ-CONNECT-OPTIONS
// DOC: https://www.postgresql.org/docs/18/runtime-config-client.html
constexpr const char* kSessionSettings =
  "-c lock_timeout=5000"
  " -c statement_timeout=10000"
  " -c idle_in_transaction_session_timeout=30000"
  " -c synchronous_commit=off";

// hostaddr: 空と書いておかないと、環境変数 PGHOSTADDR が host より優先される。
// 項目を配列で渡す PQconnectdbParams では、空の値が無視されて防げない。
// sslmode、gssencmode: TLS と GSSAPI は使わない。
// 既定では、使えるかを先に確かめる往復が増える。
// DOC: https://www.postgresql.org/docs/18/libpq-connect.html#LIBPQ-PARAMKEYWORDS
// DOC: https://www.postgresql.org/docs/18/libpq-envars.html
constexpr const char* kFixedSettings =
  " hostaddr='' sslmode=disable gssencmode=disable client_encoding=UTF8";

// libpq は、残り時間をミリ秒に切り捨てて待つので、上限より少し早く諦める。
// その分を引いて、時間切れかどうかを決める
constexpr std::chrono::milliseconds kTimeoutMargin{100};

constexpr int kBinaryFormat = 1;

void validate(const ConnectionOptions& options) {
  // 空のままだと、libpq の既定値や ~/.pgpass の値が使われる
  // DOC: https://www.postgresql.org/docs/18/libpq-connect.html#LIBPQ-PARAMKEYWORDS
  if (options.host.empty() || options.port == 0 || options.user.empty() ||
      options.password.empty() || options.database.empty()) {
    throw std::invalid_argument(
      "PostgreSQL のホスト、ポート、ユーザー、パスワード、データベースは、"
      "すべて指定する"
    );
  }
  // 0 以下は、いつまでも待つ意味になる
  if (options.connect_timeout <= std::chrono::seconds::zero()) {
    throw std::invalid_argument("接続を待つ時間は 0 より大きくする");
  }
}

// 接続に失敗した理由。
// PQerrorMessage の文章に何が入るかは決められていないので使わない。
// 接続の状態から分かることだけを書く。
const char* connect_failure_reason(const PGconn* connection, bool timed_out) {
  if (timed_out) {
    return "時間内に応答がない";
  }
  // 接続に失敗したあとも、パスワードを求められたかどうかが分かる
  // DOC: https://www.postgresql.org/docs/18/libpq-status.html#LIBPQ-PQCONNECTIONUSEDPASSWORD
  if (PQconnectionUsedPassword(connection) != 0) {
    return "サーバーに断られた。ユーザー、パスワード、データベースを確かめる";
  }
  return "サーバーに届かないか、サーバーが受け付けていない。ホスト、ポート、"
         "サーバーの状態を確かめる";
}

// 接続文字列の値にする。空白や引用符を含んでいても、1 つの値として読まれる。
// DOC: https://www.postgresql.org/docs/18/libpq-connect.html#LIBPQ-CONNSTRING-KEYWORD-VALUE
std::string quote(std::string_view value) {
  std::string quoted = "'";
  for (const char character : value) {
    if (character == '\'' || character == '\\') {
      quoted += '\\';
    }
    quoted += character;
  }
  return quoted + "'";
}

ConnectionPtr open_connection(const ConnectionOptions& options) {
  const std::string port = std::to_string(options.port);
  const std::string settings =
    "host=" + quote(options.host) + " port=" + port +
    " user=" + quote(options.user) + " password=" + quote(options.password) +
    " dbname=" + quote(options.database) +
    " connect_timeout=" + std::to_string(options.connect_timeout.count()) +
    " options=" + quote(kSessionSettings) + kFixedSettings;

  const std::chrono::steady_clock::time_point start =
    std::chrono::steady_clock::now();
  ConnectionPtr connection(PQconnectdb(settings.c_str()));
  if (!connection) {
    throw std::bad_alloc();
  }
  if (PQstatus(connection.get()) != CONNECTION_OK) {
    const bool timed_out = std::chrono::steady_clock::now() - start >=
                           options.connect_timeout - kTimeoutMargin;
    throw Error(
      "PostgreSQL (" + options.host + ":" + port + ") に接続できない: " +
        connect_failure_reason(connection.get(), timed_out),
      "", true
    );
  }
  // 既定では、警告の文章を標準エラーに出す。値が入ることがあるので捨てる
  // DOC: https://www.postgresql.org/docs/18/libpq-notice-processing.html
  PQsetNoticeReceiver(connection.get(), [](void*, const PGresult*) {}, nullptr);
  return connection;
}

Result read_result(PGresult* result) {
  Result read;
  // 行数を返さない SQL では空になり、0 のまま残る
  const std::string affected = PQcmdTuples(result);
  if (!affected.empty()) {
    const char* end = affected.data() + affected.size();
    const auto [parsed_end, error] =
      std::from_chars(affected.data(), end, read.affected_rows);
    if (error != std::errc() || parsed_end != end) {
      throw ValueError("影響した行数を読めない");
    }
  }

  const int row_count = PQntuples(result);
  const int column_count = PQnfields(result);
  read.rows.reserve(static_cast<std::size_t>(row_count));
  for (int row = 0; row < row_count; ++row) {
    Row& values = read.rows.emplace_back();
    values.reserve(static_cast<std::size_t>(column_count));
    for (int column = 0; column < column_count; ++column) {
      std::optional<std::string_view> bytes;
      if (PQgetisnull(result, row, column) == 0) {
        bytes.emplace(
          PQgetvalue(result, row, column),
          static_cast<std::size_t>(PQgetlength(result, row, column))
        );
      }
      values.push_back(decode(PQftype(result, column), bytes));
    }
  }
  return read;
}

// libpq の接続と、その上の 1 つのトランザクションの状態。
class Session {
 public:
  explicit Session(ConnectionOptions options) : options_(std::move(options)) {
    validate(options_);
    open();
  }

  void start_transaction() {
    if (in_transaction_) {
      throw std::logic_error("前のトランザクションが終わっていない");
    }
    if (!ready()) {
      open();
    }
    const ResultPtr result(
      PQexec(connection_.get(), "BEGIN ISOLATION LEVEL READ COMMITTED")
    );
    if (PQresultStatus(result.get()) != PGRES_COMMAND_OK) {
      fail(
        result.get(), "トランザクションを始められない",
        "トランザクションを始めるときに、接続が切れていた"
      );
    }
    in_transaction_ = true;
  }

  Result execute(const std::string& sql, const std::vector<Value>& params) {
    std::vector<EncodedValue> encoded;
    std::vector<Oid> types;
    std::vector<const char*> values;
    std::vector<int> lengths;
    encoded.reserve(params.size());
    for (const Value& param : params) {
      // reserve したので、続けて足しても、前の要素の bytes は動かない
      const EncodedValue& value = encoded.emplace_back(encode(param));
      types.push_back(value.type);
      values.push_back(value.bytes ? value.bytes->data() : nullptr);
      lengths.push_back(
        value.bytes ? static_cast<int>(value.bytes->size()) : 0
      );
    }
    const std::vector<int> formats(params.size(), kBinaryFormat);

    const std::string& name = prepare(sql, types);
    const ResultPtr result(PQexecPrepared(
      connection_.get(), name.c_str(), static_cast<int>(params.size()),
      values.data(), lengths.data(), formats.data(), kBinaryFormat
    ));
    const ExecStatusType status = PQresultStatus(result.get());
    if (status != PGRES_COMMAND_OK && status != PGRES_TUPLES_OK) {
      fail(result.get(), "SQL に失敗した", "SQL の途中で、接続が切れた");
    }
    // AND CHAIN を付けると、終わらせたあとに次が始まり、状態だけでは分からない
    const std::string_view tag = PQcmdStatus(result.get());
    if (PQtransactionStatus(connection_.get()) != PQTRANS_INTRANS ||
        tag == "COMMIT" || tag == "ROLLBACK") {
      throw std::logic_error("SQL の中でトランザクションを終わらせた");
    }
    return read_result(result.get());
  }

  void commit() {
    in_transaction_ = false;
    const ResultPtr result(PQexec(connection_.get(), "COMMIT"));
    if (PQresultStatus(result.get()) != PGRES_COMMAND_OK) {
      fail(
        result.get(), "COMMIT に失敗し、取り消された",
        "COMMIT の途中で接続が切れた。確定したかは分からない"
      );
    }
    // 失敗したトランザクションの COMMIT は、エラーにならずに取り消しになる。
    // execute の失敗のあとは送らない。
    // そのため、ここに来るのは、失敗を見落としたときだけになる。
    // 確定したことにしない
    // DOC: https://www.postgresql.org/docs/18/libpq-exec.html#LIBPQ-PQCMDSTATUS
    if (std::string_view(PQcmdStatus(result.get())) != "COMMIT") {
      throw Error("COMMIT したが、取り消された", "", false);
    }
  }

  void rollback() noexcept {
    in_transaction_ = false;
    const ResultPtr result(PQexec(connection_.get(), "ROLLBACK"));
    if (!ready()) {
      // 取り消せたか分からない。閉じれば、サーバーが取り消してロックを外す
      connection_.reset();
    }
  }

 private:
  void open() {
    connection_.reset();
    // プリペアドステートメントは、接続と一緒に消える
    statements_.clear();
    connection_ = open_connection(options_);
  }

  // トランザクションを始められる状態か。通信はしない。
  [[nodiscard]] bool ready() const {
    return connection_ != nullptr &&
           PQstatus(connection_.get()) == CONNECTION_OK &&
           PQtransactionStatus(connection_.get()) == PQTRANS_IDLE;
  }

  [[noreturn]] void fail(
    const PGresult* result,
    const char* message,
    const char* lost_message
  ) const {
    // 文章の欄は使わない。いちばん短い主文にも、変換できなかった値などが入る
    // DOC: https://www.postgresql.org/docs/18/libpq-exec.html#LIBPQ-PQRESULTERRORFIELD
    const char* sqlstate = PQresultErrorField(result, PG_DIAG_SQLSTATE);
    const bool lost = PQstatus(connection_.get()) != CONNECTION_OK;
    throw Error(
      lost ? lost_message : message, sqlstate != nullptr ? sqlstate : "", lost
    );
  }

  // 用意したプリペアドステートメントの名前を返す。
  const std::string& prepare(
    const std::string& sql,
    const std::vector<Oid>& types
  ) {
    // 同じ SQL でも、引数の型が違えば別に用意する
    std::string key = sql;
    for (const Oid type : types) {
      key += '\0';
      key += std::to_string(type);
    }
    if (const std::unordered_map<std::string, std::string>::iterator found =
          statements_.find(key);
        found != statements_.end()) {
      return found->second;
    }

    std::string name = "ghost_" + std::to_string(statements_.size());
    const ResultPtr result(PQprepare(
      connection_.get(), name.c_str(), sql.c_str(),
      static_cast<int>(types.size()), types.data()
    ));
    if (PQresultStatus(result.get()) != PGRES_COMMAND_OK) {
      fail(
        result.get(), "SQL を用意できない", "SQL を用意する途中で、接続が切れた"
      );
    }
    return statements_.emplace(std::move(key), std::move(name)).first->second;
  }

  const ConnectionOptions options_;
  ConnectionPtr connection_;
  // SQL と引数の型から、用意したプリペアドステートメントの名前を引く
  std::unordered_map<std::string, std::string> statements_;
  bool in_transaction_ = false;
};

class PostgresTransaction final : public Transaction {
 public:
  explicit PostgresTransaction(std::shared_ptr<Session> session)
      : session_(std::move(session)) {
    session_->start_transaction();
  }

  ~PostgresTransaction() override {
    if (state_ != State::kFinished) {
      session_->rollback();
    }
  }

  PostgresTransaction(const PostgresTransaction&) = delete;
  PostgresTransaction& operator=(const PostgresTransaction&) = delete;
  PostgresTransaction(PostgresTransaction&&) = delete;
  PostgresTransaction& operator=(PostgresTransaction&&) = delete;

  Result execute(
    const std::string& sql,
    const std::vector<Value>& params
  ) override {
    require_open();
    // 結果を読むときの失敗も含め、例外で抜けたら確定できないようにする
    state_ = State::kFailed;
    Result result = session_->execute(sql, params);
    state_ = State::kOpen;
    return result;
  }

  void commit() override {
    require_open();
    state_ = State::kFinished;
    session_->commit();
  }

 private:
  enum class State : std::uint8_t { kOpen, kFailed, kFinished };

  void require_open() const {
    if (state_ != State::kOpen) {
      throw std::logic_error("失敗したか、終わったトランザクションを使った");
    }
  }

  // 使う側が Connection を先に壊しても、取り消すまで接続を残す
  std::shared_ptr<Session> session_;
  State state_ = State::kOpen;
};

class PostgresConnection final : public Connection {
 public:
  explicit PostgresConnection(const ConnectionOptions& options)
      : session_(std::make_shared<Session>(options)) {}

  [[nodiscard]] std::unique_ptr<Transaction> begin() override {
    return std::make_unique<PostgresTransaction>(session_);
  }

 private:
  std::shared_ptr<Session> session_;
};

}  // namespace

std::unique_ptr<Connection> connect(const ConnectionOptions& options) {
  return std::make_unique<PostgresConnection>(options);
}

}  // namespace ghost::db
