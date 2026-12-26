#!/usr/bin/env bash
# 管理 API で設定した失敗が、設定どおりに出るかを確かめる。
# 確かめるのは、失敗とタイムアウトの率と、次の N 回だけの失敗 (fail_next)。
# 使い捨ての PostgreSQL とサーバーを、実行ごとに違う名前、ボリューム、
# ポートで動かす。手元のサーバーと DB には触れない。
# 購入の記録と、増えた通貨は、管理 API では戻せないため。
# payment、store、database のそれぞれで、次のことを確かめる。
# 遅延とタイムアウトは 0 にする。
#   1. 失敗の件数が範囲に入り、前半と後半で偏らず、続けて失敗しすぎないこと。
#      件数だけが外れたら、別のシードで 1 回だけやり直す
#   2. 同じシードで 10000 件を 2 回、1 件ずつ順に送ると、同じ番号が失敗すること
#   3. 同じシードで 10000 件を 8 本で並行に送っても、失敗の合計が変わらないこと
#   4. fail_next の 500 件がすべて失敗すること。
#      そのあとは、率だけのときと同じ番号が失敗すること
# 続けて、payment のタイムアウトの率だけを設定し、
# 10000 件を 8 本で並行に 1 回送る。504 の件数が範囲に入ることを確かめる。
# 504 は 1 件に 3 秒かかるので、順には送らない。
# どの送信でも、割り当てた失敗のほかの応答がないことを確かめる。
# /metrics の失敗の数が合うことも確かめる。
# payment と store では、成功した分だけ有償ジェムと記録が増えることも確かめる。
# 合わない値があっても最後まで確かめ、1 つでもあれば 1 で終わる。
# 途中で動かせなくなったときも、0 以外で終わる。
# どちらでも、ここで作ったコンテナ、ネットワーク、ボリューム、イメージを消す。
# 時間は測らないので、ほかの処理の負荷は、記録に残すだけで判定に使わない。
# 記録 (summary.md と生の値) は tmp/logs/verify-fault-rate/<日時>/ に残す。
# Mac で動かす。
# SQL の生成は手元の Go で動き、just db-load と同じ db/generated/ に書く。
# just/verify.just の verify-fault-rate から呼ぶ。
# 使い方: scripts/verify-fault-rate.sh
set -euo pipefail

# admin、set_seed、fetch_metrics、sample_load、show、write_conditions、
# fail を使う
# shellcheck source=scripts/verify-latency.sh disable=SC1091
source "$(dirname "${BASH_SOURCE[0]}")/verify-latency.sh"

# 1 回に送る件数。main で verify_target に渡す範囲と上限は、この件数で計算した。
# 変えたら計算し直す
readonly requests=10000
readonly parallel_workers=8
readonly fail_next_count=500
readonly fail_next_requests=1000
# 順に送るときは最初の 1 人、並行に送るときは 1 本に 1 人を使う。
# 1〜1000 番のトークンは期限内
readonly first_user=101
readonly product_id=gems_120
readonly product_gems=120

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

# $1 が $2 以上 $3 以下なら 0 を返す
in_range() {
  [ "$1" -ge "$2" ] && [ "$1" -le "$3" ]
}

check_range() {
  record "$1" "$2〜$3" "$4" "$(in_range "$4" "$2" "$3" && echo true || echo false)"
}

count_lines() {
  awk 'END { print NR }' "$1"
}

# 対象 $1 の失敗に割り当てた、ステータスと code を出す。
# $2: 失敗の種類 (error か timeout)
expected_error() {
  case "$1" in
    payment)
      if [ "$2" = timeout ]; then
        echo "504 payment_gateway_timeout"
        return
      fi
      echo "502 payment_gateway_error"
      ;;
    store) echo "503 store_unavailable" ;;
    database) echo "500 internal_error" ;;
  esac
}

# SQL $1 の結果を、見出しなしのタブ区切りで出す
query() {
  docker compose exec -T db psql --no-psqlrc --quiet -v ON_ERROR_STOP=1 \
    -h 127.0.0.1 -U ghost_node -d ghost_node -At -F $'\t' -c "$1" < /dev/null
}

