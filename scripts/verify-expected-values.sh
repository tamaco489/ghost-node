#!/usr/bin/env bash
# oha で測った百分位と、待ち時間の数え落とし (coordinated omission) を確かめる。
# 設定した遅延と /metrics の平均の時間から計算した期待値と比べる。
# PostgreSQL とサーバー (release のビルド) を起動する。
# 同じネットワークのコンテナの oha から、件数を決めて送る。
# 送る先は GET /v1/master/items/{item_id}。
#   1. 百分位: 遅延を 50〜150ms にし、接続 100 本で、間を空けずに 6 万件送る
#   2. 数え落とし: 遅延を 10ms にし、毎秒 100 件を接続 10 本で 6000 件送る。
#      始めて 20 秒後から 2 秒だけ 1000ms にする
#   3. 限界を超えたときの遅れ: 遅延を 100ms にし、毎秒 200 件を送る。
#      接続 10 本で 6000 件。
#      期待値は、同じ測定の間の /metrics の、1 件の平均の時間から計算する。
#      その前に、限界より少ない毎秒 50 件で送る。
#      oha の p50 が設定した遅延と合うかを確かめる
# 2 と 3 は、測り方を変えて 2 回ずつ送る。
# 予定の時刻から測る (--latency-correction あり) 場合と、
# 送った時刻から測る (なし) 場合。
# 1 は送る予定の時刻がなく、--latency-correction が無視される。1 回だけ送る。
# 合格は、百分位と全体の時間が、期待値から 5% か 2ms の大きいほう以内。
# 2 と 3 を送った時刻から測り直した百分位には、この幅を当てない。
# そのうち 2 の p99 だけは、100ms 未満かを見る。
# 2 つの測り方を見分けられたことを確かめるため。
# 次のときも合格にしない: 200 以外の応答、送信の失敗、件数の不足、
# /metrics の増分との違い、接続のつなぎ直し、遅延を変えた時間のずれ、
# 測定の前後に見つけたほかの重い処理。測定の途中だけ動いた処理は見つけられない。
# 3 の平均が 100ms より短ければ、測り直さずに不合格にする。
# 105ms を超えたら、oha の合否は決めずに、その測定だけを 1 回測り直す。
# 2 回目も超えたら、合格にせず、1 で終わる。
# 起動のあと 6 分半ほど、測り直すと最大で 9 分ほどかかる。
# ほかの重い処理が動いていたら、測らずに 1 で終わる。
# 時刻、乱数、遅延、障害の設定は、始める前と終わりに初期状態に戻す。
# DB のデータは変えない。
# 起動したコンテナは、終わったときと、途中で止めたときに消す。
# 始める前から動いていたものは残す。
# ただし、サーバーは、この作業ツリーのイメージで作り直す。設定も初期状態に戻す。
# 前のイメージと設定には戻さない。
# 生の値、サーバーのログ、まとめ (summary.md) を残す。
# 場所は tmp/logs/verify-expected-values/<日時>/。
# Mac で動かす。先に just db-load all でデータを入れておく。
# just/verify.just の verify-expected-values から呼ぶ。
# 使い方: scripts/verify-expected-values.sh
# jq の式の中の $ は、jq が展開する
# shellcheck disable=SC2016
set -euo pipefail

# scripts/verify-metrics.sh と同じものを使う。タグとダイジェストは一緒に変える
# ダイジェストは、複数の CPU をまとめた索引のもの
readonly oha_image=ghcr.io/hatoo/oha:1.17.0@sha256:9e8cd7468794d692acda410de42738aa1d2fa0268a5c56d1d58581874ee2b0eb

readonly item_path=/v1/master/items/1001
readonly item_route='/v1/master/items/{item_id}'

# 期待値から外れてよい幅。割合 (%) とミリ秒の、大きいほうを使う
readonly tolerance_percent=5
readonly tolerance_ms=2
# 数え落としの確認で、送った時刻から測った p99 の上限 (ミリ秒)。
# この値未満なら合格
# 送った時刻からなら 10ms ほど、予定の時刻からなら 1400ms ほどになる。
# その間に置き、どちらの測り方かだけを見分ける。
# 検証の計画に上限はなく、仮の値で、測った値を見て決める。
# 不合格を合格にするために広げない
readonly sent_p99_limit_ms=100
# 限界を超えたときの確認で設定する遅延と、/metrics の 1 件の平均の上限 (ミリ秒)
# タイマーは早く起きない。
# 設定した遅延より短ければ、サーバーか /metrics の誤りになる
# タイマーの遅れだけで、平均が 3〜6ms 長くなることがある。
# 上限を超えると、サーバーと環境のどちらが遅いのかを分けられない。
# そのときは、期待値の元にしない。不合格を合格にするために広げない
# 範囲の中なら、どちらが遅いのかは分けずに合格にする。
# サーバーが 5ms まで遅くなっても見つけられない
readonly overload_latency_ms=100
readonly overload_mean_limit_ms=105
# 送った件数が /metrics にそろうまで待つ上限 (秒)
readonly count_timeout=10

