#!/usr/bin/env bash
# 使い捨ての PostgreSQL を起動し、DB の結合テストを動かす。
# テストは、同じネットワークのコンテナで動かす。
# db/schema/ の定義を流した DB も作る。
# 定義の SQL が誤っていれば、テストの前に失敗する。
# 失敗したら PostgreSQL のログを出す。
# 成功でも失敗でも、終わったら、作ったコンテナとネットワークを消す。
# ここで作ったもの以外は消さない。
# just/test.just の test-db から呼ぶ。
# モジュールを渡すと、それを使う結合テストだけを動かす。
# 使い方: scripts/test-db.sh <プリセット> ["<モジュール> ..."]
set -euo pipefail

if [ "$#" -lt 1 ] || [ "$#" -gt 2 ]; then
  echo "使い方: scripts/test-db.sh <プリセット> [\"<モジュール> ...\"]" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

# DB のコンテナとネットワークの名前。
# 実行ごとに変え、ほかの DB と重ならないようにする。
# 手元の DB と、同時に動かした test-db の DB が当たる。
# build/ は分けないので、ビルドは重なる
name="ghost-node-test-db-$(openssl rand -hex 6)"

# 値がプロセスの一覧に出ないように、docker には環境変数の名前だけを渡す
export POSTGRES_USER=ghost_node
export POSTGRES_DB=ghost_node
# この実行だけで使い捨てる値
POSTGRES_PASSWORD="$(openssl rand -hex 16)"
export POSTGRES_PASSWORD
# 結合テストは、接続先を GHOST_TEST_ で始まる環境変数で受け取る
export GHOST_TEST_DB_HOST=db
export GHOST_TEST_DB_USER="$POSTGRES_USER"
export GHOST_TEST_DB_PASSWORD="$POSTGRES_PASSWORD"
export GHOST_TEST_DB_NAME="$POSTGRES_DB"
# 同じサーバーの、db/schema/ の定義を流す DB。
# 自分で表を作るテストとぶつからないように、DB を分ける
export GHOST_TEST_SCHEMA_DB_NAME=ghost_node_schema

# このテストのネットワークを、つながっているコンテナごと消す。
# 消せなければ status を 1 にする
remove_network() {
  local network id
  # ネットワークを作る途中で止まったときも消せるように、作れたかを名前で調べる
  if ! network="$(docker network ls --quiet --filter "name=^$name\$")"; then
    echo "片付けが要るかを確かめられない。$name という名前のコンテナとネットワークが残っているかもしれない" >&2
    status=1
    return 0
  fi
  if [ -z "$network" ]; then
    return 0
  fi
  # 途中で止めたときは、テストのコンテナも残っている。
  # このネットワークにつながっているものだけを消す。
  # 消し残しは、ネットワークを消すときに失敗になる
  for id in $(docker ps --all --quiet --filter "network=$name"); do
    docker rm --force "$id" > /dev/null || true
  done
  docker network rm "$name" > /dev/null || status=1
}

cleanup() {
  status=$?
  # 片付けの途中で止められると、残りが消えない
  trap '' INT TERM

  if [ "$status" -ne 0 ] && [ -n "$(docker ps --all --quiet --filter "name=^$name\$")" ]; then
    echo "PostgreSQL のログ:" >&2
    docker logs "$name" >&2 || true
  fi

  remove_network
  exit "$status"
}
trap cleanup EXIT
# 書かないと、Ctrl-C で止めたときに、終了コードが 0 になることがある
trap 'exit 130' INT
trap 'exit 143' TERM

# compose.yaml と同じイメージを使う。
# 読むだけでも、compose.yaml が POSTGRES_PASSWORD を求める
image="$(docker compose config --images db)"

docker network create "$name" > /dev/null
# データはメモリーに置く。ボリュームを作らず、ポートも開かない
docker run --detach --name "$name" \
  --network "$name" --network-alias "$GHOST_TEST_DB_HOST" \
  --tmpfs /var/lib/postgresql \
  --mount "type=bind,source=$PWD/db/schema,target=/schema,readonly" \
  --env POSTGRES_USER --env POSTGRES_DB --env POSTGRES_PASSWORD \
  "$image" > /dev/null

# 初期化中の一時的なサーバーは Unix ソケットだけで待つので、TCP で確かめる
deadline=$((SECONDS + 60))
until docker exec "$name" pg_isready --quiet \
  --host 127.0.0.1 --username "$POSTGRES_USER" --dbname "$POSTGRES_DB"; do
  if [ "$(docker inspect --format '{{.State.Running}}' "$name")" != true ]; then
    echo "PostgreSQL が起動の途中で止まった" >&2
    exit 1
  fi
  if [ "$SECONDS" -ge "$deadline" ]; then
    echo "PostgreSQL が 60 秒以内に起動しない" >&2
    exit 1
  fi
  sleep 0.5
done

# マウントしたファイルを -f で流す。
# パイプで渡すと、途切れたときに途中までが確定する
schemas=(-c 'SET LOCAL client_min_messages = warning')
for path in db/schema/*.sql; do
  schemas+=(-f "/schema/${path##*/}")
done
docker exec "$name" createdb --host 127.0.0.1 --username "$POSTGRES_USER" "$GHOST_TEST_SCHEMA_DB_NAME"
docker exec "$name" psql --no-psqlrc --quiet --single-transaction -v ON_ERROR_STOP=1 \
  -h 127.0.0.1 -U "$POSTGRES_USER" -d "$GHOST_TEST_SCHEMA_DB_NAME" "${schemas[@]}"

scripts/toolchain-run.sh --network "$name" \
  --env GHOST_TEST_DB_HOST \
  --env GHOST_TEST_DB_USER \
  --env GHOST_TEST_DB_PASSWORD \
  --env GHOST_TEST_DB_NAME \
  --env GHOST_TEST_SCHEMA_DB_NAME \
  scripts/test-labeled.sh "$1" integration "${2:-}"
