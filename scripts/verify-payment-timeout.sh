#!/usr/bin/env bash
# 購入の API が、決済のタイムアウトを 3 秒で 504 にし、待つ間もほかのリクエストが遅くならないかを確かめる。
# 動いているサーバーに、Mac のホストから curl で送る。
#   1. タイムアウトの率を 1 にし、1 件ずつ 20 回と、同時の 100 件を 3 回送る
#   2. 同時に待つ間と、待たない間に、GET /v1/health と GET /v1/users/me を同じ方法で測って比べる
#   3. 決済の遅延を 5 秒にしても 3 秒で 504 になり、エンドポイントの遅延は別に足されることを確かめる
#   4. タイムアウトでは残高が増えず、同じキーの再送で 1 回分だけ増えることを確かめる
#   5. 注入したタイムアウトのメトリクスが、送った件数だけ増えることを、1 と 3 のそれぞれで確かめる
# 3 分ほどかかる。始める前にほかの重い処理か、負荷用のポートの接続を見つけたら、確かめずに 1 で
# 終わる。始めたあとに重い処理を見つけたら、最後まで確かめるが、合格にせず、1 で終わる。
# 時刻、乱数、遅延、障害の設定は、始める前と、終わったときと、途中で止めたときに、初期状態に戻す。
# DB で変わるのは、ユーザー 191 の購入 1 回分の記録だけ。終わったときと、途中で止めたときに、
#   - 有償の残高は、始める前の値に戻す
#   - 冪等性の記録は、管理 API で消す。ほかのユーザーのものも、すべて消える
#   - 購入の記録と履歴は、戻す API がないので、1 行ずつ残る。just db-load all で消える
# 結果とまとめ (summary.md) は tmp/logs/verify-payment-timeout/<日時>/ に残す。
# Mac で動かす。直接呼ぶと、サーバーをビルドし直さず、動いているものを確かめる。
# verify.just の verify-payment-timeout から呼ぶ。
# 使い方: scripts/verify-payment-timeout.sh
set -euo pipefail

# admin、fail、fetch_metrics、reset_settings、sample_load、stats、write_conditions を使う。リポジトリの直下に移る
# shellcheck source=scripts/verify-latency.sh
source "$(dirname "${BASH_SOURCE[0]}")/verify-latency.sh"

readonly purchase_path=/v1/shop/paid-currency/purchases
# シナリオテストの範囲 (tests/scenario/support/users.hpp) に入らず、トークンの期限が切れていないユーザー
readonly user_id=191
# db/master/ の商品のうち、付与が最も少ないもの
readonly product_id=gems_120
readonly product_gems=120

readonly single_count=20
readonly burst_count=100
readonly burst_rounds=3
readonly delay_count=5
# 決済を待つ上限と、そこからの遅れの許す幅 (ms)
readonly timeout_ms=3000
readonly timeout_slack_ms=100
# エンドポイントに足す遅延 (ms)。許す幅より大きくし、足されないときと区別する
readonly endpoint_delay_ms=500

# 待つ間に測る件数。エンドポイントごと、1 回の同時の送信ごと
readonly probe_count=100
# 待つ間の値から、待たない間の値を引いた差の上限 (ms)。待つ間はワーカーも接続も使わないので、
# 差は測定のぶれだけになる。待ちに巻き込まれれば、差は数百 ms から 3 秒になる
#   p50: 注入なしの応答の p50 (0.8ms ほど) と同じ程度の差まで
#   p99: 1% 未満の外れ値が 15ms ほどまで出るので、p99 がそこに近づかない幅まで
#   最大値: 1 件だけの長い停止を見つける。504 の遅れの許す幅と同じにする
readonly probe_p50_slack_ms=1
readonly probe_p99_slack_ms=10
readonly probe_max_slack_ms=100

readonly timeout_metric='ghost_node_fault_injections_total{target="payment",kind="timeout"}'
readonly error_metric='ghost_node_fault_injections_total{target="payment",kind="error"}'

