#!/usr/bin/env bash
# 購入の API が、決済のタイムアウトを 3 秒で 504 にするかを確かめる。
# 待つ間に、ほかのリクエストが遅くならないかも確かめる。
# 動いているサーバーに、同じネットワークの k6 のコンテナから送る。
# Mac のホストから送ると、Docker の中継を通る。
# サーバーが遅れていなくても、一部の応答が 200ms ほど遅れて届くことがあり、
# 許す幅を超える。
# 送る中身は scripts/verify-payment-timeout.js にある。
# 時間を測らない管理 API、/metrics、残高は、Mac のホストの curl で読み書きする。
#   1. タイムアウトの率を 1 にし、1 件ずつ 20 回と、同時の 100 件を 3 回送る
#   2. 同時に待つ間と、待たない間に、GET /v1/health と GET /v1/users/me を測る。
#      同じ方法で測って比べる
#   3. 決済の遅延を 5 秒にしても、3 秒で 504 になることを確かめる。
#      エンドポイントの遅延が別に足されることも確かめる
#   4. タイムアウトでは残高が増えないことを確かめる。
#      同じキーの再送で、1 回分だけ増えることも確かめる
#   5. 注入したタイムアウトのメトリクスが、送った件数だけ増えることを確かめる。
#      1 と 3 のそれぞれで見る
#   6. 時間を測る間に時計が動いていないことを確かめる。
#      サーバーの測った時間も 3 秒より長いことを確かめる。
#      エンドポイントの遅延を足すときは、3.5 秒と比べる
# 3 分ほどかかる。始める前にほかの重い処理を見つけたら、確かめずに 1 で終わる。
# 負荷用のポートの接続を見つけたときも同じ。
# 始めたあとに重い処理を見つけたら、最後まで確かめるが、合格にせず、1 で終わる。
# 時刻、乱数、遅延、障害の設定は、初期状態に戻す。
# 戻すのは、始める前と、終わったときと、途中で止めたとき。
# DB で変わるのは、ユーザー 191 の購入 1 回分の記録だけ。
# 終わったときと、途中で止めたときに、
#   - 有償の残高は、始める前の値に戻す
#   - 冪等性の記録は、管理 API で消す。ほかのユーザーのものも、すべて消える
#   - 購入の記録と履歴は、戻す API がないので、1 行ずつ残る。
#     just db-load all で消える
# 結果とまとめ (summary.md) は tmp/logs/verify-payment-timeout/<日時>/ に残す。
# Mac で動かす。k6 の出力を読むのに jq が要る。
# 直接呼ぶと、サーバーをビルドし直さず、動いているものを確かめる。
# just/verify.just の verify-payment-timeout から呼ぶ。
# 使い方: scripts/verify-payment-timeout.sh
set -euo pipefail

# admin、fail、fetch_metrics、reset_settings、sample_load、show、stats、
# write_conditions を使う。リポジトリの直下に移る
# shellcheck source=scripts/verify-latency.sh
source "$(dirname "${BASH_SOURCE[0]}")/verify-latency.sh"

# タグとダイジェストは一緒に変える。
# ダイジェストは、複数の CPU をまとめた索引のもの
readonly k6_image=grafana/k6:2.4.0@sha256:d41bb79cd8de5a7ad619b53570e3712633e8bff0937010a5c6c57a4747e7a276

readonly purchase_path=/v1/shop/paid-currency/purchases
# トークンの期限が切れていないユーザー。
# シナリオテストは別の使い捨ての DB で動く。
# tests/scenario/support/users.hpp の範囲と重なってもよい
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
# 測る間の、現在時刻と /proc/uptime の進み方の差の上限 (ms)。
# /proc/uptime は 10ms 刻み。
# 時計が動かなくても、前後の 2 回分の 20ms までは差が出うる
readonly clock_slack_ms=20
# エンドポイントに足す遅延 (ms)。許す幅より大きくし、足されないときと区別する
readonly endpoint_delay_ms=500

