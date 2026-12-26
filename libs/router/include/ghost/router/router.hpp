#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/http/request_parser.hpp"
#include "ghost/router/route_table.hpp"

namespace ghost::router {

// 合ったルート。pattern と parameters はコピーで、リクエストが消えても使える。
template <typename Handler>
struct RouteMatch {
  // nullptr にはならない。
  // Router の中を指し、次の add() か、Router の破棄まで使える
  const Handler* handler;
  // 登録したとおりのパスの形
  std::string pattern;
  PathParameters parameters;
};

template <typename Handler>
using RouteResult = std::variant<RouteMatch<Handler>, RouteError>;

// メソッドとパスから、登録した処理を選ぶ。処理は呼ばない。
// 起動時にすべて登録し、そのあとは match() だけを呼ぶ。
template <typename Handler>
class Router {
 public:
  // パスの形は `/items/{id}` のように書く。
  // `{` と `}` は、`/` で分けた部分の全体を変数にするときだけ使える。
  // 変数でない部分は、届いたパスと復号せずに比べる。
  //
  // 登録した順に比べ、メソッドとパスの両方が合う最初のルートを選ぶ。
  // `/items/new` は `/items/{id}` より先に登録しないと、選ばれない。
  //
  // 次のときは std::invalid_argument を投げ、何も登録しない。
  // - 標準のメソッドでない (大文字と小文字を区別する)
  // - パスの形が正しくない、または同じ名前の変数が 2 つある。
  //   壊れた `%`、`?`、`#`、空白、制御文字、ASCII の外の文字も使えない
  // - 同じメソッドと同じパスの形がもうある。
  //   `/items/{id}` と `/items/{name}` のように、
  //   変数の名前だけが違うものも同じとみなす
  void add(std::string_view method, std::string_view pattern, Handler handler) {
    // 先に確保し、表に足したあとの push_back で、確保の例外が出ないようにする
    handlers_.reserve(handlers_.size() + 1);
    table_.add(method, pattern);
    handlers_.push_back(std::move(handler));
  }

  // リクエストの method と path だけを見る。結果は request を指さない。
  // 合わなければ、次の順で、先に当たったエラーを返す。
  // 1. パスの中に壊れた `%` がある: 400 の bad_request
  // 2. 標準のメソッドでない: 501 の method_not_implemented
  // 3. どのパスにも合わない: 404 の route_not_found
  // 4. パスは合うがメソッドが違う: 405 の method_not_allowed
  [[nodiscard]] RouteResult<Handler> match(const http::Request& request) const {
    auto result = table_.match(request);
    if (auto* error = std::get_if<RouteError>(&result)) {
      return std::move(*error);
    }
    auto& found = std::get<RouteTable::Match>(result);
    return RouteMatch<Handler>{&handlers_.at(found.index),
                               std::move(found.pattern),
                               std::move(found.parameters)};
  }

  // 登録した順の、すべてのルートのメソッドとパスの形。
  [[nodiscard]] std::vector<RouteTable::RouteName> routes() const {
    return table_.routes();
  }

 private:
  RouteTable table_;
  // 添え字は、table_ が返す番号
  std::vector<Handler> handlers_;
};

}  // namespace ghost::router
