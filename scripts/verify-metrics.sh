#!/usr/bin/env bash
# GET /metrics の値が、送ったリクエストと一致するかを確かめる。
# 見るのは、件数、時間、注入した失敗の数、接続の累計。
# PostgreSQL とサーバー (release のビルド) を起動する。
# 同じネットワークのコンテナの oha から、件数を決めて送る。
# 送る前と後の /metrics の差が、送った側の件数と 1 件でも違えば不合格にする。
# 接続の累計は、送り方から決まる本数と比べる。
#   1. 200、304、400、401、404 を混ぜて、1 件ずつ送る
#   2. 100 並列で 10 万件送る
#   3. 1 件ずつ送り、平均の時間を、注入なしと 100ms の固定で比べる
#   4. 遅延を 50〜150ms にし、区間ごとの件数を確かめる
#   5. database、store、room_allocator の障害の数を確かめる。
#      受け取った 500 と 503 の数と比べる
#   6. 管理 API を呼んでも増えないことを確かめる。
#      処理の途中で時刻を変えても、時間が乱れないことも確かめる
#   7. 途中で切った 10 件が、499 で数えられることを確かめる。
#      パスの壊れた % が、other と unmatched の 400 で数えられることも確かめる
# 7 だけは、Mac のホストの curl で送る。
# oha では、1 件ずつ切ることと、壊れた % を送ることができない。
# 起動のあと、2 分ほどかかる。
# ほかの重い処理が動いていたら、測らずに 1 で終わる。
# 測っている間に、負荷用のポートにほかから送ると、その件数もずれとして出る。
# 時刻、乱数、遅延、障害の設定は、始める前と終わりに初期状態に戻す。
# DB のデータは変えない。
# 起動したコンテナは、終わったときと、途中で止めたときに消す。
# 始める前から動いていたものは残す。
# ただし、サーバーは、この作業ツリーのイメージで作り直す。設定も初期状態に戻す。
# 前のイメージと設定には戻さない。
# 生の値、サーバーのログ、まとめ (summary.md) を残す。
# 場所は tmp/logs/verify-metrics/<日時>/。
# Mac で動かす。先に just db-load all でデータを入れておく。
# user-1 がルームにいると、5 が不合格になる。
# just/verify.just の verify-metrics から呼ぶ。
# 使い方: scripts/verify-metrics.sh
# jq の式の中の $ は、jq が展開する
# shellcheck disable=SC2016
set -euo pipefail

# タグとダイジェストは一緒に変える
# ダイジェストは、複数の CPU をまとめた索引のもの
readonly oha_image=ghcr.io/hatoo/oha:1.17.0@sha256:9e8cd7468794d692acda410de42738aa1d2fa0268a5c56d1d58581874ee2b0eb

readonly item_path=/v1/master/items/1001
readonly item_route='/v1/master/items/{item_id}'

# 送った件数がそろうまで待つ上限 (秒)
readonly count_timeout=10
# 50〜150ms の 1000 件のうち、次の区間に入る件数の合格の範囲。
# 区間は、0.05〜0.1 秒と 0.1〜0.15 秒。
# 101 通りから一様に選ぶので、どちらも平均 495 件、標準偏差 16 件になる。
# ちょうど 150ms を選んだ件 (平均 10 件) は、次の区間に入る。
# 応答を書く時間が足されるため
readonly half_min=420
readonly half_max=570
readonly over_max=50
# ほかの処理の CPU がこの割合 (1 コアで 100) 以上なら、重い処理とみなす
readonly busy_container_percent=50
readonly busy_process_percent=100

# 合格にしない理由を出して、残りの確認を続ける
fail() {
  echo "不合格: $1" >&2
  echo "$1" >> "$dir/failures.txt"
}

