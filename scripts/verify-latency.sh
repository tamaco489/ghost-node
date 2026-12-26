#!/usr/bin/env bash
# 管理 API で設定した遅延が、設定どおりの範囲と分布で出るかを確かめる。
# 外から測る。
# 動いているサーバーに、curl で 1 件ずつ順に送る。
# 送る先は GET /v1/master/items/{item_id}。
#   1. 注入なし 1000 件、100ms の固定 200 件、50〜150ms 1000 件の順に測る。
#      50〜150ms は、同じシードで 2 回測る
#   2. 固定と 50〜150ms の範囲、10ms ごとの分布、同じシードの 2 回の並び、
#      /metrics の値を確かめる
#   3. 分布だけが外れたら、別のシードで 1 回だけ測り直す
# 5 分から 8 分かかる。ほかの重い処理が動いていると、値がずれる。
# 始める前に見つけたら、測らずに 1 で終わる。
# 始めたあとに見つけたら、最後まで測るが、合格にせず、1 で終わる。
# 時刻、乱数、遅延の設定は、初期状態に戻す。
# 戻すのは、始める前と、終わったときと、途中で止めたとき。
# DB は変えない。
# 生の値とまとめ (summary.md) は tmp/logs/verify-latency/<日時>/ に残す。
# Mac で動かす。直接呼ぶと、サーバーをビルドし直さず、動いているものを測る。
# just/verify.just の verify-latency から呼ぶ。
# 環境変数 VERIFY_LATENCY_COUNT で、すべての測定の件数を変えられる。
# このスクリプトの動きを見るためのもの。
# 変えたときは合格にせず、必ず 1 で終わる。
# 使い方: scripts/verify-latency.sh
#
# 次の 6 本が、このファイルを source で読み、測らずに関数だけを使う。
# 関数、変数、出力の形を変える前に、それぞれが使うものを見る。
# source の上のコメントに、使う関数を並べてある。
#   verify-default-latency.sh、verify-fault-rate.sh、verify-payment-timeout.sh、
#   verify-per-unit-latency.sh、verify-ranking-latency.sh、verify-same-seed.sh
# main と decide_verdict は、6 本のそれぞれが、自分のものに置き換える。
# verify-ranking-latency.sh は、reset_settings と write_summary も置き換える。
# このファイルの cleanup も、置き換えたほうの reset_settings を呼ぶ。
# readonly の名前は、読んだ側の local でも使えない。
# bash 3.2 では、代入で失敗する。一般的な名前を付けない。
set -euo pipefail

readonly measured_endpoint='GET /v1/master/items/{item_id}'
readonly measured_labels='{method="GET",endpoint="/v1/master/items/{item_id}",status="200"'
# 1 区間の件数の合格の範囲。
# 101 通りから一様に選ぶので、1000 件なら 1 区間は平均 99 件になる
readonly bin_min=72
readonly bin_max=128
# ほかの処理の CPU がこの割合 (1 コアで 100) 以上なら、重い処理とみなす
readonly busy_container_percent=50
readonly busy_process_percent=100

# 合格にしない理由を出して、残りの確認を続ける
fail() {
  echo "不合格: $1" >&2
  echo "$1" >> "$dir/failures.txt"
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

# targets を省くと、限定アイテムの予約の記録も消える
reset_settings() {
  admin POST /admin/reset '{"targets":["clock","random","latency"]}' 204
}

set_latency() {
  admin PUT /admin/latency "{\"endpoint\":\"$measured_endpoint\",\"min_ms\":$1,\"max_ms\":$2}" 200
}

set_seed() {
  admin PUT /admin/random "{\"seed\":$1}" 204
}

fetch_metrics() {
  curl --disable --silent --show-error --fail --noproxy '*' --max-time 5 \
    --output "$1" "http://$admin_address/metrics"
}

# 測るサーバーと DB のほかに動いているものの CPU を load.txt に足す。
# $1: いつ見たか
# 重い処理があれば、その名前を busy に入れる。
# まとめは公開するので、名前は load.txt に書かない
sample_load() {
  local own containers container_cpu processes process_cpu load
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
    awk -v sum="$container_cpu" -v limit="$busy_container_percent" \
      'sum >= limit && NF { print "コンテナ", $0 }' <<< "$containers"
    awk -v limit="$busy_process_percent" '$1 >= limit { print "プロセス", $0 }' <<< "$processes"
  )"
  echo "| $1 | $load | $container_cpu% | $process_cpu% | $([ -n "$busy" ] && echo あり || echo なし) |" >> "$dir/load.txt"
}