# 数え落としの確認で送る件数、1 秒に送る件数、接続の数。
# simulate_switch は、ここから計算する
# 期待値の 1400ms と 1900ms、slow_min と slow_max は、この値から決めた数。
# 変えたら計算し直す
readonly omission_count=6000
readonly omission_rate=100
readonly omission_connections=10
# 限界を超えたときの確認で送る件数、1 秒に送る件数、接続の数。
# 期待値も、ここから計算する
readonly overload_count=6000
readonly overload_rate=200
readonly overload_connections=10

# 数え落としの確認で、遅延を変えるまでの時間と、変えておく時間 (秒)
readonly switch_after=20
readonly switch_seconds=2
# 遅延を戻す呼び出しを早める時間 (秒)。
# プロセスの起動が遅れても、2 秒を大きく超えないようにする
# 10 本の接続は、2 秒後まですべて塞がっている。
# 1.2〜2.0 秒のどこで戻しても、結果は変わらない
readonly switch_overhead=0.15
# 1000ms 待つ件数の範囲。
# 変えている間に、10 本の接続が 2 件ずつ受けるので、20 件になる。
# 2 秒を超えると、10ms ごとに 1 件ずつ、次の 1000ms を受ける接続が増える。
# 3 件までなら p99 は 30ms ほどしか変わらない。
# 6 件になると、p99.9 が約 2800ms に跳ぶ
readonly slow_min=20
readonly slow_max=23

# ほかの処理の CPU がこの割合 (1 コアで 100) 以上なら、重い処理とみなす
readonly busy_container_percent=50
readonly busy_process_percent=100

# 合格にしない理由を出して、残りの確認を続ける
fail() {
  echo "不合格: $1" >&2
  echo "$1" >> "$dir/failures.txt"
}

# oha の合否を決められない理由を出して、残りの確認を続ける。
# 不合格とは分けて、まとめに出す
leave_undecided() {
  echo "決められない: $1" >&2
  echo "$1" >> "$dir/undecided.txt"
}

# 前で sleep を動かすと、終わるまで trap が動かない
pause() {
  sleep "$1" &
  wait "$!"
}

# 今の時刻 (秒)。date は、macOS では 1 秒より細かく出せない
now() {
  jq --null-input now
}

# 管理 API に、メソッド $1、パス $2、本文 $3 を送る。
# ステータスが $4 かを確かめる
admin() {
  local status
  status="$(curl --disable --silent --show-error --noproxy '*' --max-time 5 \
    --request "$1" --data "$3" --output "$dir/admin-response.txt" --write-out '%{http_code}' \
    "http://$admin_address$2")"
  if [ "$status" != "$4" ]; then
    echo "$1 $2 $3 の応答が $4 ではない: $status" >&2
    cat "$dir/admin-response.txt" >&2
    exit 1
  fi
}

# targets を省くと、予約やギルドなどの DB の記録も初期状態に戻る
reset_settings() {
  admin POST /admin/reset '{"targets":["clock","random","latency","faults"]}' 204
}

set_item_latency() {
  admin PUT /admin/latency "{\"endpoint\":\"GET $item_route\",\"min_ms\":$1,\"max_ms\":$2}" 200
}

# /metrics の応答 $1 が、最後まで届いていて、どの行にも数の値があるかを確かめる
check_metrics() {
  awk '
    $1 == "#" { if ($2 == "TYPE") type[$3] = 1; next }
    NF != 2 || $2 !~ /^[0-9]+([.][0-9]+)?$/ { print "値を読めない行がある: " $0; bad = 1; next }
    $1 == "ghost_node_http_connections" { connections = 1 }
    $1 == "ghost_node_http_connections_accepted_total" { accepted = 1 }
    END {
      n = split("ghost_node_http_requests_total ghost_node_http_request_duration_seconds", names, " ")
      for (i = 1; i <= n; i++) if (!(names[i] in type)) { print "系列の宣言がない: " names[i]; bad = 1 }
      if (!connections) { print "系列がない: ghost_node_http_connections"; bad = 1 }
      if (!accepted) { print "系列がない: ghost_node_http_connections_accepted_total"; bad = 1 }
      exit bad
    }' "$1" >&2
}

fetch_metrics() {
  curl --disable --silent --show-error --fail --noproxy '*' --max-time 5 \
    --output "$1" "http://$admin_address/metrics"
  check_metrics "$1"
}

# /metrics の 2 つのファイル $1 と $2 の間に増えた件数を出す。
# 増えた系列ごとに、「メソッド パス ステータス 件数」の形にする。
# 前になかった系列は 0 とみなす
request_increases() {
  awk '
    index($1, "ghost_node_http_requests_total{") != 1 { next }
    { split($1, label, "\""); key = label[2] " " label[4] " " label[6] }
    part == "before" { before[key] = $2; next }
    $2 != before[key] + 0 { printf "%s %d\n", key, $2 - before[key] }
  ' part=before "$1" part=after "$2" | LC_ALL=C sort
}

# /metrics の 2 つのファイル $1 と $2 の間に受け付けた、接続の数を出す
accepted_increase() {
  awk '
    $1 == "ghost_node_http_connections_accepted_total" { accepted[part] = $2 }
    END { printf "%d\n", accepted["after"] - accepted["before"] }' part=before "$1" part=after "$2"
}