# 前で sleep を動かすと、終わるまで trap が動かない
pause() {
  sleep "$1" &
  wait "$!"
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
      n = split("ghost_node_http_requests_total ghost_node_http_request_duration_seconds ghost_node_fault_injections_total", names, " ")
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

# 今開いている、負荷用の接続の数を connections に入れる
# $() の中では set -e が効かず、取得の失敗を見落とすので、値を出力しない
read_connections() {
  fetch_metrics "$stage.poll.prom"
  connections="$(awk '$1 == "ghost_node_http_connections" { print $2 }' "$stage.poll.prom")"
}

# /metrics の 2 つのファイル $1 と $2 の間に増えた、リクエストの件数の合計を出す
total_increase() {
  awk '
    index($1, "ghost_node_http_requests_total{") == 1 { sum += (part == "after" ? $2 : -$2) }
    END { printf "%d\n", sum }' part=before "$1" part=after "$2"
}

# 期待する件数のファイル $1 と、/metrics の $2 と $3 の差を比べる。
# すべての系列を見る
# 期待と実際のどちらかだけにある系列も出す。前になかった系列は 0 とみなす
# 出す行は、次の 3 つのどれか
# 「requests GET パス ステータス 期待 実際 ok か ng」
# 「faults 対象 種類 期待 実際 ok か ng」
# 「connections accepted 期待 実際 ok か ng」
compare_counts() {
  awk '
    { key = "" }
    part == "expected" { key = $1; for (i = 2; i < NF; i++) key = key " " $i; expected[key] += $NF; seen[key] = 1; next }
    index($1, "ghost_node_http_requests_total{") == 1 { split($1, label, "\""); key = "requests " label[2] " " label[4] " " label[6] }
    index($1, "ghost_node_fault_injections_total{") == 1 { split($1, label, "\""); key = "faults " label[2] " " label[4] }
    $1 == "ghost_node_http_connections_accepted_total" { key = "connections accepted" }
    key == "" { next }
    { actual[key] += (part == "after" ? $2 : -$2); seen[key] = 1 }
    END {
      for (key in seen)
        if (expected[key] + 0 != 0 || actual[key] + 0 != 0)
          printf "%s %d %d %s\n", key, expected[key], actual[key], (expected[key] + 0 == actual[key] + 0 ? "ok" : "ng")
    }' part=expected "$1" part=before "$2" part=after "$3" | LC_ALL=C sort
}

# /metrics のファイル $1 の中で、次のことを、すべての系列で確かめる。
# ヒストグラムの _count と +Inf の区間が、requests_total と同じか。
# 区間の累計が減らないか。違う系列だけを出す
find_histogram_errors() {
  awk '
    # 名前とラベルに分け、le を除いたラベルで、同じ系列の値をまとめる
    {
      brace = index($1, "{")
      if (!brace) next
      name = substr($1, 1, brace - 1); labels = substr($1, brace + 1); sub(/}$/, "", labels)
    }
    name == "ghost_node_http_requests_total" { total[labels] = $2 }
    name == "ghost_node_http_request_duration_seconds_count" { count[labels] = $2 }
    name == "ghost_node_http_request_duration_seconds_sum" { sum[labels] = $2 }
    name == "ghost_node_http_request_duration_seconds_bucket" {
      infinite = (labels ~ /,le="[+]Inf"$/)
      sub(/,le="[^"]*"$/, "", labels)
      if ($2 + 0 < last[labels] + 0) print labels ": 区間の累計が減っている"
      last[labels] = $2
      if (infinite) inf[labels] = $2
    }
    END {
      for (labels in total) {
        if (!(labels in count) || !(labels in inf) || !(labels in sum)) print labels ": ヒストグラムの行が足りない"
        else if (count[labels] != total[labels] || inf[labels] != total[labels])
          print labels ": requests_total は " total[labels] "、_count は " count[labels] "、+Inf は " inf[labels]
      }
      for (labels in count) if (!(labels in total)) print labels ": requests_total の行がない"
    }' "$1"
}

