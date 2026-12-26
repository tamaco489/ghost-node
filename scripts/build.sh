#!/usr/bin/env bash
# CMake のプリセットを指定してビルドする。ターゲットを省くと、すべてをビルドする。
# justfile の build と、scripts/test-labeled.sh、scripts/test-scenario.sh、scripts/test-api.sh から、
# ビルドの道具が入ったコンテナの中で呼ぶ。
# 使い方: scripts/build.sh <プリセット> [ターゲット ...]
set -euo pipefail

if [ "$#" -lt 1 ]; then
  echo "使い方: scripts/build.sh <プリセット> [ターゲット ...]" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

preset="$1"
shift

cmake --preset "$preset"
# 統計はキャッシュと一緒に残るので、今回のビルドの分だけを数える
ccache --zero-stats
if [ "$#" -gt 0 ]; then
  set -- --target "$@"
fi
cmake --build --preset "$preset" "$@"
ccache --show-stats