# アイテムの API の 200 のうち、0.5 秒より長くかかった件数の増分を出す。
# $1 と $2: /metrics のファイル
slow_increase() {
  awk -v labels="{method=\"GET\",endpoint=\"$item_route\",status=\"200\"" '
    index($1, labels) == 0 { next }
    index($1, "ghost_node_http_request_duration_seconds_count{") == 1 { count[part] = $2; found_count = 1 }
    index($1, "ghost_node_http_request_duration_seconds_bucket{") == 1 && index($1, "le=\"0.5\"") { fast[part] = $2; found_fast = 1 }
    END {
      if (!found_count || !found_fast) { print "0.5 秒の区間か、件数の行がない" > "/dev/stderr"; exit 1 }
      printf "%d\n", (count["after"] - fast["after"]) - (count["before"] - fast["before"])
    }' part=before "$1" part=after "$2"
}

# アイテムの API の 200 の、1 件の平均の時間 (ミリ秒) を出す。
# sum と count の増分から計算する
# $1 と $2: /metrics のファイル。前になかった系列は 0 とみなす
item_mean_ms() {
  awk -v labels="{method=\"GET\",endpoint=\"$item_route\",status=\"200\"}" '
    $1 == "ghost_node_http_request_duration_seconds_sum" labels { sum[part] = $2; found_sum = (part == "after") }
    $1 == "ghost_node_http_request_duration_seconds_count" labels { count[part] = $2; found_count = (part == "after") }
    END {
      n = count["after"] - count["before"]
      if (!found_sum || !found_count || n <= 0) { print "平均を出せる行がない" > "/dev/stderr"; exit 1 }
      printf "%.6f\n", (sum["after"] - sum["before"]) * 1000 / n
    }' part=before "$1" part=after "$2"
}

# 測定 $1 を始め、oha を裏で動かす。続けて finish_stage で待つ
# $1: 名前、$2: 件数、$3: 接続の数。続き: oha の引数
# 時間ではなく件数を指定する。
# 時間で止めると、oha が途中でやめた件を、サーバーだけが数えることがある
# -t がないと、サーバーが応答しないときに、終わらずに待ち続ける
start_stage() {
  stage="$dir/$1"
  stage_name="$1"
  stage_count="$2"
  stage_connections="$3"
  shift 3
  echo "$stage_name: $stage_count 件、接続 $stage_connections 本 $*"
  fetch_metrics "$stage.before.prom"
  docker run --rm --name "$tool_name" --network "$network" --ulimit nofile=8192:8192 \
    "$oha_image" --no-tui --output-format json -t 10s -n "$stage_count" -c "$stage_connections" "$@" \
    "http://server:18080$item_path" > "$stage.json" 2> "$stage.err" &
  tool=$!
}

# oha が送り始めるまで待つ
wait_sending() {
  local deadline=$((SECONDS + 10)) connections
  while true; do
    fetch_metrics "$stage.poll.prom"
    connections="$(awk '$1 == "ghost_node_http_connections" { print $2 }' "$stage.poll.prom")"
    if [ "$connections" -gt 0 ]; then
      return
    fi
    if [ "$SECONDS" -ge "$deadline" ]; then
      echo "oha がつながらない: $stage.err" >&2
      cat "$stage.err" >&2
      exit 1
    fi
    pause 0.05
  done
}

# oha が終わるのを待ち、次のことを確かめる。
# すべて 200 か、件数が送った数と /metrics の増分の両方と合うか、
# 接続をつなぎ直していないか
finish_stage() {
  local status problem expected actual total deadline accepted
  wait "$tool" || {
    status=$?
    echo "oha が失敗した (終了コード $status): $stage.err" >&2
    cat "$stage.err" >&2
    exit "$status"
  }

  # 空のファイルを jq にそのまま読ませると、何も出さずに成功する。
  # そこで、input で読む
  # DOC: https://github.com/hatoo/oha/blob/v1.17.0/schema.json
  problem="$(jq --null-input --raw-output --argjson count "$stage_count" '
    input
    | if (.statusCodeDistribution | type) != "object" or (.errorDistribution | type) != "object" then
        error("oha の出力に、件数がない")
      elif .statusCodeDistribution != {"200": $count} or .errorDistribution != {} then
        "ステータス \(.statusCodeDistribution | tojson)、送信の失敗 \(.errorDistribution | tojson)"
      else empty end' "$stage.json")"
  if [ -n "$problem" ]; then
    fail "$stage_name の応答が、200 の $stage_count 件だけではない: $problem"
  fi

  # サーバーは、応答を書き終えたあとに数えるので、すぐに取ると足りないことがある
  expected="GET $item_route 200 $stage_count"
  deadline=$((SECONDS + count_timeout))
  while true; do
    fetch_metrics "$stage.after.prom"
    total="$(request_increases "$stage.before.prom" "$stage.after.prom" | awk '{ sum += $NF } END { printf "%d", sum }')"
    if [ "$total" -ge "$stage_count" ] || [ "$SECONDS" -ge "$deadline" ]; then
      break
    fi
    pause 0.1
  done
  # 遅れて増える、数えすぎも見つける
  pause 0.5
  fetch_metrics "$stage.after.prom"
  actual="$(request_increases "$stage.before.prom" "$stage.after.prom" | paste -s -d , -)"
  if [ "$actual" != "$expected" ]; then
    fail "$stage_name の /metrics の増分が、送った件数と違う (送った側: ${expected}、/metrics: ${actual:-なし})"
  fi

  # oha は、次を送る前に接続が切れていると、つなぎ直してから送る。
  # 失敗には数えない。
  # つなぎ直しの時間は百分位に混ざるので、受け付けた接続の数で見つける
  # 送る側は接続の数だけあり、それぞれが、最初の 1 件を送るときにつなぐ。
  # どの測定でも、すべてが 1 件は送る。
  # つなぎ直しがなければ、接続の数と等しくなる
  # - -q なし: 残りの件数を、送る側が 1 件ずつ取る。
  #   最初の応答を待つ間に、ほかのすべてが取る
  # - -q あり: 送る側は、待ち始めた順に 1 件ずつ受け取る。
  #   送り終えると列の最後に並ぶ
  # DOC: https://github.com/hatoo/oha/blob/v1.17.0/src/client.rs
  # DOC: https://docs.rs/crate/kanal/0.1.1/source/src/internal.rs
  accepted="$(accepted_increase "$stage.before.prom" "$stage.after.prom")"
  if [ "$accepted" -ne "$stage_connections" ]; then
    fail "$stage_name で受け付けた接続が、oha の接続の数と違う (oha: $stage_connections 本、/metrics の増分: $accepted 本)。多ければ、途中で切れてつなぎ直している"
  fi
  echo "| $stage_name | $stage_count | $(jq '.statusCodeDistribution["200"] // 0' "$stage.json") | ${actual:-なし} | $stage_connections | $accepted |" >> "$dir/counts-table.txt"
  write_measured
  sample_load "$stage_name のあと"
}

