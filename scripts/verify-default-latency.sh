#!/usr/bin/env bash
# 負荷用の 12 の API の既定の遅延が、仕様の範囲に出るかを、外から測って確かめる。
# 使い捨ての PostgreSQL とサーバーを、実行ごとに違う名前、ボリューム、ポートで動かし、手元の
# サーバーと DB には触れない。合成などの履歴は、管理 API では元に戻せないため。
#   1. 測る前に、管理 API で、既定の遅延が仕様の値と同じかを確かめる
#   2. API ごとに、既定、注入 0、対照 (仕様の最大と同じ長さの固定の遅延) を、curl で 1 件ずつ順に
#      送って測る。前の状態は 1 回ごとに作り直す
#   3. 既定の応答に、仕様の最小より早いものも、上限より遅いものもないことを確かめる。上限は
#      judge_upper に書いた式で、同じ実行で測った注入 0 と対照から決める
#   4. 既定が 1 つの値の API では、既定と対照の中央値の差が ±5ms に入ることも確かめる
# 決済とストアの失敗とタイムアウトの率は 0 にする。既定の側では、遅延の設定を変えない。
# どの応答でも、ステータスと本文が期待どおりかを確かめ、違えば、時間が合っていても不合格にする。
# 合わない値があっても最後まで確かめ、1 つでもあれば 1 で終わる。
# ほかの重い処理が動いているか、Mac が眠ると、値がずれる。測る前に重い処理を見つけたら、測らずに
# 1 で終わる。測り始めたあとに見つけたら、最後まで測るが、合格にせず、1 で終わる。
# どう終わっても、ここで作ったコンテナ、ネットワーク、ボリューム、イメージを消す。
# 記録 (summary.md と生の値) は tmp/logs/verify-default-latency/<日時>/ に残す。
# 起動と投入を含めて 12 分ほどかかる見込み。
# Mac で動かす。SQL の生成は手元の Go で動き、just db-load と同じ db/generated/ に書く。
# verify.just の verify-default-latency から呼ぶ。
# 使い方: scripts/verify-default-latency.sh
set -euo pipefail

# admin、stats、sample_load、write_conditions、fail を使う
# shellcheck source=scripts/verify-latency.sh disable=SC1091
source "$(dirname "${BASH_SOURCE[0]}")/verify-latency.sh"

readonly kinds=(
  login_bonus quest_finish synthesis gacha paid_currency receipt
  my_rank room_create limited_purchase guild_join guild_donation room_join
)
# 1〜1000 番のトークンは期限内。214 番は、投入したデータでイベント 1 のスコアがある
readonly measured_user=214
# 参加するルームを作る人
readonly room_owner=215
# 既定が範囲の API を、既定、注入 0、対照で測る回数。どちらの回数も偶数にして、先に送る側を半分ずつに
# し、最後を既定の側にする
readonly range_rounds=40
# 既定が 1 つの値の API を測る回数。中央値の差を見るので、多くする。20 回では、設定どおりでも、
# タイマーの遅れのばらつきで、差が次の幅を超えることがある
readonly fixed_rounds=100
# 既定と対照の、中央値の差を許す幅。遅れは両方に同じように乗り、差には、ばらつきだけが残る
readonly pair_tolerance_ms=5
# タイマーの遅れと、注入 0 のばらつきとして認める最大。コンテナの中では、タイマーを動かすだけでも、
# 最大で約 10ms 遅れるので、余裕の 5ms を足した。測った値がこれより大きくても、上限は広げない
readonly max_lateness_ms=15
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

