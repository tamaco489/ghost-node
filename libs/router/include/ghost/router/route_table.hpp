#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "ghost/http/error.hpp"
#include "ghost/http/request_parser.hpp"

namespace ghost::router {

// 変数の名前と、復号した値。値に入りうる文字は、http::percent_decode と同じ。
using PathParameters = std::map<std::string, std::string, std::less<>>;

// ルートに合わなかった。error を http::error_response に渡して応答にする。
struct RouteError {
  // 405 のときは、Allow が headers に入っている
  http::Error error;
  // 405 のときだけ、パスが合った最初のルートのパスの形。ほかは空
  std::string pattern = {};
};

// メソッドとパスの形の表。処理を持たず、登録した順の番号を返す。
// 使う側は、処理と組にした Router を使う。
class RouteTable {
 public:
  struct Match {
    std::size_t index;
    std::string pattern;
    PathParameters parameters;
  };

  // 登録したメソッドと、パスの形
  struct RouteName {
    std::string method;
    std::string pattern;
  };

  // 投げる例外は Router::add と同じ。投げたときは、何も登録しない。
  void add(std::string_view method, std::string_view pattern);

  [[nodiscard]] std::variant<Match, RouteError> match(
      const http::Request& request) const;

  // 登録した順の、すべてのルート。
  [[nodiscard]] std::vector<RouteName> routes() const;

 private:
  // パスの形を `/` で分けた 1 つ。変数なら、text は名前になる
  struct Segment {
    std::string text;
    bool is_variable;
  };
  struct Route {
    std::string method;
    std::string pattern;
    std::vector<Segment> segments;
  };

  static std::vector<Segment> parse_pattern(std::string_view pattern);
  // 変数の名前だけが違うものも、同じ形とみなす。
  static bool is_same_shape(const std::vector<Segment>& a,
                            const std::vector<Segment>& b);
  // パスが合えば true を返し、変数の部分を復号せずに values に入れる。
  static bool match_path(const std::vector<Segment>& segments,
                         std::string_view path,
                         std::vector<std::string_view>& values);

  std::vector<Route> routes_;
};

}  // namespace ghost::router