# $2 件を順に送り、測った値を $1.txt に「番号 ミリ秒」で残す。
# 前後の /metrics も取る
measure() {
  local i result status
  sample_load "$1 の前"
  echo "$1: $2 件を測る"
  fetch_metrics "$dir/$1.before.prom"
  : > "$dir/$1.raw.txt"
  for ((i = 1; i <= $2; i++)); do
    result="$(curl --disable --silent --show-error --noproxy '*' --max-time 5 --output /dev/null \
      --write-out '%{http_code} %{time_pretransfer} %{time_starttransfer}' \
      "http://$load_address/v1/master/items/1001")" || {
      status=$?
      echo "$1 の $i 件目の送信に失敗した" >&2
      exit "$status"
    }
    if [[ "$result" != "200 "* ]]; then
      echo "$1 の $i 件目の応答が 200 ではない: $result" >&2
      exit 1
    fi
    echo "$i $result" >> "$dir/$1.raw.txt"
  done
  # 接続の時間を除く
  awk '{ printf "%d %.3f\n", $1, ($4 - $3) * 1000 }' "$dir/$1.raw.txt" > "$dir/$1.txt"
  # サーバーは応答を書き終えたあとに数えるので、少し待つ
  sleep 0.2
  fetch_metrics "$dir/$1.after.prom"
}

# 値のファイル $1 の、件数、最小、p50、p99、最大、平均を出す。
# 百分位は、小さい順の ceil(p × N) 番目
stats() {
  LC_ALL=C sort -n -k 2,2 "$1" | awk '
    { value[NR] = $2; sum += $2 }
    END {
      printf "%d %.3f %.3f %.3f %.3f %.3f\n", NR, value[1], value[int((NR * 50 + 99) / 100)],
        value[int((NR * 99 + 99) / 100)], value[NR], sum / NR
    }'
}

# $1.txt のすべての値が、次の範囲に入るかを確かめる。
# 注入した遅延の最小 $2 以上、最大 $3 + 注入なしの最大 $4 以下
# $5: 同じシードのもう 1 回 (なければ空)。補正しない値で比べる
judge_bounds() {
  local outside
  awk -v low="$2" -v high="$3" -v slack="$4" '
    FNR == NR { if ($2 < low || $2 > high + slack) { order[++n] = $1; value[$1] = $2 } next }
    { other[$1] = $2 }
    END {
      for (i = 1; i <= n; i++) {
        printf "%d 件目 %sms", order[i], value[order[i]]
        if (order[i] in other) printf " (もう 1 回は %sms)", other[order[i]]
        print ""
      }
    }' "$dir/$1.txt" "${5:-/dev/null}" > "$dir/$1.outside.txt"
  if [ -s "$dir/$1.outside.txt" ]; then
    # 多いときは、先頭の 5 件だけを出す。すべては $1.outside.txt にある
    outside="$(awk 'NR <= 5 { printf "%s%s", (NR > 1 ? "、" : ""), $0 } END { if (NR > 5) printf "、ほか %d 件", NR - 5 }' "$dir/$1.outside.txt")"
    fail "$1 に、$2ms 未満か、$3ms + 注入なしの最大 ($4ms) を超える値がある: $outside"
  fi
}