# 確かめる項目 $1 を始める。送る前の /metrics を取る
begin_stage() {
  stage="$dir/$1"
  stage_name="$1"
  echo "$1"
  : > "$stage.expected.txt"
  fetch_metrics "$stage.before.prom"
}

# 増えるはずの件数を足す。続き: compare_counts と同じ系列の名前と、件数
expect() {
  echo "$*" >> "$stage.expected.txt"
}

# 送った件数が /metrics にそろうのを待ち、差を比べる
# サーバーは、応答を書き終えたあとに数える。
# 相手が切ったリクエストは、注入した遅延が終わってから数える。
# すぐに取ると足りないことがある
finish_stage() {
  local expected actual deadline key errors
  expected="$(awk '$1 == "requests" { sum += $NF } END { printf "%d", sum }' "$stage.expected.txt")"
  deadline=$((SECONDS + count_timeout))
  while true; do
    fetch_metrics "$stage.poll.prom"
    actual="$(total_increase "$stage.before.prom" "$stage.poll.prom")"
    if [ "$actual" -ge "$expected" ] || [ "$SECONDS" -ge "$deadline" ]; then
      break
    fi
    pause 0.1
  done
  # 遅れて増える、数えすぎも見つける
  pause 0.5
  fetch_metrics "$stage.after.prom"

  compare_counts "$stage.expected.txt" "$stage.before.prom" "$stage.after.prom" > "$stage.counts.txt"
  if [ "$expected" -gt 0 ] && [ ! -s "$stage.counts.txt" ]; then
    fail "$stage_name で、比べる件数がない"
  fi
  while read -r key; do
    [ -z "$key" ] || fail "$stage_name の件数が違う (系列、送った側、/metrics): ${key% ng}"
  done <<< "$(awk '$NF == "ng"' "$stage.counts.txt")"
  awk -v name="$stage_name" '
    {
      key = $2; for (i = 3; i <= NF - 3; i++) key = key " " $i
      printf "| %s | %s | %s | %s | %s |\n", name, ($1 == "faults" ? "障害" : $1 == "connections" ? "接続" : "リクエスト"), key, $(NF - 2), $(NF - 1)
    }' "$stage.counts.txt" >> "$dir/counts-table.txt"

  errors="$(find_histogram_errors "$stage.after.prom")"
  if [ -n "$errors" ]; then
    echo "$errors" >&2
    fail "$stage_name のあとの /metrics で、ヒストグラムと件数が合わない: $(head -n 1 <<< "$errors")"
  fi
}

# パス $2 に、oha のコンテナから $3 件を $4 並列で送る。
# 裏で動かすので、続けて wait_oha で待つ
# $1: 出力の名前。続き: oha の引数
# 時間ではなく件数を指定する。
# 時間で止めると、oha が途中でやめた件を、サーバーだけが数えることがある
# 開く接続は、並列数と件数の少ないほうになる。
# oha は、次を送る前に切れていた接続を、エラーにせずにつなぎ直す。
# サーバーが使い回しの接続を閉じたことは、接続の累計にだけ出る
# DOC: https://github.com/hatoo/oha/blob/v1.17.0/src/client.rs
start_oha() {
  local output="$stage.$1" path="$2" count="$3" concurrency="$4"
  shift 4
  expect connections accepted "$((count < concurrency ? count : concurrency))"
  docker run --rm --name "$tool_name" --network "$network" --ulimit nofile=8192:8192 \
    "$oha_image" --no-tui --output-format json -n "$count" -c "$concurrency" "$@" \
    "http://server:18080$path" > "$output.json" 2> "$output.err" &
  tool=$!
}

# oha が終わるのを待ち、受け取った件数を「ステータス 件数」で残す。
# 残す先は $stage.$1.status.txt
# $2: 送った件数
wait_oha() {
  local output="$stage.$1" status
  wait "$tool" || {
    status=$?
    echo "oha が失敗した (終了コード $status): $output.err" >&2
    cat "$output.err" >&2
    exit "$status"
  }
  read_oha "$output.json" "$2" > "$output.status.txt"
}

