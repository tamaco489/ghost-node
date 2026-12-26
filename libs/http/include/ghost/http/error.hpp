#pragma once

#include <string>
#include <vector>

#include "ghost/http/header.hpp"
#include "ghost/http/request_parser.hpp"
#include "ghost/http/response_writer.hpp"

namespace ghost::http {

// エラーの応答に要るもの。error_response で応答に変える。
struct Error {
  // 400 から 599 まで
  int status;
  std::string code;
  // 英語で書く
  std::string message;
  // 405 の Allow など、応答に付けるヘッダー
  std::vector<Header> headers = {};
};

// パス、引数、ヘッダー、本文の値が正しくないときの、400 の invalid_parameter。
[[nodiscard]] Error invalid_parameter(std::string message);

// サーバーの中の失敗を表す、500 の internal_error。理由は入れない。
[[nodiscard]] Error internal_error();

// 解析のエラーに、message を付ける。
[[nodiscard]] Error to_error(const ParseError& error);

// 本文が {"error":{"code":"...","message":"..."}} の応答を作る。
// エラーの応答は、すべてこの関数で作る。
//
// keep_alive は、status と code から決めた値になる。
// リクエストの keep_alive が false のときと、ExpectContinue を断るときは、
// 呼ぶ側で false に変える。
// HEAD への応答では、呼ぶ側で omit_body を true にする。
[[nodiscard]] Response error_response(const Error& error);

}  // namespace ghost::http
