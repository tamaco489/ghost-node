#pragma once

#include <string>

#include "ghost/db/loaded_table.hpp"

namespace ghost::master {

// データの入れ方を案内して、起動を止める例外を投げる。
// マスターのデータを読むほかのモジュールも使う。
// reason は、足りないものを書いた、句点のない文。
[[noreturn]] inline void throw_no_data(const std::string& reason) {
  db::throw_no_data(reason);
}

}  // namespace ghost::master
