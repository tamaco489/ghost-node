# 薄い main だけを置く。テストするロジックは、ほかのモジュールに置いてリンクする
ghost_add_executable(app src/main.cpp)
set_target_properties(ghost_app PROPERTIES OUTPUT_NAME ghost-node)
