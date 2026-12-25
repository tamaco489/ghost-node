#include "ghost/router/router.hpp"

#include <gtest/gtest.h>

#include <format>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ghost/http/error.hpp"
#include "ghost/http/request_parser.hpp"

namespace ghost::router {
namespace {

using std::string_view_literals::operator""sv;

using TestRouter = Router<std::string>;

struct RouteSpec {
  std::string method;
  std::string pattern;
};

// 処理の代わりに、「メソッド、空白、パスの形」の文字列を登録する。
TestRouter make_router(const std::vector<RouteSpec>& routes) {
  TestRouter router;
  for (const auto& [method, pattern] : routes) {
    router.add(method, pattern, std::format("{} {}", method, pattern));
  }
  return router;
}

http::Request make_request(std::string_view method, std::string_view path) {
  http::Request request;
  request.method = method;
  request.path = path;
  return request;
}

void expect_match(const TestRouter& router, const http::Request& request,
                  std::string_view pattern, const PathParameters& parameters) {
  const auto result = router.match(request);
  ASSERT_TRUE(std::holds_alternative<RouteMatch<std::string>>(result));
  const auto& match = std::get<RouteMatch<std::string>>(result);
  EXPECT_EQ(*match.handler, std::format("{} {}", request.method, pattern));
  EXPECT_EQ(match.pattern, pattern);
  EXPECT_EQ(match.parameters, parameters);
}

// 405 でなければ、allow と pattern は空にする。
void expect_error(const TestRouter& router, const http::Request& request,
                  int status, std::string_view code,
                  std::string_view allow = "", std::string_view pattern = "") {
  const auto result = router.match(request);
  ASSERT_TRUE(std::holds_alternative<RouteError>(result));
  const auto& [error, matched_pattern] = std::get<RouteError>(result);
  EXPECT_EQ(error.status, status);
  EXPECT_EQ(error.code, code);
  EXPECT_NE(error.message, "");
  EXPECT_EQ(matched_pattern, pattern);
  if (allow.empty()) {
    EXPECT_TRUE(error.headers.empty());
  } else {
    ASSERT_EQ(error.headers.size(), 1U);
    EXPECT_EQ(error.headers.front().name, "Allow");
    EXPECT_EQ(error.headers.front().value, allow);
  }
}

TEST(RouterTest, MatchesFixedAndVariablePaths) {
  const auto router = make_router({{"GET", "/"},
                                   {"GET", "/items"},
                                   {"POST", "/items"},
                                   {"GET", "/items/{id}"},
                                   {"GET", "/items/{id}/parts/{part}"}});
  expect_match(router, make_request("GET", "/"), "/", {});
  expect_match(router, make_request("GET", "/items"), "/items", {});
  expect_match(router, make_request("POST", "/items"), "/items", {});
  expect_match(router, make_request("GET", "/items/15"), "/items/{id}",
               {{"id", "15"}});
  expect_match(router, make_request("GET", "/items/15/parts/x"),
               "/items/{id}/parts/{part}", {{"id", "15"}, {"part", "x"}});
}

TEST(RouterTest, MatchesVariableWithNonNumericValue) {
  const auto router = make_router({{"GET", "/items/{id}"}});
  for (const std::string value : {"abc", "-1", "1.5", "15x", "{id}", "+"}) {
    SCOPED_TRACE(value);
    expect_match(router, make_request("GET", "/items/" + value), "/items/{id}",
                 {{"id", value}});
  }
}

TEST(RouterTest, DecodesOnlyVariablesAfterSplitting) {
  const auto router =
      make_router({{"GET", "/items/{id}"}, {"GET", "/a%20b/{id}"}});
  expect_match(router, make_request("GET", "/items/a%2Fb%2fc"), "/items/{id}",
               {{"id", "a/b/c"}});
  expect_match(router, make_request("GET", "/items/a+b%2B"), "/items/{id}",
               {{"id", "a+b+"}});
  expect_match(router, make_request("GET", "/items/%2541"), "/items/{id}",
               {{"id", "%41"}});
  expect_match(router, make_request("GET", "/items/1%00%0D%0A"), "/items/{id}",
               {{"id", std::string("1\0\r\n"sv)}});
  // 変数でない部分は、復号すると同じになるパスにも合わない
  expect_match(router, make_request("GET", "/a%20b/1"), "/a%20b/{id}",
               {{"id", "1"}});
  expect_error(router, make_request("GET", "/%69tems/1"), 404,
               "route_not_found");
  expect_error(router, make_request("GET", "/items%2F1"), 404,
               "route_not_found");
}

TEST(RouterTest, DistinguishesEmptySegmentsAndTrailingSlash) {
  const auto router = make_router({{"GET", "/items"},
                                   {"GET", "/items/{id}"},
                                   {"GET", "/items/{id}/parts"},
                                   {"GET", "/boxes/"}});
  for (const std::string_view path :
       {"/items/", "/items/1/", "/items//parts", "//items", "/items/1//parts",
        "/items/1/parts/", "/boxes", "/boxes//", "/", "", "*", "items", "/item",
        "/itemss", "/Items", "/items/1/parts/2"}) {
    SCOPED_TRACE(path);
    expect_error(router, make_request("GET", path), 404, "route_not_found");
  }
  expect_match(router, make_request("GET", "/boxes/"), "/boxes/", {});
}

TEST(RouterTest, PrefersRouteRegisteredFirst) {
  const auto fixed_first =
      make_router({{"GET", "/items/new"}, {"GET", "/items/{id}"}});
  expect_match(fixed_first, make_request("GET", "/items/new"), "/items/new",
               {});
  expect_match(fixed_first, make_request("GET", "/items/1"), "/items/{id}",
               {{"id", "1"}});

  const auto variable_first =
      make_router({{"GET", "/items/{id}"}, {"GET", "/items/new"}});
  expect_match(variable_first, make_request("GET", "/items/new"), "/items/{id}",
               {{"id", "new"}});
}

TEST(RouterTest, SkipsRouteWithDifferentMethod) {
  const auto router =
      make_router({{"GET", "/items/new"}, {"DELETE", "/items/{id}"}});
  expect_match(router, make_request("DELETE", "/items/new"), "/items/{id}",
               {{"id", "new"}});
}

TEST(RouterTest, ReturnsErrorsInDecidedOrder) {
  const auto router = make_router({{"GET", "/items/{id}"}});
  // 壊れた `%` は、ほかのどれと重なっても先になる
  for (const std::string_view path :
       {"/items/%", "/items/%4", "/items/%zz", "/none/%", "/%zz/1"}) {
    SCOPED_TRACE(path);
    expect_error(router, make_request("GET", path), 400, "bad_request");
    expect_error(router, make_request("POST", path), 400, "bad_request");
    expect_error(router, make_request("BREW", path), 400, "bad_request");
  }
  // 標準にないメソッドは、パスに合うかによらない
  for (const std::string_view method : {"BREW", "get", "GETS", "PROPFIND"}) {
    SCOPED_TRACE(method);
    expect_error(router, make_request(method, "/items/1"), 501,
                 "method_not_implemented");
    expect_error(router, make_request(method, "/none"), 501,
                 "method_not_implemented");
  }
  expect_error(router, make_request("GET", "/none"), 404, "route_not_found");
  expect_error(router, make_request("POST", "/none"), 404, "route_not_found");
  for (const std::string_view method :
       {"HEAD", "POST", "PUT", "DELETE", "CONNECT", "OPTIONS", "TRACE",
        "PATCH"}) {
    SCOPED_TRACE(method);
    expect_error(router, make_request(method, "/items/1"), 405,
                 "method_not_allowed", "GET", "/items/{id}");
  }
}

TEST(RouterTest, ListsAllowedMethodsOfEveryMatchingRouteOnce) {
  const auto router = make_router({{"GET", "/items/new"},
                                   {"PUT", "/other"},
                                   {"GET", "/items/{id}"},
                                   {"DELETE", "/items/{id}"},
                                   {"POST", "/items/new"},
                                   {"PUT", "/items/{id}"}});
  expect_error(router, make_request("PATCH", "/items/new"), 405,
               "method_not_allowed", "GET, DELETE, POST, PUT", "/items/new");
  expect_error(router, make_request("PATCH", "/items/1"), 405,
               "method_not_allowed", "GET, DELETE, PUT", "/items/{id}");
}

TEST(RouterTest, MakesErrorResponse) {
  const auto router = make_router({{"GET", "/items"}});
  const auto not_allowed = router.match(make_request("POST", "/items"));
  ASSERT_TRUE(std::holds_alternative<RouteError>(not_allowed));
  const auto response =
      http::error_response(std::get<RouteError>(not_allowed).error);
  EXPECT_EQ(response.status, 405);
  EXPECT_TRUE(response.keep_alive);
  ASSERT_EQ(response.headers.size(), 1U);
  EXPECT_EQ(response.headers.front().name, "Allow");

  const auto malformed = router.match(make_request("GET", "/%"));
  ASSERT_TRUE(std::holds_alternative<RouteError>(malformed));
  EXPECT_FALSE(
      http::error_response(std::get<RouteError>(malformed).error).keep_alive);
}

TEST(RouterTest, RejectsDuplicateRoutes) {
  auto router = make_router({{"GET", "/items/{id}"}, {"GET", "/items"}});
  for (const std::string_view pattern :
       {"/items", "/items/{id}", "/items/{name}"}) {
    SCOPED_TRACE(pattern);
    EXPECT_THROW(router.add("GET", pattern, "duplicate"),
                 std::invalid_argument);
  }
  // 失敗した登録のあとも、処理とルートの組がずれない
  router.add("POST", "/items", "POST /items");
  router.add("GET", "/items/{id}/parts", "GET /items/{id}/parts");
  expect_match(router, make_request("GET", "/items"), "/items", {});
  expect_match(router, make_request("POST", "/items"), "/items", {});
  expect_match(router, make_request("GET", "/items/1/parts"),
               "/items/{id}/parts", {{"id", "1"}});
}

TEST(RouterTest, RejectsInvalidRoutes) {
  TestRouter router;
  for (const std::string_view pattern :
       {"",        "items",   "*",          "/{}",    "/{id",
        "/id}",    "/{",      "/}",         "/a{id}", "/{id}.json",
        "/{{id}}", "/{a}{b}", "/{id}/{id}", "/a%zz",  "/a?b",
        "/a#b",    "/a b",    "/a\n",       "/a\x7f", "/あ"}) {
    SCOPED_TRACE(pattern);
    EXPECT_THROW(router.add("GET", pattern, ""), std::invalid_argument);
  }
  for (const std::string_view method : {"", "get", "BREW"}) {
    SCOPED_TRACE(method);
    EXPECT_THROW(router.add(method, "/items", ""), std::invalid_argument);
  }
  expect_error(router, make_request("GET", "/items"), 404, "route_not_found");
}

TEST(RouterTest, KeepsMatchAfterRequestIsGone) {
  const auto router = make_router({{"GET", "/items/{id}"}});
  // SSO に収まらない長さにして、解放した領域を指していれば ASan が見つける
  const std::string value(100, 'a');
  const auto result = router.match(make_request("GET", "/items/" + value));
  ASSERT_TRUE(std::holds_alternative<RouteMatch<std::string>>(result));
  const auto& match = std::get<RouteMatch<std::string>>(result);
  EXPECT_EQ(match.parameters.at("id"), value);
  EXPECT_EQ(*match.handler, "GET /items/{id}");
}

TEST(RouterTest, ListsRoutesInOrderOfRegistration) {
  const auto router = make_router(
      {{"POST", "/items"}, {"GET", "/items/{id}"}, {"GET", "/items"}});
  std::vector<std::pair<std::string, std::string>> names;
  for (const auto& route : router.routes()) {
    names.emplace_back(route.method, route.pattern);
  }
  EXPECT_EQ(
      names,
      (std::vector<std::pair<std::string, std::string>>{
          {"POST", "/items"}, {"GET", "/items/{id}"}, {"GET", "/items"}}));
}

TEST(RouterTest, AcceptsCallableAndMoveOnlyHandlers) {
  Router<std::function<int(int)>> callable;
  callable.add("GET", "/items", [](int x) { return x + 1; });
  const auto result = callable.match(make_request("GET", "/items"));
  using Match = RouteMatch<std::function<int(int)>>;
  ASSERT_TRUE(std::holds_alternative<Match>(result));
  EXPECT_EQ((*std::get<Match>(result).handler)(1), 2);

  Router<std::unique_ptr<int>> move_only;
  move_only.add("GET", "/a", std::make_unique<int>(1));
  move_only.add("GET", "/b", std::make_unique<int>(2));
  const auto second = move_only.match(make_request("GET", "/b"));
  using MoveOnlyMatch = RouteMatch<std::unique_ptr<int>>;
  ASSERT_TRUE(std::holds_alternative<MoveOnlyMatch>(second));
  EXPECT_EQ(**std::get<MoveOnlyMatch>(second).handler, 2);
}

}  // namespace
}  // namespace ghost::router
