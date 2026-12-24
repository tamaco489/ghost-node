# 配線だけの main と、ほかの部品を使わない health を置く。単体テストからは
# リンクできないので、テストするロジックは、ほかのモジュールに置いてリンクする
ghost_add_executable(app LEVEL 8 SOURCES src/health.cpp src/main.cpp)
target_link_libraries(ghost_app PRIVATE ghost::admin ghost::db ghost::http
                                        ghost::metrics ghost::server)
set_target_properties(ghost_app PROPERTIES OUTPUT_NAME ghost-node)
