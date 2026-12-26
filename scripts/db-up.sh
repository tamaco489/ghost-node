#!/usr/bin/env bash
# PostgreSQL だけを起動し、接続できるまで待つ。
# just/local.just の db-up と、scripts/server-check.sh から呼ぶ。
# CI では scripts/ci-server-image.sh も呼ぶ。
# PostgreSQL を使う scripts/verify-*.sh の多くも呼ぶ。
# 使い方: scripts/db-up.sh
set -euo pipefail

if [ "$#" -ne 0 ]; then
  echo "使い方: scripts/db-up.sh" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

# git の対象外なので、取得した直後にはない。
# Docker に作らせると、持ち主が root になる
mkdir -p db/generated
docker compose up --wait db
