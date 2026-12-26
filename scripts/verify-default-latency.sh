#!/usr/bin/env bash
# 負荷用の 12 の API の既定の遅延が、仕様の範囲に出るかを、外から測って確かめる。
# 使い捨ての PostgreSQL とサーバーを、実行ごとに違う名前、ボリューム、ポートで動かし、手元の
# サーバーと DB には触れない。合成などの履歴は、管理 API では元に戻せないため。
#   1. 測る前に、管理 API で、既定の遅延が仕様の値と同じかを確かめる。API ごとに、測る前と測ったあとの
#      設定が、既定のまま (失敗とタイムアウトの率だけが 0) なことも確かめる
#   2. API ごとに、既定、注入 0、対照 (仕様の最大と同じ長さの固定の遅延) を、curl で 1 件ずつ順に
#      送って測る。前の状態は 1 回ごとに作り直す
#   3. 既定の応答に、仕様の最小より早いものも、上限より遅いものもないことを確かめる。上限は
#      find_late に書いた式で、API ごとに、一緒に測った注入 0 と対照から決める。対照の応答に、設定した
#      長さより早いものがないことも確かめる
#   4. 対照と注入 0 の中央値の差が、設定した長さ + 15ms 以下なことを確かめる。既定が 1 つの値の API では、
#      既定と対照の中央値の差が ±5ms に入ることも確かめる
#   5. 上限だけを超えたら、その API の 3 つの側を 1 回だけ測り直し、2 回続いたら不合格にする。早い応答
#      など、ほかの項目が合わなければ、測り直さずに不合格にする。どちらの回の値も記録に残す
# 決済とストアの失敗とタイムアウトの率は 0 にする。既定の側では、遅延の設定を変えない。
# どの応答でも、ステータスと本文が期待どおりかを確かめ、違えば、時間が合っていても不合格にする。
# 合わない値があっても最後まで確かめ、1 つでもあれば 1 で終わる。
# ほかの重い処理が動いているか、Mac が眠ると、値がずれる。測る前に重い処理を見つけたら、測らずに
# 1 で終わる。測り始めたあとに見つけたら、最後まで測るが、合格にせず、1 で終わる。
# どう終わっても、ここで作ったコンテナ、ネットワーク、ボリューム、イメージを消す。
# 記録 (summary.md と生の値) は tmp/logs/verify-default-latency/<日時>/ に残す。
# 起動と投入を含めて 14 分ほどかかる見込み。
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
# この回数ごとに、ほかの重い処理がないかを見る。1 つの測定が何分も続くことがあるため
readonly load_interval=25
# 既定と対照の、中央値の差を許す幅。遅れは両方に同じように乗り、差には、ばらつきだけが残る
readonly pair_tolerance_ms=5
# 対照で測ったタイマーの遅れに足す余裕。既定と対照は同じ回数なので、設定どおりでも、既定の最大が、
# 対照の最大を少し超えることがある
readonly timer_margin_ms=5
# タイマーの遅れ (余裕を含む) と、注入 0 のばらつきとして認める最大。コンテナの中では、タイマーを動かすだけでも、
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
# 測定の名前 (API の名前か、測り直しの <API の名前>-2) も受け取る
load_spec() {
  local spec
  case "${1%%-*}" in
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

# 測定 $1 を、側 $2 (default、zero、control) で 1 回測る。$3: 何回目か
# 値を $1-$2.txt に、期待と違う応答を $1.unexpected.txt に足す
measure_once() {
  local kind="${1%%-*}"
  load_spec "$kind"
  case "$2" in
    default) use_default "$kind" ;;
    zero) put_delay "$kind" 0 0 ;;
    control) put_delay "$kind" "$max_ms" "$max_ms" ;;
  esac
  prepare "$kind"
  send_kind "$kind"
  echo "$3 $elapsed" >> "$dir/$1-$2.txt"
  summarize_response "$kind"
  if [ "$actual" != "$expected" ]; then
    echo "$2 の $3 回目: 期待 ${expected}、実際 ${actual}、本文 $body" >> "$dir/$1.unexpected.txt"
  fi
}

