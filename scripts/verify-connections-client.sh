#!/usr/bin/env bash
# サーバーと同じネットワークのコンテナの中から接続を開く。
# 接続の扱いと /metrics の値を確かめる。
# scripts/verify-connections.sh が、コンテナの bash (5 以降) で動かす。
# Mac の bash 3.2 では動かない。
# 標準出力に、確認 1 つにつき表の 1 行と、参考の値 (「- 」で始まる行) を出す。
# 進み具合は標準エラーに出す。
# 確認が外れても最後まで続けて 0 で終わる。
# 続けられないときだけ、0 以外で終わる。
# 遅延の設定を変えるが、戻さない。戻すのは、呼び出し元が行う。
# 使い方: scripts/verify-connections-client.sh <サーバーのホスト名>
set -euo pipefail

# read -N で、文字ではなくバイトを数える
export LC_ALL=C

readonly load_port=18080
readonly admin_port=19090
# kMaxLoadConnections と kIdleTimeout。
# libs/server/include/ghost/server/server.hpp にある
readonly max_connections=4096
readonly idle_seconds=120
readonly total_connections=4100
readonly item_count=500
# 応答を待つ間に切る確認で、注入する遅延 (ミリ秒)
readonly cut_delay_ms=3000
# 2 件を続けて送る確認で、1 件目に注入する遅延 (ミリ秒)
readonly pipeline_delay_ms=200
readonly newline=$'\n'

progress() {
  echo "$1" >&2
}

# 表の 1 行を出す。$4: 合格か不合格
# verify-connections.sh は、「 不合格 |」で終わる行を探して、不合格を知る。
# 形か言葉を変えたら、一緒に直す
row() {
  echo "| $1 | $2 | $3 | $4 |"
}

# 確認 $1 の値 $3 が、期待 $2 と同じか
check() {
  local result=合格
  [ "$2" = "$3" ] || result=不合格
  row "$1" "$2" "$3" "$result"
}

# 確認 $1 の値 $4 が、$2 以上 $3 以下か。
# 値は整数で、表には 1/$5 にして、単位 $6 を付けて出す
check_range() {
  local result=合格
  (($4 >= $2 && $4 <= $3)) || result=不合格
  row "$1" "$(scaled "$2" "$5")〜$(scaled "$3" "$5")$6" "$(scaled "$4" "$5")$6" "$result"
}

