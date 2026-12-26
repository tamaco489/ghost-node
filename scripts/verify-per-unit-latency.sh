#!/usr/bin/env bash
# 件数に比例する遅延が、設定した式のとおりに伸びるかを、外から測って確かめる。
# 使い捨ての PostgreSQL とサーバーを、実行ごとに違う名前、ボリューム、
# ポートで動かす。手元のサーバーと DB には触れない。
# 合成の履歴は、管理 API では元に戻せないため。
# curl で 1 件ずつ順に送り、次のことを確かめる。
# 送るのは、履歴 (ページ番号)、プレゼントの一括受け取り (件数)、
# まとめて合成 (回数)。
#   1. 中央値を件数に対して最小二乗法で近似する。
#      傾きが、設定値の -3%〜+20% に入ること
#   2. 履歴は 250 ページ目から、プレゼントは 100 件で、頭打ちになること
#   3. per_unit_ms を 2 倍にすると、傾きも 2 倍の範囲に入ること
#   4. 素材が足りない 422 でも、傾きが成功と同じ範囲に入ること
#   5. 件数ごとに、設定した式の値と同じ長さの固定の遅延を対照にする。
#      中央値の差が ±5ms に入ること。
#      どの応答も式の値より早くないことも見る。
#      対照が注入 0 より長い分が、式の値 + 15ms 以下なことも見る
# どの応答でも、ステータスと、本文の件数などが期待どおりかを確かめる。
# 違えば、時間が合っていても不合格にする。
# 合わない値があっても最後まで確かめ、1 つでもあれば 1 で終わる。
# ほかの重い処理が動いていると、値がずれる。
# 測る前に見つけたら、測らずに 1 で終わる。
# 測り始めたあとに見つけたら、最後まで測るが、合格にせず、1 で終わる。
# どう終わっても、ここで作ったものを消す。
# コンテナ、ネットワーク、ボリューム、イメージがある。
# 記録 (summary.md と生の値) を残す。
# 場所は tmp/logs/verify-per-unit-latency/<日時>/。
# 起動と投入を含めて 30 分ほどかかる。
# Mac で動かす。
# SQL の生成は手元の Go で動き、just db-load と同じ db/generated/ に書く。
# just/verify.just の verify-per-unit-latency から呼ぶ。
# 使い方: scripts/verify-per-unit-latency.sh
set -euo pipefail

# admin、stats、sample_load、show、write_conditions、fail を使う
# shellcheck source=scripts/verify-latency.sh disable=SC1091
source "$(dirname "${BASH_SOURCE[0]}")/verify-latency.sh"

# 1〜1000 番のトークンは期限内。
# 合成で増える履歴が、履歴の読み取りに混ざらないように分ける
readonly history_user=101
readonly present_user=102
readonly synthesis_user=103
# 1 回に鉄鉱石を 10 個とコインを 5000 使う。素材は、枠の上限まで入れておく
readonly recipe_id=1
readonly material_id=3001
readonly material_per_count=10
readonly material_quantity=999
readonly coins_per_count=5000
readonly initial_coins=1000000
# 1 回の一括受け取りで受け取る上限
readonly max_received=100
# 頭打ちにならなければ、比べる 2 点の差は 100ms 以上になる
readonly plateau_limit_ms=20
# コンテナの中では、タイマーを動かすだけでも、最大で約 10ms 遅れる。
# Mac の上のタイマーも同じくらい遅れる。
# OS には、タイマーをまとめる動き (timer coalescing) がある。
# これを避ける指定にすると、0.1ms 未満になる
# コンテナの中の遅れも同じ動きの影響とみられるが、確かめていない。
# 12.5ms を超えて遅れる応答が、まれに出る理由は分かっていない
#
# 既定の設定と対照を、件数ごとに測る回数。
# 偶数にして、先に送る側を半分ずつにし、最後を既定の側にする
# 20 回では、設定どおりでも、中央値の差が次の幅を超える件数が出ることがある。
# 遅れがばらつくため
readonly pair_rounds=100
# この回数ごとに、ほかの重い処理がないかを見る。1 つの測定が何分も続くため
readonly pair_load_interval=25
# 既定の設定と対照の、中央値の差を許す幅。
# 遅れは両方に同じように乗り、差には、ばらつきだけが残る
# 100 回の中央値の差なら、ばらつきは 3ms ほどに収まる見込み。
# 不合格を合格にするために広げない
readonly pair_tolerance_ms=5
# 対照の中央値が、注入 0 の中央値 + 設定した値より長くてよい分。
# 両方に共通の余分な遅れを見つける
# タイマーだけの遅れの最大 (約 10ms) に、余裕の 5ms を足した
readonly shared_delay_limit_ms=15
readonly newline=$'\n'