# oha の出力の、$1 (.latencyPercentiles のキーか total) をミリ秒で出す
# 百分位は、応答時間を小さい順に並べた、0 から数えて「件数 × 割合」番目の値
# DOC: https://github.com/hatoo/oha/blob/v1.17.0/src/result_data.rs
measured_ms() {
  jq --null-input --raw-output --arg key "$1" '
    input
    | (if $key == "total" then .summary.total else .latencyPercentiles[$key] end)
    | if type == "number" then . * 1000 * 1000 | round / 1000 else error("oha の出力に、\($key) がない") end' "$stage.json"
}

# 今の測定の百分位と全体の時間を、すべて表に残す
write_measured() {
  local key value row="| $stage_name |"
  for key in p50 p90 p99 p99.9 total; do
    value="$(measured_ms "$key")"
    row="$row $value |"
  done
  echo "$row" >> "$dir/measured-table.txt"
}

# 今の測定の $1 (p50 など) を、$2〜$3 ミリ秒の期待値と比べる。
# 決めた幅の中にあるかを確かめる
judge() {
  local value verdict low high
  value="$(measured_ms "$1")"
  read -r verdict low high <<< "$(awk -v value="$value" -v low="$2" -v high="$3" \
    -v percent="$tolerance_percent" -v ms="$tolerance_ms" '
    function slack(expected) { return (expected * percent / 100 > ms ? expected * percent / 100 : ms) }
    BEGIN {
      low -= slack(low); high += slack(high)
      printf "%s %.1f %.1f\n", (value + 0 >= low && value + 0 <= high ? "合格" : "不合格"), low, high
    }')"
  if [ "$verdict" != 合格 ]; then
    fail "$stage_name の $1 が、合格の範囲 ${low}〜${high}ms にない: ${value}ms"
  fi
  echo "| $stage_name | $1 | $([ "$2" = "$3" ] && echo "$2" || echo "${2}〜$3") | ${low}〜$high | $value | $verdict |" >> "$dir/judge-table.txt"
}

# 今の測定の、送った時刻から測った p99 が、上限未満かを確かめる
judge_sent_p99() {
  local value verdict
  value="$(measured_ms p99)"
  verdict="$(awk -v value="$value" -v limit="$sent_p99_limit_ms" \
    'BEGIN { print (value + 0 < limit + 0 ? "合格" : "不合格") }')"
  if [ "$verdict" != 合格 ]; then
    fail "$stage_name の p99 が、${sent_p99_limit_ms}ms 未満ではなく、予定の時刻から測った値と見分けられない: ${value}ms"
  fi
  echo "| $stage_name | p99 | 10 ほど | $sent_p99_limit_ms 未満 | $value | $verdict |" >> "$dir/judge-table.txt"
}

# 50〜150ms の 101 通りから一様に選ぶ。
# 149ms 以下は 100 / 101 = 99.01% で、p99 の位置に近い。
# そのため、p99 は、乱数の偏りで 149ms にも 150ms にもなる
verify_percentiles() {
  set_item_latency 50 150
  admin PUT /admin/random '{"seed":1}' 204
  start_stage percentiles 60000 100
  finish_stage
  judge p50 100 100
  judge p90 140 140
  judge p99 149 150
}