# oha の出力 $1 から、ステータスごとの件数を出す。
# 送信の失敗があるか、合計が $2 件でなければ、失敗する
# 空のファイルを jq にそのまま読ませると、何も出さずに成功するので、input で読む
# DOC: https://github.com/hatoo/oha/blob/v1.17.0/schema.json
read_oha() {
  jq --null-input --raw-output --argjson count "$2" '
    input
    | if (.statusCodeDistribution | type) != "object" or (.errorDistribution | type) != "object" then
        error("oha の出力に、件数がない")
      elif (.errorDistribution | length) > 0 then
        error("送信に失敗した件がある: \(.errorDistribution)")
      elif ([.statusCodeDistribution[]] | add) != $count then
        error("受け取った件数が \($count) 件ではない: \(.statusCodeDistribution)")
      else
        .statusCodeDistribution | to_entries[] | "\(.key) \(.value)"
      end' "$1"
}

run_oha() {
  start_oha "$@"
  wait_oha "$1" "$3"
}

# 出力の名前 $1 の、ステータス $2 の件数。なければ 0
received() {
  awk -v status="$2" '$1 == status { n = $2 } END { printf "%d\n", n }' "$stage.$1.status.txt"
}

# 出力の名前 $1 の応答が、すべてステータス $2 で、$3 件かを確かめる
check_received() {
  if [ "$(cat "$stage.$1.status.txt")" != "$2 $3" ]; then
    fail "$stage_name の $1 の応答が、$2 の $3 件ではない (ステータス、件数): $(paste -s -d , - < "$stage.$1.status.txt")"
  fi
}

# 系列 (パスの形 $1、GET の 200) の、区間の累計、合計、件数の差を残す。
# 「区切り 差」の形で、$stage.histogram.txt に書く
write_histogram() {
  awk -v labels="{method=\"GET\",endpoint=\"$1\",status=\"200\"" '
    index($1, "ghost_node_http_request_duration_seconds_") != 1 || index($1, labels) == 0 { next }
    {
      key = $1
      sub(/^ghost_node_http_request_duration_seconds_/, "", key)
      if (key ~ /^bucket/) { sub(/.*le="/, "", key); sub(/".*/, "", key) } else { sub(/[{].*/, "", key) }
      if (part == "before") before[key] = $2; else printf "%s %.9f\n", key, $2 - before[key]
    }' part=before "$stage.before.prom" part=after "$stage.after.prom" > "$stage.histogram.txt"
}

# histogram.txt の $1 の値。なければ失敗する
histogram_value() {
  awk -v key="$1" '
    $1 == key { print $2; found = 1 }
    END { if (!found) { print "ヒストグラムに " key " の行がない" > "/dev/stderr"; exit 1 } }' "$stage.histogram.txt"
}

# $1 秒より長く、$2 秒以下の件数。区間は、上限ちょうどを含む
# $() の中から呼ぶ。そこでは set -e が効かないので、失敗したら exit で伝える
count_between() {
  local low=0 high
  if [ "$1" != 0 ]; then
    low="$(histogram_value "$1")" || exit 1
  fi
  high="$(histogram_value "$2")" || exit 1
  awk -v low="$low" -v high="$high" 'BEGIN { printf "%d\n", high - low }'
}

# サーバーの平均 (_sum / _count) を、出力の名前 $1 の oha の平均と比べる
# $2: 差の上限 (ミリ秒)。空なら、値を残すだけで判定しない
# サーバーは、最初のバイトを読んでから応答を書き終えるまでを測る。
# oha より短くなる
judge_mean() {
  local sum count client result
  sum="$(histogram_value sum)"
  count="$(histogram_value count)"
  client="$(jq --null-input 'input | .summary.average | if type == "number" then . * 1000 else error("oha の出力に、平均がない") end' "$stage.$1.json")"
  result="$(awk -v sum="$sum" -v count="$count" -v client="$client" -v limit="$2" 'BEGIN {
    if (count <= 0) { print "ng 0 0 0"; exit }
    server = sum * 1000 / count
    ok = (limit == "" ? "-" : (server > 0 && server <= client && client - server <= limit + 0 ? "ok" : "ng"))
    printf "%s %.3f %.3f %.3f\n", ok, server, client, client - server
  }')"
  read -r mean_verdict mean_server mean_client mean_gap <<< "$result"
  if [ "$mean_verdict" = ng ]; then
    fail "$stage_name の /metrics の平均 ${mean_server}ms が、oha の平均 ${mean_client}ms 以下で差が ${2}ms 以内、ではない"
  fi
  echo "| $stage_name | $mean_server | $mean_client | $mean_gap | ${2:--} |" >> "$dir/mean-table.txt"
}