# 比べた値を記録する。$1: 項目、$2: 期待した値、$3: 実際の値、$4: 合えば true
record() {
  local result=合格
  if [ "$4" != true ]; then
    result=不合格
    fail "$1: 期待 $2、実際 ${3:-なし}"
  fi
  echo "| $1 | $2 | ${3:-なし} | $result |" | tee -a "$dir/checks.txt"
}

check_equal() {
  record "$1" "$2" "$3" "$([ "$2" = "$3" ] && echo true || echo false)"
}

# 項目 $1 の値 $4 が、$2 以上 $3 以下かを確かめる。小数も比べる。$5: 単位
# awk は空の値を 0 とみなすので、数でなければ不合格にする
check_range() {
  record "$1" "$2〜$3$5" "${4:+$4$5}" \
    "$(awk -v low="$2" -v high="$3" -v value="$4" 'BEGIN {
      number = value ~ /^-?[0-9]+([.][0-9]+)?$/
      print (number && value + 0 >= low + 0 && value + 0 <= high + 0 ? "true" : "false")
    }')"
}

# 種類 $1 のエンドポイントを、/admin/latency に書く形で出す
endpoint_of() {
  case "$1" in
    history) echo "GET /v1/users/me/histories" ;;
    present) echo "POST /v1/presents/receive-all" ;;
    synthesis | shortage) echo "POST /v1/synthesis/bulk" ;;
  esac
}

# verify-latency.sh の reset_settings と違い、障害の設定も戻す。
# targets を省くと、DB の記録も消える
reset_injection() {
  admin POST /admin/reset '{"targets":["clock","random","latency","faults"]}' 204
}

# 何も戻さずに、遅延の設定が既定かを確かめる。$1: 測定の名前
check_defaults() {
  local latencies=なし
  admin GET /admin/state '' 200
  if grep --quiet '"latencies":\[\]' "$dir/admin-response.txt"; then
    latencies=既定
  fi
  check_equal "$1: 遅延の設定" 既定 "$latencies"
}

# 既定の設定に戻し、遅延が既定になったかを確かめる。$1: 測定の名前
use_defaults() {
  reset_injection
  check_defaults "$1"
}

# 種類 $1 の遅延を、比例しない分 $2 と、1 件あたり $3 に変える。
# min_ms と max_ms は省けない
put_delay() {
  local endpoint
  endpoint="$(endpoint_of "$1")"
  admin PUT /admin/latency "{\"endpoint\":\"$endpoint\",\"min_ms\":$2,\"max_ms\":$2,\"per_unit_ms\":$3}" 200
}

# 既定の設定に戻してから、種類 $2 の per_unit_ms を $4 に変える。
# $1: 測定の名前、$3: 比例しない分
# 注入を 0 にするとき以外は、比例しない分に、既定と同じ値を書く
use_unit_delay() {
  reset_injection
  put_delay "$2" "$3" "$4"
  echo "$1: $(cat "$dir/admin-response.txt")" >> "$dir/settings.txt"
}

# 種類 $1 を件数 $2 で測る前の状態に、ユーザーを戻す。
# 履歴は、読むだけで変わらない
reset_user() {
  local presents
  case "$1" in
    present)
      presents="$(awk -v count="$2" 'BEGIN {
        for (i = 1; i <= count; i++) {
          printf "%s{\"reward\":{\"type\":\"coins\",\"item_id\":null,\"quantity\":1}}", (i > 1 ? "," : "")
        }
      }')"
      admin PUT "/admin/users/$present_user" "{\"wallet\":{\"coins\":0},\"presents\":[$presents]}" 200
      ;;
    synthesis)
      admin PUT "/admin/users/$synthesis_user" \
        "{\"wallet\":{\"coins\":$initial_coins},\"inventory\":[{\"item_id\":$material_id,\"quantity\":$material_quantity}]}" 200
      ;;
    shortage)
      admin PUT "/admin/users/$synthesis_user" "{\"wallet\":{\"coins\":$initial_coins},\"inventory\":[]}" 200
      ;;
  esac
}

# ユーザー $1 のトークンで、残りの引数を curl に渡して 1 件送る。
# http_status、body と、接続の時間を除いた elapsed (ミリ秒) に入れる。
# トークンは、プロセスの一覧に出ないように、標準入力で渡す
send() {
  local user="$1" result status
  shift
  result="$(printf 'header = "Authorization: Bearer user-%d"\n' "$user" |
    curl --disable --silent --show-error --noproxy '*' --max-time 10 --config - \
      --write-out '\n%{http_code} %{time_pretransfer} %{time_starttransfer}' "$@")" || {
    status=$?
    echo "送信に失敗した (終了コード $status)" >&2
    exit "$status"
  }
  body="${result%"$newline"*}"
  read -r http_status elapsed <<< "$(awk '{ printf "%s %.3f\n", $1, ($3 - $2) * 1000 }' <<< "${result##*"$newline"}")"
}