# API $1 の、仕様の最小と最大、遅延を決める呼び出し先 (なければ -)、/admin/latency に書く形を、
# min_ms、max_ms、target、api に入れる。測る回数は rounds に入れる
load_spec() {
  local spec
  case "$1" in
    login_bonus) spec="80 80 - POST /v1/login-bonus" ;;
    quest_finish) spec="10 30 - POST /v1/quests/{quest_id}/finish" ;;
    synthesis) spec="50 150 - POST /v1/synthesis" ;;
    gacha) spec="30 100 - POST /v1/gacha/{gacha_id}/draws" ;;
    paid_currency) spec="200 800 payment POST /v1/shop/paid-currency/purchases" ;;
    receipt) spec="300 1500 store POST /v1/shop/receipts/verify" ;;
    my_rank) spec="20 50 - GET /v1/rankings/{event_id}/me" ;;
    room_create) spec="100 500 room_allocator POST /v1/rooms" ;;
    limited_purchase) spec="20 20 - POST /v1/limited-items/{limited_item_id}/purchases" ;;
    guild_join) spec="10 10 - POST /v1/guilds/{guild_id}/join" ;;
    guild_donation) spec="5 5 - POST /v1/guilds/{guild_id}/donations" ;;
    room_join) spec="5 5 - POST /v1/rooms/{room_id}/join" ;;
    *)
      echo "知らない API: $1" >&2
      exit 1
      ;;
  esac
  read -r min_ms max_ms target api <<< "$spec"
  rounds="$range_rounds"
  if [ "$min_ms" -eq "$max_ms" ]; then
    rounds="$fixed_rounds"
  fi
}

# API $1 の遅延を既定に戻す。呼び出し先の失敗とタイムアウトの率だけを 0 にし、遅延は書かない。
# 遅延を書くと、既定の値を測ったことにならない
use_default() {
  load_spec "$1"
  case "$target" in
    -) admin POST /admin/reset '{"targets":["latency"]}' 204 ;;
    payment)
      admin POST /admin/reset '{"targets":["faults"]}' 204
      admin PUT /admin/faults '{"target":"payment","error_rate":0,"timeout_rate":0}' 200
      ;;
    # timeout_rate は、payment のほかには書けない
    *)
      admin POST /admin/reset '{"targets":["faults"]}' 204
      admin PUT /admin/faults "{\"target\":\"$target\",\"error_rate\":0}" 200
      ;;
  esac
}

# API $1 の遅延を、$2〜$3 ミリ秒に変える
put_delay() {
  load_spec "$1"
  if [ "$target" = - ]; then
    admin PUT /admin/latency "{\"endpoint\":\"$api\",\"min_ms\":$2,\"max_ms\":$3}" 200
  else
    admin PUT /admin/faults "{\"target\":\"$target\",\"latency_ms\":{\"min\":$2,\"max\":$3}}" 200
  fi
}

# /admin/state の応答から、呼び出し先 $1 の設定を target_state に入れる。JSON の項目は名前の順に並ぶ
read_target() {
  local number='([0-9.e+-]+)' pattern
  pattern="\{\"error_rate\":$number,\"fail_next\":$number,\"latency_ms\":\{\"max\":$number,\"min\":$number\},\"target\":\"$1\",\"timeout_rate\":$number\}"
  target_state=読めない
  if [[ "$(cat "$dir/admin-response.txt")" =~ $pattern ]]; then
    target_state="${BASH_REMATCH[4]}〜${BASH_REMATCH[3]}ms"
    target_state="$target_state 失敗 $(awk -v rate="${BASH_REMATCH[1]}" 'BEGIN { print rate + 0 }')"
    target_state="$target_state タイムアウト $(awk -v rate="${BASH_REMATCH[5]}" 'BEGIN { print rate + 0 }')"
    target_state="$target_state 残り ${BASH_REMATCH[2]}"
  fi
}

# API $1 の設定が、測るときの既定の側と同じかを、変えずに確かめる。$2: いつ見たか
check_default_side() {
  local latencies=変えたものがある
  load_spec "$1"
  admin GET /admin/state '' 200
  if grep --quiet '"latencies":\[\]' "$dir/admin-response.txt"; then
    latencies=既定
  fi
  check_equal "$1: $2の、エンドポイントの遅延の設定" 既定 "$latencies"
  if [ "$target" != - ]; then
    read_target "$target"
    check_equal "$1: $2の、$target の設定" "${min_ms}〜${max_ms}ms 失敗 0 タイムアウト 0 残り 0" "$target_state"
  fi
}