# 比べた値を表に足し、合わなければ不合格にする。$1: 確認、$2: 期待、$3: 実際、$4: ok か ng
check() {
  if [ "$4" = ok ]; then
    echo "| $1 | $2 | $3 | 合格 |" >> "$dir/checks.txt"
  else
    echo "| $1 | $2 | $3 | 不合格 |" >> "$dir/checks.txt"
    fail "$1: 期待 ${2}、実際 $3"
  fi
}

check_equal() {
  check "$1" "$2" "$3" "$([ "$2" = "$3" ] && echo ok || echo ng)"
}

# /metrics のファイル $1 から、系列 $2 の値を出す。1 回も数えていない系列は出ないので、0 とみなす
metric() {
  awk -v series="$2" '$1 == series { value = $2 } END { printf "%d\n", value }' "$1"
}

reset_injection() {
  reset_settings
  admin POST /admin/reset '{"targets":["faults"]}' 204
}

# 決済の遅延を $1 ms、タイムアウトの率を $2、失敗の率を 0 にする
set_payment() {
  admin PUT /admin/faults \
    "{\"target\":\"payment\",\"latency_ms\":{\"min\":$1,\"max\":$1},\"error_rate\":0,\"timeout_rate\":$2}" 200
}

set_purchase_latency() {
  admin PUT /admin/latency "{\"endpoint\":\"POST $purchase_path\",\"min_ms\":$1,\"max_ms\":$1}" 200
}

# 有償の残高を出す
paid_gems() {
  local status value
  status="$(curl --disable --silent --show-error --noproxy '*' --max-time 5 \
    --header "Authorization: Bearer user-$user_id" --output "$dir/wallet.json" --write-out '%{http_code}' \
    "http://$load_address/v1/users/me/wallet")"
  value="$(sed -n 's/.*"paid_gems":\([0-9][0-9]*\).*/\1/p' "$dir/wallet.json")"
  if [ "$status" != 200 ] || [ -z "$value" ]; then
    echo "ユーザー $user_id の残高を読めない: $status" >&2
    cat "$dir/wallet.json" >&2
    exit 1
  fi
  echo "$value"
}

# 購入を $2 件送る、curl の設定を出す。$1: 測定の名前、$3: 冪等性のキー (省くと 1 件ごとに変える)
# トークンを含むので、ファイルに残さず、パイプで curl に渡す
purchase_config() {
  local i
  mkdir -p "$dir/bodies/$1"
  for ((i = 1; i <= $2; i++)); do
    if ((i > 1)); then
      echo next
    fi
    cat << END
url = "http://$load_address$purchase_path"
http1.1
noproxy = "*"
max-time = 10
header = "Authorization: Bearer user-$user_id"
header = "Content-Type: application/json"
header = "Idempotency-Key: ${3:-$run-$1-$i}"
data = "{\"product_id\":\"$product_id\"}"
output = "$dir/bodies/$1/$i.json"
write-out = "$i %{http_code} %{time_pretransfer} %{time_total}\n"
END
  done
}

# 購入を 1 件ずつ順に送り、「番号 ステータス 送る直前 終わり」を $1.raw.txt に残す。前後の /metrics も取る
# 引数は purchase_config と同じ
send_purchases() {
  fetch_metrics "$dir/$1.before.prom"
  # 送れなかったものは、ステータスが 000 になり、判定で見つかる
  purchase_config "$@" | curl --disable --silent --show-error --config - > "$dir/$1.raw.txt" ||
    echo "$1 に、送れなかったものがある" >&2
  # タイムアウトは、応答を書く前に数えるので、待たずに読める
  fetch_metrics "$dir/$1.after.prom"
}

# 2 つの GET を交互に $probe_count 件ずつ送り、probe-$1.raw.txt に足す
# 1 つの curl が同じ接続で順に送るので、起動と接続の時間は入らない
probe() {
  local i
  {
    # 認証が要らないほうは、Authorization を読まない
    cat << END
http1.1
noproxy = "*"
max-time = 5
header = "Authorization: Bearer user-$user_id"
write-out = "%{url} %{http_code} %{time_pretransfer} %{time_total}\n"
END
    for ((i = 1; i <= probe_count; i++)); do
      cat << END
url = "http://$load_address/v1/health"
output = "/dev/null"
url = "http://$load_address/v1/users/me"
output = "/dev/null"
END
    done
  } | curl --disable --silent --show-error --config - >> "$dir/probe-$1.raw.txt" ||
    echo "$1 の GET に、送れなかったものがある" >&2
}

