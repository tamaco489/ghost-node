#!/usr/bin/env bash
# CMake のプリセットを指定してビルドする。
# ターゲットを省くと、すべてをビルドする。
# --modules は、libs/ のモジュールと、その依存だけをビルドする。
# 空なら、すべてをビルドする。モジュールのテストはビルドしない。
# ビルドの道具が入ったコンテナの中で呼ぶ。
# 呼び出し元は、just/local.just の build と、次のスクリプト。
#   scripts/test-labeled.sh
#   scripts/test-scenario.sh
#   scripts/test-api.sh
# 使い方: scripts/build.sh <プリセット> [ターゲット ...]
#         scripts/build.sh <プリセット> --modules "[<モジュール> ...]"
set -euo pipefail

usage() {
  echo "使い方: scripts/build.sh <プリセット> [ターゲット ...]" >&2
  echo "        scripts/build.sh <プリセット> --modules \"[<モジュール> ...]\"" >&2
  exit 1
}

if [ "$#" -lt 1 ]; then
  usage
fi

cd "$(dirname "$0")/.."

preset="$1"
shift

if [ "${1:-}" = --modules ]; then
  if [ "$#" -ne 2 ]; then
    usage
  fi
  read -r -a modules <<< "${2//$'\n'/ }"
  set --
  # ターゲットの名前は、cmake/GhostModule.cmake が決める
  for module in ${modules[@]+"${modules[@]}"}; do
    if [[ ! "$module" =~ ^[a-z0-9_]+$ ]] || [ ! -f "libs/$module/CMakeLists.txt" ]; then
      echo "libs/ にないモジュール: $module" >&2
      exit 1
    fi
    set -- "$@" "ghost_$module"
  done
fi

cmake --preset "$preset"
# 統計はキャッシュと一緒に残るので、今回のビルドの分だけを数える。
# Mac では保存先を共有する。
# scripts/heavy.sh を通さずに重ねると、ほかのビルドの分も混ざる
ccache --zero-stats
if [ "$#" -gt 0 ]; then
  set -- --target "$@"
fi
cmake --build --preset "$preset" "$@"
ccache --show-stats
