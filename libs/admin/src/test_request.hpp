#pragma once

#include <gtest/gtest.h>

#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <variant>

#include "ghost/http/response_writer.hpp"
#include "ghost/server/handler.hpp"

namespace ghost::admin {

// body を送ったときの、handler の応答を返す。
// 待たずに応答しなければ、テストを失敗にし、ステータスが 599 の応答を返す。
inline http::Response send_body(const server::Handler& handler,
                                std::string body) {
  const auto exchange = std::make_shared<server::Exchange>();
  exchange->request.body = std::move(body);
  const server::Step step = handler(exchange);
  const auto* response = std::get_if<http::Response>(&step.action);
  if (response == nullptr) {
    ADD_FAILURE() << "応答ではなく、待ちを返した";
    return {.status = 599};
  }
  return *response;
}

// エラーの応答の code。エラーの形でなければ、例外でテストが失敗する。
inline std::string error_code(const http::Response& response) {
  return nlohmann::json::parse(response.body).at("error").at("code");
}

// エラーの応答の message。
inline std::string error_message(const http::Response& response) {
  return nlohmann::json::parse(response.body).at("error").at("message");
}

// 処理の 1 歩目が、DB を使わずに 400 を返したことを確かめる。
// エラーの message を返す。
inline std::string expect_rejected(const server::Step& step) {
  const auto* response = std::get_if<http::Response>(&step.action);
  if (response == nullptr) {
    ADD_FAILURE() << "応答ではなく、待ちを返した";
    return "";
  }
  EXPECT_EQ(response->status, 400);
  EXPECT_EQ(error_code(*response), "invalid_parameter");
  return error_message(*response);
}

}  // namespace ghost::admin