# 種類 $1 を、件数 $2 で 1 件送る
send_kind() {
  case "$1" in
    history) send "$history_user" "http://$load_address/v1/users/me/histories?page=$2" ;;
    present) send "$present_user" --data '' "http://$load_address/v1/presents/receive-all" ;;
    synthesis | shortage)
      send "$synthesis_user" --data "{\"recipe_id\":$recipe_id,\"count\":$2}" "http://$load_address/v1/synthesis/bulk"
      ;;
  esac
}

# body の、正規表現 $1 の括弧に当たった値を matched に入れる。なければ、なし
match_body() {
  matched=なし
  if [[ "$body" =~ $1 ]]; then
    matched="${BASH_REMATCH[1]}"
  fi
}

# 種類 $1 の、直前の応答の要点を actual に入れる
summarize_response() {
  local success
  actual="$http_status"
  case "$1" in
    history)
      match_body '"page":([0-9]+)'
      actual="$actual page=$matched"
      ;;
    present)
      match_body '"received_count":([0-9]+)'
      actual="$actual received=$matched"
      match_body '"remaining_count":([0-9]+)'
      actual="$actual remaining=$matched"
      match_body '"rewards":\[\{[^]]*"quantity":([0-9]+)'
      actual="$actual rewards=$matched"
      ;;
    synthesis)
      match_body '"success_count":([0-9]+)'
      success="$matched"
      match_body '"failure_count":([0-9]+)'
      if [ "$success" != なし ] && [ "$matched" != なし ]; then
        matched=$((success + matched))
      fi
      actual="$actual total=$matched"
      match_body '"coins":([0-9]+)'
      actual="$actual coins=$matched"
      match_body '"consumed":\[\{[^]]*"quantity":([0-9]+)'
      actual="$actual consumed=$matched"
      ;;
    shortage)
      match_body '"code":"([^"]*)"'
      actual="$actual code=$matched"
      ;;
  esac
}

# 種類 $1 を件数 $2 で送ったときの、応答の要点の期待を expected に入れる
expect_response() {
  local received="$2"
  case "$1" in
    history) expected="200 page=$2" ;;
    present)
      if [ "$received" -gt "$max_received" ]; then
        received="$max_received"
      fi
      expected="200 received=$received remaining=$(($2 - received)) rewards=$received"
      ;;
    synthesis)
      expected="200 total=$2 coins=$((initial_coins - coins_per_count * $2)) consumed=$((material_per_count * $2))"
      ;;
    shortage) expected="422 code=insufficient_materials" ;;
  esac
}

# $1 の名前で残す測定の、値のファイルを空にする。残りの引数: 件数
start_points() {
  local name="$1" point
  shift
  : > "$dir/$name.unexpected.txt"
  for point in "$@"; do
    : > "$dir/$name-$point.txt"
  done
}

# $1 の名前で、種類 $2 を、件数 $4 で 1 回測る。$3: 何回目か
# 値を $1-<件数>.txt に、期待と違う応答を $1.unexpected.txt に足す
measure_once() {
  reset_user "$2" "$4"
  send_kind "$2" "$4"
  echo "$3 $elapsed" >> "$dir/$1-$4.txt"
  summarize_response "$2"
  expect_response "$2" "$4"
  if [ "$actual" != "$expected" ]; then
    echo "$3 回目の件数 $4: 期待 ${expected}、実際 ${actual}、本文 $body" >> "$dir/$1.unexpected.txt"
  fi
}

# $1 の名前で測った値を、残りの引数の件数ごとにまとめる。
# 中央値を $1.medians.txt に残す
finish_points() {
  local name="$1" point summary
  shift
  for point in "$@"; do
    summary="$(stats "$dir/$name-$point.txt")"
    awk -v point="$point" '{ print point, $3 }' <<< "$summary" >> "$dir/$name.medians.txt"
    awk -v name="$name" -v point="$point" \
      '{ printf "| %s | %s | %s | %s | %s | %s | %s |\n", name, point, $1, $2, $3, $4, $5 }' <<< "$summary" >> "$dir/points.txt"
  done
  check_equal "$name: 期待と違う応答の数" 0 "$(awk 'END { print NR }' "$dir/$name.unexpected.txt")"
}