# /v1 のエンドポイント $2 の既定の遅延が、$3〜$4 ミリ秒かを確かめる。$1: API の名前
# 管理 API は、既定の値を直接は返さない。/admin/state の latencies には、既定と違う設定だけが入るので、
# 仕様の値を書いても入らなければ、既定は仕様の値と同じ。1ms 変えれば入ることも見て、この確かめ方が
# 効いていることを確かめる
check_endpoint_default() {
  local same=違う changed=入らない
  admin PUT /admin/latency "{\"endpoint\":\"$2\",\"min_ms\":$3,\"max_ms\":$4}" 200
  admin GET /admin/state '' 200
  if grep --quiet '"latencies":\[\]' "$dir/admin-response.txt"; then
    same=同じ
  fi
  check_equal "$1: $2 の既定の遅延と、仕様の値 ($3〜${4}ms)" 同じ "$same"
  admin PUT /admin/latency "{\"endpoint\":\"$2\",\"min_ms\":$3,\"max_ms\":$(($4 + 1))}" 200
  admin GET /admin/state '' 200
  if grep --quiet --fixed-strings "\"endpoint\":\"$2\"" "$dir/admin-response.txt"; then
    changed=入る
  fi
  check_equal "$1: 仕様の値から 1ms 変えたときの、/admin/state の latencies" 入る "$changed"
  admin POST /admin/reset '{"targets":["latency"]}' 204
}

# 測る前に、すべての API の既定の遅延を、仕様の値と比べる
check_specs() {
  local kind
  for kind in "${kinds[@]}"; do
    load_spec "$kind"
    if [ "$target" = - ]; then
      check_endpoint_default "$kind" "$api" "$min_ms" "$max_ms"
    else
      # 呼び出し先の遅延に、エンドポイントの遅延が足される
      check_endpoint_default "$kind" "$api" 0 0
      admin GET /admin/state '' 200
      read_target "$target"
      check_equal "$kind: $target の既定の遅延" "${min_ms}〜${max_ms}ms" "${target_state%% *}"
    fi
  done
}

# 項目 $1 に書いたもの (JSON の配列の中身) を、初期状態に戻す
reset_records() {
  admin POST /admin/reset "{\"targets\":[$1]}" 204
}

put_user() {
  admin PUT "/admin/users/$measured_user" "$1" 200
}

# ユーザー $1 のトークンで、残りの引数を curl に渡して 1 件送る。http_status、body と、接続の時間を
# 除いた elapsed (ミリ秒) に入れる。トークンは、プロセスの一覧に出ないように、標準入力で渡す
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

# 前の状態を作る呼び出しの応答が、ステータス $1 かを確かめる
require_status() {
  if [ "$http_status" != "$1" ]; then
    echo "前の状態を作れない: $http_status $body" >&2
    exit 1
  fi
}

# API $1 を測る前の状態を作る。どの側でも、1 回ごとに同じ状態から始める
# 管理 API では作れない、ギルドのメンバーとルームだけは、負荷用の API で作る
prepare() {
  case "$1" in
    # 受け取ったことがない状態に戻す。プレゼントは、溜まらないように消す
    login_bonus) put_user '{"last_login_bonus_date":null,"presents":[]}' ;;
    quest_finish)
      put_user '{"quest_in_progress":{"quest_id":10,"started_at":"2026-01-01T00:00:00Z"},"inventory":[]}'
      ;;
    # レシピ 1 は、1 回に鉄鉱石を 10 個とコインを 5000 使う
    synthesis)
      put_user '{"wallet":{"coins":5000},"inventory":[{"item_id":3001,"quantity":10}]}'
      ;;
    gacha) put_user '{"wallet":{"paid_gems":0,"free_gems":300},"inventory":[]}' ;;
    # 同じ Idempotency-Key を使うので、前の回の記録を消す
    paid_currency)
      reset_records '"idempotency"'
      put_user '{"wallet":{"paid_gems":0}}'
      ;;
    # 同じレシートを使うので、使用済みの記録を消す
    receipt)
      reset_records '"receipts"'
      put_user '{"wallet":{"paid_gems":0}}'
      ;;
    # 順位は、読むだけで変わらない
    my_rank) ;;
    room_create) reset_records '"rooms"' ;;
    limited_purchase)
      put_user '{"wallet":{"paid_gems":3000},"inventory":[],"limited_items":[{"limited_item_id":1,"status":"reserved"}]}'
      ;;
    guild_join) reset_records '"guilds"' ;;
    guild_donation)
      reset_records '"guilds"'
      put_user '{"wallet":{"coins":1000}}'
      send "$measured_user" --data '' "http://$load_address/v1/guilds/1/join"
      require_status 200
      ;;
    room_join)
      reset_records '"rooms"'
      send "$room_owner" --data '{"capacity":4}' "http://$load_address/v1/rooms"
      require_status 201
      match_body '"id":([0-9]+)'
      room_id="$matched"
      ;;
  esac
}