# 負荷用のポートの接続が $1 本以上になるまで待つ。1 秒ほどでそろわなければ all_open を ng にする
wait_for_connections() {
  local i
  all_open=ok
  for ((i = 0; i < 50; i++)); do
    fetch_metrics "$dir/open.prom"
    if [ "$(metric "$dir/open.prom" ghost_node_http_connections)" -ge "$1" ]; then
      return
    fi
    sleep 0.02
  done
  all_open=ng
}

# 待たない間の GET を測ってから、$burst_count 件を同時に送り、待つ間の GET を測る。$1: 測定の名前
run_burst() {
  local all_open
  probe idle
  fetch_metrics "$dir/$1.before.prom"
  # 1 つの curl が 1 本のスレッドで全件を送るので、プロセスを 100 個起動する遅れがない。
  # 時間は 1 件ごとに、接続ができて送る直前から測るので、接続の順番を待つ時間も入らない
  purchase_config "$1" "$burst_count" |
    curl --disable --silent --show-error --parallel --parallel-immediate --parallel-max "$burst_count" \
      --config - > "$dir/$1.raw.txt" &
  # パイプラインの最後なので、curl の PID になる
  burst_pid=$!
  wait_for_connections "$burst_count"
  # キーの登録が終わり、全件が決済を待つまで待つ。504 が 3.1 秒以内なら、登録は 0.1 秒以内に終わっている
  sleep 0.5
  probe waiting
  fetch_metrics "$dir/$1.waiting.prom"
  wait "$burst_pid" || echo "$1 に、送れなかったものがある" >&2
  burst_pid=""
  fetch_metrics "$dir/$1.after.prom"

  check "$1 の接続" "$burst_count 本が同時に開く" "$([ "$all_open" = ok ] && echo 開いた || echo そろわない)" "$all_open"
  # 1 件でも終わっていれば、待つ間だけを測ったことにならない
  check_equal "$1 の、GET を測り終えたときに終わっていた購入" 0 \
    "$(($(metric "$dir/$1.waiting.prom" "$timeout_metric") - $(metric "$dir/$1.before.prom" "$timeout_metric")))"
  # 閉じた接続が、次の回の接続の数に混ざらないようにする
  sleep 0.2
}

# $1 の $2 件が、すべて 504 (payment_gateway_timeout) で、時間が $3〜$3 + $timeout_slack_ms ms かを確かめる
judge_timeouts() {
  local high=$(($3 + timeout_slack_ms)) matched min max outside
  # 終わりまでの時間を使う。応答は小さいので、最初のバイトまでの時間とほぼ同じになる
  LC_ALL=C sort -n "$dir/$1.raw.txt" | awk '{ printf "%d %.3f\n", $1, ($4 - $3) * 1000 }' > "$dir/$1.txt"
  matched="$(awk '$2 == 504 { print $1 }' "$dir/$1.raw.txt" | while read -r i; do
    if grep -q -s -F '"code":"payment_gateway_timeout"' "$dir/bodies/$1/$i.json"; then
      echo "$i"
    fi
  done | awk 'END { print NR }')"
  check_equal "$1 の 504 (payment_gateway_timeout) の件数" "$2" "$matched"
  if [ ! -s "$dir/$1.txt" ]; then
    check "$1 の時間" "${3}〜${high}ms" 測れない ng
    return
  fi
  read -r _ min _ _ max _ <<< "$(stats "$dir/$1.txt")"
  outside="$(awk -v low="$3" -v high="$high" '$2 < low || $2 > high { n++ } END { printf "%d", n }' "$dir/$1.txt")"
  check "$1 の時間" "${3}〜${high}ms" "${min}〜${max}ms (外れたのは $outside 件)" "$([ "$outside" = 0 ] && echo ok || echo ng)"
}

