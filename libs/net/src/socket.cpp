#include "socket.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <cerrno>
#include <stdexcept>
#include <system_error>

namespace ghost::net {
namespace {

[[noreturn]] void throw_errno(const char* what) {
  throw std::system_error(errno, std::system_category(), what);
}

}  // namespace

void enable_option(const UniqueFd& fd, int level, int name) {
  const int on = 1;
  if (::setsockopt(fd.get(), level, name, &on, sizeof(on)) != 0) {
    throw_errno("setsockopt");
  }
}

UniqueFd listen_on(const std::string& address, std::uint16_t port) {
  sockaddr_in endpoint{};
  endpoint.sin_family = AF_INET;
  endpoint.sin_port = htons(port);
  if (::inet_pton(AF_INET, address.c_str(), &endpoint.sin_addr) != 1) {
    throw std::invalid_argument("IPv4 のアドレスではない");
  }

  UniqueFd fd(::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
  if (!fd) {
    throw_errno("socket");
  }
  // 再起動のときに、前の接続の TIME_WAIT が残っていても待ち受けられるようにする
  enable_option(fd, SOL_SOCKET, SO_REUSEADDR);
  if (::bind(
        fd.get(), reinterpret_cast<const sockaddr*>(&endpoint), sizeof(endpoint)
      ) != 0) {
    throw_errno("bind");
  }
  if (::listen(fd.get(), SOMAXCONN) != 0) {
    throw_errno("listen");
  }
  return fd;
}

std::uint16_t local_port(const UniqueFd& fd) {
  sockaddr_in address{};
  socklen_t size = sizeof(address);
  if (::getsockname(fd.get(), reinterpret_cast<sockaddr*>(&address), &size) !=
      0) {
    throw_errno("getsockname");
  }
  return ntohs(address.sin_port);
}

}  // namespace ghost::net