# 50〜150ms の測定 (送った件数 $1) の、区間ごとの件数を確かめる
judge_halves() {
  local under low high over
  under="$(count_between 0 0.05)"
  low="$(count_between 0.05 0.1)"
  high="$(count_between 0.1 0.15)"
  over=$(($1 - under - low - high))
  echo "| $under | $low | $high | $over |" >> "$dir/halves-table.txt"
  if [ "$under" -ne 0 ]; then
    fail "50〜150ms の測定に、0.05 秒以下の件がある: $under 件"
  fi
  if [ "$low" -lt "$half_min" ] || [ "$low" -gt "$half_max" ] || [ "$high" -lt "$half_min" ] || [ "$high" -gt "$half_max" ]; then
    fail "50〜150ms の測定で、半分の区間が ${half_min}〜$half_max 件ではない: 0.05〜0.1 秒 $low 件、0.1〜0.15 秒 $high 件"
  fi
  if [ "$over" -lt 0 ] || [ "$over" -gt "$over_max" ]; then
    fail "50〜150ms の測定で、0.15 秒を超えた件が 0〜$over_max 件ではない: $over 件"
  fi
}

# 200、304、400、401、404 を混ぜて送る。
# 件数をすべて変え、系列の取り違えも見つける
verify_mixed() {
  local round
  begin_stage mixed
  for round in 1 2 3 4 5; do
    run_oha "ok-$round" "$item_path" 10 1
    run_oha "not-modified-$round" /v1/master/items 8 1 -H 'If-None-Match: *'
    run_oha "bad-request-$round" /v1/master/items/abc 6 1
    run_oha "unauthorized-$round" /v1/users/me 4 1
    run_oha "no-route-$round" /v1/no-such-path 3 1
    run_oha "no-item-$round" /v1/master/items/999999999 2 1
    check_received "ok-$round" 200 10
    check_received "not-modified-$round" 304 8
    check_received "bad-request-$round" 400 6
    check_received "unauthorized-$round" 401 4
    check_received "no-route-$round" 404 3
    check_received "no-item-$round" 404 2
  done
  expect requests GET "$item_route" 200 50
  expect requests GET /v1/master/items 304 40
  expect requests GET "$item_route" 400 30
  expect requests GET /v1/users/me 401 20
  expect requests GET unmatched 404 15
  expect requests GET "$item_route" 404 10
  finish_stage
}

# アイテムの API に送り、すべて 200 かと件数を確かめ、時間の値を読めるようにする
# $1: 項目の名前、$2: 件数、$3: 並列数
measure_items() {
  begin_stage "$1"
  run_oha oha "$item_path" "$2" "$3"
  check_received oha 200 "$2"
  expect requests GET "$item_route" 200 "$2"
  finish_stage
  write_histogram "$item_route"
}

verify_parallel() {
  measure_items parallel 100000 100
  # 並列に送ると、oha の値には、サーバーが読むまでの待ちが入る。
  # サーバーの値と違うので、判定しない
  judge_mean oha ""
}

