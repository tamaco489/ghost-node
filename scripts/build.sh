#!/usr/bin/env bash
# CMake のプリセットを指定して、すべてのターゲットをビルドする。
# justfile の build と、scripts/test-unit.sh、scripts/test-integration.sh、
# scripts/test-scenario.sh から、ビルドの道具が入ったコンテナの中で呼ぶ。
# 使い方: scripts/build.sh <プリセット>
set -euo pipefail

if [ "$#" -ne 1 ]; then
  echo "使い方: scripts/build.sh <プリセット>" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

cmake --preset "$1"
cmake --build --preset "$1"