# $1 の名前で、種類 $2 を、残りの引数の件数ごとに $3 回測る
# 件数ごとにまとめず、1 回ずつ順に回す。
# 途中で遅くなっても、1 つの件数だけに偏らせない
measure_points() {
  local name="$1" kind="$2" rounds="$3" round point
  shift 3
  echo "$name: 件数 $* を $rounds 回ずつ測る"
  start_points "$name" "$@"
  for ((round = 1; round <= rounds; round++)); do
    for point in "$@"; do
      measure_once "$name" "$kind" "$round" "$point"
    done
  done
  finish_points "$name" "$@"
  watch_load "$name のあと"
}

# 設定した式の値を出す。比例しない分 $1 + 1 件あたりの遅延 $2 × 件数 $4。
# 件数が $3 を超えると、$3 の値で止まる
formula_ms() {
  echo "$(($1 + $2 * ($4 > $3 ? $3 : $4)))"
}

# 種類 $1 を件数 $3 で、既定の設定と対照で 1 回ずつ測る。
# 対照は、件数に比例しない $4 ミリ秒の遅延
# $2: 何回目か。回ごとに順番を入れ替え、先に送る側を偏らせない。
# 対照の値は、$1-control の名前で残す
# 既定の設定は、毎回 /admin/reset で戻す。
# 値を書くと、既定の値を確かめたことにならない
measure_pair() {
  local side sides=("$1" "$1-control")
  if (($2 % 2 == 0)); then
    sides=("$1-control" "$1")
  fi
  for side in "${sides[@]}"; do
    if [ "$side" = "$1" ]; then
      admin POST /admin/reset '{"targets":["latency"]}' 204
    else
      put_delay "$1" "$4" 0
    fi
    measure_once "$side" "$1" "$2" "$3"
  done
}

# 種類 $1 を、残りの引数の件数ごとに、既定の設定と対照で、1 件ずつ交互に測る
# $2、$3、$4: formula_ms の $1、$2、$3
measure_pairs() {
  local kind="$1" fixed="$2" unit="$3" max="$4" round point value
  shift 4
  # 奇数だと、最後が対照の側になる。
  # すると、終わりの確認で、/admin/reset が効いたかが分からない
  if ((pair_rounds % 2 != 0)); then
    echo "pair_rounds は偶数にする: $pair_rounds" >&2
    exit 1
  fi
  use_defaults "$kind"
  echo "$kind: 件数 $* を、既定の設定と対照で、$pair_rounds 回ずつ交互に測る"
  start_points "$kind" "$@"
  start_points "$kind-control" "$@"
  for ((round = 1; round <= pair_rounds; round++)); do
    for point in "$@"; do
      value="$(formula_ms "$fixed" "$unit" "$max" "$point")"
      measure_pair "$kind" "$round" "$point" "$value"
    done
    # すべての件数を測り終えた、回の間で見る。最後の回のあとは、下でまとめて見る
    if ((round % pair_load_interval == 0 && round < pair_rounds)); then
      watch_load "$kind と対照の $round 回目のあと"
    fi
  done
  # 最後は、対照の設定を /admin/reset で戻してから測った既定の側。
  # 効いていなければ、対照の設定が残っている
  check_defaults "$kind と対照のあと"
  finish_points "$kind" "$@"
  finish_points "$kind-control" "$@"
  watch_load "$kind と対照のあと"
}

# 件数と中央値のファイル $1 の、件数が $2 以下の点を、
# 最小二乗法で直線に近似する。傾きと切片を出す
fit_line() {
  awk -v max="$2" '
    $1 <= max { n++; sx += $1; sy += $2; sxx += $1 * $1; sxy += $1 * $2 }
    END {
      slope = (n * sxy - sx * sy) / (n * sxx - sx * sx)
      printf "%.3f %.3f\n", slope, (sy - slope * sx) / n
    }' "$1"
}

# 件数と中央値のファイル $1 から、件数 $2 の中央値を出す。
# ファイルか値がなければ、何も出さない
median_of() {
  if [ -e "$1" ]; then
    awk -v point="$2" '$1 == point && $2 + 0 > 0 { print $2 }' "$1"
  fi
}

# ファイル $1 の件数 $2 の中央値から、ファイル $3 の件数 $4 の中央値を引く。
# どちらかがなければ、何も出さない
median_difference() {
  local value base
  value="$(median_of "$1" "$2")"
  base="$(median_of "$3" "$4")"
  if [ -n "$value" ] && [ -n "$base" ]; then
    awk -v value="$value" -v base="$base" 'BEGIN { printf "%.3f\n", value - base }'
  fi
}

