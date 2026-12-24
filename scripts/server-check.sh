#!/usr/bin/env bash
# サーバーをビルドして起動し、2 つのポートの応答と、止めたときの終了コードを確かめる。
# 失敗したときは、ログを見られるようにコンテナを残す。
# justfile の server-check から呼ぶ。
# 使い方: scripts/server-check.sh
set -euo pipefail

if [ "$#" -ne 0 ]; then
  echo "使い方: scripts/server-check.sh" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

# コンテナの中のポート $1 に、ホストからつないで応答を確かめる
check_response() {
  local address status
  echo "ポート $1 を確かめる"
  address="$(docker compose port server "$1")"
  status="$(curl --silent --show-error --noproxy '*' --max-time 5 \
    --output /dev/null --write-out '%{http_code}' "http://$address/")"
  # ルートがないので、404 が正しい応答になる
  if [ "$status" != 404 ]; then
    echo "ポート $1 の応答が 404 ではない: $status" >&2
    exit 1
  fi
  echo "ポート $1: $status"
}

docker compose up --build --wait server
container="$(docker compose ps --quiet server)"

check_response 18080
check_response 19090

docker stop "$container"
exit_code="$(docker inspect --format '{{.State.ExitCode}}' "$container")"
if [ "$exit_code" != 0 ]; then
  echo "サーバーの終了コードが 0 ではない: $exit_code" >&2
  exit 1
fi
echo "終了コード: $exit_code"

docker compose down server
