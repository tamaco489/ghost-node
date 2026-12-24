#!/usr/bin/env bash
# CMake のプリセットを指定してビルドし、単体テストを動かす。
# justfile の test-unit と test-unit-tsan から、ビルドの道具が入ったコンテナの中で呼ぶ。
# 使い方: scripts/test-unit.sh <プリセット>
set -euo pipefail

if [ "$#" -ne 1 ]; then
  echo "使い方: scripts/test-unit.sh <プリセット>" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

scripts/build.sh "$1"
ctest --preset "$1" -L unit