# $1 の傾きが、1 件あたりの遅延 $2 の -3%〜+20% に入るかを確かめる。
# $3: 近似に使う件数の最大
# 続き: 測った件数。
# $3 以下の件数の中央値が 1 つでもなければ、近似せずに不合格にする
# 上に広いのは、遅延のあとの DB の処理も、件数に比例して長くなるため
judge_slope() {
  local name="$1" unit="$2" max="$3" medians="$dir/$1.medians.txt" item point median slope intercept low high
  shift 3
  item="$name: 件数 $max までの、1 件あたりの傾き"
  read -r low high <<< "$(awk -v unit="$unit" 'BEGIN { printf "%.2f %.2f\n", unit * 0.97, unit * 1.2 }')"
  if [ "$#" -eq 0 ]; then
    record "$item" "${low}〜${high}ms" "測った件数が渡されていない" false
    return
  fi
  for point in "$@"; do
    median="$(median_of "$medians" "$point")"
    if [ "$point" -le "$max" ] && [ -z "$median" ]; then
      record "$item" "${low}〜${high}ms" "件数 $point の中央値がない" false
      return
    fi
  done
  read -r slope intercept <<< "$(fit_line "$medians" "$max")"
  echo "| $name | $max まで | $unit | $slope | $intercept |" >> "$dir/slopes.txt"
  check_range "$item" "$low" "$high" "$slope" ms
}

# $1 の件数 $3 の中央値が、頭打ちになる件数 $2 の中央値と変わらないかを確かめる
judge_plateau() {
  local difference medians="$dir/$1.medians.txt"
  difference="$(median_difference "$medians" "$3" "$medians" "$2")"
  check_range "$1: 件数 $2 と $3 の中央値の差" 0 "$plateau_limit_ms" "${difference#-}" ms
}

# 測定 $1 の件数 $2 の値が、1 件ずつ、すべて $3 ミリ秒以上かを確かめる
# タイマーは期限より前に起きないので、早い応答があれば、待つ時間が足りていない
judge_not_early() {
  local file="$dir/$1-$2.txt" early=""
  if [ -e "$file" ]; then
    early="$(awk -v low="$3" -v rounds="$pair_rounds" '
      $2 !~ /^[0-9]+([.][0-9]+)?$/ { next }
      { n++; if ($2 + 0 < low + 0) early++ }
      END { if (n == rounds) print early + 0; else printf "値が %d 件ある (測ったのは %d 回)\n", n, rounds }' "$file")"
  fi
  check_equal "$1: 件数 $2 の、${3}ms より早い応答の数" 0 "$early"
}

# 種類 $1 の件数 $2 の遅延の長さを、$3 ミリ秒の対照と比べる
judge_pair() {
  local control="$dir/$1-control.medians.txt" difference
  difference="$(median_difference "$dir/$1.medians.txt" "$2" "$control" "$2")"
  check_range "$1: 件数 $2 の中央値と、対照 (${3}ms) の中央値の差" "-$pair_tolerance_ms" "$pair_tolerance_ms" "$difference" ms
  judge_not_early "$1" "$2" "$3"
  judge_not_early "$1-control" "$2" "$3"
  difference="$(median_difference "$control" "$2" "$dir/$1-zero.medians.txt" "$2")"
  check_range "$1-control: 件数 $2 の中央値と、注入 0 の中央値の差 (設定は ${3}ms)" 0 "$(($3 + shared_delay_limit_ms))" "$difference" ms
}

# 種類 $1 の遅延の長さを、残りの引数の件数ごとに確かめる。
# $2、$3、$4: formula_ms の $1、$2、$3
# すべての件数に同じだけ余分な遅延が乗ると、傾きでは分からないので、値を見る
judge_pairs() {
  local name="$1" fixed="$2" unit="$3" max="$4" point value
  shift 4
  if [ "$#" -eq 0 ]; then
    record "$name: 対照と比べる件数" "1 つ以上" "" false
  fi
  for point in "$@"; do
    value="$(formula_ms "$fixed" "$unit" "$max" "$point")"
    judge_pair "$name" "$point" "$value"
  done
}

# 測っている間に、ほかの重い処理があったかを見る。$1: いつ見たか
watch_load() {
  sample_load "$1"
  if [ -n "$busy" ]; then
    echo "ほかの重い処理が動いている ($1):" >&2
    echo "$busy" >&2
    busy_when="${busy_when:+${busy_when}、}$1"
  fi
}

# 投入とビルドの直後は、Docker の後始末で CPU を使うことがある。落ち着くまで待つ
wait_until_quiet() {
  local attempt
  for attempt in 1 2 3 4 5 6 7 8 9 10; do
    sample_load "測る前 ($attempt 回目)"
    if [ -z "$busy" ]; then
      return
    fi
    sleep 10
  done
  echo "重い処理が終わらないので、測らない:" >&2
  echo "$busy" >&2
  exit 1
}