# 待つ間に測る件数。エンドポイントごと、1 回の同時の送信ごと
readonly probe_count=100
# 待つ間の値から、待たない間の値を引いた差の上限 (ms)。
# 待つ間はワーカーも接続も使わないので、差は測定のぶれだけになる。
# 待ちに巻き込まれれば、差は数百 ms から 3 秒になる
#   p50: 応答の p50 は 0.1ms ほどで、測定のぶれを含めても、この幅に収まる
#   p99: 1% 未満の外れ値で決まり、p50 よりぶれるので、幅を 10 倍にする
#   最大値: 1 件だけの長い停止を見つける。504 の遅れの許す幅と同じにする
readonly probe_p50_slack_ms=1
readonly probe_p99_slack_ms=10
readonly probe_max_slack_ms=100

readonly timeout_metric='ghost_node_fault_injections_total{target="payment",kind="timeout"}'
readonly accepted_metric=ghost_node_http_connections_accepted_total
# 504 で返した購入の件数。この後ろに、区切りの秒を続ける
readonly purchase_504_bucket="ghost_node_http_request_duration_seconds_bucket{method=\"POST\",endpoint=\"$purchase_path\",status=\"504\",le="
readonly error_metric='ghost_node_fault_injections_total{target="payment",kind="error"}'

# 比べた値を表に足し、合わなければ不合格にする。
# $1: 確認、$2: 期待、$3: 実際、$4: 合えば true
record() {
  local result=合格
  if [ "$4" != true ]; then
    result=不合格
    fail "$1: 期待 ${2}、実際 $3"
  fi
  echo "| $1 | $2 | $3 | $result |" >> "$dir/checks.txt"
}

check_equal() {
  record "$1" "$2" "$3" "$([ "$2" = "$3" ] && echo true || echo false)"
}

# /metrics のファイル $1 から、系列 $2 の値を出す。
# 1 回も数えていない系列は出ないので、0 とみなす
metric() {
  awk -v series="$2" '$1 == series { value = $2 } END { printf "%d\n", value }' "$1"
}

