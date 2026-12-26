#!/usr/bin/env bash
# libs/ と tests/ の C++ のコードを clang-tidy で検査する。
# 範囲 for の寿命の検査も、.clang-tidy の CustomChecks で一緒に動く。
# FetchContent で取ったコードは除く。
# ファイルを渡すと、そのファイルだけを検査する。
# --shard を付けると、分けた組のうちの 1 つだけを検査する。
# just/local.just の tidy と scripts/ci-tidy.sh から呼ぶ。
# ビルドの道具が入ったコンテナの中で動かす。
# 使い方: scripts/tidy.sh [--shard <組>/<組の数>] [リポジトリの直下からの .cpp のパス ...]
set -euo pipefail

shard=1/1
if [ "${1:-}" = --shard ]; then
  if [ "$#" -lt 2 ]; then
    echo "使い方: scripts/tidy.sh [--shard <組>/<組の数>] [リポジトリの直下からの .cpp のパス ...]" >&2
    exit 1
  fi
  shard="$2"
  shift 2
fi

cd "$(dirname "$0")/.."

# 検査に使う compile_commands.json を作る
cmake --preset release

# compile_commands.json にないファイルが 1 つでもあれば、すべてを検査する。
# どの組も同じファイルを受け取るので、すべての組が同じ判定になる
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

exec scripts/tidy-run.sh build/release "$shard" "${patterns[@]}"
