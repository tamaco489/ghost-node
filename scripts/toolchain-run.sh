#!/usr/bin/env bash
# ビルドの道具が入ったコンテナの中で、コマンドを実行する。
# リポジトリをマウントするので、ビルドの出力は手元の build/ に残る。
# justfile の build、test-unit、test-unit-tsan、fmt、fmt-check、tidy から呼ぶ。
# 使い方: scripts/toolchain-run.sh <コマンド> [引数 ...]
set -euo pipefail

if [ "$#" -lt 1 ]; then
  echo "使い方: scripts/toolchain-run.sh <コマンド> [引数 ...]" >&2
  exit 1
fi

root="$(cd "$(dirname "$0")/.." && pwd)"

iidfile="$(mktemp)"
trap 'rm -f "$iidfile"' EXIT

docker build --target toolchain --tag ghost-node-toolchain:local --iidfile "$iidfile" "$root"
image="$(cat "$iidfile")"

# 手元のユーザーで動かし、build/ の持ち主が root になるのを防ぐ
docker run --rm --init \
  --user "$(id -u):$(id -g)" \
  --env HOME=/tmp \
  --mount "type=bind,source=$root,target=/workspace" \
  "$image" "$@"