# /metrics の、$1.before.prom から $1.$2.prom までに、系列 $3 が増えた数を出す
increase() {
  echo "$(($(metric "$dir/$1.$2.prom" "$3") - $(metric "$dir/$1.before.prom" "$3")))"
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

# k6 のコンテナを、裏で動かす。PID を tool に入れる。
# 出力は $dir/$1.out と $dir/$1.err に残す
# $1: 測定の名前、$2: 送り方 (serial、burst、probe)、$3: 件数、
# $4: 冪等性のキー (省くと 1 件ごとに変える)
start_tool() {
  # 使った記録を、k6 の開発元に送らせない
  docker run --rm --name "$tool_name-$2" --network "$network" --ulimit nofile=8192:8192 --interactive \
    "$k6_image" run --quiet --no-usage-report --out json=- \
    --env "MODE=$2" --env "COUNT=$3" --env "USER_ID=$user_id" --env "PURCHASE_PATH=$purchase_path" \
    --env "PRODUCT_ID=$product_id" --env "KEY_PREFIX=$run-$1" --env "KEY=${4:-}" - \
    < scripts/verify-payment-timeout.js > "$dir/$1.out" 2> "$dir/$1.err" &
  tool=$!
}

# PID が $2 の k6 が終わるのを待ち、1 件ごとの値を $1.raw.txt に残す。
# 形は「番号かパス ステータス ミリ秒 エラーのコード」
# 送れなかったものは、ステータスが 0 になり、判定で見つかる
wait_tool() {
  local status
  wait "$2" || {
    status=$?
    cat "$dir/$1.err" >&2
    fail "$1 の k6 が失敗した (終了コード $status)"
  }
  jq --raw-output '
    select(.type == "Point" and .metric == "ghost_request") | .data
    | "\(.tags.label) \(.tags.status_code) \(.value) \(.tags.code)"' "$dir/$1.out" > "$dir/$1.raw.txt"
}

# 現在時刻と、起動からの時間を、$1.clock.txt に 1 行足す
# k6 は、時刻合わせで動く時計の差で時間を出す。
# 測る間に時計が動くと、値がずれる。どのコンテナも同じ仮想マシンの時計を読む。
# k6 のコンテナが動いていない間も読めるように、サーバーのコンテナで読む
# DOC: https://man7.org/linux/man-pages/man5/proc_uptime.5.html
read_clock() {
  # shellcheck disable=SC2016 # コンテナの中の bash が展開する
  docker exec "$server" bash -c 'read -r uptime _ < /proc/uptime && echo "${EPOCHREALTIME/,/.} $uptime"' >> "$dir/$1.clock.txt"
}

# 購入を 1 本の接続で 1 件ずつ順に送る。前後の時計と /metrics も取る
# $1: 測定の名前、$2: 件数、$3: 冪等性のキー (省くと 1 件ごとに変える)
send_purchases() {
  fetch_metrics "$dir/$1.before.prom"
  read_clock "$1"
  start_tool "$1" serial "$2" "${3:-}"
  wait_tool "$1" "$tool"
  read_clock "$1"
  # サーバーは応答を書き終えたあとに時間を数えるので、少し待つ
  sleep 0.2
  fetch_metrics "$dir/$1.after.prom"
}

# 負荷用のポートの接続が $1 本以上になるまで待つ。
# k6 の起動を含めて 10 秒ほどでそろわなければ all_open を false にする
wait_for_connections() {
  local deadline=$((SECONDS + 10))
  all_open=true
  while [ "$SECONDS" -lt "$deadline" ]; do
    fetch_metrics "$dir/open.prom"
    if [ "$(metric "$dir/open.prom" ghost_node_http_connections)" -ge "$1" ]; then
      return
    fi
    sleep 0.02
  done
  all_open=false
}

# 待たない間の GET を測る。
# そのあと、$burst_count 件を同時に送り、待つ間の GET を測る。$1: 測定の名前
run_burst() {
  local all_open burst
  fetch_metrics "$dir/$1-idle.before.prom"
  read_clock "$1-idle"
  start_tool "$1-idle" probe "$probe_count"
  wait_tool "$1-idle" "$tool"
  read_clock "$1-idle"
  fetch_metrics "$dir/$1-idle.after.prom"

  fetch_metrics "$dir/$1.before.prom"
  # 待つ間の GET は、この前後の時計の間に入る
  read_clock "$1"
  start_tool "$1" burst "$burst_count"
  burst="$tool"
  wait_for_connections "$burst_count"
  # キーの登録が終わり、全件が決済を待つまで待つ。
  # 504 が 3.1 秒以内なら、登録は 0.1 秒以内に終わっている
  sleep 0.5
  start_tool "$1-waiting" probe "$probe_count"
  wait_tool "$1-waiting" "$tool"
  fetch_metrics "$dir/$1.waiting.prom"
  wait_tool "$1" "$burst"
  read_clock "$1"
  # サーバーは応答を書き終えたあとに時間を数えるので、少し待つ。
  # 閉じた接続が、次の回の接続の数に混ざらないようにもする
  sleep 0.2
  fetch_metrics "$dir/$1.after.prom"

  record "$1 の接続" "$burst_count 本が同時に開く" "$([ "$all_open" = true ] && echo 開いた || echo そろわない)" "$all_open"
  # 1 件でも終わっていれば、待つ間だけを測ったことにならない
  check_equal "$1 の、GET を測り終えたときに終わっていた購入" 0 "$(increase "$1" waiting "$timeout_metric")"
  judge_connections "$1-idle" 1
  judge_clock "$1-idle"
  # 購入の 1 件ごとの接続と、待つ間の GET の 1 本
  judge_connections "$1" "$((burst_count + 1))"
  judge_clock "$1"
}

# $1 の間に開いた接続が $2 本かを確かめる
# k6 は、使い回す接続が応答の前に切れると、つなぎ直して送り直す。
# それを結果に残さない。
# Idempotency-Key の付いた POST も送り直す。
# 送れなかった件を見落とさないように、接続の数で見つける
# DOC: https://pkg.go.dev/net/http#Transport
judge_connections() {
  check_equal "$1 の間に開いた接続の数" "$2" "$(increase "$1" after "$accepted_metric")"
}

# $1 を測る間に、時計が動いていないかを確かめる
judge_clock() {
  local drift result
  read -r drift result <<< "$(awk -v slack="$clock_slack_ms" '
    { now[NR] = $1; uptime[NR] = $2 }
    END {
      drift = ((now[2] - now[1]) - (uptime[2] - uptime[1])) * 1000
      printf "%.1f %s\n", drift, (NR == 2 && drift <= slack && drift >= -slack ? "true" : "false")
    }' "$dir/$1.clock.txt")"
  record "$1 を測る間の、現在時刻と起動からの時間の進み方の差" "±${clock_slack_ms}ms" \
    "${drift}ms$([ "$result" = true ] || echo "。時計が動いたので測れない")" "$result"
}

# $1 の $2 件の 504 を、サーバーが $3 秒以下で返していないかを確かめる。
# $3 は /metrics の区切りにある値にする
# サーバーは時刻合わせで動かない時計 (std::chrono::steady_clock) で測る。
# そのため、時計が動いても見つけられる
judge_server_time() {
  local early total
  early="$(increase "$1" after "${purchase_504_bucket}\"$3\"}")"
  total="$(increase "$1" after "${purchase_504_bucket}\"+Inf\"}")"
  check_equal "$1 の 504 のうち、サーバーの測った時間が $3 秒以下の件数" "$2 件のうち 0 件" "$total 件のうち $early 件"
}