# 測定 $1 の API を、既定、注入 0、対照で、1 件ずつ順に測る
# まとめて測らず、交互に送る。途中で遅くなっても、1 つの側だけに偏らせない
measure_run() {
  local name="$1" round side sides
  load_spec "$name"
  # 奇数だと、最後が対照の側になり、終わりの確認で、既定に戻せていたかが分からない
  if ((rounds % 2 != 0)); then
    echo "測る回数は偶数にする: $rounds" >&2
    exit 1
  fi
  echo "$name: $api を、既定、注入 0、対照 (${max_ms}ms) で、$rounds 回ずつ順に測る"
  : > "$dir/$name.unexpected.txt"
  for side in default zero control; do
    : > "$dir/$name-$side.txt"
  done
  # 呼び出し先の失敗の率を、注入 0 と対照でも 0 にしておく
  use_default "$name"
  check_default_side "$name" 測る前
  for ((round = 1; round <= rounds; round++)); do
    sides=(default zero control)
    if ((round % 2 == 0)); then
      sides=(control zero default)
    fi
    for side in "${sides[@]}"; do
      measure_once "$name" "$side" "$round"
    done
    # 3 つの側を測り終えた、回の間で見る。最後の回のあとは、下でまとめて見る
    if ((round % load_interval == 0 && round < rounds)); then
      watch_load "$name の $round 回目のあと"
    fi
  done
  # 最後は、対照と注入 0 のあとで既定に戻した側。戻せていなければ、変えた設定が残っている
  check_default_side "$name" 測ったあと
  # ほかの API を測るときに、変えた設定を残さない
  admin POST /admin/reset '{"targets":["latency","faults"]}' 204
  watch_load "$name のあと"
}

# 測定 $1 の側 $2 の統計を、次の変数に入れる: count、low、median、p99、high
read_stats() {
  read -r count low median p99 high _ <<< "$(stats "$dir/$1-$2.txt")"
}

# 測定 $1 の側 $2 の値のうち、$3 が early なら $4 ミリ秒より早いもの、late なら遅いものを出す。なければ、なし
# 多いときは、先頭の 5 件だけを出す。すべては $1-$2.txt にある
list_outside() {
  awk -v side="$3" -v limit="$4" '
    (side == "early" && $2 + 0 < limit + 0) || (side == "late" && $2 + 0 > limit + 0) {
      if (++n <= 5) printf "%s%d 回目 %sms", (n > 1 ? "、" : ""), $1, $2
    }
    END { if (n == 0) print "なし"; else if (n > 5) printf "、ほか %d 件\n", n - 5; else print "" }' "$dir/$1-$2.txt"
}

# 測定 $1 の側 $2 の値が、1 件ずつ、すべて $3 ミリ秒以上かを確かめる
# タイマーは期限より前に起きないので、早い応答があれば、待つ時間が足りていない
judge_not_early() {
  local early
  early="$(list_outside "$1" "$2" early "$3")"
  check_equal "$1: $2 の、${3}ms より早い応答" なし "$early"
}

# 測定 $1 の、既定の値の上限を upper に、上限より遅い応答を late に入れる (なければ、なし)
#   上限 = 仕様の最大 + 注入 0 の最大 (中央値 + 15ms で頭打ち) + タイマーの遅れ
#   タイマーの遅れ = 対照の最大 − 設定した長さ − 注入 0 の中央値 + 余裕の 5ms (15ms で頭打ち)
# 応答の時間は、選ばれた遅延、処理の時間、タイマーの遅れの和で、それぞれの最大を足せば上限になる。
# タイマーの遅れは、長さによって違うので、ほかの API の値を使わない
# 注入 0 の外れ値は、DB や OS の都合でも出るので、不合格にはしない。そのまま使うと上限が広がり、遅れを
# 見落とすので、頭打ちにし、その API と値を記録に残す
find_late() {
  local control_high lateness timer zero_high
  load_spec "$1"
  read_stats "$1" control
  control_high="$high"
  read_stats "$1" zero
  lateness="$(awk -v high="$control_high" -v set="$max_ms" -v base="$median" 'BEGIN { printf "%.3f", high - set - base }')"
  timer="$(awk -v raw="$lateness" -v margin="$timer_margin_ms" -v limit="$max_lateness_ms" \
    'BEGIN { sum = raw + margin; printf "%.3f", (sum > limit + 0 ? limit : sum) }')"
  zero_high="$(awk -v high="$high" -v median="$median" -v limit="$max_lateness_ms" \
    'BEGIN { printf "%.3f", (high - median > limit + 0 ? median + limit : high) }')"
  if [ "$zero_high" != "$high" ]; then
    echo "$1: 注入 0 の最大 ${high}ms は、中央値 ${median}ms から離れすぎているので、${zero_high}ms とみなした" |
      tee -a "$dir/outliers.txt"
  fi
  upper="$(awk -v set="$max_ms" -v base="$zero_high" -v timer="$timer" 'BEGIN { printf "%.3f", set + base + timer }')"
  late="$(list_outside "$1" default late "$upper")"
  echo "| $1 | $max_ms | $control_high | $median | $lateness | $timer | $high | $zero_high | $upper |" >> "$dir/limits.txt"
}

