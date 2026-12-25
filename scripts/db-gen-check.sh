#!/usr/bin/env bash
# マスター、共有の表、ユーザーの SQL を 2 回生成し、出力が同じになることを確かめる。CSV に誤りがあるときも失敗する。
# justfile の db-gen-check から呼ぶ。
# 使い方: scripts/db-gen-check.sh
set -euo pipefail

if [ "$#" -ne 0 ]; then
  echo "使い方: scripts/db-gen-check.sh" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

first=$(mktemp -d)
trap 'rm -f "$first/master.sql" "$first/shared.sql" "$first/users.sql"; rmdir "$first"' EXIT

scripts/db-gen.sh
cp db/generated/master.sql db/generated/shared.sql db/generated/users.sql "$first"
scripts/db-gen.sh
diff -u "$first/master.sql" db/generated/master.sql
diff -u "$first/shared.sql" db/generated/shared.sql
# 5 万人分あり、違いが多いと読めないので、中身は出さない
cmp "$first/users.sql" db/generated/users.sql