verify_history() {
  local points=(1 50 100 150 200 250 300 400) double_points=(1 50 100)
  measure_pairs history 5 2 250 "${points[@]}"
  judge_slope history 2 250 "${points[@]}"
  # 1 件あたりの遅延が長すぎると、手前で頭打ちになる。
  # すると、250 までの傾きが範囲に収まることがある
  judge_slope history 2 150 "${points[@]}"
  judge_plateau history 250 300
  judge_plateau history 250 400
  use_unit_delay history-zero history 0 0
  measure_points history-zero history 20 "${points[@]}"
  judge_pairs history 5 2 250 "${points[@]}"
  # 比例する分の上限は変わらず、125 ページで頭打ちになるので、その手前までを測る
  use_unit_delay history-double history 5 4
  measure_points history-double history 20 "${double_points[@]}"
  judge_slope history-double 4 100 "${double_points[@]}"
}

verify_present() {
  local points=(1 25 50 75 100 150) double_points=(1 50 100)
  measure_pairs present 0 5 100 "${points[@]}"
  judge_slope present 5 100 "${points[@]}"
  judge_plateau present 100 150
  use_unit_delay present-zero present 0 0
  measure_points present-zero present 20 "${points[@]}"
  judge_pairs present 0 5 100 "${points[@]}"
  use_unit_delay present-double present 0 10
  measure_points present-double present 20 "${double_points[@]}"
  judge_slope present-double 10 100 "${double_points[@]}"
}

# 合成は、成功と失敗で DB の処理の量が違うので、2 倍の測定も回数を増やす
verify_synthesis() {
  local points=(1 5 10 15 20) double_points=(1 10 20) shortage_points=(1 10 20)
  measure_pairs synthesis 0 30 20 "${points[@]}"
  judge_slope synthesis 30 20 "${points[@]}"
  measure_points synthesis-shortage shortage 20 "${shortage_points[@]}"
  judge_slope synthesis-shortage 30 20 "${shortage_points[@]}"
  use_unit_delay synthesis-zero synthesis 0 0
  measure_points synthesis-zero synthesis 20 "${points[@]}"
  judge_pairs synthesis 0 30 20 "${points[@]}"
  use_unit_delay synthesis-double synthesis 0 60
  measure_points synthesis-double synthesis 100 "${double_points[@]}"
  judge_slope synthesis-double 60 20 "${double_points[@]}"
}

# 使い捨ての DB にデータを入れる。裏で動かし、続けて wait で待つ
start_load() {
  # プロセスのグループを分け、Ctrl-C を直接届かせない。
  # SQL を生成する Go が途中で止まると、db/generated/ に一時ファイルが残る。
  # 止めるのは cleanup_project が行う
  set -m
  (
    # 渡し漏れると、手元の DB の表を作り直してしまう。
    # db-load.sh と同じ指定で見える DB が、ここで起動したものかを見る。
    # 違えば、投入しない
    if ! target="$(docker compose ps --quiet db)" || [ -z "$target" ] ||
      ! owner="$(docker inspect --format '{{index .Config.Labels "com.docker.compose.project"}}' "$target")" ||
      [ "$owner" != "$project" ]; then
      echo "投入先が、ここで起動した DB ではない" >&2
      exit 1
    fi
    exec scripts/db-load.sh all
  ) > "$dir/db-load.log" 2>&1 &
  load=$!
  set +m
}

# 使い捨ての DB とサーバーを起動し、データを入れる
start_project() {
  local status server
  echo "使い捨ての DB を起動し、データを入れる (ログ: $dir/db-load.log)"
  scripts/db-up.sh
  start_load
  wait "$load" || {
    status=$?
    tail -n 30 "$dir/db-load.log" >&2
    echo "使い捨ての DB への投入に失敗した。上に just db-load や just db-up の案内があっても、手元の DB 向けなので従わない" >&2
    exit "$status"
  }
  echo "サーバーをビルドして起動する (ログ: $dir/build.log)"
  docker compose build server > "$dir/build.log" 2>&1 || {
    status=$?
    tail -n 30 "$dir/build.log" >&2
    exit "$status"
  }
  docker compose up --detach --no-build --wait --wait-timeout 60 server
  load_address="$(docker compose port server 18080)"
  # verify-latency.sh の関数が使う
  # shellcheck disable=SC2034
  admin_address="$(docker compose port server 19090)"
  server="$(docker compose ps --quiet server)"
  server_image="$(docker inspect --format '{{.Image}}' "$server")"
  server_image_created="$(docker image inspect --format '{{.Created}}' "$server_image")" || server_image_created=不明
}