# API $1 に 1 件送る
send_kind() {
  local base="http://$load_address/v1"
  case "$1" in
    login_bonus) send "$measured_user" --data '' "$base/login-bonus" ;;
    quest_finish) send "$measured_user" --data '' "$base/quests/10/finish" ;;
    synthesis) send "$measured_user" --data '{"recipe_id":1}' "$base/synthesis" ;;
    gacha) send "$measured_user" --data '{"count":1}' "$base/gacha/1/draws" ;;
    paid_currency)
      send "$measured_user" --header 'Idempotency-Key: default-latency' --data '{"product_id":"gems_120"}' \
        "$base/shop/paid-currency/purchases"
      ;;
    receipt)
      send "$measured_user" --data '{"store":"apple","receipt":"gems_120:default-latency"}' "$base/shop/receipts/verify"
      ;;
    my_rank) send "$measured_user" "$base/rankings/1/me" ;;
    room_create) send "$measured_user" --data '{"capacity":4}' "$base/rooms" ;;
    limited_purchase) send "$measured_user" --data '' "$base/limited-items/1/purchases" ;;
    guild_join) send "$measured_user" --data '' "$base/guilds/1/join" ;;
    guild_donation) send "$measured_user" --data '{"coins":100}' "$base/guilds/1/donations" ;;
    room_join) send "$measured_user" --data '' "$base/rooms/$room_id/join" ;;
  esac
}

# body の、正規表現 $1 の括弧に当たった値を matched に入れる。なければ、なし
match_body() {
  matched=なし
  if [[ "$body" =~ $1 ]]; then
    matched="${BASH_REMATCH[1]}"
  fi
}

# 応答の要点に、名前 $1 で、正規表現 $2 に当たった値を足す
add_field() {
  match_body "$2"
  actual="$actual $1=$matched"
}

# API $1 の、直前の応答の要点を actual に、期待を expected に入れる
summarize_response() {
  actual="$http_status"
  case "$1" in
    login_bonus)
      add_field received '"received":(true|false)'
      add_field days '"consecutive_days":([0-9]+)'
      expected="200 received=true days=1"
      ;;
    quest_finish)
      add_field quest '"quest_id":([0-9]+)'
      expected="200 quest=10"
      ;;
    synthesis)
      add_field coins '"coins":([0-9]+)'
      add_field consumed '"consumed":\[\{[^]]*"quantity":([0-9]+)'
      expected="200 coins=0 consumed=10"
      ;;
    gacha)
      add_field gacha '"gacha_id":([0-9]+)'
      add_field free_gems '"free_gems":([0-9]+)'
      expected="200 gacha=1 free_gems=0"
      ;;
    paid_currency | receipt)
      add_field granted '"granted_paid_gems":([0-9]+)'
      add_field paid_gems '"paid_gems":([0-9]+)'
      expected="200 granted=120 paid_gems=120"
      ;;
    # 順位が null なら、自分より上の人を数えていない
    my_rank)
      add_field event '"event_id":([0-9]+)'
      match_body '"rank":([0-9]+)'
      actual="$actual rank=$([ "$matched" = なし ] && echo なし || echo あり)"
      expected="200 event=1 rank=あり"
      ;;
    room_create)
      add_field owner '"owner_user_id":([0-9]+)'
      add_field member '"user_id":([0-9]+)'
      expected="201 owner=$measured_user member=$measured_user"
      ;;
    limited_purchase)
      add_field limited_item '"limited_item_id":([0-9]+)'
      add_field paid_gems '"paid_gems":([0-9]+)'
      expected="200 limited_item=1 paid_gems=0"
      ;;
    guild_join)
      add_field guild '"guild_id":([0-9]+)'
      add_field members '"member_count":([0-9]+)'
      expected="200 guild=1 members=1"
      ;;
    guild_donation)
      add_field donated '"donated_coins":([0-9]+)'
      add_field coins '"coins":([0-9]+)'
      expected="200 donated=100 coins=900"
      ;;
    room_join)
      add_field room '"id":([0-9]+)'
      add_field member "\"user_id\":($measured_user)[,}]"
      expected="200 room=$room_id member=$measured_user"
      ;;
  esac
}