verify_means() {
  local p50 limit
  measure_items mean-none 1000 1
  p50="$(jq --null-input 'input | .latencyPercentiles.p50 | if type == "number" then . * 1000 else error("oha の出力に、p50 がない") end' "$stage.oha.json")"
  # scripts/verify-latency.sh と同じ条件にする
  limit="$(awk -v p50="$p50" 'BEGIN { printf "%.3f", p50 + 1 }')"
  judge_mean oha "$limit"
  set_item_latency 100 100
  measure_items mean-fixed-100 200 1
  judge_mean oha "$limit"
  mean_limit="$limit"
}

verify_halves() {
  set_item_latency 50 150
  admin PUT /admin/random '{"seed":1}' 204
  measure_items range-50-150 1000 10
  judge_mean oha ""
  judge_halves 1000
}

# 障害の数を、受け取った失敗の数と比べる。どれも、失敗すると DB に何も書かない
verify_faults() {
  local ok failed
  # 率で失敗させる
  admin PUT /admin/random '{"seed":1}' 204
  admin PUT /admin/faults '{"target":"database","error_rate":0.2}' 200
  begin_stage database-rate
  run_oha oha /v1/users/me 1000 10 -H 'Authorization: Bearer user-1'
  ok="$(received oha 200)"
  failed="$(received oha 500)"
  if [ "$((ok + failed))" -ne 1000 ] || [ "$ok" -eq 0 ] || [ "$failed" -eq 0 ]; then
    fail "database-rate の応答が、200 と 500 の両方だけではない (ステータス、件数): $(paste -s -d , - < "$stage.oha.status.txt")"
  fi
  expect requests GET /v1/users/me 200 "$ok"
  expect requests GET /v1/users/me 500 "$failed"
  expect faults database error "$failed"
  finish_stage

  # 決めた回数だけ失敗させる。
  # 件数が少なく、すぐに応答すると、
  # oha が一部の接続を開く前に送り終えることがある。
  # 成功と失敗の両方に掛かる遅延を付け、10 本すべてを使わせる
  admin PUT /admin/faults '{"target":"database","latency_ms":{"min":10,"max":10},"error_rate":0,"fail_next":25}' 200
  begin_stage database-next
  run_oha oha /v1/users/me 100 10 -H 'Authorization: Bearer user-1'
  if [ "$(received oha 500)" -ne 25 ] || [ "$(received oha 200)" -ne 75 ]; then
    fail "database-next の応答が、500 の 25 件と 200 の 75 件ではない (ステータス、件数): $(paste -s -d , - < "$stage.oha.status.txt")"
  fi
  expect requests GET /v1/users/me 200 75
  expect requests GET /v1/users/me 500 25
  expect faults database error 25
  finish_stage
  admin PUT /admin/faults '{"target":"database","latency_ms":{"min":0,"max":0}}' 200

  # 送る件数をすべて失敗させる。1 件でも成功すると、DB に書いてしまう
  admin PUT /admin/faults '{"target":"store","latency_ms":{"min":0,"max":0},"fail_next":20}' 200
  begin_stage store
  run_oha oha /v1/shop/receipts/verify 20 1 -m POST -H 'Authorization: Bearer user-1' \
    -d '{"store":"apple","receipt":"gems_120:verify-metrics"}'
  check_received oha 503 20
  expect requests POST /v1/shop/receipts/verify 503 20
  expect faults store error 20
  finish_stage

  # user-1 がすでにルームにいると、割り当てを呼ばずに 409 になる
  admin PUT /admin/faults '{"target":"room_allocator","latency_ms":{"min":0,"max":0},"fail_next":15}' 200
  begin_stage room-allocator
  run_oha oha /v1/rooms 15 1 -m POST -H 'Authorization: Bearer user-1' -d '{}'
  check_received oha 503 15
  if [ "$(received oha 409)" -gt 0 ]; then
    fail "user-1 がルームにいるので、room_allocator の障害を確かめられない。サーバーを動かして POST /admin/reset の targets に rooms を渡すか、サーバーを止めて just db-load で入れ直す (どちらも、すべてのルームが消える)"
  fi
  expect requests POST /v1/rooms 503 15
  expect faults room_allocator error 15
  finish_stage
}