# 整数 $1 を 1/$2 にして、小数で出す。$2 は 100 か 1000
scaled() {
  local digits=$((${#2} - 1))
  printf "%d.%0${digits}d" "$(($1 / $2))" "$(($1 % $2))"
}

# 今の時刻 (マイクロ秒) を now に入れる
read_now() {
  now="${EPOCHREALTIME/./}"
}

# 起動してからの時間 (1/100 秒) を uptime に入れる。
# 時刻合わせで動かないので、長い待ちに使う
read_uptime() {
  local seconds
  read -r seconds _ < /proc/uptime
  uptime=$((10#${seconds/./}))
}

# 負荷用のポートに 1 本つなぎ、その番号を fd に入れる
connect() {
  exec {fd}<> "/dev/tcp/$address/$load_port"
}

disconnect() {
  local target="$1"
  exec {target}>&-
}

# GET $1 のリクエストを request に入れる。$2: 足すヘッダー (なければ空)
# 改行のところで書き込みが分かれても、サーバーは続きを待つ
make_request() {
  request="GET $1 HTTP/1.1"$'\r\n'"Host: $server"$'\r\n'"${2:+$2$'\r\n'}"$'\r\n'
}

# 接続か writer $1 に、$2 を書き込む
# 相手が先に閉じていても止めない。
# 続けて読む read_response が「応答なし」になり、その確認が不合格になる
send() {
  printf '%s' "$2" >&"$1" || progress "番号 $1 に書き込めない。相手が閉じたかもしれない"
}

# 接続 $1 に、$2 バイトずつまとめて書き込むプロセスを動かす。
# 渡す先の番号を writer に入れる
# bash の printf は改行ごとに書き込む。分かれると、2 件を一度に送れない。
# 2 つ目からの小さい書き込みは、ACK を待って遅れることもある。
# そのため、応答の時間も測れない
# 使い終わったら writer も閉じる。閉じないと、このプロセスが接続を持ち続ける
open_writer() {
  local target="$1"
  exec {writer}> >(exec dd "bs=$2" iflag=fullblock status=none >&"$target")
}

# 接続 $1 から応答を 1 件読み、status、connection_header、body、
# first_at に入れる。first_at は、最初の行を読んだ時刻
# 読めなければ、status にその理由を入れる
read_response() {
  local line length=0
  status=応答なし
  connection_header=""
  body=""
  read_now
  first_at="$now"
  IFS= read -r -t 10 -u "$1" line || return 0
  read_now
  first_at="$now"
  if ! [[ "$line" =~ ^HTTP/1\.1\ ([0-9]{3})\  ]]; then
    status=応答の始まりが違う
    return 0
  fi
  local code="${BASH_REMATCH[1]}"
  while true; do
    IFS= read -r -t 10 -u "$1" line || {
      status=ヘッダーが途中
      return 0
    }
    line="${line%$'\r'}"
    case "${line,,}" in
      "") break ;;
      content-length:*) length="${line#*: }" ;;
      connection:*) connection_header="${line#*: }" ;;
    esac
  done
  if [ "$length" -gt 0 ]; then
    IFS= read -r -t 10 -N "$length" -u "$1" body || true
  fi
  if [ "${#body}" -ne "$length" ]; then
    status=本文が途中
    return 0
  fi
  status="$code"
}

# 接続 $1 が $2 秒以内に閉じるかを、closed に入れる
wait_closed() {
  local result=0
  IFS= read -r -t "$2" -N 1 -u "$1" _ || result=$?
  closed=閉じた
  if [ "$result" -eq 0 ]; then
    closed=余分なデータが届いた
  fi
  if [ "$result" -gt 128 ]; then
    closed=開いたまま
  fi
}

# 管理 API に、メソッド $1、パス $2、本文 $3 を送る。
# ステータスが 200 かを確かめる
admin() {
  # {名前} で開くと、多くの接続を開いている間は 1024 以上の番号になる。
  # その番号では、read -t が bash ごと落ちる
  exec 3<> "/dev/tcp/$address/$admin_port"
  send 3 "$1 $2 HTTP/1.1"$'\r\n'"Host: $server"$'\r\n'"Connection: close"$'\r\n'"Content-Length: ${#3}"$'\r\n\r\n'"$3"
  read_response 3
  exec 3>&-
  if [ "$status" != 200 ]; then
    echo "$1 $2 $3 の応答が 200 ではない: $status $body" >&2
    exit 1
  fi
}

set_latency() {
  admin PUT /admin/latency "{\"endpoint\":\"GET $1\",\"min_ms\":$2,\"max_ms\":$2,\"reset_rate\":0}"
}

# /metrics の行 $1 の値を value に入れる。なければ 0
metric() {
  value=0
  if [[ "$metrics" =~ "$newline$1 "([0-9]+) ]]; then
    value="${BASH_REMATCH[1]}"
  fi
}

# 接続の数を open、accepted、rejected に入れる。
# 応答の前に切れた件数は cut_requests に入れる
fetch_metrics() {
  admin GET /metrics ""
  metrics="$newline$body"
  metric ghost_node_http_connections
  open="$value"
  metric ghost_node_http_connections_accepted_total
  accepted="$value"
  metric ghost_node_http_connections_rejected_total
  rejected="$value"
  metric 'ghost_node_http_requests_total{method="GET",endpoint="/v1/master/version",status="499"}'
  cut_requests="$value"
}

# /metrics の変数 $1 が $2 になるまで、$3 秒を期限に待つ。
# ならなくても、最後の値を残して戻る
wait_metric() {
  # SECONDS は秒の変わり目で増えるので、待つ時間は最大 1 秒短くなる
  local deadline=$((SECONDS + $3))
  while true; do
    fetch_metrics
    if [ "${!1}" -eq "$2" ] || [ "$SECONDS" -ge "$deadline" ]; then
      return 0
    fi
    sleep 0.05
  done
}

# $1 (確認の名前) の接続 $2 が閉じるまで待ち、時刻 $3 からの時間を確かめる
watch_close() {
  wait_closed "$2" "$((idle_seconds + 10))"
  read_uptime
  check "アイドル: $1" 閉じた "$closed"
  # 期限はサーバーが数え始めるので、ここで測る時間は、必ず期限より長い。
  # 下の幅は、時刻の刻みの分
  check_range "アイドル: $1が閉じるまで" \
    "$((idle_seconds * 100 - 2))" "$((idle_seconds * 100 + 100))" "$((uptime - $3))" 100 " 秒"
}

# 何も送らない接続と、1 件だけ送った接続が閉じるまでの時間を確かめる。
# ほかの確認と並べて動かす
# サーバーは、応答を返すと期限を数え直す。
# 順に待つと、2 本目が早く閉じても気付けないので、同時に待つ
watch_idle() {
  local silent used silent_start used_start silent_watch used_watch result=0
  read_uptime
  silent_start="$uptime"
  connect
  silent="$fd"
  connect
  used="$fd"
  read_uptime
  used_start="$uptime"
  make_request /v1/health ""
  send "$used" "$request"
  read_response "$used"
  check "アイドル: 1 件だけ送った接続の応答" 200 "$status"
  watch_close "何も送らない接続" "$silent" "$silent_start" &
  silent_watch=$!
  watch_close "1 件だけ送った接続" "$used" "$used_start" &
  used_watch=$!
  wait "$silent_watch" || result=$?
  wait "$used_watch" || result=$?
  return "$result"
}

check_reuse() {
  local before i ok=0
  progress "1 本の接続で 100 回送る"
  fetch_metrics
  before="$accepted"
  connect
  make_request /v1/health ""
  open_writer "$fd" "${#request}"
  for ((i = 0; i < 100; i++)); do
    send "$writer" "$request"
    read_response "$fd"
    [ "$status" != 200 ] || ok=$((ok + 1))
  done
  disconnect "$writer"
  disconnect "$fd"
  fetch_metrics
  check "使い回す: 200 の件数" 100 "$ok"
  check "使い回す: 累計の増加" 1 "$((accepted - before))"

  progress "Connection: close を付けて 100 回送る"
  local closed_count=0
  before="$accepted"
  ok=0
  make_request /v1/health "Connection: close"
  for ((i = 0; i < 100; i++)); do
    connect
    send "$fd" "$request"
    read_response "$fd"
    [ "$status" != 200 ] || ok=$((ok + 1))
    wait_closed "$fd" 5
    [ "$closed" != 閉じた ] || closed_count=$((closed_count + 1))
    disconnect "$fd"
  done
  fetch_metrics
  check "Connection: close: 200 の件数" 100 "$ok"
  check "Connection: close: サーバーが閉じた接続" 100 "$closed_count"
  check "Connection: close: 累計の増加" 100 "$((accepted - before))"
}

# 50 本を開き、それぞれに $2 を送ってから閉じる (空なら送らない)。
# そのあと、開いている数が戻るかを確かめる
# 送り始めた時刻を cut_start に、開いている数が戻った時刻を cut_end に入れる
check_cut() {
  local before i fds=()
  progress "50 本を開いて閉じる ($1)"
  wait_metric open "$idle_connections" 5
  check "$1: 始める前の数 (アイドルの確認の分)" "$idle_connections" "$open"
  before="$open"
  for ((i = 0; i < 50; i++)); do
    connect
    fds+=("$fd")
  done
  read_now
  cut_start="$now"
  if [ -n "$2" ]; then
    for fd in "${fds[@]}"; do
      send "$fd" "$2"
    done
    # サーバーが読み終えたかは外から見えないので、少し待つ
    sleep 0.5
  fi
  wait_metric open "$((before + 50))" 2
  check "$1: 開いたときの増加" 50 "$((open - before))"
  for fd in "${fds[@]}"; do
    disconnect "$fd"
  done
  wait_metric open "$before" 5
  read_now
  cut_end="$now"
  check "$1: 閉じたあとに残った数" 0 "$((open - before))"
}

check_cuts() {
  local before
  check_cut "何も送らずに切る" ""
  # 空行を送らないので、ヘッダーの途中になる
  check_cut "リクエストの途中で切る" "GET /v1/health HTTP/1.1"$'\r\n'"Host: $server"$'\r\n'

  set_latency /v1/master/version "$cut_delay_ms"
  fetch_metrics
  before="$cut_requests"
  make_request /v1/master/version ""
  check_cut "応答を待つ間に切る" "$request"
  # 遅延が終わるより前に戻っていれば、応答を待たずに閉じている
  check_range "応答を待つ間に切る: 送り始めてから、数が戻るまで" \
    0 "$((cut_delay_ms - 1))" "$(((cut_end - cut_start) / 1000))" 1000 " 秒"
  # サーバーは、遅延が終わったときに数える
  wait_metric cut_requests "$((before + 50))" "$((cut_delay_ms / 1000 + 5))"
  check "応答を待つ間に切る: 499 の件数の増加" 50 "$((cut_requests - before))"
  set_latency /v1/master/version 0
}

check_limit() {
  local before_open before_accepted before_rejected count i closed_count=0 fds=()
  progress "合わせて $total_connections 本を開く"
  wait_metric open "$idle_connections" 5
  check "上限: 始める前の数 (アイドルの確認の分)" "$idle_connections" "$open"
  before_open="$open"
  before_accepted="$accepted"
  before_rejected="$rejected"
  # アイドルの確認の接続も、上限に数えられる
  count=$((total_connections - before_open))
  for ((i = 0; i < count; i++)); do
    connect
    fds+=("$fd")
  done
  wait_metric rejected "$((before_rejected + total_connections - max_connections))" 10
  check "上限: 開いている数" "$max_connections" "$open"
  check "上限: 断った数の増加" "$((total_connections - max_connections))" "$((rejected - before_rejected))"
  check "上限: 累計の増加 (断った分は含まない)" "$((max_connections - before_open))" "$((accepted - before_accepted))"
  # 1 本ずつ順に開いたので、断られるのは最後の分になる
  for fd in "${fds[@]:max_connections - before_open}"; do
    # read -t は select を使い、1024 以上の番号では bash ごと落ちる。
    # 小さい番号に写して読む
    exec 4<&"$fd"
    wait_closed 4 5
    exec 4<&-
    [ "$closed" != 閉じた ] || closed_count=$((closed_count + 1))
  done
  check "上限: 断られて閉じた接続" "$((total_connections - max_connections))" "$closed_count"
  make_request /v1/health ""
  send "${fds[0]}" "$request"
  read_response "${fds[0]}"
  check "上限: 上限まで開いた間の、受け付けた接続の応答" 200 "$status"
  for fd in "${fds[@]}"; do
    disconnect "$fd"
  done
  wait_metric open "$before_open" 10
  check "上限: 閉じたあとに残った数" 0 "$((open - before_open))"
  connect
  send "$fd" "$request"
  read_response "$fd"
  check "上限: 閉じたあとの、新しい接続の応答" 200 "$status"
  disconnect "$fd"
}

# 続きの値の、小さい順の真ん中を middle に入れる
median() {
  middle="$(printf '%s\n' "$@" | sort -n | sed -n "$((($# + 1) / 2))p")"
}

check_list() {
  local i start first_body="" without_id same=0 first_times=() last_times=()
  progress "500 件の一覧を、1 本の接続で 100 回受ける"
  connect
  make_request /v1/master/items ""
  open_writer "$fd" "${#request}"
  for ((i = 0; i < 100; i++)); do
    read_now
    start="$now"
    send "$writer" "$request"
    read_response "$fd"
    read_now
    if [ "$i" -eq 0 ]; then
      first_body="$body"
    fi
    if [ "$i" -gt 0 ]; then
      first_times+=("$((first_at - start))")
      last_times+=("$((now - start))")
    fi
    if [ "$status" = 200 ] && [ "$body" = "$first_body" ]; then
      same=$((same + 1))
    fi
  done
  disconnect "$writer"
  disconnect "$fd"
  without_id="${first_body//\"id\":/}"
  check "一覧: 1 件目の件数" "$item_count" "$(((${#first_body} - ${#without_id}) / 5))"
  check "一覧: 1 件目の終わり" ']}' "${first_body: -2}"
  check "一覧: 200 で、本文が 1 件目と同じ件数" 100 "$same"
  median "${first_times[@]}"
  check_range "一覧: 2 件目からの、応答が始まるまでの p50" 0 3000 "$middle" 1000 "ms"
  # 小さい書き込みが ACK を待つと、40ms ほど遅れる
  median "${last_times[@]}"
  check_range "一覧: 2 件目からの、読み終えるまでの p50" 0 20000 "$middle" 1000 "ms"
  echo "- 一覧の本文の大きさ: ${#first_body} バイト"
  echo "- 一覧の 2 件目からの、応答が始まるまでの最大: $(scaled "$(printf '%s\n' "${first_times[@]}" | sort -n | tail -n 1)" 1000)ms"
  echo "- 一覧の 2 件目からの、読み終えるまでの最大 (bash が読む時間を含む): $(scaled "$(printf '%s\n' "${last_times[@]}" | sort -n | tail -n 1)" 1000)ms"
}

check_pipeline() {
  local both kind start
  progress "2 件を一度に書き込む"
  # 1 件目だけを遅らせ、先にできた 2 件目が追い越さないかを見る
  set_latency /v1/master/version "$pipeline_delay_ms"
  make_request /v1/master/version ""
  both="$request"
  make_request /v1/health ""
  both+="$request"
  connect
  open_writer "$fd" "${#both}"
  read_now
  start="$now"
  send "$writer" "$both"
  read_response "$fd"
  kind=違う本文
  [[ "$body" != *'"version":'* ]] || kind=version
  check "続けて送る: 1 件目の応答" "200 version" "$status $kind"
  # 遅延が効いていないと、2 件目が追い越す誤りがあっても、順番が合う
  check_range "続けて送る: 1 件目の応答が始まるまで" \
    "$((pipeline_delay_ms * 1000))" "$(((pipeline_delay_ms + 1000) * 1000))" "$((first_at - start))" 1000 "ms"
  read_response "$fd"
  kind=違う本文
  [[ "$body" != '{"status":"ok"}' ]] || kind=health
  check "続けて送る: 2 件目の応答" "200 health" "$status $kind"
  disconnect "$writer"
  disconnect "$fd"
  set_latency /v1/master/version 0
}

check_errors() {
  progress "400 のあとの接続を見る"
  connect
  make_request /v1/master/items/%zz ""
  send "$fd" "$request"
  read_response "$fd"
  check "壊れた %: 応答" "400 close" "$status $connection_header"
  wait_closed "$fd" 5
  check "壊れた %: 接続" 閉じた "$closed"
  disconnect "$fd"

  connect
  make_request /v1/master/items/0 ""
  send "$fd" "$request"
  read_response "$fd"
  check "値の誤り: 応答" 400 "$status"
  check "値の誤り: Connection ヘッダー" なし "${connection_header:-なし}"
  make_request /v1/health ""
  send "$fd" "$request"
  read_response "$fd"
  check "値の誤り: 同じ接続の次の応答" 200 "$status"
  disconnect "$fd"
}

main() {
  local endpoint idle addresses
  if [ "$#" -ne 1 ]; then
    echo "使い方: scripts/verify-connections-client.sh <サーバーのホスト名>" >&2
    exit 1
  fi
  server="$1"
  # 接続のたびに名前を引くと、その時間と失敗が、確認に混ざる
  addresses="$(getent ahostsv4 "$server")" || {
    echo "$server の IP アドレスが分からない" >&2
    exit 1
  }
  address="${addresses%%[[:space:]]*}"
  # 相手が閉じた接続に書いても、止まらずに失敗として扱う
  trap '' PIPE

  for endpoint in /v1/health /v1/master/version /v1/master/items '/v1/master/items/{item_id}'; do
    set_latency "$endpoint" 0
  done
  wait_metric open 0 5
  if [ "$open" -ne 0 ]; then
    echo "負荷用のポートに、ほかの接続が $open 本ある。閉じてから、やり直す" >&2
    exit 1
  fi

  progress "アイドルの接続を開く ($idle_seconds 秒待つ間に、ほかの確認をする)"
  watch_idle &
  idle=$!
  idle_connections=2
  wait_metric open "$idle_connections" 5
  if [ "$open" -ne "$idle_connections" ]; then
    echo "アイドルの確認の接続が、開いている数に出ない: $open" >&2
    exit 1
  fi

  check_reuse
  check_cuts
  check_limit
  # アイドルの接続が閉じると、接続の数の差がずれる
  check_range "接続の数の確認が、アイドルの期限の前に終わった" 0 "$(((idle_seconds - 5) * 1000))" "$((SECONDS * 1000))" 1000 " 秒"
  check_list
  check_pipeline
  check_errors
  progress "アイドルの接続が閉じるのを待つ"
  wait "$idle"
}

main "$@"
