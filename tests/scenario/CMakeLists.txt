# テストのクライアントは、ghost:: のモジュールを使わない。HTTP の解析などをサーバーと共有すると、
# 同じ誤り方をして、誤りを見逃す
find_package(CURL REQUIRED)

ghost_add_scenario_test(
  SOURCES
  main.cpp
  support/error_response.cpp
  support/http_client.cpp
  support/metrics.cpp
  support/scenario_test.cpp
  admin_settings.test.cpp
  error_response.test.cpp
  health.test.cpp
  histories.test.cpp
  inventory.test.cpp
  master_item.test.cpp
  master_lists.test.cpp
  metrics.test.cpp
  token_refresh.test.cpp
  users_me.test.cpp
  admin_state.test.cpp
  admin_tokens.test.cpp
  LIBS
  CURL::libcurl
  nlohmann_json::nlohmann_json)
