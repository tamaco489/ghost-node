#!/usr/bin/env bash
# マスターの CSV から SQL を 2 回生成し、出力が同じになることを確かめる。CSV に誤りがあるときも失敗する。
# justfile の db-gen-check から呼ぶ。
# 使い方: scripts/db-gen-check.sh
set -euo pipefail

if [ "$#" -ne 0 ]; then
  echo "使い方: scripts/db-gen-check.sh" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

output=db/generated/master.sql
first=$(mktemp)
trap 'rm -f "$first"' EXIT

scripts/db-gen.sh
cp "$output" "$first"
scripts/db-gen.sh
diff -u "$first" "$output"