# 管理 API を呼んでも、件数と障害の数が変わらない。DB を変えるものは呼ばない
verify_admin() {
  local i
  begin_stage admin
  for ((i = 1; i <= 10; i++)); do
    admin GET /admin/state '' 200
    admin GET '/admin/tokens?status=valid&page=1&page_size=1' '' 200
    admin PUT /admin/clock '{"mode":"offset","advance_seconds":3600}' 200
    admin PUT /admin/clock '{"mode":"unknown"}' 400
    admin PUT /admin/random '{"seed":1}' 204
    set_item_latency 0 0
    admin PUT /admin/faults '{"target":"database","error_rate":0}' 200
    admin GET /admin/no-such-path '' 404
    reset_settings
  done
  finish_stage
}

# 100ms の処理の途中で、時刻を進め、実時間に戻す。
# 時間の値は 100ms より長く、oha の平均と合うはず
verify_clock() {
  local i deadline on_time
  set_item_latency 100 100
  begin_stage clock
  start_oha oha "$item_path" 500 10
  deadline=$((SECONDS + 10))
  while true; do
    read_connections
    if [ "$connections" -gt 0 ]; then
      break
    fi
    if [ "$SECONDS" -ge "$deadline" ]; then
      echo "oha がつながらない: $stage.oha.err" >&2
      cat "$stage.oha.err" >&2
      exit 1
    fi
    pause 0.05
  done
  for ((i = 1; i <= 10; i++)); do
    admin PUT /admin/clock '{"mode":"offset","advance_seconds":3600}' 200
    pause 0.05
    admin PUT /admin/clock '{"mode":"real"}' 200
    pause 0.05
  done
  read_connections
  if [ "$connections" -eq 0 ]; then
    fail "clock で、時刻を変え終える前に oha が終わったので、途中で変えたことにならない"
  fi
  wait_oha oha 500
  check_received oha 200 500
  expect requests GET "$item_route" 200 500
  finish_stage
  write_histogram "$item_route"
  judge_mean oha "$mean_limit"
  on_time="$(count_between 0.1 0.2)"
  if [ "$on_time" -ne 500 ]; then
    fail "clock で、時刻を変えると、100ms の固定の遅延が 0.1〜0.2 秒から外れた: $((500 - on_time)) 件"
  fi
}

# 応答を待つ間に切る。サーバーは 1 秒待ってから、切れていることに気付いて数える
verify_aborted() {
  local i result status
  set_item_latency 1000 1000
  begin_stage aborted
  for ((i = 1; i <= 10; i++)); do
    status=0
    result="$(curl --disable --silent --noproxy '*' --connect-timeout 5 --max-time 0.3 --output /dev/null \
      --write-out '%{http_code} %{time_pretransfer}' "http://$load_address$item_path")" || status=$?
    # 28 は時間切れ。
    # 送り始めた時間が 0 なら、送る前に切れているので、切った件数に入れない
    if [ "$status" -ne 28 ] || [[ "$result" != "000 "* ]] || [[ "$result" =~ \ 0[.]0+$ ]]; then
      echo "aborted の $i 件目を、応答の前に切れなかった (curl の終了コード ${status}、ステータスと送り始めた秒数 $result)" >&2
      exit 1
    fi
  done
  expect requests GET "$item_route" 499 10
  # curl は、1 件ごとに起動するので、接続も 1 件に 1 本になる
  expect connections accepted 10
  finish_stage
  set_item_latency 0 0
}

