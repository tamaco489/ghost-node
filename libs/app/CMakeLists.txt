# 配線だけの main、エンドポイントの一覧と、ほかの部品を使わない health を置く。
# 単体テストからはリンクできないので、テストするロジックは、ほかのモジュールに置いてリンクする
ghost_add_executable(app LEVEL 8 SOURCES src/endpoints.cpp src/health.cpp
                                         src/main.cpp)
target_link_libraries(ghost_app PRIVATE ghost::admin ghost::auth ghost::db
                                        ghost::friend ghost::gacha
                                        ghost::guild
                                        ghost::history ghost::http
                                        ghost::idempotency ghost::inventory
                                        ghost::item_use ghost::limited_item
                                        ghost::login_bonus
                                        ghost::master ghost::metrics
                                        ghost::notice ghost::present ghost::quest
                                        ghost::raid ghost::ranking ghost::room
                                        ghost::server ghost::shop ghost::sim
                                        ghost::synthesis
                                        ghost::user ghost::wallet)
set_target_properties(ghost_app PROPERTIES OUTPUT_NAME ghost-node)