# 遅延を 1000ms に変え、2 秒後に戻す。呼び出しの前と後の時刻を残す
# 設定は、リクエストが届いたときのものが、最後まで使われる。
# 戻す前に届いた件は、戻したあとも待つ
switch_latency() {
  local started on_before on_after off_before off_after rest
  wait_sending
  started="$(now)"
  pause "$switch_after"
  on_before="$(now)"
  set_item_latency 1000 1000
  on_after="$(now)"
  rest="$(jq --null-input --argjson from "$on_before" --argjson seconds "$switch_seconds" \
    --argjson overhead "$switch_overhead" '[$from + $seconds - $overhead - now, 0] | max')"
  pause "$rest"
  off_before="$(now)"
  set_item_latency 10 10
  off_after="$(now)"
  # サーバーが設定を変えた時刻は、呼び出しの前と後の間にある
  switch_row="$(awk -v start="$started" -v a="$on_before" -v b="$on_after" -v c="$off_before" -v d="$off_after" \
    'BEGIN { printf "%.3f %.3f %.3f\n", a - start, c - b, d - a }')"
}

# 遅延を $1 秒だけ 1000ms にしたときの値を計算する。
# 計算するのは、予定の時刻から測った p99、p99.9 (ミリ秒) と、1000ms 待つ件数。
# $2: 変えてから、次のリクエストの予定までの時間 (秒)。
# 10ms ごとに送るので、0〜0.01
# 届いた順に、いちばん早く空く接続で送る。送ったときの遅延を、最後まで使う
simulate_switch() {
  awk -v seconds="$1" -v phase="$2" -v after="$switch_after" -v total="$omission_count" \
    -v rate="$omission_rate" -v connections="$omission_connections" 'BEGIN {
    on = after - phase
    for (i = 0; i < total; i++) {
      planned = i / rate; first = 0
      for (c = 1; c < connections; c++) if (free[c] < free[first]) first = c
      sent = (free[first] > planned ? free[first] : planned)
      slow = (sent >= on && sent < on + seconds)
      count += slow
      free[first] = sent + (slow ? 1 : 0.01)
      printf "%.3f %d\n", (free[first] - planned) * 1000, count
    }
  }' | LC_ALL=C sort -n | awk -v total="$omission_count" '
    # 百分位の位置は、measured_ms のコメントと同じ。
    # NR は 1 から数えるので、1 を足す
    BEGIN { p99_row = int(total * 99 / 100) + 1; p999_row = int(total * 999 / 1000) + 1 }
    # 1000ms 待った件数の累計は、並べ替えたあとの最大を使う
    { if ($2 > count) count = $2 }
    NR == p99_row { p99 = $1 }
    NR == p999_row { p999 = $1 }
    END { printf "%.0f %.0f %d\n", p99, p999, count }'
}

# 遅延を変えた時間のずれと、それが p99 と p99.9 に与える幅を表に残す。
# ずれが大きければ合格にしない
judge_switch() {
  local start shortest longest slow seconds phase
  read -r start shortest longest <<< "$switch_row"
  slow="$(slow_increase "$stage.before.prom" "$stage.after.prom")"
  for seconds in "$shortest" "$longest"; do
    for phase in 0 0.009; do
      simulate_switch "$seconds" "$phase"
    done
  done > "$stage.simulated.txt"
  awk -v name="$stage_name" -v start="$start" -v shortest="$shortest" -v longest="$longest" -v slow="$slow" '
    { for (i = 1; i <= 3; i++) { if (NR == 1 || $i < low[i]) low[i] = $i; if (NR == 1 || $i > high[i]) high[i] = $i } }
    END {
      printf "| %s | %s | %s〜%s | %d | %d〜%d | %d〜%d | %d〜%d |\n", name, start, shortest, longest, slow,
        low[3], high[3], low[1], high[1], low[2], high[2]
    }' "$stage.simulated.txt" >> "$dir/switch-table.txt"
  if [ "$slow" -lt "$slow_min" ] || [ "$slow" -gt "$slow_max" ]; then
    fail "$stage_name で、1000ms 待った件数が ${slow_min}〜$slow_max 件ではない: $slow 件。遅延を変えた時間がずれたので、測り直しが要る"
  fi
}

# 変えたあとに届いた 20 件が 1000ms 待ち、ほかの件は、空く接続を待つ。
# 待ちは、予定の時刻から測ったときだけに出る。
# 送った時刻から測ると、遅いのは 6000 件のうち 20 件だけになる。
# p99 は 10ms ほどになる
verify_omission() {
  set_item_latency 10 10
  start_stage omission-corrected "$omission_count" "$omission_connections" -q "$omission_rate" --latency-correction
  switch_latency
  finish_stage
  judge_switch
  judge p99 1400 1400
  judge p99.9 1900 1900

  start_stage omission-uncorrected "$omission_count" "$omission_connections" -q "$omission_rate"
  switch_latency
  finish_stage
  judge_switch
  judge_sent_p99
}

