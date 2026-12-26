#!/usr/bin/env bash
# 接続の使い回し、切断、上限、期限の動きを確かめる。
# /metrics の接続の数が、実際の接続と合うかも確かめる。
# 動いているサーバーに、同じネットワークのコンテナから送る。
# 送るのには、bash の /dev/tcp を使う。
# Mac のホストから送ると、Docker の中継が接続を受ける。
# そのため、上限の動きが見えない。
# 送る側は、scripts/verify-connections-client.sh。
# サーバーと同じイメージの bash で動かす。
#   1. 1 本で 100 回送ったときと、
#      Connection: close を付けて 100 回送ったときの、累計の増え方
#   2. 50 本を、何も送らず、リクエストの途中、応答を待つ間に切ったときの、
#      開いている数の戻り方
#   3. 4100 本を開いたときの、開いている数と断った数
#   4. 500 件の一覧の本文と応答の時間、2 件を一度に書き込んだときの応答の順番、
#      400 のあとの接続
#   5. 120 秒何も送らない接続が閉じること。1〜4 と並べて待つ
# 2 分半ほどかかる。
# 始める前にほかの重い処理を見つけたら、確かめずに 1 で終わる。
# 終わりに見つけたら、合格にせず、1 で終わる。
# 負荷用のポートにほかの接続があるときも、1 で終わる。
# ただし、just から呼ぶと、先に just _server-up が動く。
# サーバーを作り直すと、ほかの接続も、変えてあった設定も、この確認の前に消える。
# 使っている人を守れるのは、直接呼ぶときと、作り直しがないとき。
# 遅延の設定は、始める前と、終わったときと、途中で止めたときに、初期状態に戻す。
# DB は変えない。
# 結果とまとめ (summary.md) は tmp/logs/verify-connections/<日時>/ に残す。
# Mac で動かす。直接呼ぶと、サーバーをビルドし直さず、動いているものを確かめる。
# just/verify.just の verify-connections から呼ぶ。
# 使い方: scripts/verify-connections.sh
set -euo pipefail

# ほかの処理の CPU がこの割合 (1 コアで 100) 以上なら、重い処理とみなす
readonly busy_container_percent=50
readonly busy_process_percent=100

# targets を省くと、予約やギルドなどの DB の記録も初期状態に戻る
reset_latency() {
  local status
  status="$(curl --disable --silent --show-error --noproxy '*' --max-time 5 \
    --request POST --data '{"targets":["latency"]}' --output "$dir/admin-response.txt" \
    --write-out '%{http_code}' "http://$admin_address/admin/reset")"
  if [ "$status" != 204 ]; then
    echo "POST /admin/reset の応答が 204 ではない: $status" >&2
    cat "$dir/admin-response.txt" >&2
    exit 1
  fi
}

# サーバーと DB のほかに動いているものの CPU を load.txt に足す。$1: いつ見たか
# 重い処理があれば、その名前を busy に入れる。
# まとめは公開するので、名前は load.txt に書かない
sample_load() {
  local own toolchain containers container_cpu processes process_cpu load
  # /workspace は、ビルドとテストの道具のコンテナがリポジトリをマウントする場所
  toolchain="$(docker ps --filter volume=/workspace --format 'ビルドかテストのコンテナ {{.Names}}')"
  own="$(docker compose ps --quiet | paste -s -d , -)"
  docker stats --no-stream --format '{{.ID}} {{.CPUPerc}} {{.Name}}' > "$dir/stats.txt"
  containers="$(awk -v own="$own" 'index(own, $1) == 0 { sub(/%/, "", $2); print $2, $3 }' "$dir/stats.txt")"
  container_cpu="$(awk '{ sum += $1 } END { printf "%.1f", sum }' <<< "$containers")"
  # 1 回目の値は起動してからの平均なので、2 回目を使う。
  # イメージのビルドは docker stats に出ない。
  # Docker の仮想マシンのプロセスの CPU には出る
  top -l 2 -s 2 -n 5 -o cpu -stats cpu,command > "$dir/top.txt"
  processes="$(awk '$1 == "%CPU" { header++; next } header == 2 && NF' "$dir/top.txt")"
  process_cpu="$(awk 'NR == 1 { print $1 }' <<< "$processes")"
  load="$(sysctl -n vm.loadavg | tr -d '{}' | xargs)"
  {
    echo "== $1"
    echo "$containers"
    echo "$processes"
  } >> "$dir/load-detail.txt"
  busy="$(
    echo "$toolchain"
    awk -v sum="$container_cpu" -v limit="$busy_container_percent" \
      'sum >= limit && NF { print "コンテナ", $0 }' <<< "$containers"
    awk -v limit="$busy_process_percent" '$1 >= limit { print "プロセス", $0 }' <<< "$processes"
  )"
  busy="$(sed '/^$/d' <<< "$busy")"
  echo "| $1 | $load | $container_cpu% | $process_cpu% | $([ -n "$busy" ] && echo あり || echo なし) |" >> "$dir/load.txt"
}

