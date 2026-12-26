#!/usr/bin/env bash
# サーバーをビルドして起動する。
# 2 つのポートの応答と、止めたときの終了コードを確かめる。
# PostgreSQL は、動いていなければ起動し、終わったら止める。データは変えない。
# 先に just db-load all でデータを入れておく。
# 入っていなければ、サーバーが出す理由と案内を見せて失敗する。
# 失敗したときと、途中で止めたときは、ログを見られるようにコンテナを残す。
# 残った DB は、次に成功しても止まらない。止めるときは just db-down を使う。
# just/server.just の server-check から呼ぶ。
# 使い方: scripts/server-check.sh
set -euo pipefail

if [ "$#" -ne 0 ]; then
  echo "使い方: scripts/server-check.sh" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

body_file="$(mktemp)"
trap 'rm -f "$body_file"' EXIT

# コンテナの中のポート $1 のパス $2 に、ホストからつなぐ。
# ステータスが $3 かを確かめる。
# 本文は body_file に、確かめた場所は checked に残す
check_status() {
  local address status
  checked="ポート $1 の $2"
  echo "$checked を確かめる"
  address="$(docker compose port server "$1")"
  status="$(curl --silent --show-error --noproxy '*' --max-time 5 \
    --output "$body_file" --write-out '%{http_code}' "http://$address$2")"
  if [ "$status" != "$3" ]; then
    echo "$checked の応答が $3 ではない: $status" >&2
    exit 1
  fi
  echo "$checked: $status"
}

# 直前に確かめた応答の本文に、$1 と同じ行があるかを確かめる
check_body_line() {
  if ! grep --quiet --line-regexp --fixed-strings -- "$1" "$body_file"; then
    echo "$checked の本文に次の行がない: $1" >&2
    cat "$body_file" >&2
    exit 1
  fi
}

db_was_running="$(docker compose ps --quiet --status running db)"
scripts/db-up.sh

# 件数を 0 から数えるため、動いていても作り直す
docker compose build server
docker compose up --force-recreate --wait server || {
  status=$?
  echo "サーバーを起動できない。サーバーのログ:" >&2
  docker compose logs --no-color --no-log-prefix server >&2 || true
  exit "$status"
}
container="$(docker compose ps --quiet server)"

# ルートのないパスは、どちらのポートでも 404 になる
check_status 18080 / 404
check_status 19090 / 404
check_status 18080 /v1/health 200
check_body_line '{"status":"ok"}'
check_status 18080 /v1/master/items/1001 200
check_body_line '{"category":"weapon","id":1001,"max_stack":1,"name":"鉄の剣","rarity":3,"stamina_recovery":null}'
# 負荷用のポートの分だけを数える
check_status 19090 /metrics 200
check_body_line 'ghost_node_http_requests_total{method="GET",endpoint="/v1/health",status="200"} 1'
check_body_line 'ghost_node_http_requests_total{method="GET",endpoint="unmatched",status="404"} 1'
check_body_line 'ghost_node_http_requests_total{method="GET",endpoint="/v1/master/items/{item_id}",status="200"} 1'
check_body_line 'ghost_node_http_connections_accepted_total 3'

docker stop "$container"
exit_code="$(docker inspect --format '{{.State.ExitCode}}' "$container")"
if [ "$exit_code" != 0 ]; then
  echo "サーバーの終了コードが 0 ではない: $exit_code" >&2
  exit 1
fi
echo "終了コード: $exit_code"

docker compose down server
if [ -z "$db_was_running" ]; then
  docker compose down db
fi