# 毎秒 200 件を接続 10 本で 6000 件送る。
# /metrics の 1 件の平均が範囲の中なら、期待値を計算し、
# overload_decided を true にする。
# 期待値は、overload_p50、overload_p99、overload_total (ミリ秒) に入れる。
# 上限を超えたら、1 回だけ測り直す
# 平均は、この測定の前と後の /metrics の差から出す。ほかの測定の件は入らない。
# 499 などの、200 以外の件が 1 件でもあれば、finish_stage が不合格にする
# $1: 名前。続き: oha の引数
# 接続 10 本では、1 秒に 10 ÷ L 件しか終わらない。
# k 番目の件は、L ÷ 10 秒ごとに終わり、1 ÷ 200 秒ごとに予定される。
# 遅れは k × (L ÷ 10 − 1 ÷ 200) 秒になる
measure_overload() {
  local name="$1" attempt mean verdict
  shift
  overload_decided=false
  # 1 回目に見つけた重い処理は、ほかの測定にも重なったかもしれない。
  # 測り直しても合格にしない
  for attempt in "$name" "$name-retry"; do
    start_stage "$attempt" "$overload_count" "$overload_connections" -q "$overload_rate" "$@"
    finish_stage
    mean="$(item_mean_ms "$stage.before.prom" "$stage.after.prom")"
    verdict="$(awk -v mean="$mean" -v low="$overload_latency_ms" -v high="$overload_mean_limit_ms" \
      'BEGIN { print (mean + 0 < low + 0 ? "短い" : (mean + 0 > high + 0 ? "長い" : "範囲の中")) }')"
    echo "| $stage_name | $mean | ${overload_latency_ms}〜$overload_mean_limit_ms | $verdict |" >> "$dir/mean-table.txt"
    if [ "$verdict" != 長い ]; then
      break
    fi
    echo "$stage_name の 1 件の平均が ${overload_mean_limit_ms}ms を超えたので、oha の合否は決められない: ${mean}ms" >&2
  done

  if [ "$verdict" = 短い ]; then
    fail "$stage_name の /metrics の 1 件の平均が、設定した遅延 ${overload_latency_ms}ms より短い: ${mean}ms"
    return
  fi
  if [ "$verdict" = 長い ]; then
    leave_undecided "$name は、測り直しても /metrics の 1 件の平均が ${overload_mean_limit_ms}ms を超えたので、oha の合否は決められない: 2 回目は ${mean}ms"
    return
  fi
  read -r overload_p50 overload_p99 overload_total <<< "$(awk -v ms="$mean" -v total="$overload_count" -v rate="$overload_rate" \
    -v connections="$overload_connections" 'BEGIN {
    step = ms / connections - 1000 / rate
    printf "%.1f %.1f %.1f\n", total * 50 / 100 * step, total * 99 / 100 * step, total * ms / connections
  }')"
  overload_decided=true
}

verify_overload() {
  set_item_latency "$overload_latency_ms" "$overload_latency_ms"
  # 限界より少なく送り、/metrics を使わずに、oha の値を設定した遅延と直接比べる
  start_stage overload-base 1500 10 -q 50
  finish_stage
  judge p50 "$overload_latency_ms" "$overload_latency_ms"

  measure_overload overload-corrected --latency-correction
  if [ "$overload_decided" = true ]; then
    judge p50 "$overload_p50" "$overload_p50"
    judge p99 "$overload_p99" "$overload_p99"
    judge total "$overload_total" "$overload_total"
  fi

  measure_overload overload-uncorrected
  if [ "$overload_decided" = true ]; then
    judge total "$overload_total" "$overload_total"
  fi
}

# 測るサーバーと DB のほかに動いている重い処理を busy に入れる。
# load average などは load.txt に残す。$1: いつ見たか
# 一度でもあれば、disturbed を true にする
# まとめは公開するので、コンテナとプロセスの名前は、まとめに書かない
sample_load() {
  local own toolchain containers container_cpu process_cpu
  # /workspace は、ビルドとテストの道具のコンテナがリポジトリをマウントする場所
  toolchain="$(docker ps --filter volume=/workspace --format 'ビルドかテストのコンテナ {{.Names}}')"
  own="$(docker compose ps --quiet | paste -s -d , -)"
  docker stats --no-stream --format '{{.ID}} {{.CPUPerc}} {{.Name}}' > "$dir/stats.txt"
  containers="$(awk -v own="$own" 'index(own, $1) == 0 { sub(/%/, "", $2); print $2, $3 }' "$dir/stats.txt")"
  # 1 回目の値は起動してからの平均なので、2 回目を使う。
  # イメージのビルドは docker stats に出ない。
  # Docker の仮想マシンのプロセスの CPU には出る
  top -l 2 -s 2 -n 10 -o cpu -stats cpu,command > "$dir/top.txt"
  container_cpu="$(awk 'NF { sum += $1 } END { printf "%.1f", sum }' <<< "$containers")"
  process_cpu="$(awk '$1 == "%CPU" { header++; next } header == 2 && NF && !found { print $1; found = 1 }' "$dir/top.txt")"
  busy="$(
    echo "$toolchain"
    awk -v limit="$busy_container_percent" '
      { sum += $1; line[NR] = $0 }
      END { if (sum >= limit) for (i = 1; i <= NR; i++) print "コンテナ", line[i] }' <<< "$containers"
    awk -v limit="$busy_process_percent" '
      $1 == "%CPU" { header++; next }
      header == 2 && $1 >= limit { print "プロセス", $0 }' "$dir/top.txt"
  )"
  busy="$(sed '/^$/d' <<< "$busy")"
  if [ -n "$busy" ]; then
    disturbed=true
  fi
  echo "| $1 | $(sysctl -n vm.loadavg | tr -d '{}' | xargs) | $container_cpu% | $process_cpu% | $([ -n "$busy" ] && echo あり || echo なし) |" >> "$dir/load.txt"
}

