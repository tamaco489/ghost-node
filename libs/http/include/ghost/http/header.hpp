#pragma once

#include <string>

namespace ghost::http {

struct Header {
  std::string name;
  std::string value;
};

}  // namespace ghost::http