# 測定 $1 の既定の最小と最大を記録し、範囲の端の値が選ばれていないと分かれば、その API を記録する
# 応答は、選ばれた遅延より早くならず、上限の計算で使った分より遅くならない。最大の応答が仕様の最大より
# 早いか、最小の応答が、仕様の最小にその分を足した値より遅ければ、端の値は選ばれていない。それ以外は、
# 応答の時間だけでは決められない
record_range() {
  local low_end high_end missing=""
  load_spec "$1"
  read_stats "$1" default
  if [ "$min_ms" -eq "$max_ms" ]; then
    echo "| $1 | $min_ms | $low | $high | - | - |" >> "$dir/ranges.txt"
    return
  fi
  low_end="$(awk -v value="$low" -v min="$min_ms" -v max="$max_ms" -v upper="$upper" \
    'BEGIN { print (value - min > upper - max ? "出ていない" : "出た可能性がある") }')"
  high_end="$(awk -v value="$high" -v max="$max_ms" \
    'BEGIN { print (value + 0 < max + 0 ? "出ていない" : "出た可能性がある") }')"
  echo "| $1 | ${min_ms}〜$max_ms | $low | $high | $low_end | $high_end |" >> "$dir/ranges.txt"
  if [ "$low_end" = 出ていない ]; then
    missing="最小の ${min_ms}ms"
  fi
  if [ "$high_end" = 出ていない ]; then
    missing="${missing:+${missing}と、}最大の ${max_ms}ms"
  fi
  if [ -n "$missing" ]; then
    echo "$1: ${missing}が選ばれていないので、範囲の端に出ることは確かめられていない" | tee -a "$dir/unseen.txt"
  fi
}

# 測定 $1 の対照と注入 0 の中央値の差から、両方の側に共通の余分な遅れを見つける。既定が 1 つの値なら、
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

# 測定 $1 のうち、上限のほかを確かめる
judge_others() {
  local side
  load_spec "$1"
  for side in default zero control; do
    read_stats "$1" "$side"
    check_equal "$1: $side の件数" "$rounds" "$count"
    echo "| $1 | $side | $count | $low | $median | $p99 | $high |" >> "$dir/points.txt"
  done
  check_equal "$1: 期待と違う応答の数" 0 "$(awk 'END { print NR }' "$dir/$1.unexpected.txt")"
  judge_not_early "$1" default "$min_ms"
  judge_not_early "$1" control "$max_ms"
  judge_medians "$1"
}

count_failures() {
  awk 'END { print NR }' "$dir/failures.txt"
}

