#pragma once

#include <cstdint>
#include <string>

#include "unique_fd.hpp"

namespace ghost::net {

// 失敗したら std::system_error を投げる。
// listen_on だけは、address が IPv4 でなければ std::invalid_argument を投げる。

// 値が真偽の設定を有効にする。
void enable_option(const UniqueFd& fd, int level, int name);

// 待ち受けを始めたソケットを返す。port が 0 なら OS が選ぶ。
[[nodiscard]] UniqueFd listen_on(const std::string& address,
                                 std::uint16_t port);

// ソケットに割り当てられたポート。
[[nodiscard]] std::uint16_t local_port(const UniqueFd& fd);

}  // namespace ghost::net