# API $1 を、側 $2 (default、zero、control) で 1 回測る。$3: 何回目か
# 値を $1-$2.txt に、期待と違う応答を $1.unexpected.txt に足す
measure_once() {
  load_spec "$1"
  case "$2" in
    default) use_default "$1" ;;
    zero) put_delay "$1" 0 0 ;;
    control) put_delay "$1" "$max_ms" "$max_ms" ;;
  esac
  prepare "$1"
  send_kind "$1"
  echo "$3 $elapsed" >> "$dir/$1-$2.txt"
  summarize_response "$1"
  if [ "$actual" != "$expected" ]; then
    echo "$2 の $3 回目: 期待 ${expected}、実際 ${actual}、本文 $body" >> "$dir/$1.unexpected.txt"
  fi
}

# API $1 を、既定、注入 0、対照で、1 件ずつ順に測る
# まとめて測らず、交互に送る。途中で遅くなっても、1 つの側だけに偏らせない
measure_kind() {
  local kind="$1" round side sides
  load_spec "$kind"
  # 奇数だと、最後が対照の側になり、終わりの確認で、既定に戻せていたかが分からない
  if ((rounds % 2 != 0)); then
    echo "測る回数は偶数にする: $rounds" >&2
    exit 1
  fi
  echo "$kind: $api を、既定、注入 0、対照 (${max_ms}ms) で、$rounds 回ずつ順に測る"
  : > "$dir/$kind.unexpected.txt"
  for side in default zero control; do
    : > "$dir/$kind-$side.txt"
  done
  # 呼び出し先の失敗の率を、注入 0 と対照でも 0 にしておく
  use_default "$kind"
  check_default_side "$kind" 測る前
  for ((round = 1; round <= rounds; round++)); do
    sides=(default zero control)
    if ((round % 2 == 0)); then
      sides=(control zero default)
    fi
    for side in "${sides[@]}"; do
      measure_once "$kind" "$side" "$round"
    done
  done
  # 最後は、対照と注入 0 のあとで既定に戻した側。戻せていなければ、変えた設定が残っている
  check_default_side "$kind" 測ったあと
  # ほかの API を測るときに、変えた設定を残さない
  admin POST /admin/reset '{"targets":["latency","faults"]}' 204
  watch_load "$kind のあと"
}

# API $1 の側 $2 の統計を、次の変数に入れる: count、low、median、p99、high
read_stats() {
  read -r count low median p99 high _ <<< "$(stats "$dir/$1-$2.txt")"
}

# 対照で測ったタイマーの遅れを timer_ms に、頭打ちにする前の値を raw_timer_ms に入れる
# 1 つの対照の遅れは、対照の最大 − 設定した長さ − 注入 0 の中央値。その最大を、すべての API で使う
# API ごとに決めないのは、既定と対照の回数が同じだと、設定どおりでも、半分の確率で、既定の最大が
# 対照の最大を少し超えるため。短い遅延では遅れも小さく、上限が甘くなる分は、中央値の差で見る
measure_timer() {
  local kind side_high lateness
  raw_timer_ms=0
  for kind in "${kinds[@]}"; do
    load_spec "$kind"
    read_stats "$kind" control
    side_high="$high"
    read_stats "$kind" zero
    lateness="$(awk -v high="$side_high" -v set="$max_ms" -v base="$median" 'BEGIN { printf "%.3f", high - set - base }')"
    echo "| $kind | $max_ms | $side_high | $median | $lateness |" >> "$dir/lateness.txt"
    raw_timer_ms="$(awk -v a="$raw_timer_ms" -v b="$lateness" 'BEGIN { print (b + 0 > a + 0 ? b : a) }')"
  done
  timer_ms="$(awk -v raw="$raw_timer_ms" -v limit="$max_lateness_ms" 'BEGIN { print (raw + 0 > limit + 0 ? limit : raw) }')"
}

