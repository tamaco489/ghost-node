#pragma once

#include <stdexcept>
#include <string>

namespace ghost::master {

// データの入れ方を案内して、起動を止める例外を投げる。
// マスターのデータを読むほかのモジュールも使う。
// reason は、足りないものを書いた、句点のない文。
[[noreturn]] inline void throw_no_data(const std::string& reason) {
  throw std::runtime_error(
      reason + "。just db-load all でデータを入れてから、もう一度起動する");
}

}  // namespace ghost::master
