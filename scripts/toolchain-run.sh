#!/usr/bin/env bash
# ビルドの道具が入ったコンテナの中で、コマンドを実行する。
# リポジトリをマウントするので、ビルドの出力は手元の build/ に残る。
# justfile の build、test-unit、test-unit-tsan、fmt、fmt-check、tidy と、scripts/test-db.sh から呼ぶ。
# 使い方: scripts/toolchain-run.sh [--network <ネットワーク>] [--env <環境変数の名前>]... <コマンド> [引数 ...]
set -euo pipefail

usage="使い方: scripts/toolchain-run.sh [--network <ネットワーク>] [--env <環境変数の名前>]... <コマンド> [引数 ...]"

options=(--rm --init)
while [ "$#" -ge 2 ]; do
  case "$1" in
    --network) options+=(--network "$2") ;;
    --env)
      # 値は、プロセスの一覧に出るので受け取らない
      if [[ "$2" == *=* ]]; then
        echo "$usage" >&2
        exit 1
      fi
      options+=(--env "$2")
      ;;
    *) break ;;
  esac
  shift 2
done

if [ "$#" -lt 1 ] || [[ "$1" == -* ]]; then
  echo "$usage" >&2
  exit 1
fi

root="$(cd "$(dirname "$0")/.." && pwd)"

iidfile="$(mktemp)"
trap 'rm -f "$iidfile"' EXIT

docker build --target toolchain --tag ghost-node-toolchain:local --iidfile "$iidfile" "$root"
image="$(cat "$iidfile")"

# 手元のユーザーで動かし、build/ の持ち主が root になるのを防ぐ
docker run "${options[@]}" \
  --user "$(id -u):$(id -g)" \
  --env HOME=/tmp \
  --mount "type=bind,source=$root,target=/workspace" \
  "$image" "$@"