# $1 の $2 件が、すべて 504 (payment_gateway_timeout) かを確かめる。
# 時間が $3〜$3 + $timeout_slack_ms ms かも確かめる
judge_timeouts() {
  local high=$(($3 + timeout_slack_ms)) matched min max outside
  LC_ALL=C sort -n "$dir/$1.raw.txt" | awk '{ printf "%d %.3f\n", $1, $3 }' > "$dir/$1.txt"
  matched="$(awk '$2 == 504 && $4 == "payment_gateway_timeout" { n++ } END { printf "%d", n }' "$dir/$1.raw.txt")"
  check_equal "$1 の 504 (payment_gateway_timeout) の件数" "$2" "$matched"
  if [ ! -s "$dir/$1.txt" ]; then
    record "$1 の時間" "${3}〜${high}ms" 測れない false
    return
  fi
  read -r _ min _ _ max _ <<< "$(stats "$dir/$1.txt")"
  outside="$(awk -v low="$3" -v high="$high" '$2 < low || $2 > high { n++ } END { printf "%d", n }' "$dir/$1.txt")"
  record "$1 の時間" "${3}〜${high}ms" "${min}〜${max}ms (外れたのは $outside 件)" "$([ "$outside" = 0 ] && echo true || echo false)"
}

# $1 の前後の /metrics の差を確かめる。タイムアウトの差は $2 件、失敗の差は 0 件
judge_fault_count() {
  check_equal "$1 のメトリクス (timeout) の増えた数" "$2" "$(increase "$1" after "$timeout_metric")"
  check_equal "$1 のメトリクス (error) の増えた数" 0 "$(increase "$1" after "$error_metric")"
}