# API $1 を測って確かめる。上限だけを超えたら、1 回だけ測り直す
# タイマーが、まれに大きく遅れることがある。1 回だけなら環境の遅れとみなし、続けば、サーバーの遅れを
# 疑う。早い応答は、タイマーの遅れでは起きないので、測り直さない
verify_kind() {
  local kind="$1" name="$1" before item
  before="$(count_failures)"
  measure_run "$name"
  judge_others "$name"
  find_late "$name"
  if [ "$late" != なし ] && [ "$(count_failures)" = "$before" ]; then
    item="$name: default の、上限 ${upper}ms より遅い応答"
    echo "| $item | なし | $late | 測り直す |" | tee -a "$dir/checks.txt"
    record_range "$name"
    retried="${retried:+${retried}、}$kind"
    name="$kind-2"
    measure_run "$name"
    judge_others "$name"
    find_late "$name"
  fi
  check_equal "$name: default の、上限 ${upper}ms より遅い応答" なし "$late"
  record_range "$name"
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
  if [ -s "$dir/unseen.txt" ]; then
    printf '\n範囲の端が確かめられていない API (合否には使わない)。\n\n'
    sed 's/^/- /' "$dir/unseen.txt"
  fi
  if [ -s "$dir/outliers.txt" ]; then
    printf '\n注入 0 に外れ値があった API (合否には使わない)。\n\n'
    sed 's/^/- /' "$dir/outliers.txt"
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
  printf '\n名前に -2 が付く測定は、上限だけを超えたので、測り直したもの。\n'
  printf '\n## 既定の遅延の範囲 (ms)\n\n'
  echo "端の値は、応答の時間から、選ばれていないと分かるときだけ「出ていない」とする。"
  printf '\n| 測定 | 仕様 | 測った最小 | 測った最大 | 最小の値 | 最大の値 |\n| --- | --- | --- | --- | --- | --- |\n'
  cat "$dir/ranges.txt"
  printf '\n## 上限の計算 (ms)\n\n'
  echo "上限は、設定した長さ (仕様の最大) + 注入 0 の最大 + タイマーの遅れ。タイマーの遅れは、対照の最大 − 設定した長さ − 注入 0 の中央値に、余裕の ${timer_margin_ms}ms を足し、${max_lateness_ms}ms で頭打ちにした値。注入 0 の最大は、中央値 + ${max_lateness_ms}ms で頭打ちにする。"
  printf '\n| 測定 | 設定した長さ | 対照の最大 | 注入 0 の中央値 | 測った遅れ | タイマーの遅れ | 注入 0 の最大 | 上限に使った最大 | 上限 |\n'
  echo "| --- | --- | --- | --- | --- | --- | --- | --- | --- |"
  cat "$dir/limits.txt"
  printf '\n## 測った値 (ms)\n\n'
  echo "値は \`time_starttransfer - time_pretransfer\`。default は既定のまま、zero は注入 0、control は仕様の最大と同じ長さの固定の遅延。"
  printf '\n| 測定 | 側 | 回数 | 最小 | 中央値 | p99 | 最大 |\n| --- | --- | --- | --- | --- | --- | --- |\n'
  cat "$dir/points.txt"
  printf '\n## 比べた値\n\n'
  echo "| 確認 | 期待 | 実際 | 判定 |"
  echo "| --- | --- | --- | --- |"
  cat "$dir/checks.txt"
  printf '\n## 確かめていないこと\n\n'
  echo "- 並行に送ったときの遅延"
  echo "- 範囲の中の分布と、範囲の端の値が選ばれること (シードが同じなので、測り直さない限り、選ばれる値も同じ)"
  echo "- 失敗の応答の遅延"
  echo "- 既定が範囲の API で、既定の側だけに乗る余分な遅れのうち、上限を超えないもの"
  echo "- 既定が 1 つの値の API で、既定の側だけに乗る、${pair_tolerance_ms}ms 未満の遅れ"
  echo "- 注入を 0 にしても乗る、余分な遅延"
  echo "- 1 回目だけ上限を超えた応答の、遅れの理由"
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
  if [ -n "$retried" ]; then
    verdict="$verdict (上限だけを超えたので測り直した: $retried)"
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
  touch "$dir/failures.txt" "$dir/load.txt" "$dir/points.txt" "$dir/ranges.txt" "$dir/limits.txt" \
    "$dir/unseen.txt" "$dir/outliers.txt" "$dir/checks.txt"
  finished=false
  busy_when=""
  # 測り直した API の名前
  retried=""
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
    verify_kind "$kind"
  done

  finished=true
  if [ -s "$dir/failures.txt" ] || [ -n "$busy_when" ]; then
    exit 1
  fi
}

# source で読むと、測らずに関数だけを使える
if [ "${BASH_SOURCE[0]}" = "$0" ]; then
  main "$@"
fi