# まとめを書く。$1: 判定
write_report() {
  printf '# 件数に比例する遅延\n\n## 判定\n\n%s\n' "$1"
  if [ -s "$dir/failures.txt" ]; then
    echo
    sed 's/^/- /' "$dir/failures.txt"
  fi
  printf '\n## 条件\n\n'
  write_conditions
  echo "| DB | 使い捨ての PostgreSQL に、\`scripts/db-load.sh all\` で入れたデータ |"
  echo "| かかった時間 | $SECONDS 秒 |"
  printf '\n名前に double か zero が付く測定では、遅延の設定を次のとおりに変えた。\n\n'
  # shellcheck disable=SC2016 # ` は Markdown のコードブロック
  printf '```text\n%s\n```\n' "$(cat "$dir/settings.txt")"
  printf '\n名前に control が付く測定は対照で、件数ごとに、式の値と同じ長さの、件数に比例しない遅延を設定した。ほかの測定では、既定のまま変えていない。\n'
  printf '\nここで作ったサーバーと DB のほかに動いていたもの。\n\n'
  echo "| いつ | load average | ほかのコンテナの CPU の合計 | CPU が最大のプロセス | 重い処理 |"
  echo "| --- | --- | --- | --- | --- |"
  cat "$dir/load.txt"
  printf '\n## 測った値 (ms)\n\n'
  echo "値は \`time_starttransfer - time_pretransfer\`。中央値は、小さい順の (回数 / 2) 番目。件数は、history ではページ番号、present ではプレゼントの数、synthesis では \`count\`。"
  printf '\n| 測定 | 件数 | 回数 | 最小 | 中央値 | p99 | 最大 |\n| --- | --- | --- | --- | --- | --- | --- |\n'
  cat "$dir/points.txt"
  printf '\n## 中央値を近似した直線 (ms)\n\n'
  echo "切片は判定に使わない。頭打ちを見る件数 (history の 300 と 400、present の 150) は、近似に含めない。"
  printf '\n| 測定 | 近似に使った件数 | 設定した 1 件あたりの遅延 | 傾き | 切片 |\n| --- | --- | --- | --- | --- |\n'
  cat "$dir/slopes.txt"
  printf '\n## 比べた値\n\n'
  echo "対照との差を許す幅は ±${pair_tolerance_ms}ms。対照と注入 0 (名前に zero が付く測定) の差の上限は、設定した値 + ${shared_delay_limit_ms}ms で、タイマーだけの遅れの最大 (約 10ms) と余裕 (5ms) から決めた。"
  echo
  echo "| 確認 | 期待 | 実際 | 判定 |"
  echo "| --- | --- | --- | --- |"
  cat "$dir/checks.txt"
  printf '\n## 確かめていないこと\n\n'
  echo "- 並行に送ったときの遅延"
  echo "- コインが足りない 422 の遅延"
  echo "- 2 倍にしたときの、頭打ちになる件数"
  echo "- 素材が足りない 422 と、2 倍にしたときの、件数ごとの遅延の長さ (傾きだけを確かめた)"
  echo "- 注入を 0 にしても乗る、余分な遅延"
  echo "- 既定の設定と対照の両方に乗る余分な遅れのうち、タイマーの遅れと足して ${shared_delay_limit_ms}ms までのもの"
  echo "- 既定の設定だけに乗る、${pair_tolerance_ms}ms 未満の遅れ (少し超えるものも、ばらつきで見落とす件数がある)"
}

# 判定を出す。上にあるものほど優先する。$1: 終了コード
decide_verdict() {
  if [ "$finished" = false ]; then
    echo "途中で終わった (終了コード $1)。確かめていない項目がある"
    return
  fi
  if [ -s "$dir/failures.txt" ]; then
    echo 不合格
    return
  fi
  if [ -n "$busy_when" ]; then
    echo 合格にしない
    return
  fi
  echo 合格
}

