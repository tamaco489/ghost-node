#!/usr/bin/env bash
# CMake のプリセットを指定してビルドし、DB が要る結合テストだけを動かす。
# 接続先は GHOST_TEST_DB_HOST、_USER、_PASSWORD、_NAME の環境変数で受け取る。
# GHOST_TEST_SCHEMA_DB_NAME は、同じサーバーの、db/schema/ の定義を流した DB の名前。
# scripts/test-db.sh から、ビルドの道具が入ったコンテナの中で呼ぶ。
# モジュールを渡すと、それを使うテストだけを動かす。
# 使い方: scripts/test-integration.sh <プリセット> ["<モジュール> ..."]
set -euo pipefail

if [ "$#" -lt 1 ] || [ "$#" -gt 2 ]; then
  echo "使い方: scripts/test-integration.sh <プリセット> [\"<モジュール> ...\"]" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

scripts/test-labeled.sh "$1" integration "${2:-}"