# 送るユーザーの有償ジェムと、購入とレシートの記録の数を $1 に残す
snapshot() {
  query "SELECT 'wallet', user_id, paid_gems FROM wallets
      WHERE user_id BETWEEN $first_user AND $((first_user + parallel_workers - 1))
    UNION ALL SELECT 'payment', 0, count(*) FROM paid_currency_purchases
    UNION ALL SELECT 'store', 0, count(*) FROM receipts" > "$1"
}

# verify-latency.sh の reset_settings と違い、障害の設定も戻す。
# targets を省くと、DB の記録も消える
reset_injection() {
  admin POST /admin/reset '{"targets":["clock","random","latency","faults"]}' 204
}

# 設定を初期状態に戻してから、対象 $1 の障害を設定する。
# 失敗の率を $2、fail_next を $3、シードを $4 にする
# $5: payment のタイムアウトの率。省くと 0
# 初期状態では database の失敗の率が 0。
# payment と store の送信に、database の失敗は混ざらない
configure() {
  local timeout_rate=""
  # payment のほかでは、0 でも指定できない
  if [ "$1" = payment ]; then
    timeout_rate=",\"timeout_rate\":${5:-0}"
  fi
  reset_injection
  admin PUT /admin/faults "{\"target\":\"$1\",\"latency_ms\":{\"min\":0,\"max\":0},\"error_rate\":$2$timeout_rate,\"fail_next\":$3}" 200
  echo "$(cat "$dir/admin-response.txt") シード $4" >> "$dir/settings.txt"
  set_seed "$4"
}

# curl の設定を出す。
# $1: 送信の名前、$2: 対象、$3: 件数、$4: 並行の数、$5: 何本目か (1 から)
# 番号は全体で 1〜$3 で、1 本が $4 件おきに受け持つ。
# 送信ごとに違うキーとレシートを使い、前の送信の再送として扱われないようにする
request_config() {
  awk -v name="$1" -v target="$2" -v count="$3" -v step="$4" -v first="$5" \
    -v user="$((first_user + $5 - 1))" -v product="$product_id" -v address="$load_address" '
    BEGIN {
      path["payment"] = "/v1/shop/paid-currency/purchases"
      path["store"] = "/v1/shop/receipts/verify"
      path["database"] = "/v1/users/me"
      for (n = first; n <= count; n += step) {
        if (n > first) print "next"
        printf "url = \"http://%s%s\"\n", address, path[target]
        printf "header = \"Authorization: Bearer user-%d\"\n", user
        if (target != "database") print "header = \"Content-Type: application/json\""
        if (target == "payment") {
          printf "header = \"Idempotency-Key: %s-%d\"\n", name, n
          printf "data = \"{\\\"product_id\\\":\\\"%s\\\"}\"\n", product
        } else if (target == "store") {
          printf "data = \"{\\\"store\\\":\\\"apple\\\",\\\"receipt\\\":\\\"%s:%s-%d\\\"}\"\n", product, name, n
        }
        printf "noproxy = \"*\"\nmax-time = 30\nwrite-out = \"\\t%%{http_code}\\t%%{num_connects}\\t%d\\n\"\n", n
      }
    }'
}

