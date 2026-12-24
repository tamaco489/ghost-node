#include "ghost/db/value.hpp"

#include "ghost/db/error.hpp"

namespace ghost::db {

void Value::throw_null() { throw ValueError("NULL を値として読んだ"); }

void Value::throw_type_mismatch() {
  throw ValueError("列の型と、読もうとした型が違う");
}

}  // namespace ghost::db