# 50〜150ms で測った $1.txt の分布を確かめる。$2: 補正
# 外れたときは、測り直せるように、fail を呼ばずに bins_ok を false にする
judge_bins() {
  # 注入は整数の ms なので、0.5 を足す。
  # 足さないと、区間の境の値が、わずかなずれで隣に入る
  awk -v correction="$2" -v low="$bin_min" -v high="$bin_max" '
    { bin = ($2 - correction + 0.5) / 10; if (bin < 5) under++; else if (bin >= 16) over++; else count[int(bin)]++ }
    END {
      for (i = 5; i < 15; i++) {
        printf "%d〜%dms %d %s\n", i * 10, i * 10 + 9, count[i], (count[i] >= low && count[i] <= high ? "ok" : "ng")
      }
      printf "150〜159ms %d -\n50ms未満 %d -\n160ms以上 %d -\n", count[15], under, over
    }' "$dir/$1.txt" > "$dir/$1.bins.txt"
  bins_ok=true
  if grep --quiet ' ng$' "$dir/$1.bins.txt"; then
    bins_ok=false
    echo "$1 の分布が外れた (${bin_min}〜$bin_max 件ではない区間がある):" >&2
    grep ' ng$' "$dir/$1.bins.txt" >&2
  fi
}

# 同じシードで測った $1.txt と $2.txt を、同じ順番の値どうしで比べる
# 数件は OS の割り込みで外れうるので、99% 以上が 1ms 以内ならよい
judge_order() {
  local over total
  paste -d ' ' "$dir/$1.txt" "$dir/$2.txt" | awk '
    { diff = $2 - $4; if (diff < 0) diff = -diff; printf "%d %s %s %.3f\n", $1, $2, $4, diff }' > "$dir/order.txt"
  awk '$4 > 1' "$dir/order.txt" > "$dir/order-over.txt"
  order_max="$(awk '$4 > max { max = $4 } END { printf "%.3f", max }' "$dir/order.txt")"
  total="$(awk 'END { print NR }' "$dir/order.txt")"
  over="$(awk 'END { print NR }' "$dir/order-over.txt")"
  order_over="$over"
  if ((over * 100 > total)); then
    fail "同じシードの 2 回の差が 1ms を超えた件が、1% を超える: $total 件のうち $over 件"
  fi
}