# $1 の前後の /metrics の、タイムアウトの差が $2 件で、失敗の差が 0 件かを確かめる
judge_fault_count() {
  local before="$dir/$1.before.prom" after="$dir/$1.after.prom"
  check_equal "$1 のメトリクス (timeout) の増えた数" "$2" \
    "$(($(metric "$after" "$timeout_metric") - $(metric "$before" "$timeout_metric")))"
  check_equal "$1 のメトリクス (error) の増えた数" 0 \
    "$(($(metric "$after" "$error_metric") - $(metric "$before" "$error_metric")))"
}

# パスが $2 の GET の、待つ間と待たない間の値を比べる。$1: ファイルの名前に使う短い名前
judge_probe() {
  local phase count expected=$((probe_count * burst_rounds)) measured=true
  local idle_p50 idle_p99 idle_max waiting_p50 waiting_p99 waiting_max name slack idle waiting
  for phase in idle waiting; do
    awk -v url="http://$load_address$2" \
      '$1 == url && $2 == 200 { printf "%d %.3f\n", ++n, ($4 - $3) * 1000 }' \
      "$dir/probe-$phase.raw.txt" > "$dir/$1-$phase.txt"
    count="$(awk 'END { print NR }' "$dir/$1-$phase.txt")"
    check_equal "GET $2 ($phase) の 200 の件数" "$expected" "$count"
    [ "$count" -gt 0 ] || measured=false
  done
  if [ "$measured" = false ]; then
    return
  fi
  read -r _ _ idle_p50 idle_p99 idle_max _ <<< "$(stats "$dir/$1-idle.txt")"
  read -r _ _ waiting_p50 waiting_p99 waiting_max _ <<< "$(stats "$dir/$1-waiting.txt")"
  while read -r name slack idle waiting; do
    check "GET $2 の $name の差 (待つ間 − 待たない間)" "${slack}ms 以下" \
      "$(awk -v a="$waiting" -v b="$idle" 'BEGIN { printf "%.3fms", a - b }')" \
      "$(awk -v a="$waiting" -v b="$idle" -v slack="$slack" 'BEGIN { print (a - b <= slack ? "ok" : "ng") }')"
  done << END
p50 $probe_p50_slack_ms $idle_p50 $waiting_p50
p99 $probe_p99_slack_ms $idle_p99 $waiting_p99
最大値 $probe_max_slack_ms $idle_max $waiting_max
END
}

# タイムアウトした購入のキー $1 で 2 回送り直し、1 回分だけ増えるかを確かめる
judge_resend() {
  local gems name status
  gems="$(paid_gems)"
  check_equal "タイムアウトのあとの残高" "$gems_before" "$gems"

  set_payment 0 0
  for name in resend-1 resend-2; do
    send_purchases "$name" 1 "$1"
    status="$(awk '{ print $2 }' "$dir/$name.raw.txt")"
    check_equal "$name (タイムアウトした購入と同じキー) のステータス" 200 "$status"
    gems="$(paid_gems)"
    check_equal "$name のあとの残高" "$((gems_before + product_gems))" "$gems"
  done
  check "resend-2 の本文" "resend-1 と同じ" \
    "$(cmp -s "$dir/bodies/resend-1/1.json" "$dir/bodies/resend-2/1.json" && echo 同じ || echo 違う)" \
    "$(cmp -s "$dir/bodies/resend-1/1.json" "$dir/bodies/resend-2/1.json" && echo ok || echo ng)"
}

