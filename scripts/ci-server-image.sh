#!/usr/bin/env bash
# サーバーのイメージのビルドと、データの投入を、同時に動かす。
# 投入の前に、PostgreSQL も起動する。サーバーは起動しない。
# どちらかが失敗しても、もう片方が終わるまで待ち、両方の結果を出す。
# 途中で止めたときは、両方を止める。
# ビルドのログは、投入のログと混ざらないように、最後にまとめて出す。
# justfile の ci-server-image から呼ぶ。
# .github/workflows/ci-cpp.yaml が使う。
# 手元では使わない。DB の表を作り直すため。
# 終了コードは、失敗したもののコード。両方なら、投入のコード。
# 使い方: scripts/ci-server-image.sh
set -euo pipefail

if [ "$#" -ne 0 ]; then
  echo "使い方: scripts/ci-server-image.sh" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

build_log="$(mktemp)"
results="$(mktemp)"

# 名前 $1 を付けて、残りの引数のコマンドを動かす。
# 結果と秒数を results に足し、コマンドの終了コードを返す
run_timed() {
  local name="$1" started="$SECONDS" status=0
  shift
  "$@" || status=$?
  if [ "$status" -ne 0 ]; then
    echo "::error::${name}に失敗した (終了コード ${status}、$((SECONDS - started)) 秒)" >> "$results"
    return "$status"
  fi
  echo "$name: 成功 ($((SECONDS - started)) 秒)" >> "$results"
}

load_data() {
  run_timed "PostgreSQL の起動" scripts/db-up.sh
  run_timed "データの投入" scripts/db-load.sh all
}

# 残っている処理を止め、ビルドのログと結果を出す。
# どの終わり方でも、最後に動く
finish() {
  local status=$? pid
  trap '' HUP INT TERM
  for pid in $(jobs -p); do
    # 終わったものには届かない
    kill -TERM -- "-$pid" 2> /dev/null || true
  done
  wait || true

  echo "::endgroup::"
  echo "::group::イメージのビルドのログ"
  cat "$build_log"
  echo "::endgroup::"
  cat "$results"
  rm -f "$build_log" "$results"
  exit "$status"
}
trap finish EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

echo "::group::PostgreSQL の起動とデータの投入のログ"
# 処理ごとにプロセスグループを分け、子や孫もまとめて止められるようにする
set -m
run_timed "イメージのビルド" docker compose build server < /dev/null > "$build_log" 2>&1 &
build_pid=$!
load_data < /dev/null &
load_pid=$!
set +m

# 前面で動かすと、終わるまでシグナルを受け取れないので、どちらも wait で待つ
load_status=0
wait "$load_pid" || load_status=$?
build_status=0
wait "$build_pid" || build_status=$?

if [ "$load_status" -ne 0 ]; then
  exit "$load_status"
fi
if [ "$build_status" -ne 0 ]; then
  exit "$build_status"
fi
