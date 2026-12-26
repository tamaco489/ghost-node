# nlohmann/json の取得。
# 使うモジュールは nlohmann_json::nlohmann_json をリンクする。

include(FetchContent)

set(JSON_BuildTests OFF)
set(JSON_Install OFF)

# SYSTEM: 自分たちの警告を、nlohmann/json のヘッダーにかけない。
# ヘッダーだけなので、サニタイザーは、使う側のターゲットの設定が効く
# DOC: https://github.com/nlohmann/json/releases/tag/v3.12.0
FetchContent_Declare(
  nlohmann_json
  URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
  URL_HASH
    SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
  SYSTEM EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(nlohmann_json)