# 個人の情報 (ホスト名、ユーザー名、IP) と、ほかのコンテナの名前は書かない
write_conditions() {
  local changes
  changes="$(git status --porcelain | awk '{ printf "%s%s", (NR > 1 ? "、" : ""), $NF }')"
  cat << END
| 項目 | 値 |
| --- | --- |
| 始めた日時 | $started_at |
| 終わった日時 | $(date '+%Y-%m-%d %H:%M:%S %z') |
| マシン | $(sysctl -n hw.model)、$(sysctl -n machdep.cpu.brand_string)、$(sysctl -n hw.ncpu) コア |
| OS | $(sw_vers -productName) $(sw_vers -productVersion) |
| Docker | $(docker info --format '{{.OperatingSystem}}')、Engine $(docker version --format '{{.Server.Version}}') |
| Docker の割り当て | CPU $(docker info --format '{{.NCPU}}')、メモリ $(docker info --format '{{.MemTotal}}' | awk '{ printf "%.1f GiB", $1 / 1024 ^ 3 }') |
| ビルド | \`release\` (\`Dockerfile\` の \`runtime\`) |
| サーバーのイメージ | $server_image (作成 $server_image_created) |
| 作業ツリーの HEAD | $(git rev-parse HEAD) |
| 作業ツリーの変更 | ${changes:-なし} |
| 送る場所 | サーバーと同じ Docker のネットワークのコンテナ (サーバーと同じイメージの bash) |
END
}

# まとめを書く。$1: 判定
write_summary() {
  echo "## 判定"
  echo
  echo "$1"
  if [ -s "$dir/failures.txt" ]; then
    echo
    sed 's/^/- /' "$dir/failures.txt"
  fi
  printf '\n## 確かめた条件\n\n'
  write_conditions
  printf '\nサーバーと DB のほかに動いていたもの。\n\n'
  echo "| いつ | load average | ほかのコンテナの CPU の合計 | CPU が最大のプロセス | 重い処理 |"
  echo "| --- | --- | --- | --- | --- |"
  cat "$dir/load.txt"
  printf '\n## 比べた値\n\n'
  echo "| 確認 | 期待 | 実際 | 判定 |"
  echo "| --- | --- | --- | --- |"
  awk '/^[|]/' "$dir/client.txt"
  printf '\n## 参考の値\n\n判定に使わない。\n\n'
  awk '/^- /' "$dir/client.txt"
}

# 負荷用のポートに接続があれば、何も変えずに 1 で終わる。
# 使っている人の遅延の設定を消さないため
require_no_connections() {
  local open
  curl --disable --silent --show-error --fail --noproxy '*' --max-time 5 \
    --output "$dir/before.prom" "http://$admin_address/metrics"
  open="$(awk '$1 == "ghost_node_http_connections" { print $2 }' "$dir/before.prom")"
  if [ "$open" != 0 ]; then
    echo "負荷用のポートにほかの接続があるので、確かめない: ${open:-不明} 本" >&2
    exit 1
  fi
}

# 送る側のコンテナを消す。なくても失敗にしない。
# 残っていないかは、require_client_removed で見る
# docker は INT を自分で受ける。
# ここで無視しても、もう一度 Ctrl-C を押すと途中で終わる。
# プロセスのグループを分け、届かせない
remove_client() {
  set -m
  docker rm --force "$client_name" > "$dir/remove.log" 2>&1 < /dev/null &
  set +m
  wait "$!" || true
}

# 送る側のコンテナが残っていれば、名前を出して 1 を返す。
# 残っていないことを確かめられないときも同じ
require_client_removed() {
  local list_status=0
  set -m
  docker ps --all --filter "name=^/?$client_name\$" --format '{{.Names}}' > "$dir/left.txt" 2>> "$dir/remove.log" < /dev/null &
  set +m
  wait "$!" || list_status=$?
  if [ "$list_status" -ne 0 ] || [ -s "$dir/left.txt" ]; then
    show "送る側のコンテナが残っているかもしれない。docker rm --force $client_name で消す (記録: $dir/remove.log)" >&2
    return 1
  fi
}

# 片付けの途中で、画面に 1 行出す。出せなくても続ける。
# 出せなかった行は bash に残り、次に書くファイルに混ざる。
# サブシェルで出して、これを防ぐ
show() {
  (echo "$1" 2> /dev/null) || true
}

cleanup() {
  local status=$? deadline
  # 片付けの途中で止められると、遅延の設定とコンテナが残る
  # 出力を tee に渡していると、Ctrl-C で tee も終わる。
  # すると、画面に出すだけで SIGPIPE が届くので、これも無視する
  trap '' INT TERM PIPE
  # 止まる前に出せなかった行が、bash に残っていることがある。
  # 次に書くファイルや $() に混ざるので、捨てる
  echo -n > /dev/null
  # bash 3.2 は、未定義の変数で止まると、
  # 終了コードを 0 にして EXIT の trap を動かす
  if [ "$finished" = false ] && [ "$status" -eq 0 ]; then
    status=1
  fi
  # 送る側が動いていると、戻したあとに、また遅延を変えることがある
  remove_client
  if [ -n "$client" ]; then
    # コンテナを作る途中だと、1 回目の削除は空振りする。
    # docker run が終わるまで繰り返す
    deadline=$((SECONDS + 30))
    while kill -0 "$client" 2> /dev/null; do
      remove_client
      if [ "$SECONDS" -ge "$deadline" ]; then
        kill -KILL "$client" 2> /dev/null || true
      fi
      sleep 0.2
    done
    wait "$client" 2> /dev/null || true
    remove_client
  fi
  require_client_removed || {
    [ "$status" -ne 0 ] || status=1
  }
  # サブシェルで動かし、失敗しても終了コードを選べるようにする
  (reset_latency) || {
    show "遅延の設定を初期状態に戻せない。just server-up などで、サーバーを起動し直す" >&2
    [ "$status" -ne 0 ] || status=1
  }
  exit "$status"
}

# 判定を verdict に、合格なら true を passed に入れる。上にあるものほど優先する
# $1: 終わりに見つけた重い処理 (なければ空)
decide_verdict() {
  passed=false
  if [ -s "$dir/failures.txt" ]; then
    verdict=不合格
    return
  fi
  if [ -n "$1" ]; then
    verdict="合格にしない"
    return
  fi
  passed=true
  verdict=合格
}

main() {
  local server network client_status=0 verdict passed
  if [ "$#" -ne 0 ]; then
    echo "使い方: scripts/verify-connections.sh" >&2
    exit 1
  fi

  started_at="$(date '+%Y-%m-%d %H:%M:%S %z')"
  dir="tmp/logs/verify-connections/$(date +%Y%m%d-%H%M%S)"
  mkdir -p "$dir"
  touch "$dir/failures.txt"
  admin_address="$(docker compose port server 19090)"
  server="$(docker compose ps --quiet server)"
  # 直接呼ぶと、作業ツリーと違うソースから作ったサーバーを確かめうる。
  # 動いているものを記録する
  server_image="$(docker inspect --format '{{.Image}}' "$server")"
  server_image_created="$(docker image inspect --format '{{.Created}}' "$server_image")" || server_image_created=不明
  network="$(docker inspect --format '{{range $name, $_ := .NetworkSettings.Networks}}{{println $name}}{{end}}' "$server" | head -n 1)"
  client_name="ghost-node-connections-$$"
  client=""
  finished=false

  sample_load 始める前
  if [ -n "$busy" ]; then
    echo "ほかの重い処理が動いているので、確かめない:" >&2
    echo "$busy" >&2
    exit 1
  fi

  require_no_connections

  trap cleanup EXIT
  # 書かないと、Ctrl-C で止めたときに、終了コードが 0 になることがある
  trap 'exit 130' INT
  trap 'exit 143' TERM
  reset_latency

  # 前で動かすと、終わるまで trap が動かない
  # プロセスのグループを分け、Ctrl-C を直接届かせない。止めるのは cleanup が行う
  # nofile: 接続 1 本ごとにファイル記述子を 1 つ使う。4100 本より大きくする
  set -m
  docker run --rm --init --name "$client_name" --network "$network" --ulimit nofile=8192:8192 \
    --mount "type=bind,source=$PWD/scripts/verify-connections-client.sh,target=/client.sh,readonly" \
    --entrypoint bash "$server_image" /client.sh server > "$dir/client.txt" < /dev/null &
  client=$!
  set +m
  wait "$client" || client_status=$?
  client=""

  # 送る側は、値が合わなくても 0 で終わるので、表の行の「不合格」を読む。
  # verify-connections-client.sh の row の形か言葉を変えたら、ここも直す。
  # 直さないと、不合格を見落とし、合格になる
  awk '/ 不合格 [|]$/' "$dir/client.txt" | sed 's/^| //; s/ | 不合格 |$//; s/ | /: 期待 /; s/ | /、実際 /' > "$dir/failures.txt"
  if [ "$client_status" -ne 0 ]; then
    echo "送る側が途中で終わった (終了コード ${client_status})。残りは確かめていない" >> "$dir/failures.txt"
  fi
  sample_load 終わり

  decide_verdict "$busy"
  if [ -n "$busy" ]; then
    verdict="${verdict}。終わりに重い処理があったので、やり直しが要る"
  fi
  write_summary "$verdict" > "$dir/summary.md"
  cat "$dir/summary.md"
  echo
  echo "記録: $dir"
  finished=true
  if [ "$passed" = false ]; then
    exit 1
  fi
}

cd "$(dirname "${BASH_SOURCE[0]}")/.."

# source で読むと、確かめずに関数だけを使える
if [ "${BASH_SOURCE[0]}" = "$0" ]; then
  main "$@"
fi
