#!/usr/bin/env bash
# サーバーとテストをビルドし、使い捨ての PostgreSQL とサーバーを起動して、同じネットワークの
# コンテナからシナリオテストを動かす。そのあとサーバーを SIGTERM で止め、終了コードと、
# ログにサニタイザーの報告がないことも確かめる。
# 失敗したら、サーバーと PostgreSQL のログを出す。終わったら、成功でも失敗でも、ここで作った
# コンテナとネットワークだけを消す。
# justfile の test-scenario と test-scenario-tsan から呼ぶ。
# 使い方: scripts/test-scenario.sh <プリセット>
set -euo pipefail

if [ "$#" -ne 1 ]; then
  echo "使い方: scripts/test-scenario.sh <プリセット>" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

# 実行ごとに変え、手元のサーバーと DB や、同時に動かしたテストと重ならないようにする
project="ghost-node-scenario-$(openssl rand -hex 6)"
# Compose が作るネットワークの名前
network="${project}_default"

export GHOST_SCENARIO_PRESET="$1"
# この実行だけで使い捨てる値。プロセスの一覧に出ないように、環境変数で渡す
POSTGRES_PASSWORD="$(openssl rand -hex 16)"
export POSTGRES_PASSWORD
export GHOST_SCENARIO_HOST=server
export GHOST_SCENARIO_LOAD_PORT=18080
export GHOST_SCENARIO_ADMIN_PORT=19090

# 道具のイメージの ID を、toolchain-run.sh が書き出す
image_id_file="$(mktemp)"
# ビルドのあとに ID に変える。それまでは、compose.yaml を読めるようにするだけの値
export GHOST_SCENARIO_IMAGE=ghost-node-toolchain:local

compose() {
  # --env-file: .env を読ませない
  docker compose --env-file /dev/null --project-name "$project" \
    --file tests/scenario/compose.yaml "$@"
}

# 道具のコンテナを裏で動かす。続けて wait で待つ。前で動かすと、終わるまで trap が動かず、
# 途中で止められない。compose を前で動かす起動待ちと停止の間は、スクリプトだけに届いた
# SIGTERM は、それが終わるまで効かない
start_toolchain() {
  scripts/toolchain-run.sh --network "$network" \
    --image-id-file "$image_id_file" \
    --env GHOST_SCENARIO_HOST \
    --env GHOST_SCENARIO_LOAD_PORT \
    --env GHOST_SCENARIO_ADMIN_PORT \
    "$@" &
  toolchain=$!
}

cleanup() {
  status=$?
  # 片付けの途中で止められると、残りが消えない
  trap '' INT TERM

  # 途中で止めたときは、道具のコンテナがまだ動いている。toolchain-run.sh を先に止めると、
  # その中の docker が残るので、docker から止める
  for pid in $(jobs -pr); do
    pkill -TERM -P "$pid" || true
    kill -TERM "$pid" 2> /dev/null || true
    wait "$pid" || true
  done
  # 書き込む toolchain-run.sh が止まってから消す
  rm -f "$image_id_file"

  # 途中で止めたときは出さない。サーバーのログは、埋もれないように最後に出す
  if [ "$status" -ne 0 ] && [ "$status" -ne 130 ] && [ "$status" -ne 143 ]; then
    for service in db server; do
      echo "$service のログ:" >&2
      compose logs --no-color --no-log-prefix "$service" >&2 || true
    done
  fi

  # 道具のコンテナは Compose の管理の外なので、ネットワークから探す
  if containers="$(docker ps --all --quiet --filter "network=$network")"; then
    for id in $containers; do
      docker rm --force "$id" > /dev/null || true
    done
  fi
  if ! compose down --volumes --timeout 0; then
    echo "片付けに失敗した。$project で始まる名前のコンテナとネットワークが残っているかもしれない" >&2
    [ "$status" -ne 0 ] || status=1
  fi
  exit "$status"
}
trap cleanup EXIT
# 書かないと、Ctrl-C で止めたときに、終了コードが 0 になることがある
trap 'exit 130' INT
trap 'exit 143' TERM

# 先に起動し、ビルドの間に初期化を済ませる。道具のコンテナがつなぐネットワークもここで作る
compose up --detach db

start_toolchain scripts/build.sh "$1"
wait "$toolchain"
GHOST_SCENARIO_IMAGE="$(cat "$image_id_file")"

compose up --detach --wait --wait-timeout 60 db
if ! compose up --detach --wait --wait-timeout 30 server; then
  echo "サーバーが起動の途中で止まったか、30 秒以内に GET /v1/health に 200 を返さない" >&2
  exit 1
fi
server="$(compose ps --all --quiet server)"

start_toolchain ctest --preset "$1" -L scenario
status=0
wait "$toolchain" || status=$?

# ここからは、失敗しても最後まで確かめ、見つけた誤りをすべて出す
running="$(docker inspect --format '{{.State.Running}}' "$server")"
if [ "$running" != true ]; then
  echo "サーバーがテストの途中で止まった" >&2
  [ "$status" -ne 0 ] || status=1
fi

compose stop server
exit_code="$(docker inspect --format '{{.State.ExitCode}}' "$server")"
echo "サーバーの終了コード: $exit_code"
if [ "$exit_code" != 0 ]; then
  echo "サーバーの終了コードが 0 ではない: $exit_code" >&2
  [ "$status" -ne 0 ] || status=1
fi

# サーバーが処理を打ち切って終わると、報告があっても終了コードが 0 になることがある
log="$(compose logs --no-color --no-log-prefix server)"
if grep --quiet --extended-regexp 'Sanitizer|: runtime error: ' <<< "$log"; then
  echo "サーバーのログに、サニタイザーの報告がある" >&2
  [ "$status" -ne 0 ] || status=1
fi
if [ "$status" -ne 0 ]; then
  exit "$status"
fi