# ほかの重い処理があれば、名前を出して 1 で終わる。$1: いつ見たか
require_idle() {
  sample_load "$1"
  if [ -n "$busy" ]; then
    echo "ほかの重い処理が動いているので、測らない:" >&2
    echo "$busy" >&2
    exit 1
  fi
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
| 測ったサーバーのイメージ | $server_image |
| 作業ツリーの HEAD | $(git rev-parse HEAD) |
| 作業ツリーの変更 | ${changes:-なし} |
| 送る場所 | サーバーと同じ Docker のネットワークのコンテナ (接続は使い回す) |
| 道具 | \`${oha_image%@*}\` |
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
  if [ -s "$dir/undecided.txt" ]; then
    echo
    sed 's/^/- /' "$dir/undecided.txt"
  fi
  printf '\n## 測った条件\n\n'
  write_conditions
  printf '\n測るサーバーと DB のほかに動いていたもの。\n\n'
  echo "| いつ | load average | ほかのコンテナの CPU の合計 | CPU が最大のプロセス | 重い処理 |"
  echo "| --- | --- | --- | --- | --- |"
  cat "$dir/load.txt"
  printf '\n## 期待値との比較 (ms)\n\n'
  echo "合格の範囲は、期待値から $tolerance_percent% か ${tolerance_ms}ms の大きいほう以内。\`omission-uncorrected\` の p99 だけは、測り方を見分けるための仮の上限と比べる。\`total\` は、送り終わりまでの時間。"
  echo "\`overload-corrected\` と \`overload-uncorrected\` の期待値は、同じ測定の間の /metrics の 1 件の平均から計算した。"
  echo
  echo "- 1 件ずつ送ったときの /metrics の時間は、\`just verify-latency\` が curl の値と比べている。並列に送ったときに、/metrics と oha が同じ向きに同じだけ間違えていると、見つけられない。"
  echo "- 平均が ${overload_latency_ms}〜${overload_mean_limit_ms}ms なら、サーバーと環境のどちらが遅いのかは分けずに合格にする。限界を超えて送ったときだけサーバーが少し遅くなっても、この範囲の中なら見つけられない。"
  echo "- \`overload-corrected\` の p50 は、前半の $((overload_count / 2)) 件の速さで決まるが、期待値は $overload_count 件の平均から計算している。p50 だけが外れ、p99 と \`total\` が合うなら、測る途中で 1 件の時間が変わった疑いがある。この記録だけでは、oha の誤りと見分けられない。"
  printf '\n| 測定 | 項目 | 期待値 | 合格の範囲 | 測った値 | 判定 |\n| --- | --- | --- | --- | --- | --- |\n'
  cat "$dir/judge-table.txt"
  printf '\n## 限界を超えて送った間の、/metrics の 1 件の平均 (ms)\n\n'
  echo "${overload_latency_ms}ms より短ければ不合格。${overload_mean_limit_ms}ms を超えると、サーバーと環境のどちらが遅いのかを分けられず、oha の合否を決められないので、1 回だけ測り直す。測り直したものは \`-retry\` を付け、1 回目の値も残す。"
  printf '\n| 測定 | 平均 | 期待値の元にする範囲 | 結果 |\n| --- | --- | --- | --- |\n'
  cat "$dir/mean-table.txt"
  printf '\n## 測ったすべての値 (ms)\n\n'
  echo "\`corrected\` は予定の時刻から、\`uncorrected\` とほかは送った時刻から測った。\`uncorrected\` の百分位は、\`omission-uncorrected\` の p99 のほかは、判定に使わない。"
  printf '\n| 測定 | p50 | p90 | p99 | p99.9 | total |\n| --- | --- | --- | --- | --- | --- |\n'
  cat "$dir/measured-table.txt"
  printf '\n## 遅延を変えた時間のずれ\n\n'
  echo "計算した値は、1000ms にしていた時間がこの幅のどこかだったときの、予定の時刻から測った値の幅。"
  echo "待った件数は、/metrics で 0.5 秒より長くかかった件数。${slow_min}〜$slow_max 件でなければ、合格にしない。"
  printf '\n| 測定 | 始めてから変えるまで (秒) | 1000ms にしていた時間 (秒) | 待った件数 | 計算した件数 | 計算した p99 (ms) | 計算した p99.9 (ms) |\n'
  echo "| --- | --- | --- | --- | --- | --- | --- |"
  cat "$dir/switch-table.txt"
  printf '\n## 件数と接続\n\n'
  echo "受け付けた接続は、/metrics の増分。oha の接続の数より多ければ、途中で切れてつなぎ直している。"
  printf '\n| 測定 | 送った件数 | oha が受けた 200 | /metrics の増分 | oha の接続 | 受け付けた接続 |\n| --- | --- | --- | --- | --- | --- |\n'
  cat "$dir/counts-table.txt"
}

# 片付けの docker を動かす。$1: 出力を足すファイル。続き: docker の引数
# docker は INT を自分で受ける。
# こちらで無視しても、もう一度 Ctrl-C を押すと途中で終わる。
# プロセスのグループを分け、届かせない
run_detached_docker() {
  local output="$1"
  shift
  set -m
  docker "$@" >> "$output" 2>&1 < /dev/null &
  set +m
  wait "$!"
}

# 片付けの途中で、画面に 1 行出す。
# 出せなかった行は bash に残り、次に書くファイルに混ざる。
# サブシェルで出して、これを防ぐ
show() {
  (echo "$1" 2> /dev/null) >&2
}

cleanup() {
  local status=$? log="$dir/cleanup.log" failed=false pid
  # 出力を tee に渡しているときに Ctrl-C で止めると、tee が先に終わる。
  # すると、書き込みで SIGPIPE を受ける。
  # 書き込みの失敗でも途中で終わらないようにし、コマンドの出力はファイルに残す
  trap '' INT TERM HUP PIPE
  set +e
  # 止まる前に出せなかった行が bash に残っていれば、捨てる
  echo -n > /dev/null
  # oha は SIGTERM では終わらないことがある。
  # docker run を先に止めようとすると、待ち続ける
  run_detached_docker "$log" rm --force "$tool_name"
  for pid in $(jobs -pr); do
    kill -TERM "$pid" 2>> "$log"
    wait "$pid" 2>> "$log"
  done
  # docker run がコンテナを作る途中だったときのために、もう一度消す
  run_detached_docker "$log" rm --force "$tool_name"

  run_detached_docker "$dir/server.log" compose logs --no-color server
  if [ -n "$server_was_running" ] && [ -n "$admin_address" ]; then
    # admin は失敗すると exit するので、サブシェルで動かす
    if ! (reset_settings) >> "$log" 2>&1; then
      failed=true
      show "設定を初期状態に戻せない。just server-up などで、サーバーを起動し直す: $log"
    fi
  fi
  # 片方を消せなくても、もう片方を消す
  if [ -z "$server_was_running" ] && ! run_detached_docker "$log" compose down server; then
    failed=true
    show "起動したサーバーのコンテナを消せない。just server-down で消す: $log"
  fi
  if [ -z "$db_was_running" ] && ! run_detached_docker "$log" compose down db; then
    failed=true
    show "起動した DB のコンテナを消せない。just db-down で消す: $log"
  fi
  # macOS の bash 3.2 では、変数の誤りで止まると、ここに 0 で来る。
  # 最後まで進んだときだけ 0 にする
  if [ "$status" -eq 0 ] && { [ "$failed" = true ] || [ "$passed" = false ]; }; then
    status=1
  fi
  exit "$status"
}

start_server() {
  local status
  scripts/db-up.sh
  docker compose up --build --wait server || {
    status=$?
    echo "サーバーを起動できない。サーバーのログ:" >&2
    docker compose logs --no-color --no-log-prefix server >&2 || true
    exit "$status"
  }
  server="$(docker compose ps --quiet server)"
  admin_address="$(docker compose port server 19090)"
  server_image="$(docker inspect --format '{{.Image}}' "$server")"
  network="$(docker inspect --format '{{range $name, $_ := .NetworkSettings.Networks}}{{println $name}}{{end}}' "$server" | head -n 1)"
}

# 判定を出す。上にあるものほど優先する
decide_verdict() {
  if [ -s "$dir/failures.txt" ]; then
    echo 不合格
    return
  fi
  if [ -s "$dir/undecided.txt" ]; then
    echo "合格にしない。oha の合否を決められない測定がある"
    return
  fi
  if [ "$disturbed" = true ]; then
    echo "合格にしない。途中で重い処理が始まったので、測り直しが要る"
    return
  fi
  echo 合格
}

main() {
  local verdict
  if [ "$#" -ne 0 ]; then
    echo "使い方: scripts/verify-expected-values.sh" >&2
    exit 1
  fi

  started_at="$(date '+%Y-%m-%d %H:%M:%S %z')"
  dir="tmp/logs/verify-expected-values/$(date +%Y%m%d-%H%M%S)"
  mkdir -p "$dir"
  tool_name="ghost-node-expected-$$"
  admin_address=""
  disturbed=false
  passed=false
  require_idle 起動の前
  server_was_running="$(docker compose ps --quiet --status running server)"
  db_was_running="$(docker compose ps --quiet --status running db)"

  trap cleanup EXIT
  # 書かないと、Ctrl-C で止めたときに、終了コードが 0 になることがある
  trap 'exit 130' INT
  trap 'exit 143' TERM
  trap 'exit 129' HUP
  # 書かないと、tee が先に終わったときに、cleanup を通らずに終わる
  trap 'exit 141' PIPE

  # 取得の通信と展開が、測定に重ならないようにする
  docker pull --quiet "$oha_image"
  start_server
  require_idle 測る前
  reset_settings

  verify_percentiles
  verify_omission
  verify_overload
  reset_settings

  verdict="$(decide_verdict)"
  write_summary "$verdict" > "$dir/summary.md"
  cat "$dir/summary.md"
  echo
  echo "記録: $dir"
  if [ "$verdict" != 合格 ]; then
    exit 1
  fi
  passed=true
}

cd "$(dirname "${BASH_SOURCE[0]}")/.."

# source で読むと、測らずに関数だけを使える
if [ "${BASH_SOURCE[0]}" = "$0" ]; then
  main "$@"
fi
