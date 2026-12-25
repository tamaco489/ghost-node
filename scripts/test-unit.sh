#!/usr/bin/env bash
# CMake のプリセットを指定してビルドし、単体テストを動かす。
# justfile の test-unit と test-unit-tsan から、ビルドの道具が入ったコンテナの中で呼ぶ。
# モジュールを渡すと、それを使うテストだけを動かす。
# 使い方: scripts/test-unit.sh <プリセット> ["<モジュール> ..."]
set -euo pipefail

if [ "$#" -lt 1 ] || [ "$#" -gt 2 ]; then
  echo "使い方: scripts/test-unit.sh <プリセット> [\"<モジュール> ...\"]" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

scripts/test-labeled.sh "$1" unit "${2:-}"
