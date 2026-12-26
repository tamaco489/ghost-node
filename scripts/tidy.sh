#!/usr/bin/env bash
# libs/ と tests/ の C++ のコードを clang-tidy と clang-query で検査する。
# FetchContent で取ったコードは除く。
# ファイルを渡すと、そのファイルだけを検査する。
# justfile の tidy と scripts/ci-tidy.sh から呼ぶ。
# ビルドの道具が入ったコンテナの中で動かす。
# 使い方: scripts/tidy.sh [リポジトリの直下からの .cpp のパス ...]
set -euo pipefail

cd "$(dirname "$0")/.."

# 検査に使う compile_commands.json を作る
cmake --preset release

# run-clang-tidy は、引数を正規表現として読み、1 件も当たらなくても成功する。
# compile_commands.json にないファイルが 1 つでもあれば、すべてを検査する
patterns=()
for file in "$@"; do
  if ! grep --quiet --fixed-strings -- "\"file\": \"$PWD/$file\"" build/release/compile_commands.json; then
    echo "compile_commands.json にないので、すべてを検査する: $file"
    patterns=()
    break
  fi
  patterns+=("^$PWD/${file//./\\.}\$")
done
if [ "${#patterns[@]}" -eq 0 ]; then
  patterns=("^$PWD/(libs|tests)/")
fi

# ビルドと同じ並列数にする。0 は、コアの数に任せる
run-clang-tidy -quiet -j "${CMAKE_BUILD_PARALLEL_LEVEL:-0}" -p build/release "${patterns[@]}"

# clang-tidy が指摘しない、範囲 for の寿命の誤りを探す
scripts/tidy-query.sh build/release .clang-query "${patterns[@]}"