# 応答の本文と write-out の行を、次の形にする。
# 「番号、ステータス、エラーの code、有償ジェム、開いた接続の数」
# code と有償ジェムは、なければ - にする。本文は 1 行の JSON で、タブは入らない
parse_responses() {
  LC_ALL=C awk -F '\t' -v OFS='\t' '
    {
      code = "-"
      gems = "-"
      if (match($1, /"code":"[^"]*"/)) code = substr($1, RSTART + 8, RLENGTH - 9)
      if (match($1, /"paid_gems":[0-9]+/)) gems = substr($1, RSTART + 12, RLENGTH - 12)
      print $4, $2, code, gems, $3
    }'
}

# request_config と同じ引数の分を、1 つの curl で 1 件ずつ順に送る。
# 接続を使い回すので、1 件ごとに起動するより速い。
# 設定にはトークンが入るので、ファイルに書かずに渡す
send_part() {
  request_config "$@" |
    curl --disable --silent --show-error --fail-early --config - |
    parse_responses
}

# $1 の名前で、対象 $2 に $3 件を $4 本で送り、応答を番号の順に $1.tsv に残す
send() {
  local worker pid status=0 started
  local pids=() parts=()
  echo "$1: $3 件を $4 本で送る"
  snapshot "$dir/$1.before.tsv"
  fetch_metrics "$dir/$1.before.prom"
  started="$SECONDS"
  # 前で動かすと、終わるまで trap が動かない
  for ((worker = 1; worker <= $4; worker++)); do
    send_part "$1" "$2" "$3" "$4" "$worker" > "$dir/$1.part-$worker.tsv" &
    pids+=("$!")
    parts+=("$dir/$1.part-$worker.tsv")
  done
  for pid in "${pids[@]}"; do
    wait "$pid" || status=$?
  done
  if [ "$status" -ne 0 ]; then
    echo "$1 の送信に失敗した (終了コード $status)" >&2
    exit "$status"
  fi
  elapsed=$((SECONDS - started))
  LC_ALL=C sort -n "${parts[@]}" > "$dir/$1.tsv"
  fetch_metrics "$dir/$1.after.prom"
  snapshot "$dir/$1.after.tsv"
}

# $1.tsv を数え、次の数を出す。
# 「応答、成功、割り当てた失敗、それ以外、前半の失敗、後半の失敗、開いた接続」。
# 失敗した番号を $1.failed.txt に、それ以外の応答を $1.other.txt に残す。
# $2: 対象、$3: 件数
# $4: 失敗の種類
tally() {
  local expected
  expected="$(expected_error "$2" "$4")"
  : > "$dir/$1.failed.txt"
  : > "$dir/$1.other.txt"
  awk -F '\t' -v expected="$expected" -v half="$(($3 / 2))" \
    -v failed_file="$dir/$1.failed.txt" -v other_file="$dir/$1.other.txt" '
    { connections += $5 }
    $2 == 200 { ok++; next }
    $2 " " $3 == expected { failed++; if ($1 <= half) first++; else second++; print $1 > failed_file; next }
    { other++; print > other_file }
    END { print NR, ok + 0, failed + 0, other + 0, first + 0, second + 0, connections + 0 }' "$dir/$1.tsv"
}

# $1 の前後の /metrics の差から、次の数を出す。
# 「対象 $2 の種類 $3 の失敗、それ以外の注入」
# 前にない系列は 0 とみなす
count_injected() {
  awk -v own="ghost_node_fault_injections_total{target=\"$2\",kind=\"$3\"}" '
    index($0, "ghost_node_fault_injections_total{") != 1 { next }
    FNR == NR { before[$1] = $2; next }
    $1 == own { injected = $2 - before[$1]; next }
    { rest += $2 - before[$1] }
    END { print injected + 0, rest + 0 }' "$dir/$1.before.prom" "$dir/$1.after.prom"
}

# 成功するたびに、有償ジェムがちょうど商品の分だけ増えたかを数える。
# 応答と DB の値で見る。
# 失敗した購入で増えていれば、次に成功した応答か、終わりの残高が合わなくなる。
# 次の数を出す。
# 「増え方が違う応答、終わりの残高が違うユーザー、対象 $2 の記録の増えた数」。
# $3: 並行の数
count_grants() {
  awk -F '\t' -v target="$2" -v workers="$3" -v user="$first_user" -v granted="$product_gems" '
    FNR == 1 { file++ }
    file == 1 && $1 == "wallet" { gems[$2] = $3 }
    file == 1 && $1 == target { records = $3 }
    file == 2 && $2 == 200 {
      id = user + ($1 - 1) % workers
      gems[id] += granted
      if ($4 != gems[id]) wrong++
    }
    file == 3 && $1 == "wallet" && $3 != gems[$2] { unequal++ }
    file == 3 && $1 == target { records = $3 - records }
    END { print wrong + 0, unequal + 0, records + 0 }' \
    "$dir/$1.before.tsv" "$dir/$1.tsv" "$dir/$1.after.tsv"
}

# $1 の名前で送って件数を数え、どの送信でも成り立つことを確かめる。
# 引数は send と同じで、$5 に失敗の種類を足せる。省くと error
# failed、first_half、second_half に失敗の数を入れる。
# clean には、ここで不合格がなければ true を入れる
run() {
  local total ok other connections injected rest wrong unequal records problems
  local kind="${5:-error}" kind_name=失敗
  if [ "$kind" = timeout ]; then
    kind_name=タイムアウト
  fi
  problems="$(count_lines "$dir/failures.txt")"
  send "$@"
  read -r total ok failed other first_half second_half connections <<< "$(tally "$1" "$2" "$3" "$kind")"
  echo "| $1 | $total | $4 | $ok | $failed | $other | $first_half | $second_half | $connections | $elapsed |" >> "$dir/runs.txt"
  check_equal "$1: 応答の数" "$3" "$total"
  check_equal "$1: 200 と、割り当てた失敗 ($(expected_error "$2" "$kind")) のほかの応答" 0 "$other"
  read -r injected rest <<< "$(count_injected "$1" "$2" "$kind")"
  check_equal "$1: /metrics の $2 の${kind_name}の増えた数" "$failed" "$injected"
  check_equal "$1: /metrics のほかの注入の増えた数" 0 "$rest"
  if [ "$2" != database ]; then
    read -r wrong unequal records <<< "$(count_grants "$1" "$2" "$4")"
    check_equal "$1: 有償ジェムが、成功 1 件につき $product_gems ずつ増えていない応答" 0 "$wrong"
    check_equal "$1: 終わりの有償ジェムが、成功した分の増加と違うユーザー" 0 "$unequal"
    check_equal "$1: DB の記録の増えた数" "$ok" "$records"
  fi
  clean=false
  if [ "$(count_lines "$dir/failures.txt")" = "$problems" ]; then
    clean=true
  fi
}

# $1 の失敗が、続けて $2 件を超えて出ていないかを確かめる。
# 超えていれば、clean を false にする
# 番号の順に数える。
# 1 本で順に送るので、番号の順は、送った順と応答の順と同じになる。
# サーバーが乱数を引く順とも同じになる。
# 並行に送ると、番号の順と乱数を引く順が違うので、使わない
check_longest_run() {
  local longest
  longest="$(awk '
    { len = (NR > 1 && $1 == last + 1) ? len + 1 : 1; last = $1; if (len > longest) longest = len }
    END { print longest + 0 }' "$dir/$1.failed.txt")"
  check_range "$1: 続けて失敗した件数の最長" 0 "$2" "$longest"
  if ! in_range "$longest" 0 "$2"; then
    clean=false
  fi
}

# $1 と $2 で違う行の数を出す
count_differences() {
  local status=0 differences
  differences="$(diff "$1" "$2")" || status=$?
  # 1 は違いがあること、2 以上は比べられなかったことを表す
  if [ "$status" -gt 1 ]; then
    return "$status"
  fi
  awk '/^[<>]/ { n++ } END { print n + 0 }' <<< "$differences"
}

# fail_next を付けたときに失敗するはずの番号を出す。
# $1: 率だけのときに失敗した番号のファイル
# fail_next で失敗させる間も、乱数を引く。
# そのあとは、率だけのときと同じ番号が失敗する
expected_fail_next() {
  awk -v forced="$fail_next_count" -v count="$fail_next_requests" '
    BEGIN { for (n = 1; n <= forced; n++) print n }
    $1 > forced && $1 <= count { print $1 }' "$1"
}

# 失敗の件数が範囲を外れたときに、ほかに不合格がなければ、
# シード 2 で 1 回だけやり直す。引数は verify_target と同じ。
# name と retried を書き換え、やり直すと run が failed なども入れ直す。
# 値が消えるので、$( ) で呼ばない
retry_target() {
  if [ "$clean" != true ]; then
    echo "$name は、件数のほかも合わないので、やり直さない" >&2
    return
  fi
  echo "$name の失敗の件数 $failed が $3〜$4 を外れたので、シード 2 で 1 回だけやり直す"
  echo "| $name: 失敗の件数 | $3〜$4 | $failed | シード 2 でやり直す |" >> "$dir/checks.txt"
  retried="${retried:+${retried}、}$1"
  name="$1-seed2"
  configure "$1" "$2" 0 2
  run "$name" "$1" "$requests" 1
  check_longest_run "$name" "$6"
}

# 対象 $1 を確かめる。
# $2: 率、$3 と $4: 失敗の件数の範囲、$5: 前半と後半の差の上限
# $6: 続けて失敗する件数の上限
verify_target() {
  local base="$1-seed1" base_failed name differences overlap remaining difference
  configure "$1" "$2" 0 1
  run "$base-a" "$1" "$requests" 1
  base_failed="$failed"
  name="$base-a"
  # やり直しの前に見る。
  # 上限を超えるのは偶然ではまず起きないので、別のシードの結果で隠さない
  check_longest_run "$name" "$6"
  if ! in_range "$failed" "$3" "$4"; then
    retry_target "$@"
  fi
  check_range "$name: 失敗の件数" "$3" "$4" "$failed"
  difference=$((first_half - second_half))
  check_range "$name: 前半と後半の失敗の件数の差" 0 "$5" "${difference#-}"

  configure "$1" "$2" 0 1
  run "$base-b" "$1" "$requests" 1
  differences="$(count_differences "$dir/$base-a.failed.txt" "$dir/$base-b.failed.txt")"
  check_equal "$1: 同じシードの 2 回で、片方だけが失敗した番号" 0 "$differences"

  configure "$1" "$2" 0 1
  run "$base-parallel" "$1" "$requests" "$parallel_workers"
  check_equal "$1: 並行に送ったときの失敗の件数" "$base_failed" "$failed"

  configure "$1" "$2" "$fail_next_count" 1
  run "$1-fail-next" "$1" "$fail_next_requests" 1
  expected_fail_next "$dir/$base-a.failed.txt" > "$dir/$1-fail-next.expected.txt"
  differences="$(count_differences "$dir/$1-fail-next.expected.txt" "$dir/$1-fail-next.failed.txt")"
  check_equal "$1: fail_next $fail_next_count を付けたとき、期待と違う番号" 0 "$differences"
  # 率でも失敗する番号が fail_next の間にないと、どちらが先かを見分けられない
  overlap="$(awk -v forced="$fail_next_count" '$1 <= forced { n++ } END { print n + 0 }' "$dir/$base-a.failed.txt")"
  record "$1: fail_next の間にある、率でも失敗する番号の数" "1 以上" "$overlap" \
    "$([ "$overlap" -ge 1 ] && echo true || echo false)"
  # 対象だけを書くと、何も変えずに、今の設定が返る
  admin PUT /admin/faults "{\"target\":\"$1\"}" 200
  remaining="$(sed -n 's/.*"fail_next":\([0-9]*\).*/\1/p' "$dir/admin-response.txt")"
  check_equal "$1: 送り終えたあとの fail_next の残り" 0 "$remaining"
}

# payment のタイムアウトの率を確かめる。$1: 率、$2 と $3: 504 の件数の範囲
# 並行に送ると、番号の順と乱数を引く順が違う。件数だけを見て、番号や偏りは見ない
verify_payment_timeout() {
  local name=payment-timeout-seed1-parallel
  configure payment 0 0 1 "$1"
  run "$name" payment "$requests" "$parallel_workers" timeout
  check_range "$name: タイムアウトの件数" "$2" "$3" "$failed"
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
  printf '# 障害の率と回数\n\n## 判定\n\n%s\n' "$1"
  if [ -s "$dir/failures.txt" ]; then
    echo
    sed 's/^/- /' "$dir/failures.txt"
  fi
  printf '\n## 条件\n\n'
  # 送り方の行だけが、verify-latency.sh と違う
  write_conditions |
    sed 's/^| 送る場所 |.*/| 送る場所 | Mac のホスト (1 本につき 1 つの curl で、接続を使い回す) |/'
  echo "| DB | 使い捨ての PostgreSQL に、\`scripts/db-load.sh all\` で入れたデータ |"
  echo "| かかった時間 | $SECONDS 秒 |"
  printf '\n送信の前ごとに、設定を初期状態に戻し、対象の設定を次のとおりに変え、シードを入れ直した。\n\n'
  # shellcheck disable=SC2016 # ` は Markdown のコードブロック
  printf '```text\n%s\n```\n' "$(cat "$dir/settings.txt")"
  printf '\nここで作ったサーバーと DB のほかに動いていたもの。時間は測らないので、判定に使わない。\n\n'
  echo "| いつ | load average | ほかのコンテナの CPU の合計 | CPU が最大のプロセス | 重い処理 |"
  echo "| --- | --- | --- | --- | --- |"
  cat "$dir/load.txt"
  printf '\n## 送信ごとの件数\n\n'
  echo "| 送信 | 応答 | 並行の数 | 成功 | 割り当てた失敗 | それ以外 | 前半の失敗 | 後半の失敗 | 開いた接続 | 秒 |"
  echo "| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |"
  cat "$dir/runs.txt"
  printf '\n## 比べた値\n\n'
  echo "失敗の件数の範囲と、前半と後半の差の上限は、二項分布の標準偏差の 3 倍から決めた。"
  echo "続けて失敗する件数の上限は、正しいサーバーが超える確率が 0.01% 以下になる、最も小さい値にした。"
  printf '\n| 確認 | 期待 | 実際 | 判定 |\n| --- | --- | --- | --- |\n'
  cat "$dir/checks.txt"
  printf '\n## 確かめていないこと\n\n'
  echo "- 504 を返すまでの時間 (3 秒)"
  echo "- \`room_allocator\` の失敗"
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
  if [ -n "$retried" ]; then
    echo "合格 (シード 1 の件数が外れ、シード 2 でやり直した: $retried)"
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

  # 途中で止めたときは、送信か投入がまだ動いている。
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

  # 途中で止めても、障害の設定はサーバーと一緒に消える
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
    echo "使い方: scripts/verify-fault-rate.sh" >&2
    exit 1
  fi

  dir="tmp/logs/verify-fault-rate/$(date +%Y%m%d-%H%M%S)"
  mkdir -p "$dir"
  # 1 行も書かないことがあるので、先に作る
  touch "$dir/failures.txt" "$dir/settings.txt" "$dir/load.txt" "$dir/runs.txt" "$dir/checks.txt"
  finished=false
  retried=""
  # ここから 3 つは、write_conditions が使う
  # shellcheck disable=SC2034
  started_at="$(date '+%Y-%m-%d %H:%M:%S %z')"
  server_image=不明
  # shellcheck disable=SC2034
  server_image_created=不明

  project="ghost-node-faults-$(openssl rand -hex 6)"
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

  trap cleanup_project EXIT
  # 書かないと、Ctrl-C で止めたときに、終了コードが 0 になることがある
  trap 'exit 130' INT
  trap 'exit 143' TERM

  sample_load 始める前
  start_project
  sample_load 送る前

  # 件数の範囲は 10000 件 × 率 ± 3σ。
  # 前半と後半の差の σ は、合計の σ と同じになる
  # 続けて失敗する件数の上限は、超える確率が 0.01% 以下になる、最も小さい値。
  # 確率は、1 件ごとに独立に失敗するサーバーが、10000 件のどこかで超える確率。
  # 計算には漸化式を使い、「今、続けて失敗している件数」ごとの確率を、
  # 1 件ずつ進めた。
  # 成功 (1 - 率) で 0 件に戻り、失敗 (率) で 1 件増え、上限を超えたら抜ける
  #   payment:  4 を超えるのは 0.0031% (3 なら 0.16%)
  #   store:    3 を超えるのは 0.0099% (2 なら 0.98%)
  #   database: 7 を超えるのは 0.0090% (6 なら 0.090%)
  # 計算で決めた値なので、測った値に合わせて変えない。
  # 不合格を合格にするために広げない
  verify_target payment 0.02 158 242 42 4
  verify_target store 0.01 71 129 29 3
  verify_target database 0.1 910 1090 90 7
  verify_payment_timeout 0.005 29 71

  reset_injection
  sample_load 終わり
  finished=true
  if [ -s "$dir/failures.txt" ]; then
    exit 1
  fi
}

# source で読むと、確かめずに関数だけを使える
if [ "${BASH_SOURCE[0]}" = "$0" ]; then
  main "$@"
fi
