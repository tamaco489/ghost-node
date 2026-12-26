#!/usr/bin/env bash
# CSV (db/master/) を検査し、投入用の SQL を生成する。
# 生成するのは、db/generated/ の master.sql、shared.sql、users.sql。
# コンテナではなく、手元の Go で動かす。
# just/local.just の db-gen と、scripts/db-load.sh、scripts/db-gen-check.sh から呼ぶ。
# 使い方: scripts/db-gen.sh
set -euo pipefail

if [ "$#" -ne 0 ]; then
  echo "使い方: scripts/db-gen.sh" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

go -C tools/sqlgen run .