cleanup_project() {
  local status=$? verdict pid report_status down_status=0 removed=true
  # 片付けの途中で止められると、残りが消えない。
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

  # 途中で止めたときは、投入がまだ動いている。
  # SQL を生成する Go には送らず、書き終えさせる
  for pid in $(jobs -pr); do
    pkill -TERM -P "$pid" || true
    kill -TERM "$pid" 2> /dev/null || true
    wait "$pid" || true
  done

  # 値が合わないだけのときと、途中で止めたときは出さない
  # 出力はファイルに向ける。
  # docker は、画面に書けないと、SIGPIPE を無視していても途中で終わる
  # DOC: https://pkg.go.dev/os/signal#hdr-SIGPIPE
  if [ "$finished" = false ] && [ "$status" -ne 0 ] && [ "$status" -ne 130 ] && [ "$status" -ne 143 ]; then
    show "サーバーと DB のログ:" >&2
    docker compose logs --no-color > "$dir/compose.log" 2>&1 || true
    cat "$dir/compose.log" >&2 2> /dev/null || true
  fi

  # 途中で止めても、遅延の設定はサーバーと一緒に消える
  # --rmi local: compose.yaml に名前のないイメージだけを消す。
  # このプロジェクトのサーバーが当たる
  # docker は INT を自分で受ける。
  # ここで無視しても、もう一度 Ctrl-C を押すと途中で終わる。
  # プロセスのグループを分け、届かせない
  set -m
  docker compose down --volumes --rmi local --timeout 0 > "$dir/down.log" 2>&1 < /dev/null &
  set +m
  wait "$!" || down_status=$?
  cat "$dir/down.log" >&2 2> /dev/null || true
  if [ "$down_status" -ne 0 ]; then
    show "片付けに失敗した。$project で始まる名前のコンテナ、ボリューム、イメージが残っているかもしれない" >&2
    removed=false
    [ "$status" -ne 0 ] || status=1
  fi

  verdict="$(decide_verdict "$status")"
  if [ -n "$busy_when" ]; then
    verdict="${verdict}。途中で重い処理があったので、測り直しが要る ($busy_when)"
  fi
  if [ "$removed" = false ]; then
    verdict="$verdict (片付けに失敗した)"
  fi
  # 条件の中で呼ぶと、途中の失敗を見落とす。
  # サブシェルで動かし、終了コードを受け取る
  set +e
  (
    set -e
    write_report "$verdict"
  ) > "$dir/summary.md"
  report_status=$?
  set -e
  if [ "$report_status" -ne 0 ]; then
    show "まとめを最後まで書けない (終了コード $report_status)" >&2
    verdict="$verdict (まとめを最後まで書けていない)"
    [ "$status" -ne 0 ] || status=1
  fi
  show ""
  show "判定: $verdict"
  if [ -s "$dir/failures.txt" ]; then
    cat "$dir/failures.txt" >&2 2> /dev/null || true
  fi
  show "記録: $dir/summary.md"
  exit "$status"
}

# source した verify-latency.sh の main を置き換える
main() {
  if [ "$#" -ne 0 ]; then
    echo "使い方: scripts/verify-per-unit-latency.sh" >&2
    exit 1
  fi

  dir="tmp/logs/verify-per-unit-latency/$(date +%Y%m%d-%H%M%S)"
  mkdir -p "$dir"
  # 1 行も書かないことがあるので、先に作る
  touch "$dir/failures.txt" "$dir/settings.txt" "$dir/load.txt" "$dir/points.txt" "$dir/slopes.txt" "$dir/checks.txt"
  finished=false
  busy_when=""
  # ここから 3 つは、write_conditions が使う
  # shellcheck disable=SC2034
  started_at="$(date '+%Y-%m-%d %H:%M:%S %z')"
  server_image=不明
  # shellcheck disable=SC2034
  server_image_created=不明

  project="ghost-node-units-$(openssl rand -hex 6)"
  # ここから後の docker compose と、scripts/db-*.sh を、
  # すべて使い捨てのプロジェクトに向ける
  export COMPOSE_PROJECT_NAME="$project"
  export COMPOSE_FILE="compose.yaml:$dir/ports.yaml"
  export COMPOSE_PATH_SEPARATOR=:
  # .env を読ませない
  export COMPOSE_ENV_FILES=/dev/null
  # この実行だけで使い捨てる値。プロセスの一覧に出ないように、環境変数で渡す
  POSTGRES_PASSWORD="$(openssl rand -hex 16)"
  export POSTGRES_PASSWORD
  # 手元のサーバーと重ならないように、空いているポートを Docker に選ばせる
  cat > "$dir/ports.yaml" << 'YAML'
services:
  server:
    ports: !override
      - "127.0.0.1::18080"
      - "127.0.0.1::19090"
YAML

  sample_load 始める前
  if [ -n "$busy" ]; then
    echo "ほかの重い処理が動いているので、測らない:" >&2
    echo "$busy" >&2
    exit 1
  fi

  trap cleanup_project EXIT
  # 書かないと、Ctrl-C で止めたときに、終了コードが 0 になることがある
  trap 'exit 130' INT
  trap 'exit 143' TERM

  start_project
  wait_until_quiet
  verify_history
  verify_present
  verify_synthesis

  finished=true
  if [ -s "$dir/failures.txt" ] || [ -n "$busy_when" ]; then
    exit 1
  fi
}

# source で読むと、測らずに関数だけを使える
if [ "${BASH_SOURCE[0]}" = "$0" ]; then
  main "$@"
fi