# まとめを書く。$1: 判定。続き: 購入の測定の名前
write_timeout_summary() {
  local name
  echo "## 判定"
  echo
  echo "$1"
  shift
  if [ -s "$dir/failures.txt" ]; then
    echo
    sed 's/^/- /' "$dir/failures.txt"
  fi
  printf '\n## 確かめた条件\n\n'
  write_conditions | awk '
    /^[|] 送る場所 / { print "| 送る場所 | Mac のホスト (測定ごとに 1 つの curl。同時の購入は 1 件ごとに別の接続) |"; next }
    { print }'
  echo "| 決済の障害 | \`single\` と \`burst\` は \`timeout_rate\` 1、遅延 0ms。\`delay\` は \`timeout_rate\` 0、遅延 5000ms。\`error_rate\` はすべて 0 |"
  echo "| エンドポイントの遅延 | \`delay-endpoint\` だけ ${endpoint_delay_ms}ms。ほかは 0ms |"
  printf '\nサーバーと DB のほかに動いていたもの。\n\n'
  echo "| いつ | load average | ほかのコンテナの CPU の合計 | CPU が最大のプロセス | 重い処理 |"
  echo "| --- | --- | --- | --- | --- |"
  cat "$dir/load.txt"
  printf '\n## 比べた値\n\n'
  echo "| 確認 | 期待 | 実際 | 判定 |"
  echo "| --- | --- | --- | --- |"
  cat "$dir/checks.txt"
  printf '\n## 測った値 (ms)\n\n'
  echo "値は \`time_total - time_pretransfer\` (送る直前から、応答を受け取り終わるまで)。接続の時間は入らない。"
  echo "\`idle\` は購入を送っていない間、\`waiting\` は $burst_count 件が決済を待つ間。"
  printf '\n| 測定 | 件数 | 最小 | p50 | p99 | 最大 | 平均 |\n| --- | --- | --- | --- | --- | --- | --- |\n'
  for name in "$@" health-idle health-waiting me-idle me-waiting; do
    if [ -s "$dir/$name.txt" ]; then
      stats "$dir/$name.txt" | awk -v name="$name" '{ printf "| %s | %s | %s | %s | %s | %s | %s |\n", name, $1, $2, $3, $4, $5, $6 }'
    fi
  done
  printf '\n## DB に残るもの\n\n'
  echo "ユーザー $user_id の購入の記録と履歴が、成功した購入 1 回につき 1 行ずつ残る。残高は始める前の値に戻し、冪等性の記録はすべて消す。"
}

# DB で変えたものを戻す。先に冪等性の記録を消すと、処理中の購入は失敗するので、残高を戻したあとに増えない
restore_records() {
  admin POST /admin/reset '{"targets":["idempotency"]}' 204
  admin PUT "/admin/users/$user_id" "{\"wallet\":{\"paid_gems\":$gems_before}}" 200
}

# 片付けの途中で、画面に 1 行出す。出せなくても続ける。サブシェルで出すのは、出せなかった行が
# bash に残り、次に書くファイルに混ざるため
show() {
  (echo "$1" 2> /dev/null) || true
}

restore_all() {
  local status=$?
  # 片付けの途中で止められると、設定と残高が残る。出力を tee に渡していると、Ctrl-C で tee も終わり、
  # 画面に出すだけで SIGPIPE が届くので、これも無視する
  trap '' INT TERM PIPE
  # 止まる前に出せなかった行が bash に残っていると、次に書くファイルや $() に混ざるので、捨てる
  echo -n > /dev/null
  # bash 3.2 は、未定義の変数で止まったときに、終了コードを 0 にして EXIT の trap を動かす
  if [ "$finished" = false ] && [ "$status" -eq 0 ]; then
    status=1
  fi
  if [ -n "$burst_pid" ]; then
    kill "$burst_pid" 2> /dev/null || true
    wait "$burst_pid" 2> /dev/null || true
  fi
  # サブシェルで動かし、失敗しても残りを続けられるようにする
  if [ -n "$gems_before" ]; then
    (restore_records) || {
      show "ユーザー $user_id の残高 (始める前は $gems_before) か、冪等性の記録を戻せない" >&2
      [ "$status" -ne 0 ] || status=1
    }
  fi
  (reset_injection) || {
    show "設定を初期状態に戻せない。just server-up などで、サーバーを起動し直す" >&2
    [ "$status" -ne 0 ] || status=1
  }
  exit "$status"
}