# パスが $2 の GET の、待つ間と待たない間の値を比べる。
# $1: ファイルの名前に使う短い名前
judge_probe() {
  local phase count expected=$((probe_count * burst_rounds)) measured=true
  local idle_p50 idle_p99 idle_max waiting_p50 waiting_p99 waiting_max name slack idle waiting
  for phase in idle waiting; do
    awk -v path="$2" '$1 == path && $2 == 200 { printf "%d %.3f\n", ++n, $3 }' \
      "$dir"/burst-*-"$phase".raw.txt > "$dir/$1-$phase.txt"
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
    record "GET $2 の $name の差 (待つ間 − 待たない間)" "${slack}ms 以下" \
      "$(awk -v a="$waiting" -v b="$idle" 'BEGIN { printf "%.3fms", a - b }')" \
      "$(awk -v a="$waiting" -v b="$idle" -v slack="$slack" 'BEGIN { print (a - b <= slack ? "true" : "false") }')"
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
    judge_connections "$name" 1
    jq --raw-output 'select(.type == "Point" and .metric == "ghost_request") | .data.tags.body' \
      "$dir/$name.out" > "$dir/$name.body.json"
    gems="$(paid_gems)"
    check_equal "$name のあとの残高" "$((gems_before + product_gems))" "$gems"
  done
  record "resend-2 の本文" "resend-1 と同じ" \
    "$(cmp -s "$dir/resend-1.body.json" "$dir/resend-2.body.json" && echo 同じ || echo 違う)" \
    "$(cmp -s "$dir/resend-1.body.json" "$dir/resend-2.body.json" && echo true || echo false)"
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
    /^[|] 送る場所 / { print "| 送る場所 | サーバーと同じ Docker のネットワークのコンテナ (測定ごとに 1 つの k6。同時の購入は 1 件ごとに別の接続) |"; next }
    /^[|] curl / { next }
    { print }'
  echo "| 道具 | \`${k6_image%@*}\` |"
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
  echo "値は k6 の \`timings.duration\` で、接続ができて送る直前から、応答を受け取り終わるまで。接続の時間は入らない。"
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

# DB で変えたものを戻す。先に冪等性の記録を消すと、処理中の購入は失敗する。
# そのため、残高を戻したあとに増えない
restore_records() {
  admin POST /admin/reset '{"targets":["idempotency"]}' 204
  admin PUT "/admin/users/$user_id" "{\"wallet\":{\"paid_gems\":$gems_before}}" 200
}

# 片付けの中で、コマンドを動かす。docker は INT を自分で受ける。
# こちらで無視しても、もう一度 Ctrl-C を押すと途中で終わる。
# プロセスのグループを分け、届かせない
run_shielded() {
  local code=0
  set -m
  "$@" < /dev/null &
  set +m
  wait "$!" || code=$?
  return "$code"
}

# k6 のコンテナを消す。なくても失敗にしない。
# 残っていないかは、require_tools_removed で見る
remove_tools() {
  run_shielded docker rm --force "$tool_name-serial" "$tool_name-burst" "$tool_name-probe" > "$dir/remove.log" 2>&1 || true
}

# k6 のコンテナが残っていれば、名前を出して 1 を返す。
# 残っていないことを確かめられないときも同じ
require_tools_removed() {
  local listed=0
  run_shielded docker ps --all --filter "name=^/?$tool_name-" --format '{{.Names}}' > "$dir/left.txt" 2>> "$dir/remove.log" || listed=$?
  if [ "$listed" -ne 0 ] || [ -s "$dir/left.txt" ]; then
    show "k6 のコンテナが残っているかもしれない。docker rm --force $tool_name-{serial,burst,probe} で消す (記録: $dir/remove.log)" >&2
    return 1
  fi
}

restore_all() {
  local status=$? pid deadline
  # 片付けの途中で止められると、設定と残高とコンテナが残る。
  # 出力を tee に渡していると、Ctrl-C で tee も終わる。
  # すると、画面に出すだけで SIGPIPE が届くので、これも無視する
  trap '' INT TERM HUP PIPE
  # 止まる前に出せなかった行が、bash に残っていることがある。
  # 次に書くファイルや $() に混ざるので、捨てる
  echo -n > /dev/null
  # bash 3.2 は、未定義の変数で止まると、
  # 終了コードを 0 にして EXIT の trap を動かす
  if [ "$finished" = false ] && [ "$status" -eq 0 ]; then
    status=1
  fi
  # 道具は SIGTERM では終わらないことがある。
  # docker run を先に止めようとすると待ち続けるので、コンテナを消す
  remove_tools
  # コンテナを作る途中だと、1 回目の削除は空振りする。
  # docker run が終わるまで繰り返す
  deadline=$((SECONDS + 30))
  for pid in $(jobs -pr); do
    while kill -0 "$pid" 2> /dev/null; do
      remove_tools
      if [ "$SECONDS" -ge "$deadline" ]; then
        kill -KILL "$pid" 2> /dev/null || true
      fi
      sleep 0.1
    done
    wait "$pid" 2> /dev/null || true
  done
  remove_tools
  require_tools_removed || {
    [ "$status" -ne 0 ] || status=1
  }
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

# 判定を verdict に、合格なら true を passed に入れる。上にあるものほど優先する
# $1: 途中で重い処理があったとき (なければ空)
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
  local i open name verdict busy_when passed
  local names=(single)

  if [ "$#" -ne 0 ]; then
    echo "使い方: scripts/verify-payment-timeout.sh" >&2
    exit 1
  fi
  # ないと、最初の測定を終えてから止まる
  if ! command -v jq > /dev/null; then
    echo "jq がないので、確かめない。k6 の出力を読むのに使う" >&2
    exit 1
  fi

  started_at="$(date '+%Y-%m-%d %H:%M:%S %z')"
  run="$(date +%Y%m%d-%H%M%S)"
  dir="tmp/logs/verify-payment-timeout/$run"
  mkdir -p "$dir"
  touch "$dir/checks.txt"
  tool_name="ghost-node-payment-timeout-$$"
  gems_before=""
  load_address="$(docker compose port server 18080)"
  admin_address="$(docker compose port server 19090)"
  # 直接呼ぶと、作業ツリーと違うソースから作ったサーバーを確かめうる。
  # 動いているものを記録する
  server="$(docker compose ps --quiet server)"
  server_image="$(docker inspect --format '{{.Image}}' "$server")"
  server_image_created="$(docker image inspect --format '{{.Created}}' "$server_image")" || server_image_created=不明
  network="$(docker inspect --format '{{range $name, $_ := .NetworkSettings.Networks}}{{println $name}}{{end}}' "$server" | head -n 1)"
  # 取得の通信と展開が、測定に重ならないようにする
  docker pull --quiet "$k6_image"

  sample_load 始める前
  if [ -n "$busy" ]; then
    echo "ほかの重い処理が動いているので、確かめない:" >&2
    echo "$busy" >&2
    exit 1
  fi
  # 使っている人がいると、その人の設定と冪等性の記録を消す。
  # 購入もタイムアウトにする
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
  trap 'exit 129' HUP
  trap 'exit 141' PIPE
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
  judge_server_time single "$single_count" 3
  for ((i = 1; i <= burst_rounds; i++)); do
    judge_timeouts "burst-$i" "$burst_count" "$timeout_ms"
    judge_fault_count "burst-$i" "$burst_count"
    judge_server_time "burst-$i" "$burst_count" 3
  done
  # burst の時計と接続は、run_burst の中で確かめている
  for name in single delay delay-endpoint; do
    judge_connections "$name" 1
    judge_clock "$name"
  done
  judge_probe health /v1/health
  judge_probe me /v1/users/me
  judge_timeouts delay "$delay_count" "$timeout_ms"
  judge_fault_count delay "$delay_count"
  judge_server_time delay "$delay_count" 3
  judge_timeouts delay-endpoint "$delay_count" "$((timeout_ms + endpoint_delay_ms))"
  judge_fault_count delay-endpoint "$delay_count"
  judge_server_time delay-endpoint "$delay_count" 3.5
  judge_resend "$run-single-1"
  sample_load 終わり

  # 始める前に見つけたときは確かめないので、ここに残るのは、始めたあとのものだけ
  busy_when="$(awk -F ' [|] ' '/ あり [|]$/ { sub(/^[|] /, "", $1); printf "%s%s", (n++ ? "、" : ""), $1 }' "$dir/load.txt")"
  decide_verdict "$busy_when"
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
