#pragma once

#include <string>

#include "ghost/db/connection.hpp"
#include "ghost/http/response_writer.hpp"
#include "ghost/server/handler.hpp"

namespace ghost::master {

// 投入したマスターのバージョンと日時。起動のときに 1 回だけ読む。
class Version {
 public:
  // master_meta の 1 行を読む。戻ったあとは、connection を使わない。
  //
  // 表がないときと 1 行もないときは、
  // データの入れ方を案内する std::runtime_error を投げる。
  // ほかの DB の失敗では ghost::db::Error をそのまま投げる。
  explicit Version(db::Connection& connection);

  // マスターのバージョン (12 文字)
  [[nodiscard]] const std::string& version() const { return version_; }

  // バージョンと updated_at を返す、組み立て済みの 200 の応答
  [[nodiscard]] const http::Response& response() const { return response_; }

 private:
  std::string version_;
  http::Response response_;
};

// バージョンを返す処理を作る。DB は使わない。
// 応答は作るときにコピーするので、version は作ったあとに壊してよい。
[[nodiscard]] server::Handler version_handler(const Version& version);

}  // namespace ghost::master