# API $1 の側 $2 の値のうち、$3 が early なら $4 ミリ秒より早いもの、late なら遅いものを出す。なければ、なし
# 多いときは、先頭の 5 件だけを出す。すべては $1-$2.txt にある
list_outside() {
  awk -v side="$3" -v limit="$4" '
    (side == "early" && $2 + 0 < limit + 0) || (side == "late" && $2 + 0 > limit + 0) {
      if (++n <= 5) printf "%s%d 回目 %sms", (n > 1 ? "、" : ""), $1, $2
    }
    END { if (n == 0) print "なし"; else if (n > 5) printf "、ほか %d 件\n", n - 5; else print "" }' "$dir/$1-$2.txt"
}

# API $1 の側 $2 の値が、1 件ずつ、すべて $3 ミリ秒以上かを確かめる
# タイマーは期限より前に起きないので、早い応答があれば、待つ時間が足りていない
judge_not_early() {
  local early
  early="$(list_outside "$1" "$2" early "$3")"
  check_equal "$1: $2 の、${3}ms より早い応答" なし "$early"
}

# API $1 の既定の値が、1 件ずつ、すべて上限以下かを確かめる
#   上限 = 仕様の最大 + 注入 0 の最大 + タイマーの遅れ (measure_timer)
# 応答の時間は、選ばれた遅延、処理の時間、タイマーの遅れの和で、それぞれの最大を足せば上限になる。
# どれも同じ実行で測るので、環境が違っても、決まった幅で甘くなることがない
judge_upper() {
  local upper late
  load_spec "$1"
  read_stats "$1" zero
  # 注入 0 に外れ値があると、上限が広がり、遅れを見落とす
  check_range "$1: zero の最大と中央値の差" 0 "$max_lateness_ms" \
    "$(awk -v high="$high" -v median="$median" 'BEGIN { printf "%.3f", high - median }')" ms
  upper="$(awk -v set="$max_ms" -v base="$high" -v timer="$timer_ms" 'BEGIN { printf "%.3f", set + base + timer }')"
  late="$(list_outside "$1" default late "$upper")"
  check_equal "$1: default の、上限 ${upper}ms より遅い応答" なし "$late"
  read_stats "$1" default
  echo "| $1 | ${min_ms}〜$max_ms | ${low}〜$high | $upper |" >> "$dir/ranges.txt"
}

# API $1 の対照と注入 0 の中央値の差から、両方の側に共通の余分な遅れを見つける。既定が 1 つの値なら、
# 既定と対照の中央値も比べ、既定の側だけに乗る遅れを見つける
judge_medians() {
  local default_median control_median
  load_spec "$1"
  read_stats "$1" default
  default_median="$median"
  read_stats "$1" control
  control_median="$median"
  read_stats "$1" zero
  check_range "$1: control と zero の中央値の差 (設定は ${max_ms}ms)" 0 "$((max_ms + max_lateness_ms))" \
    "$(awk -v a="$control_median" -v b="$median" 'BEGIN { printf "%.3f", a - b }')" ms
  if [ "$min_ms" -eq "$max_ms" ]; then
    check_range "$1: default と control の中央値の差" "-$pair_tolerance_ms" "$pair_tolerance_ms" \
      "$(awk -v a="$default_median" -v b="$control_median" 'BEGIN { printf "%.3f", a - b }')" ms
  fi
}

# すべての API を判定する。タイマーの遅れをすべての対照から決めるので、測り終えてから呼ぶ
judge_all() {
  local kind side
  measure_timer
  for kind in "${kinds[@]}"; do
    load_spec "$kind"
    for side in default zero control; do
      read_stats "$kind" "$side"
      check_equal "$kind: $side の件数" "$rounds" "$count"
      echo "| $kind | $side | $count | $low | $median | $p99 | $high |" >> "$dir/points.txt"
    done
    check_equal "$kind: 期待と違う応答の数" 0 "$(awk 'END { print NR }' "$dir/$kind.unexpected.txt")"
    judge_not_early "$kind" default "$min_ms"
    judge_not_early "$kind" control "$max_ms"
    judge_upper "$kind"
    judge_medians "$kind"
  done
}

# 測っている間に、ほかの重い処理があったか、Mac が眠ったかを見る。$1: いつ見たか
watch_load() {
  local slept
  sample_load "$1"
  if [ -n "$busy" ]; then
    echo "ほかの重い処理が動いている ($1):" >&2
    echo "$busy" >&2
    busy_when="${busy_when:+${busy_when}、}$1"
  fi
  slept="$(sysctl -n kern.sleeptime)"
  if [ "$slept" != "$last_sleep" ]; then
    echo "Mac が眠った ($1)" >&2
    busy_when="${busy_when:+${busy_when}、}$1 (Mac が眠った)"
    last_sleep="$slept"
  fi
}