main() {
  local i open verdict busy_when passed=false
  local names=(single)

  if [ "$#" -ne 0 ]; then
    echo "使い方: scripts/verify-payment-timeout.sh" >&2
    exit 1
  fi

  started_at="$(date '+%Y-%m-%d %H:%M:%S %z')"
  run="$(date +%Y%m%d-%H%M%S)"
  dir="tmp/logs/verify-payment-timeout/$run"
  mkdir -p "$dir"
  touch "$dir/checks.txt"
  burst_pid=""
  gems_before=""
  load_address="$(docker compose port server 18080)"
  admin_address="$(docker compose port server 19090)"
  # 直接呼ぶと、作業ツリーと違うソースから作ったサーバーを確かめうるので、動いているものを記録する
  server_image="$(docker inspect --format '{{.Image}}' "$(docker compose ps --quiet server)")"
  server_image_created="$(docker image inspect --format '{{.Created}}' "$server_image")" || server_image_created=不明

  sample_load 始める前
  if [ -n "$busy" ]; then
    echo "ほかの重い処理が動いているので、確かめない:" >&2
    echo "$busy" >&2
    exit 1
  fi
  # 使っている人がいると、その人の設定と冪等性の記録を消し、購入もタイムアウトにする
  fetch_metrics "$dir/start.prom"
  open="$(metric "$dir/start.prom" ghost_node_http_connections)"
  if [ "$open" != 0 ]; then
    echo "負荷用のポートにほかの接続があるので、確かめない: $open 本" >&2
    exit 1
  fi

  finished=false
  trap restore_all EXIT
  # 書かないと、Ctrl-C で止めたときに、終了コードが 0 になることがある
  trap 'exit 130' INT
  trap 'exit 143' TERM
  reset_injection
  gems_before="$(paid_gems)"

  set_payment 0 1
  echo "single: $single_count 件を 1 件ずつ送る"
  send_purchases single "$single_count"
  for ((i = 1; i <= burst_rounds; i++)); do
    sample_load "burst-$i の前"
    echo "burst-$i: $burst_count 件を同時に送る"
    run_burst "burst-$i"
    names+=("burst-$i")
  done
  sample_load "delay の前"
  set_payment 5000 0
  echo "delay: 決済の遅延を 5 秒にして、$delay_count 件を 1 件ずつ送る"
  send_purchases delay "$delay_count"
  set_purchase_latency "$endpoint_delay_ms"
  echo "delay-endpoint: エンドポイントの遅延も足して、$delay_count 件を 1 件ずつ送る"
  send_purchases delay-endpoint "$delay_count"
  set_purchase_latency 0
  names+=(delay delay-endpoint)

  judge_timeouts single "$single_count" "$timeout_ms"
  judge_fault_count single "$single_count"
  for ((i = 1; i <= burst_rounds; i++)); do
    judge_timeouts "burst-$i" "$burst_count" "$timeout_ms"
    judge_fault_count "burst-$i" "$burst_count"
  done
  judge_probe health /v1/health
  judge_probe me /v1/users/me
  judge_timeouts delay "$delay_count" "$timeout_ms"
  judge_fault_count delay "$delay_count"
  judge_timeouts delay-endpoint "$delay_count" "$((timeout_ms + endpoint_delay_ms))"
  judge_fault_count delay-endpoint "$delay_count"
  judge_resend "$run-single-1"
  sample_load 終わり

  # 始める前に見つけたときは確かめないので、ここに残るのは、始めたあとのものだけ
  busy_when="$(awk -F ' [|] ' '/ あり [|]$/ { sub(/^[|] /, "", $1); printf "%s%s", (n++ ? "、" : ""), $1 }' "$dir/load.txt")"
  if [ -s "$dir/failures.txt" ]; then
    verdict=不合格
  elif [ -n "$busy_when" ]; then
    verdict="合格にしない"
  else
    passed=true
    verdict=合格
  fi
  if [ -n "$busy_when" ]; then
    verdict="${verdict}。途中で重い処理があったので、やり直しが要る ($busy_when)"
  fi
  write_timeout_summary "$verdict" "${names[@]}" > "$dir/summary.md"
  finished=true
  cat "$dir/summary.md"
  echo
  echo "記録: $dir"
  if [ "$passed" = false ]; then
    exit 1
  fi
}

# source で読むと、確かめずに関数だけを使える
if [ "${BASH_SOURCE[0]}" = "$0" ]; then
  main "$@"
fi