# $1 の測定の前後の /metrics の差を、curl の値と比べる。$2: 注入なしの p50
# サーバーは、最初のバイトを読んでから応答を書き終えるまでを測る。
# 中継の分だけ短くなる
judge_metrics() {
  local sent curl_mean count mean result
  read -r sent _ _ _ _ curl_mean <<< "$(stats "$dir/$1.txt")"
  # 「le 件数の差」の行と、count と sum の差の行にする。
  # 前になかった系列は 0 とみなす
  awk -v labels="$measured_labels" '
    index($0, "ghost_node_http_request_duration_seconds_") != 1 || index($0, labels) == 0 { next }
    {
      key = $0
      sub(/^ghost_node_http_request_duration_seconds_/, "", key)
      if (key ~ /^bucket/) { sub(/.*le="/, "", key); sub(/".*/, "", key) } else { sub(/[{].*/, "", key) }
      if (FNR == NR) { before[key] = $NF } else { printf "%s %.9f\n", key, $NF - before[key] }
    }' "$dir/$1.before.prom" "$dir/$1.after.prom" > "$dir/$1.metrics.txt"
  count="$(awk '$1 == "count" { printf "%d", $2 }' "$dir/$1.metrics.txt")"
  if [ "$count" != "$sent" ]; then
    fail "$1 の /metrics の件数の差が、送った件数と違う: ${count:-なし} (送った件数は $sent)"
    return
  fi
  mean="$(awk -v count="$count" '$1 == "sum" { printf "%.3f", $2 * 1000 / count }' "$dir/$1.metrics.txt")"
  result="$(awk -v a="$curl_mean" -v b="$mean" -v p50="$2" 'BEGIN { print (b <= a && a - b <= p50 + 1 ? "ok" : "ng") }')"
  if [ "$result" != ok ]; then
    fail "$1 の /metrics の平均 ${mean}ms が、curl の平均 ${curl_mean}ms 以下で差が注入なしの p50 + 1ms 以内、ではない"
  fi
  echo "| $1 | $count | $mean | $curl_mean | $(awk -v a="$curl_mean" -v b="$mean" 'BEGIN { printf "%.3f", a - b }') |" >> "$dir/metrics-table.txt"

  # 区切りごとの累計。サーバーと同じく、上限ちょうどを含める
  awk -v name="$1" '
    FNR == NR { value[++n] = $2 / 1000; next }
    $1 == "count" || $1 == "sum" { next }
    {
      curl = 0
      for (i = 1; i <= n; i++) if ($1 == "+Inf" || value[i] <= $1 + 0) curl++
      # 0 件か全件でそろう区切りは、省く
      if (!((curl == 0 && $2 == 0) || (curl == n && $2 == n))) printf "| %s | %s | %d | %d | %d |\n", name, $1, $2, curl, $2 - curl
    }' "$dir/$1.txt" "$dir/$1.metrics.txt" >> "$dir/buckets-table.txt"
}

# 個人の情報 (ホスト名、ユーザー名、IP) と、ほかのコンテナの名前は書かない
# 次の行は、ほかのスクリプトが、行の見出しで見つけて書き換える。
# 「送る場所」は verify-fault-rate.sh と verify-payment-timeout.sh、
# 「curl」は verify-payment-timeout.sh。見出しを変えたら、一緒に直す
write_conditions() {
  local header=libs/server/include/ghost/server/server.hpp changes
  changes="$(git status --porcelain | awk '{ printf "%s%s", (NR > 1 ? "、" : ""), $NF }')"
  cat << EOF
| 項目 | 値 |
| --- | --- |
| 始めた日時 | $started_at |
| 終わった日時 | $(date '+%Y-%m-%d %H:%M:%S %z') |
| マシン | $(sysctl -n hw.model)、$(sysctl -n machdep.cpu.brand_string)、$(sysctl -n hw.ncpu) コア |
| OS | $(sw_vers -productName) $(sw_vers -productVersion) |
| Docker | $(docker info --format '{{.OperatingSystem}}')、Engine $(docker version --format '{{.Server.Version}}') |
| Docker の割り当て | CPU $(docker info --format '{{.NCPU}}')、メモリ $(docker info --format '{{.MemTotal}}' | awk '{ printf "%.1f GiB", $1 / 1024 ^ 3 }') |
| ビルド | \`release\` (\`Dockerfile\` の \`runtime\`) |
| 測ったサーバーのイメージ | $server_image (作成 $server_image_created) |
| 作業ツリーの HEAD | $(git rev-parse HEAD) |
| 作業ツリーの変更 | ${changes:-なし} |
| 送る場所 | Mac のホスト (1 件ごとに curl を起動し、接続を作り直す) |
| curl | $(curl --version | awk 'NR == 1 { print $2, $3 }') |
| ワーカーの数 | 通常 $(sed -n 's/.* kGeneralWorkers = \([0-9]*\);/\1/p' "$header")、競合 $(sed -n 's/.* kContentionWorkers = \([0-9]*\);/\1/p' "$header")、管理 $(sed -n 's/.* kAdminWorkers = \([0-9]*\);/\1/p' "$header") |
EOF
}

# まとめを書く。$1: 判定。続き: 50〜150ms の測定の名前
write_summary() {
  local verdict="$1" name
  shift
  echo "## 判定"
  echo
  echo "$verdict"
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
  printf '\n## 測った値 (ms)\n\n'
  echo "値は \`time_starttransfer - time_pretransfer\`。補正 (100ms の固定の p50 − 100) は ${correction}ms。"
  printf '\n| 測定 | 件数 | 最小 | p50 | p99 | 最大 | 平均 |\n| --- | --- | --- | --- | --- | --- | --- |\n'
  for name in none fixed-100 "$@"; do
    stats "$dir/$name.txt" | awk -v name="$name" '{ printf "| %s | %s | %s | %s | %s | %s | %s |\n", name, $1, $2, $3, $4, $5, $6 }'
  done
  printf '\n注入なしの上位 5 件: %s\n' "$(LC_ALL=C sort -n -r -k 2,2 "$dir/none.txt" |
    awk 'NR <= 5 { printf "%s%s", (NR > 1 ? "、" : ""), $2 }')"
  echo
  echo "上限は、注入なしの最大に合わせて動く。上位 5 件に外れ値があるときと、補正が大きいときは、合格でも値を見る。"
  printf '\n## 50〜150ms の分布 (補正した値の件数)\n\n'
  echo "合格は、50〜149ms の 10 区間が、それぞれ ${bin_min}〜$bin_max 件。"
  for name in "$@"; do
    printf '\n%s\n\n| 区間 | 件数 | 判定 |\n| --- | --- | --- |\n' "$name"
    awk '{ printf "| %s | %s | %s |\n", $1, $2, $3 }' "$dir/$name.bins.txt"
  done
  printf '\n## 同じシードの 2 回の並び\n\n'
  echo "差の最大は ${order_max}ms、差が 1ms を超えたのは ${order_over} 件。"
  if [ "$order_over" -gt 0 ]; then
    printf '\n| 番号 | 1 回目 | 2 回目 | 差 |\n| --- | --- | --- | --- |\n'
    head -n 20 "$dir/order-over.txt" | awk '{ printf "| %s | %s | %s | %s |\n", $1, $2, $3, $4 }'
    if [ "$order_over" -gt 20 ]; then
      printf '\n先頭の 20 件だけを載せた。\n'
    fi
  fi
  printf '\n## /metrics との比較\n\n'
  echo "| 測定 | 件数の差 | /metrics の平均 (ms) | curl の平均 (ms) | 平均の差 (ms) |"
  echo "| --- | --- | --- | --- | --- |"
  cat "$dir/metrics-table.txt"
  printf '\n区切りごとの累計。両方が 0 件か全件の区切りは省いた。差は判定に使わない。\n\n'
  echo "| 測定 | 区切り (秒) | /metrics | curl | 差 |"
  echo "| --- | --- | --- | --- | --- |"
  cat "$dir/buckets-table.txt"
}

# 片付けの途中で、画面に 1 行出す。出せなくても続ける。
# 出せなかった行は bash に残り、次に書くファイルに混ざる。
# サブシェルで出して、これを防ぐ
show() {
  (echo "$1" 2> /dev/null) || true
}

cleanup() {
  local status=$?
  # 片付けの途中で止められると、遅延の設定が残る。
  # 出力を tee に渡していると、Ctrl-C で tee も終わる。
  # すると、画面に出すだけで SIGPIPE が届くので、これも無視する
  trap '' INT TERM PIPE
  # 止まる前に出せなかった行が、bash に残っていることがある。
  # 次に書くファイルや $() に混ざるので、捨てる
  echo -n > /dev/null
  # bash 3.2 は、未定義の変数で止まると、
  # 終了コードを 0 にして EXIT の trap を動かす
  if [ "$finished" = false ] && [ "$status" -eq 0 ]; then
    show "最後まで測らずに終わったので、失敗にする" >&2
    status=1
  fi
  # サブシェルで動かし、失敗しても終了コードを選べるようにする
  (reset_settings) || {
    show "設定を初期状態に戻せない。just server-up などで、サーバーを起動し直す" >&2
    [ "$status" -ne 0 ] || status=1
  }
  exit "$status"
}

# 判定を verdict に、合格なら true を passed に入れる。上にあるものほど優先する
# $1: 途中で重い処理があったとき (なければ空)、$2: 50〜150ms で測った回数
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
  if [ -n "${VERIFY_LATENCY_COUNT:-}" ]; then
    verdict="件数を変えたので、判定しない"
    return
  fi
  passed=true
  if [ "$2" -gt 2 ]; then
    verdict="合格 (シード 1 の分布が外れ、シード 2 で測り直した)"
    return
  fi
  verdict=合格
}

main() {
  local count_none=1000 count_fixed=200 count_range=1000 first_bins_ok verdict passed
  local none_p50 none_max fixed_p50 name busy_when
  local runs=(range-seed1-a range-seed1-b)

  if [ "$#" -ne 0 ]; then
    echo "使い方: scripts/verify-latency.sh" >&2
    exit 1
  fi
  if [ -n "${VERIFY_LATENCY_COUNT:-}" ]; then
    if ! [[ "$VERIFY_LATENCY_COUNT" =~ ^[1-9][0-9]{0,5}$ ]]; then
      echo "VERIFY_LATENCY_COUNT は 1 以上の整数にする: $VERIFY_LATENCY_COUNT" >&2
      exit 1
    fi
    count_none="$VERIFY_LATENCY_COUNT"
    count_fixed="$VERIFY_LATENCY_COUNT"
    count_range="$VERIFY_LATENCY_COUNT"
  fi

  started_at="$(date '+%Y-%m-%d %H:%M:%S %z')"
  dir="tmp/logs/verify-latency/$(date +%Y%m%d-%H%M%S)"
  mkdir -p "$dir"
  # 1 行も書かないことがあるので、先に作る
  touch "$dir/metrics-table.txt" "$dir/buckets-table.txt"
  load_address="$(docker compose port server 18080)"
  admin_address="$(docker compose port server 19090)"
  # 直接呼ぶと、作業ツリーと違うソースから作ったサーバーを測りうる。
  # 動いているものを記録する
  server_image="$(docker inspect --format '{{.Image}}' "$(docker compose ps --quiet server)")"
  server_image_created="$(docker image inspect --format '{{.Created}}' "$server_image")" || server_image_created=不明

  sample_load 始める前
  if [ -n "$busy" ]; then
    echo "ほかの重い処理が動いているので、測らない:" >&2
    echo "$busy" >&2
    exit 1
  fi

  finished=false
  trap cleanup EXIT
  # 書かないと、Ctrl-C で止めたときに、終了コードが 0 になることがある
  trap 'exit 130' INT
  trap 'exit 143' TERM
  reset_settings

  measure none "$count_none"
  set_latency 100 100
  measure fixed-100 "$count_fixed"
  set_latency 50 150
  set_seed 1
  measure range-seed1-a "$count_range"
  set_seed 1
  measure range-seed1-b "$count_range"

  read -r _ _ none_p50 _ none_max _ <<< "$(stats "$dir/none.txt")"
  read -r _ _ fixed_p50 _ <<< "$(stats "$dir/fixed-100.txt")"
  correction="$(awk -v p50="$fixed_p50" 'BEGIN { printf "%.3f", p50 - 100 }')"

  judge_bounds fixed-100 100 100 "$none_max" ""
  judge_bounds range-seed1-a 50 150 "$none_max" "$dir/range-seed1-b.txt"
  judge_bounds range-seed1-b 50 150 "$none_max" "$dir/range-seed1-a.txt"
  judge_bins range-seed1-a "$correction"
  first_bins_ok="$bins_ok"
  judge_bins range-seed1-b "$correction"
  if [ "$first_bins_ok" = false ] || [ "$bins_ok" = false ]; then
    if [ -s "$dir/failures.txt" ]; then
      fail "シード 1 の分布が外れた。範囲も外れているので、測り直さない"
    else
      echo "シード 1 の分布だけが外れたので、シード 2 で 1 回だけ測り直す"
      set_seed 2
      measure range-seed2 "$count_range"
      runs+=(range-seed2)
      judge_bounds range-seed2 50 150 "$none_max" ""
      judge_bins range-seed2 "$correction"
      if [ "$bins_ok" = false ]; then
        fail "シード 1 とシード 2 の両方で、分布が外れた"
      fi
    fi
  fi
  # 並びの違いは、測り直すかどうかに関わらない
  judge_order range-seed1-a range-seed1-b
  for name in none fixed-100 "${runs[@]}"; do
    judge_metrics "$name" "$none_p50"
  done
  sample_load 終わり

  # 始める前に見つけたときは測らないので、ここに残るのは、始めたあとのものだけ
  busy_when="$(awk -F ' [|] ' '/ あり [|]$/ { sub(/^[|] /, "", $1); printf "%s%s", (n++ ? "、" : ""), $1 }' "$dir/load.txt")"
  decide_verdict "$busy_when" "${#runs[@]}"
  if [ -n "$busy_when" ]; then
    verdict="${verdict}。途中で重い処理があったので、測り直しが要る ($busy_when)"
  fi
  write_summary "$verdict" "${runs[@]}" > "$dir/summary.md"
  cat "$dir/summary.md"
  echo
  echo "記録: $dir"
  finished=true
  if [ "$passed" = false ]; then
    exit 1
  fi
}

cd "$(dirname "${BASH_SOURCE[0]}")/.."

# source で読むと、測らずに関数だけを使える
if [ "${BASH_SOURCE[0]}" = "$0" ]; then
  main "$@"
fi