# 投入とビルドの直後は、Docker の後始末で CPU を使うことがあるので、落ち着くまで待つ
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

# 使い捨ての DB にデータを入れる。裏で動かし、続けて wait で待つ
start_load() {
  # プロセスのグループを分け、Ctrl-C を直接届かせない。SQL を生成する Go が途中で止まると、
  # db/generated/ に一時ファイルが残る。止めるのは cleanup_project が行う
  set -m
  (
    # 渡し漏れると、手元の DB の表を作り直してしまう。db-load.sh と同じ指定で見える DB が、
    # ここで起動したものでなければ、投入しない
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
  printf '# 既定の遅延\n\n## 判定\n\n%s\n' "$1"
  if [ -s "$dir/failures.txt" ]; then
    echo
    sed 's/^/- /' "$dir/failures.txt"
  fi
  printf '\n## 条件\n\n'
  write_conditions
  echo "| DB | 使い捨ての PostgreSQL に、\`scripts/db-load.sh all\` で入れたデータ |"
  echo "| 乱数のシード | 初期値 (42)。同じ順に送れば、選ばれる遅延も同じになる |"
  echo "| 失敗とタイムアウトの率 | 0 |"
  echo "| かかった時間 | $SECONDS 秒 |"
  printf '\nここで作ったサーバーと DB のほかに動いていたもの。\n\n'
  echo "| いつ | load average | ほかのコンテナの CPU の合計 | CPU が最大のプロセス | 重い処理 |"
  echo "| --- | --- | --- | --- | --- |"
  cat "$dir/load.txt"
  printf '\n## 既定の遅延の範囲 (ms)\n\n'
  echo "上限は、仕様の最大 + 注入 0 の最大 + タイマーの遅れ (${timer_ms}ms)。"
  printf '\n| API | 仕様 | 測った最小〜最大 | 上限 |\n| --- | --- | --- | --- |\n'
  cat "$dir/ranges.txt"
  printf '\n## 対照で測ったタイマーの遅れ (ms)\n\n'
  echo "遅れは、対照の最大 − 設定した長さ − 注入 0 の中央値。いちばん大きい ${raw_timer_ms}ms を、${max_lateness_ms}ms で頭打ちにして使う。"
  printf '\n| API | 設定した長さ | 対照の最大 | 注入 0 の中央値 | 遅れ |\n| --- | --- | --- | --- | --- |\n'
  cat "$dir/lateness.txt"
  printf '\n## 測った値 (ms)\n\n'
  echo "値は \`time_starttransfer - time_pretransfer\`。default は既定のまま、zero は注入 0、control は仕様の最大と同じ長さの固定の遅延。"
  printf '\n| API | 側 | 回数 | 最小 | 中央値 | p99 | 最大 |\n| --- | --- | --- | --- | --- | --- | --- |\n'
  cat "$dir/points.txt"
  printf '\n## 比べた値\n\n'
  echo "| 確認 | 期待 | 実際 | 判定 |"
  echo "| --- | --- | --- | --- |"
  cat "$dir/checks.txt"
  printf '\n## 確かめていないこと\n\n'
  echo "- 並行に送ったときの遅延"
  echo "- 範囲の中の分布と、範囲の端の値が選ばれること"
  echo "- 失敗の応答の遅延"
  echo "- 既定が範囲の API で、既定の側だけに乗る余分な遅れのうち、上限を超えないもの"
  echo "- 既定が 1 つの値の API で、既定の側だけに乗る、${pair_tolerance_ms}ms 未満の遅れ"
  echo "- 注入を 0 にしても乗る、余分な遅延"
}

# 片付けの途中で、画面に 1 行出す。出せなくても続ける。サブシェルで出すのは、出せなかった行が
# bash に残り、次に書くファイルに混ざるため
show() {
  (echo "$1" 2> /dev/null) || true
}

cleanup_project() {
  local status=$? verdict pid report_status down_status=0 removed=true
  # 片付けの途中で止められると、残りが消えない。出力を tee に渡していると、Ctrl-C で tee も終わり、
  # 画面に出すだけで SIGPIPE が届くので、これも無視する
  trap '' INT TERM PIPE
  # 止まる前に出せなかった行が bash に残っていると、次に書くファイルや $() に混ざるので、捨てる
  echo -n > /dev/null
  # bash 3.2 は、未定義の変数で止まったときに、終了コードを 0 にして EXIT の trap を動かす
  if [ "$finished" = false ] && [ "$status" -eq 0 ]; then
    status=1
  fi

  # 途中で止めたときは、投入がまだ動いている。SQL を生成する Go には送らず、書き終えさせる
  for pid in $(jobs -pr); do
    pkill -TERM -P "$pid" || true
    kill -TERM "$pid" 2> /dev/null || true
    wait "$pid" || true
  done

  # 値が合わないだけのときと、途中で止めたときは出さない
  # 出力はファイルに向ける。docker は、画面に書けないと、SIGPIPE を無視していても途中で終わる
  # DOC: https://pkg.go.dev/os/signal#hdr-SIGPIPE
  if [ "$finished" = false ] && [ "$status" -ne 0 ] && [ "$status" -ne 130 ] && [ "$status" -ne 143 ]; then
    show "サーバーと DB のログ:" >&2
    docker compose logs --no-color > "$dir/compose.log" 2>&1 || true
    cat "$dir/compose.log" >&2 2> /dev/null || true
  fi

  # 途中で止めても、遅延の設定はサーバーと一緒に消える
  # --rmi local: compose.yaml に名前のないイメージ (このプロジェクトのサーバー) だけを消す
  # docker は INT を自分で受けるので、ここで無視しても、もう一度 Ctrl-C を押すと途中で終わる。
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

  if [ "$finished" = false ]; then
    verdict="途中で終わった (終了コード $status)。確かめていない項目がある"
  elif [ -s "$dir/failures.txt" ]; then
    verdict=不合格
  elif [ -n "$busy_when" ]; then
    verdict=合格にしない
  else
    verdict=合格
  fi
  if [ -n "$busy_when" ]; then
    verdict="${verdict}。途中で重い処理があったか、Mac が眠ったので、測り直しが要る ($busy_when)"
  fi
  if [ "$removed" = false ]; then
    verdict="$verdict (片付けに失敗した)"
  fi
  # 条件の中で呼ぶと、途中の失敗を見落とす。サブシェルで動かし、終了コードを受け取る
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
  local kind
  if [ "$#" -ne 0 ]; then
    echo "使い方: scripts/verify-default-latency.sh" >&2
    exit 1
  fi

  dir="tmp/logs/verify-default-latency/$(date +%Y%m%d-%H%M%S)"
  mkdir -p "$dir"
  # 1 行も書かないことがあるので、先に作る
  touch "$dir/failures.txt" "$dir/load.txt" "$dir/points.txt" "$dir/ranges.txt" "$dir/lateness.txt" "$dir/checks.txt"
  finished=false
  busy_when=""
  # 途中で終わっても、まとめを書けるようにする
  timer_ms=未計算
  raw_timer_ms=未計算
  # ここから 3 つは、write_conditions が使う
  # shellcheck disable=SC2034
  started_at="$(date '+%Y-%m-%d %H:%M:%S %z')"
  server_image=不明
  # shellcheck disable=SC2034
  server_image_created=不明

  project="ghost-node-defaults-$(openssl rand -hex 6)"
  # ここから後の docker compose と、scripts/db-*.sh を、すべて使い捨てのプロジェクトに向ける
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

  # 触らずに置いておくと、Mac が眠り、値がずれる
  caffeinate -i -w "$$" &
  start_project
  wait_until_quiet
  last_sleep="$(sysctl -n kern.sleeptime)"
  admin POST /admin/reset '{"targets":["clock","random","latency","faults"]}' 204
  check_specs
  for kind in "${kinds[@]}"; do
    measure_kind "$kind"
  done
  judge_all

  finished=true
  if [ -s "$dir/failures.txt" ] || [ -n "$busy_when" ]; then
    exit 1
  fi
}

# source で読むと、測らずに関数だけを使える
if [ "${BASH_SOURCE[0]}" = "$0" ]; then
  main "$@"
fi
