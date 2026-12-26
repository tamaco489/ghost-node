#!/usr/bin/env bash
# db/generated/ の SQL を 2 回生成し、出力が同じになることを確かめる。
# CSV に誤りがあるときも失敗する。
# just/db.just の db-gen-check から呼ぶ。
# 使い方: scripts/db-gen-check.sh
set -euo pipefail

if [ "$#" -ne 0 ]; then
  echo "使い方: scripts/db-gen-check.sh" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

first=$(mktemp -d)
trap 'rm -f "$first"/*.sql; rmdir "$first"' EXIT

scripts/db-gen.sh
# 出力されなくなったファイルを、比べないまま通さない
for name in master.sql shared.sql users.sql; do
  if [ ! -f "db/generated/$name" ]; then
    echo "db/generated/$name が生成されていない" >&2
    exit 1
  fi
done
cp db/generated/*.sql "$first"
scripts/db-gen.sh
for file in db/generated/*.sql; do
  name="${file##*/}"
  if [ "$name" = users.sql ]; then
    # 5 万人分あり、違いが多いと読めないので、中身は出さない
    cmp "$first/$name" "$file"
    continue
  fi
  diff -u "$first/$name" "$file"
done
