#!/usr/bin/env bash
# libs/ と tests/ の C++ のコードを clang-tidy で検査する。FetchContent で取ったコードは除く。
# justfile の tidy から、ビルドの道具が入ったコンテナの中で呼ぶ。
# 使い方: scripts/tidy.sh
set -euo pipefail

if [ "$#" -ne 0 ]; then
  echo "使い方: scripts/tidy.sh" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

# 検査に使う compile_commands.json を作る
cmake --preset release
run-clang-tidy -quiet -p build/release "^$PWD/(libs|tests)/"