verify_broken_percent() {
  local i path status
  begin_stage broken-percent
  for ((i = 1; i <= 3; i++)); do
    # shellcheck disable=SC1083
    for path in /% /%4 /v1/health% /v1/master/items/%zz; do
      status="$(curl --disable --silent --show-error --globoff --path-as-is --noproxy '*' --max-time 5 \
        --output /dev/null --write-out '%{http_code}' "http://$load_address$path")"
      if [ "$status" != 400 ]; then
        fail "GET $path の応答が 400 ではない: $status"
      fi
    done
  done
  # パスを読み取れないリクエストは、メソッドも other で数える
  expect requests other unmatched 400 12
  # curl は、1 件ごとに起動するので、接続も 1 件に 1 本になる
  expect connections accepted 12
  finish_stage
}

# 測るサーバーと DB のほかに動いている重い処理を busy に入れる。
# load average などは load.txt に残す。$1: いつ見たか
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
| 送る場所 | サーバーと同じ Docker のネットワークのコンテナ (接続は使い回す)。\`aborted\` と \`broken-percent\` だけは Mac のホスト |
| 道具 | \`${oha_image%@*}\`、curl $(curl --version | awk 'NR == 1 { print $2 }') |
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
  printf '\n## 測った条件\n\n'
  write_conditions
  printf '\n測るサーバーと DB のほかに動いていたもの。\n\n'
  echo "| いつ | load average | ほかのコンテナの CPU の合計 | CPU が最大のプロセス | 重い処理 |"
  echo "| --- | --- | --- | --- | --- |"
  cat "$dir/load.txt"
  printf '\n## 件数\n\n'
  echo "送った側と /metrics の差が、すべての系列で同じなら合格。\`admin\` は、増えた系列がなければ、行がない。"
  echo "接続は、oha の並列数か、起動した curl の数と比べる。多ければ、使い回す接続が途中で切れて、つなぎ直している。少なければ、oha が、開くはずの接続の一部を使わずに送り終えている。"
  printf '\n| 項目 | 種類 | 系列 | 送った側 | /metrics |\n| --- | --- | --- | --- | --- |\n'
  cat "$dir/counts-table.txt"
  printf '\n## 平均の時間 (ms)\n\n'
  echo "/metrics は \`_sum / _count\` の差。差の上限が - の項目は、並列に送ったので、判定しない。"
  printf '\n| 項目 | /metrics | oha | 差 | 差の上限 |\n| --- | --- | --- | --- | --- |\n'
  cat "$dir/mean-table.txt"
  printf '\n## 50〜150ms の 1000 件の区間\n\n'
  echo "合格は、0.05 秒以下が 0 件、中の 2 つの区間がそれぞれ ${half_min}〜$half_max 件、0.15 秒を超えた件が $over_max 件以下。"
  printf '\n| 0.05 秒以下 | 0.05〜0.1 秒 | 0.1〜0.15 秒 | 0.15 秒を超える |\n| --- | --- | --- | --- |\n'
  cat "$dir/halves-table.txt"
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
  load_address="$(docker compose port server 18080)"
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
  if [ -n "$busy" ]; then
    echo "合格にしない。途中で重い処理が始まったので、測り直しが要る"
    return
  fi
  echo 合格
}

main() {
  local verdict
  if [ "$#" -ne 0 ]; then
    echo "使い方: scripts/verify-metrics.sh" >&2
    exit 1
  fi

  started_at="$(date '+%Y-%m-%d %H:%M:%S %z')"
  dir="tmp/logs/verify-metrics/$(date +%Y%m%d-%H%M%S)"
  mkdir -p "$dir"
  tool_name="ghost-node-metrics-$$"
  admin_address=""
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

  verify_mixed
  verify_parallel
  verify_means
  verify_halves
  # 遅延のない状態で確かめる
  reset_settings
  verify_faults
  verify_admin
  verify_clock
  verify_aborted
  verify_broken_percent
  sample_load 終わり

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
