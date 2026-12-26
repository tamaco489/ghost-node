#!/usr/bin/env bash
# 1 つの行を取り合う API に同時に送ると、行ロックの中の遅延が順番待ちで積み上がるかを確かめる。
# 動いているサーバーに、同じネットワークの k6 のコンテナから、限定アイテムの予約、スコアの送信、
# レイドの攻撃を送り、理屈の値 (1 段 = 遅延 + d、平均 = (N + 1) / 2 段、最大 = N 段) と比べる。
#   1. 同時 10 件で続けて送り、ロックを持つ間の、遅延のほかの時間 d を測る
#   2. 同時に 10、50、100 件を 1 人 1 件で送ることを 20 回ずつ繰り返し、段の幅がそろうかを見る
#      段の幅と、50 件と 100 件の平均と最大が、理屈の値に近いかも見る
#      件数/秒が、遅延だけで決まる上限を超えないかは、同時に送るすべての段階で見る
#   3. 遅延を 10ms 増やし、1 段が 10ms 増えるかを見る
#   4. 予約で、2 つの限定アイテムに分けたとき、GET /v1/users/me を一緒に送ったとき、在庫が 50 のときを見る
#   5. 途中で重い処理が割り込んだ段階を、1 回だけ測り直す
# どの段階でも、サーバーが受け付けた接続の数が、送る側の人数と同じかも見る。
# 13 分ほどかかる。ほかの重い処理が動いていたら、測らずに 1 で終わる。合格の基準を満たさないか、
# 送信の失敗、想定外の応答、件数の不足、割り込みのない値の不足があれば、まとめを出してから 1 で終わる。
# 始める前と、終わったときと、途中で止めたときに、次のものを初期状態に戻す。測る前の値は残らない。
#   - すべての限定アイテムの予約と購入の記録を消し、在庫、価格、販売期間をマスターの値にする
#   - ランキングのスコアを、投入した初期のスコアにする
#   - レイドの攻撃と討伐の記録を消し、最大 HP と残り HP をマスターの値にする
#   - 時刻、乱数、遅延、障害の設定を、既定にする
# 1 件ごとの値とまとめ (summary.md) は tmp/logs/verify-contention/<日時>/ に残す。
# Mac で動かす。直接呼ぶと、サーバーをビルドし直さず、動いているものを測る。
# verify.just の verify-contention から呼ぶ。
# 環境変数 VERIFY_CONTENTION_ROUNDS で繰り返しの回数を変えられる。このスクリプトの動きを見る
# ためのもので、変えたときは合格にせず、必ず 1 で終わる。
# 使い方: scripts/verify-contention.sh
# jq の式の中の $ は、jq が展開する
# shellcheck disable=SC2016
set -euo pipefail

# タグとダイジェストは一緒に変える。ダイジェストは、複数の CPU をまとめた索引のもの
readonly k6_image=grafana/k6:2.4.0@sha256:d41bb79cd8de5a7ad619b53570e3712633e8bff0937010a5c6c57a4747e7a276

# 段の幅がそろっているとみなす、ずれの割合 (%)
readonly tolerance_percent=10
# 段の幅、平均、最大が、理屈の値に近いとみなす、ずれの割合 (%)。合格の基準として
# 決めた値。不合格を合格にするために広げない
readonly theory_percent=10
# 遅延を 10ms 増やしたときの、1 段の増え方のずれの上限 (ミリ秒)。10ms の 10%
readonly added_tolerance_ms=1
# 一緒に送る GET の p50 が、増えてよい幅 (ミリ秒)。注入できる遅延の最小の単位と同じ
readonly probe_slack_ms=1
# 回と回の間を決めるときに見込む d (ミリ秒) と、足す余裕 (ミリ秒)。d が大きく、次の回と重なったら、
# k6 の側で見つけて不合格にする
readonly assumed_hold_ms=5
readonly gap_ms=700
# k6 が接続を張り終えるまで、最初の回を待つ時間 (ミリ秒)
readonly lead_ms=3000
# ほかの処理の CPU がこの割合 (1 コアで 100) 以上なら、重い処理が動いているとみなす
readonly busy_container_percent=50
readonly busy_process_percent=100
# 測っている間の、Docker の中の、測る対象のほかの合計。どのコンテナにも数えられないカーネルの処理も
# 含むので、始める前より緩くする
readonly busy_vm_percent=100
# Mac の、Docker の仮想マシンのほかの処理の合計。すぐ終わるプロセスが続くビルドも、これに出る
readonly busy_mac_percent=300
# top に出る、Docker の仮想マシンのプロセス
readonly vm_process='^(OrbStack|com[.]docker|com[.]apple[.]Virtu)'

# 測る段階。名前、送り方、API、同時の件数、遅延 (ミリ秒)、限定アイテムの数、在庫
# 送り方: sustained (続けて送る)、burst (全員が 1 件ずつ、同時に送る)、probe (burst と一緒に GET も送る)
readonly stages='reservation-d sustained reservation 10 10 1 1000
reservation-10 burst reservation 10 10 1 1000
reservation-50 burst reservation 50 10 1 1000
reservation-100 burst reservation 100 10 1 1000
reservation-added burst reservation 100 20 1 1000
reservation-items burst reservation 100 10 2 1000
reservation-probe probe reservation 100 10 1 1000
reservation-stock burst reservation 100 10 1 50
score-d sustained score 10 3 1 0
score-10 burst score 10 3 1 0
score-50 burst score 50 3 1 0
score-100 burst score 100 3 1 0
score-added burst score 100 13 1 0
raid-d sustained raid 10 5 1 0
raid-10 burst raid 10 5 1 0
raid-50 burst raid 50 5 1 0
raid-100 burst raid 100 5 1 0
raid-added burst raid 100 15 1 0'

# 合格にしない理由を出して、残りの測定を続ける
fail() {
  echo "不合格: $1" >&2
  echo "$1" >> "$dir/failures.txt"
}

# 前で sleep を動かすと、終わるまで trap が動かない
pause() {
  sleep "$1" &
  wait "$!"
}
# API の名前から、管理 API と /metrics で使うエンドポイントの名前 (メソッドを除く) を出す
route_of() {
  case "$1" in
    reservation) echo '/v1/limited-items/{limited_item_id}/reservations' ;;
    score) echo '/v1/rankings/{event_id}/scores' ;;
    raid) echo '/v1/raids/{raid_id}/attacks' ;;
  esac
}

# 管理 API に、メソッド $1、パス $2、本文 $3 を送り、ステータスが $4 かを確かめる
# 応答の本文は admin-response.txt に残す
admin() {
  local status
  status="$(curl --disable --silent --show-error --noproxy '*' --max-time 30 \
    --request "$1" --data "$3" --output "$dir/admin-response.txt" --write-out '%{http_code}' \
    "http://$admin_address$2")"
  if [ "$status" != "$4" ]; then
    echo "$1 $2 $3 の応答が $4 ではない: $status" >&2
    cat "$dir/admin-response.txt" >&2
    exit 1
  fi
}

# 測る API が書く表も戻す。targets を省くと、使わないギルドなどの記録も戻る
reset_state() {
  admin POST /admin/reset \
    '{"targets":["clock","random","latency","faults","limited_items","rankings","raids"]}' 204
}

fetch_metrics() {
  curl --disable --silent --show-error --fail --noproxy '*' --max-time 5 \
    --output "$1" "http://$admin_address/metrics"
}

load_average() {
  sysctl -n vm.loadavg | tr -d '{}' | xargs
}

# top の出力 $1 の 2 回目の値から、Docker の仮想マシンのほかの、合計の CPU と、最大のプロセスの CPU と
# 名前を出す。1 回目の値は、起動してからの平均なので使わない
# kernel_task は、負荷を掛けると増えるので、最大のプロセスには数えない
mac_cpu() {
  awk -v cores="$(sysctl -n hw.ncpu)" -v vm="$vm_process" '
    /^Processes:/ { sample++; body = 0; next }
    sample < 2 { next }
    /^CPU usage:/ { for (i = 2; i <= NF; i++) if ($i ~ /^idle/) total = (100 - $(i - 1)) * cores; next }
    $1 == "%CPU" { body = 1; next }
    !body || !NF { next }
    {
      cpu = $1; name = $0; sub(/^[ ]*[^ ]+[ ]+/, "", name); sub(/[ ]+$/, "", name)
      if (name ~ vm) vm_cpu += cpu
      else if (name != "kernel_task" && cpu + 0 > max) { max = cpu + 0; max_name = name }
    }
    END { other = total - vm_cpu; printf "%.1f %.1f %s\n", (other > 0 ? other : 0), max, max_name }' "$1"
}

# 測り始める前に、ほかの重い処理がないことを確かめる。あれば、名前を出して 1 で終わる
# まとめは公開するので、コンテナとプロセスの名前は、まとめに書かない
require_idle() {
  local own toolchain containers busy
  # /workspace は、ビルドとテストの道具のコンテナがリポジトリをマウントする場所
  toolchain="$(docker ps --filter volume=/workspace --format 'ビルドかテストのコンテナ {{.Names}}')"
  own="$(docker compose ps --quiet | paste -s -d , -)"
  docker stats --no-stream --format '{{.ID}} {{.CPUPerc}} {{.Name}}' > "$dir/stats.txt"
  containers="$(awk -v own="$own" 'index(own, $1) == 0 { sub(/%/, "", $2); print $2, $3 }' "$dir/stats.txt")"
  # イメージのビルドは docker stats に出ないが、Docker の仮想マシンのプロセスの CPU に出る
  top -l 2 -s 2 -n 10 -o cpu -stats cpu,command > "$dir/top.txt"
  start_load="$(load_average)"
  start_containers="$(awk 'NF { n++; sum += $1 } END { printf "%d 個、CPU の合計 %.1f%%", n, sum }' <<< "$containers")"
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
    echo "ほかの重い処理が動いているので、測らない:" >&2
    echo "$busy" >&2
    exit 1
  fi
}

# k6 のコンテナを、裏で動かす。続けて wait_tool で待つ。出力は $1.out と $1.err に残す
# 続き: 送り方、API、同時の件数、繰り返しの数、間隔 (ミリ秒)、限定アイテムの数、在庫
start_tool() {
  # 使った記録を、k6 の開発元に送らせない
  docker run --rm --name "$tool_name" --network "$network" --ulimit nofile=8192:8192 --interactive \
    "$k6_image" run --quiet --no-usage-report --out json=- \
    --env LOAD_URL=http://server:18080 --env ADMIN_URL=http://server:19090 \
    --env "MODE=$2" --env "API=$3" --env "VUS=$4" --env "COUNT=$5" --env "INTERVAL_MS=$6" \
    --env "ITEMS=$7" --env "STOCK=$8" --env "LEAD_MS=$lead_ms" --env "SCORE_BASE=$score_base" - \
    < scripts/verify-contention.js > "$1.out" 2> "$1.err" &
  tool=$!
}

wait_tool() {
  local status
  wait "$tool" || {
    status=$?
    echo "負荷を掛ける道具が失敗した (終了コード $status): $1.err" >&2
    cat "$1.err" >&2
    exit "$status"
  }
}

# 道具のコンテナが動き始めるまで待つ
wait_tool_running() {
  local deadline=$((SECONDS + 10))
  while [ "$(docker inspect --format '{{.State.Running}}' "$tool_name" 2> /dev/null)" != true ]; do
    if [ "$SECONDS" -ge "$deadline" ]; then
      echo "負荷を掛ける道具のコンテナが動き始めない: $1.err" >&2
      cat "$1.err" >&2
      exit 1
    fi
    sleep 0.05
  done
}

# 3 つのコンテナの CPU の累計を $1.<名前>.$2 に残す。経過時間は、同じときに読んだ uptime から出す
# サーバーでは、イベントループのスレッドと、仮想マシン全体の CPU も読む。Server::run は main の
# スレッドで動くので、スレッドの番号は 1
# DOC: https://docs.kernel.org/admin-guide/cgroup-v2.html#cpu-interface-files
# DOC: https://man7.org/linux/man-pages/man5/proc_pid_stat.5.html
snapshot() {
  local pids=() pid
  docker exec "$server" cat /proc/uptime /sys/fs/cgroup/cpu.stat /proc/1/task/1/stat /proc/stat > "$1.server.$2" &
  pids+=("$!")
  docker exec "$db" cat /proc/uptime /sys/fs/cgroup/cpu.stat > "$1.db.$2" &
  pids+=("$!")
  docker exec "$tool_name" cat /proc/uptime /sys/fs/cgroup/cpu.stat > "$1.tool.$2" &
  pids+=("$!")
  for pid in "${pids[@]}"; do
    wait "$pid" || {
      echo "コンテナの CPU を読めない。道具が先に終わったかもしれない: $1" >&2
      exit 1
    }
  done
}

# snapshot の 2 つのファイルの差から、コンテナ、ループのスレッド、仮想マシン全体の CPU (1 コアで 100) を出す
# コンテナの値は、割り込みの処理 (irq と softirq) を含む。仮想マシン全体にも含めて、引き算できるようにする
cpu_between() {
  awk '
    FNR == 1 { file++; uptime[file] = $1; next }
    $1 == "usage_usec" { usage[file] = $2 }
    # 前後が逆でも読めるように、USER_HZ (100) の数で持つ
    $1 == "1" && $2 ~ /^[(]/ { loop[file] = $14 + $15 }
    $1 == "cpu" { vm[file] = $2 + $3 + $4 + $7 + $8 }
    END {
      seconds = uptime[2] - uptime[1]
      if (seconds <= 0) exit 1
      printf "%.1f %.1f %.1f\n", (usage[2] - usage[1]) / 10000 / seconds, (loop[2] - loop[1]) / seconds, (vm[2] - vm[1]) / seconds
    }' "$1" "$2"
}

# /metrics の 2 つのファイル $2 と $3 の差から、API $1 の、すべてのステータスの件数を出す
metrics_between() {
  awk -v labels="{method=\"POST\",endpoint=\"$(route_of "$1")\",status=" '
    FNR == 1 { file++ }
    index($0, "ghost_node_http_request_duration_seconds_count" labels) == 1 { count[file] += $NF }
    END { printf "%d\n", count[2] - count[1] }' "$2" "$3"
}

# /metrics の 2 つのファイル $1 と $2 の差から、負荷用のポートで受け付けた接続の数を出す
# 断った接続は含まない。どちらかのファイルに行がなければ失敗する
accepted_between() {
  awk '
    FNR == 1 { file++ }
    $1 == "ghost_node_http_connections_accepted_total" { value[file] = $2; found++ }
    END { if (found != 2) exit 1; printf "%d\n", value[2] - value[1] }' "$1" "$2"
}

# /metrics の 2 つのファイル $1 と $2 の差から、応答を書き終える前に切れた GET /v1/users/me の件数を出す
# 1 件も切れていないと、行がない
aborted_probes_between() {
  awk '
    FNR == 1 { file++ }
    $1 == "ghost_node_http_requests_total{method=\"GET\",endpoint=\"/v1/users/me\",status=\"499\"}" { count[file] = $2 }
    END { printf "%d\n", count[2] - count[1] }' "$1" "$2"
}

# k6 の出力 $1 から、1 件ごとの値を取り出す。end は、応答を受け取った時刻 (ミリ秒)
extract_requests() {
  jq --compact-output '
    select(.type == "Point" and .metric == "ghost_request")
    | .data
    | (.time | capture("^(?<seconds>[^.Z+]+)(?<fraction>[.][0-9]+)?(Z|[+]00:00)$")) as $time
    | {
        kind: .tags.kind,
        round: (.tags.round | tonumber),
        item: (.tags.item | tonumber),
        status: (.tags.status_code | tonumber),
        code: .tags.code,
        late: (.tags.late == "true"),
        connecting: (.tags.connecting | tonumber),
        ms: .value,
        end: (($time.seconds + "Z" | fromdateiso8601) * 1000 + ("0" + ($time.fraction // ".0") | tonumber) * 1000)
      }' "$1"
}

# 1 件ごとの値 $1 を集計し、段階の条件 $2 (JSON) と合わせて 1 行の JSON にする
# 1 回目 (round が 0) は、DB の接続ごとの準備を含むので、件数とステータスだけを確かめ、値には使わない
summarize() {
  jq --slurp --compact-output --argjson stage "$2" '
    def median: sort | (.[(length - 1) / 2 | floor] + .[length / 2 | floor]) / 2;
    def percentile($p): sort | .[([length * $p / 100 | ceil, 1] | max) - 1];
    # 終わった時刻の並びから、間隔の中央値を出す
    def width: sort | [.[1:], .[:-1]] | transpose | map(.[0] - .[1]) | median;
    def spans: (map(.end - .ms) | min) as $start | {
      start: $start, end: (map(.end) | max),
      max: (map(.ms) | max), mean: (map(.ms) | add / length),
      # 送る時刻がばらついても、待ち行列が空かなければ変わらない
      mean_from_first: (map(.end - $start) | add / length),
      spread: (map(.end - .ms) | max - min),
      width: (map(.end) | width)
    };
    # 条件の外れを、文章で並べる。1 つでもあれば、合格にしない
    def problems($posts; $clears; $probes):
      ($stage | if .mode == "sustained" then .count else .vus * .count end) as $expected
      | (if $stage.api == "reservation" then 201 else 200 end) as $success
      | (if ($posts | length) != $expected then
          "送った件数が足りない: \($posts | length) 件 (\($expected) 件のはず)" else empty end),
        (if $stage.mode != "sustained" and ($posts | group_by(.round) | map(length)) != [range($stage.count) | $stage.vus] then
          "件数が \($stage.vus) 件ではない回がある" else empty end),
        ($posts | map(select((.status == $success and .code == "ok" or ($stage.short and .code == "out_of_stock")) | not))
          | group_by([.status, .code])[] | "想定外の応答か送信の失敗: \(.[0].status) \(.[0].code) が \(length) 件"),
        (if $stage.short then
          ($posts | group_by(.round)[] | {round: .[0].round, ok: map(select(.status == $success)) | length, ng: map(select(.code == "out_of_stock" and .status == 409)) | length}
            | select(.ok != $stage.stock or .ng != $stage.vus - $stage.stock)
            | "\(.round) 回目の 201 が \(.ok) 件、409 (out_of_stock) が \(.ng) 件 (\($stage.stock) 件と \($stage.vus - $stage.stock) 件のはず)")
          else empty end),
        ($posts + $probes | map(select(.connecting > 0)) | if length > 0 then "測る間に接続を張り直した: \(length) 件" else empty end),
        (if $stage.api == "reservation" and $stage.mode != "sustained" then
          ($clears | map(select(.status == 200)) | length) as $cleared
          | if $cleared != $stage.count * $stage.items or ($clears | length) != $cleared then
              "予約の記録を消す呼び出しの成功が \($cleared) 件 (\($stage.count * $stage.items) 件のはず)" else empty end
          else empty end),
        ($probes | map(select(.status != 200)) | if length > 0 then "GET の 200 ではない応答: \(length) 件" else empty end);
    # 送る時刻の乱れ。重い処理が割り込んだときにも起きる
    def late: map(select(.late)) | if length > 0 then "前の回と重なったか、送る時刻に遅れた: \(length) 件" else empty end;
    def by_kind($kind): map(select(.kind == $kind));
    by_kind("post") as $posts
    | by_kind("probe") as $probes
    | [problems($posts; by_kind("clear"); $probes)] as $problems
    | [late] as $late
    # 件数が合わないと計算できないので、値を出さない
    | (if $problems != [] or $late != [] then {}
      elif $stage.mode == "sustained" then
        # 終わった間隔の平均。最初の 1 件の、ロックを取る前の時間を含めない
        ($posts | map(.end) | (max - min) / (length - 1)) as $step
        # 待つ処理がまれに遅れて起きると、平均だけが上がり、中央値はほとんど変わらない。平均と最大の理屈の
        # 値は間隔の和なので平均の d から、段の幅の理屈の値は中央値の d から出す
        | ($posts | map(.end) | width) as $width
        | {step: $step, d: ($step - $stage.latency), width: $width, width_d: ($width - $stage.latency)}
      else
        ($posts | map(select(.round > 0)) | group_by(.round) | map(spans)) as $rounds
        | ($rounds | {
            max: (map(.max) | median), mean: (map(.mean) | median),
            mean_from_first: (map(.mean_from_first) | median), width: (map(.width) | median),
            spread: (map(.spread) | median), makespan: (map(.end - .start) | median),
            step_min: (map(.end - .start) | min / $stage.vus), step_max: (map(.end - .start) | max / $stage.vus)
          })
        # 着いた順に進むと、最後に終わるのは遅く送った人になり、max は、送る時刻がばらついた分だけ短くなる。
        # 判定には、最初の送信から最後の応答までの makespan を使い、max は記録だけにする
        | .step = .makespan / $stage.vus
        | .rps = $stage.vus * 1000 / .makespan
        # いちばん速い回の件数/秒。時刻は 1µs より細かい所が計算で丸められるので、時間を 1µs にそろえてから割る
        | .rps_max = $stage.vus * 1000 / ($rounds | map(.end - .start) | min | . * 1000 | round / 1000)
        | .per_item = [range(1; $stage.items + 1) as $item
            | $posts | map(select(.round > 0 and .item == $item)) | group_by(.round)
            | {count: (.[0] | length), makespan: (map((map(.end) | max) - (map(.end - .ms) | min)) | median)}
            | .step = .makespan / .count]
        | if $stage.mode == "probe" then
            ($probes | map(.start = .end - .ms | select(.start >= $rounds[0].start))
              | map(. as $probe | .overlap = any($rounds[]; .start < $probe.end and $probe.start < .end)
                | .inside = any($rounds[]; .start <= $probe.start and $probe.end <= .end))) as $marked
            | .probe = {
                busy: ($marked | map(select(.inside).ms) | {count: length, p50: (percentile(50)? // null), p99: (percentile(99)? // null)}),
                idle: ($marked | map(select(.overlap | not).ms) | {count: length, p50: (percentile(50)? // null), p99: (percentile(99)? // null)})
              }
          else . end
      end) as $values
    | $problems
      + (if $values.d != null and $values.d <= 0 then ["1 件あたりの時間が遅延より短い (\($values.step)ms)。1 件ずつ進んでいない"] else [] end)
      + (if $values.probe != null and ([$values.probe[].count] | min) < 100 then ["GET の標本が 100 件に足りない"] else [] end)
    | $stage + {
        problems: .,
        timing: ($late + (if $values.spread != null and $values.spread > $stage.vus * $stage.latency / 2 then
          ["送る時刻のばらつきが大きく、同時に送れていない (\($values.spread)ms)"] else [] end)),
        values: $values
      }' "$1"
}

# 段階 1 つ (stages の 1 行) を測り、rows.jsonl に 1 行足す。$1: first か retry。続き: stages の列
measure() {
  local run="$1" name="$2" mode="$3" api="$4" vus="$5" latency="$6" items="$7" stock="$8"
  local stage="$dir/$2-$1" count interval=0 min_ms window top_seconds top_pid condition short=false problem
  local server_cpu loop_cpu vm_cpu db_cpu tool_cpu mac_other mac_max mac_name metrics_count load
  local connections expected_connections aborted_probes
  if [ "$mode" = sustained ]; then
    # 10 秒ほど続く件数。予約は 1 人 1 件なので、1000 人の 1000 件までにする
    count=$((latency == 3 ? 3000 : 10000 / latency))
    min_ms=$((count * latency))
  else
    count=$((rounds + 1))
    interval=$((vus * (latency + assumed_hold_ms) / items + gap_ms))
    # 送っていない間の GET も、同じくらいの件数にする
    if [ "$mode" = probe ]; then
      interval=$((interval * 2))
    fi
    min_ms=$((lead_ms + rounds * interval))
  fi
  if [ "$api" = reservation ] && [ "$stock" -lt "$vus" ]; then
    short=true
  fi
  # 送るたびに自己ベストが上がるように、段階ごとに、前より高い点から始める
  score_base=$((score_base + 10000))
  echo "$name ($run): $((min_ms / 1000)) 秒以上"
  admin PUT /admin/latency \
    "{\"endpoint\":\"POST $(route_of "$api")\",\"min_ms\":$latency,\"max_ms\":$latency,\"reset_rate\":0}" 200
  if [ "$api" = reservation ]; then
    admin PUT /admin/limited-items/1 "{\"stock_total\":$stock,\"clear_records\":true}" 200
  fi

  # 道具が終わる前に、2 回目の CPU を読み終える
  window=$((min_ms / 1000 - 3))
  window=$((window < 1 ? 1 : window))
  top_seconds=$((window > 3 ? window - 2 : 1))
  load="$(load_average)"
  fetch_metrics "$stage.metrics.before"
  start_tool "$stage" "$mode" "$api" "$vus" "$count" "$interval" "$items" "$stock"
  wait_tool_running "$stage"
  pause 1
  snapshot "$stage" before
  top -l 2 -s "$top_seconds" -n 10 -o cpu -stats cpu,command > "$stage.top" &
  top_pid=$!
  pause "$window"
  snapshot "$stage" after
  wait_tool "$stage"
  wait "$top_pid"
  # サーバーは応答を書き終えたあとに数えるので、少し待つ
  pause 0.2
  fetch_metrics "$stage.metrics.after"

  extract_requests "$stage.out" > "$stage.requests.jsonl"
  # ほかの指標の行も入っていて、1 段階で 10MB を超える
  rm -f "$stage.out"
  read -r server_cpu loop_cpu vm_cpu <<< "$(cpu_between "$stage.server.before" "$stage.server.after")"
  read -r db_cpu _ <<< "$(cpu_between "$stage.db.before" "$stage.db.after")"
  read -r tool_cpu _ <<< "$(cpu_between "$stage.tool.before" "$stage.tool.after")"
  read -r mac_other mac_max mac_name <<< "$(mac_cpu "$stage.top")"
  metrics_count="$(metrics_between "$api" "$stage.metrics.before" "$stage.metrics.after")"
  connections="$(accepted_between "$stage.metrics.before" "$stage.metrics.after")" || {
    echo "/metrics に、受け付けた接続の数がない: $stage.metrics.before、$stage.metrics.after" >&2
    exit 1
  }
  aborted_probes="$(aborted_probes_between "$stage.metrics.before" "$stage.metrics.after")"
  # k6 は段階ごとに起動し直し、VU ごとに 1 本の接続を最後まで使い回す。GET を送る VU は 1 つ。
  # 予約の記録を消す VU と、この台本の PUT は、管理用のポートに送るので、数に入らない
  expected_connections="$vus"
  if [ "$mode" = probe ]; then
    expected_connections=$((vus + 1))
  fi
  condition="$(jq --null-input --compact-output \
    --arg name "$name" --arg run "$run" --arg mode "$mode" --arg api "$api" --argjson vus "$vus" \
    --argjson count "$count" --argjson latency "$latency" --argjson items "$items" --argjson stock "$stock" \
    --argjson short "$short" --argjson server "$server_cpu" --argjson loop "$loop_cpu" --argjson db "$db_cpu" \
    --argjson tool "$tool_cpu" --argjson vm "$vm_cpu" --argjson mac "$mac_other" --argjson mac_max "$mac_max" \
    --argjson vm_limit "$busy_vm_percent" --argjson process_limit "$busy_process_percent" \
    --argjson mac_limit "$busy_mac_percent" --argjson metrics_count "$metrics_count" --arg load "$load" \
    --argjson connections "$connections" --argjson expected_connections "$expected_connections" \
    --argjson aborted_probes "$aborted_probes" '
    ([$vm - $server - $db - $tool, 0] | max) as $other
    | {$name, $run, $mode, $api, $vus, $count, $latency, $items, $stock, $short, $metrics_count, $load,
        $connections, $expected_connections, $aborted_probes,
        cpu: {$server, $loop, $db, $tool, $other, $mac},
        disturbed: ($other >= $vm_limit or $mac >= $mac_limit or $mac_max >= $process_limit)}')"
  summarize "$stage.requests.jsonl" "$condition" > "$stage.json"
  cat "$stage.json" >> "$dir/rows.jsonl"

  while IFS= read -r problem; do
    [ -z "$problem" ] || fail "$name ($run): $problem"
  done <<< "$(jq --raw-output '.problems[]' "$stage.json")"
  # 割り込まれた 1 回目は、測り直すので、時刻の乱れだけでは不合格にしない
  while IFS= read -r problem; do
    if [ -z "$problem" ]; then
      continue
    elif [ "$run" = first ] && [ "$(jq .disturbed "$stage.json")" = true ]; then
      echo "$name ($run): ${problem}。測り直す" >&2
    else
      fail "$name ($run): $problem"
    fi
  done <<< "$(jq --raw-output '.timing[]' "$stage.json")"
  if [ "$metrics_count" != "$(jq 'if .mode == "sustained" then .count else .vus * .count end' "$stage.json")" ]; then
    fail "$name ($run): /metrics の件数の差 $metrics_count 件が、送るはずの件数と違う"
  fi
  # 使い回す接続が応答の前に切れると、k6 (Go の net/http) は、つなぎ直して送り直し、成功 1 件に数える
  # ことがある。このとき k6 の値では接続を張った時間が 0 のままなので、サーバーが受け付けた数で見つける
  # DOC: https://github.com/golang/go/blob/go1.27.3/src/net/http/transport.go
  # DOC: https://github.com/grafana/k6/blob/v2.4.0/lib/netext/httpext/tracer.go
  if [ "$connections" -ne "$expected_connections" ]; then
    fail "$name ($run): サーバーが受け付けた接続が $connections 本 ($expected_connections 本のはず)"
  fi
  if [ "$aborted_probes" -ne 0 ]; then
    fail "$name ($run): 応答を書き終える前に切れた GET /v1/users/me (499) が $aborted_probes 件"
  fi
  if [ "$(jq .disturbed "$stage.json")" = true ]; then
    echo "$name の途中で、重い処理が割り込んだ (CPU が最大のプロセス: $mac_name $mac_max%)" >&2
  fi
}

# rows.jsonl の形のファイル $2 を読み、下の関数を使った jq の式 $1 の値を出す
query() {
  jq --slurp --raw-output \
    --argjson tolerance "$tolerance_percent" --argjson theory_tolerance "$theory_percent" \
    --argjson added_tolerance "$added_tolerance_ms" \
    --argjson probe_slack "$probe_slack_ms" --arg names "$(awk '{ print $1 }' <<< "$stages")" '
    # 小数の桁を 3 つまでにする
    def ms: . * 1000 | round / 1000;
    # 段階 1 つの値。測り直したら、あとの値を使う。割り込みか、送るときの問題があれば null
    def values($name):
      map(select(.name == $name)) | last
      | if . == null or .disturbed or .problems + .timing != [] then null else .values end;
    def missing: {ok: false, detail: "使える値がそろわない"};
    # $a が $b から許す割合の中にあるか
    def near($a; $b): ($a / $b - 1 | fabs) * 100 <= $tolerance;
    def ratio($a; $b): "\(($a / $b - 1) * 1000 | round / 10)%";
    def judge_even($api):
      [values("\($api)-10", "\($api)-50", "\($api)-100")]
      | if any(. == null) then missing else
          map(.step) as $steps | ($steps | add / length) as $center
          | {ok: all($steps[]; near(.; $center)),
             detail: "最初の送信から最後の応答まで ÷ N は、10、50、100 件で \($steps | map("\(ms)ms") | join("、"))。平均 \($center | ms)ms からのずれは \($steps | map(ratio(.; $center)) | join("、"))"}
        end;
    # {n, value, theory} の並びが、すべて理屈の値に近いか
    def judge_theory($compared; $unit):
      {ok: all($compared[]; (.value / .theory - 1 | fabs) * 100 <= $theory_tolerance),
       detail: ($compared | map("\(.n) 件の\($unit)は \(.value | ms)ms (理屈の値 \(.theory | ms)ms、\(ratio(.value; .theory)))") | join("、"))};
    # 段の幅は、送る人数によらず 1 段になる。中央値なので、続けて送ったときの間隔も中央値で比べる
    def judge_width($api):
      . as $rows | values("\($api)-d").width as $step
      | [10, 50, 100 | . as $n | $rows | values("\($api)-\($n)") | {n: $n, value: .width?, theory: $step}]
      | if any(.value == null or .theory == null) then missing else judge_theory(.; "段の幅") end;
    # 10 件では、最初の 1 件がロックを取る前の時間の割合が大きいので、記録だけにする
    def judge_total($api; $key; $unit):
      . as $rows | values("\($api)-d").step as $step
      | [50, 100 | . as $n | $rows | values("\($api)-\($n)") | {n: $n, value: .[$key]?, theory: null}]
      | if $step == null or any(.value == null) then missing else
          map(.theory = (if $key == "mean_from_first" then (.n + 1) / 2 else .n end) * $step) | judge_theory(.; $unit)
        end;
    # 同時に送るすべての段階で、いちばん速い回の件数/秒が、遅延だけで決まる上限を超えないか。
    # 件数を割る時間は、最初の送信から最後の応答まで。送信と応答の時刻は、どちらも k6 のコンテナの同じ時計で
    # 読む。N 件に N 回の待ちが入る区間なので、最初の応答から測るなど、端の扱いを変えると待ちが 1 回分減り、
    # N が小さいほど値が大きく変わる (N = 10 では 1 割)。
    # 正しいサーバーは超えない。ロックの中の待ちは、設定した遅延より短くならず、同じ行では重ならない。
    # 409 の在庫切れもロックの中で待ち、待たない応答 (400、401、404) があれば、値を使わない。
    # 送信の時刻は、応答を読んだあとの処理の分だけ遅く見えるが、N 件分の d のほうがはるかに長い。
    # そのため、許す幅は付けない。測る間に k6 のコンテナの時計が巻き戻ったときだけは、超えて見えうる
    def judge_rate($api):
      . as $rows
      | [$names | split("\n")[] | select(startswith("\($api)-") and (endswith("-d") | not)) | . as $name
          | ($rows | map(select(.name == $name)) | last) as $row
          | {name: $name, value: ($rows | values($name).rps_max?), limit: (if $row == null then null else 1000 / $row.latency * $row.items end)}]
      | if any(.value == null) then missing else
          {ok: all(.[]; .value <= .limit),
           detail: (map("\(.name) は \(.value | ms) (上限 \(.limit | ms))") | join("、"))}
        end;
    def judge_added($api):
      [values("\($api)-100", "\($api)-added")]
      | if any(. == null) then missing else
          (.[1].step - .[0].step) as $added
          | {ok: ($added - 10 | fabs <= $added_tolerance), detail: "1 段は \($added | ms)ms 増えた"}
        end;
    def judge_items:
      [values("reservation-50", "reservation-items")]
      | if any(. == null) then missing else
          .[0].step as $single | .[1].per_item as $items
          | {ok: (($items | map(.count)) == [50, 50] and all($items[]; near(.step; $single))),
             detail: "最初の送信から最後の応答まで ÷ 50 は、アイテムごとに \($items | map("\(.step | ms)ms") | join("、"))。1 つのアイテムに 50 件のときは \($single | ms)ms"}
        end;
    def judge_probe:
      values("reservation-probe").probe
      | if . == null then missing else
          {ok: (.busy.p50 - .idle.p50 <= $probe_slack and .busy.p99 - .idle.p99 < 10),
           detail: "予約を送る間は p50 \(.busy.p50 | ms)ms、p99 \(.busy.p99 | ms)ms (\(.busy.count) 件)。送らない間は p50 \(.idle.p50 | ms)ms、p99 \(.idle.p99 | ms)ms (\(.idle.count) 件)"}
        end;
    def judge_stock:
      [values("reservation-100", "reservation-stock")]
      | if any(. == null) then missing else
          {ok: near(.[1].makespan; .[0].makespan),
           detail: "すべての回で 201 と 409 が 50 件ずつ。最初の送信から最後の応答までは \(.[1].makespan | ms)ms で、在庫が足りるときは \(.[0].makespan | ms)ms (\(ratio(.[1].makespan; .[0].makespan)))"}
        end;
    def judgements:
      . as $rows
      | (("reservation", "score", "raid") as $api
          | ({name: "\($api): N を変えても 1 段がそろう"} + ($rows | judge_even($api))),
            ({name: "\($api): 段の幅が、遅延 + d に近い"} + ($rows | judge_width($api))),
            ({name: "\($api): 平均が、理屈の値に近い"} + ($rows | judge_total($api; "mean_from_first"; "最初に送った時刻からの平均"))),
            ({name: "\($api): 最大が、理屈の値に近い"} + ($rows | judge_total($api; "makespan"; "最初の送信から最後の応答まで"))),
            ({name: "\($api): 遅延を 10ms 増やすと 1 段が 10ms 増える"} + ($rows | judge_added($api))),
            ({name: "\($api): いちばん速い回の件数/秒が、1000 ÷ 遅延 × アイテムの数を超えない"} + ($rows | judge_rate($api)))),
        ({name: "2 つの限定アイテムが独立している"} + judge_items),
        ({name: "GET /v1/users/me の時間が変わらない"} + judge_probe),
        ({name: "在庫が 50 でも最大が変わらない"} + judge_stock);
    # 測り直しが要るか、値を使えない段階
    def unusable:
      . as $rows | $names | split("\n")[] | . as $name | select($rows | values($name) == null);
    '"$1" "$2"
}

# 個人の情報 (ホスト名、ユーザー名、IP) と、ほかのコンテナの名前は書かない
write_conditions() {
  local header=libs/server/include/ghost/server/server.hpp changes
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
| 測ったサーバーのイメージ | $server_image (作成 $server_image_created) |
| 作業ツリーの HEAD | $(git rev-parse HEAD) |
| 作業ツリーの変更 | ${changes:-なし} |
| 送る場所 | サーバーと同じ Docker のネットワークのコンテナ (接続は、測る前に 1 人 1 本張り、使い回す) |
| 道具 | \`${k6_image%@*}\` |
| 繰り返し | $rounds 回 (その前の、値に使わない 1 回を除く) |
| ワーカーの数 | 通常 $(sed -n 's/.* kGeneralWorkers = \([0-9]*\);/\1/p' "$header")、競合 $(sed -n 's/.* kContentionWorkers = \([0-9]*\);/\1/p' "$header")、管理 $(sed -n 's/.* kAdminWorkers = \([0-9]*\);/\1/p' "$header") |
| 始める前の load average | $start_load |
| 始める前の、ほかのコンテナ | $start_containers |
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
  printf '\n| 確かめること | 結果 | 値 |\n| --- | --- | --- |\n'
  jq --raw-output '"| \(.name) | \(if .ok then "合格" else "不合格" end) | \(.detail) |"' "$dir/judgements.jsonl"
  printf '\n## 測った条件\n\n'
  write_conditions
  printf '\n## ロックを持つ間の時間\n\n'
  echo "同時 10 件で続けて送ったときの、終わった間隔の平均から、遅延を引いた値が d。中央値から引いた値が、中央値の d。どちらも、SQL、確定、次の人を起こす時間と、待つ処理が遅れて起きる分を含む。まれな遅れは、平均の d だけを大きくする。"
  printf '\n| API | 遅延 (ms) | 間隔の平均 (ms) | d (ms) | 間隔の中央値 (ms) | 中央値の d (ms) |\n| --- | --- | --- | --- | --- | --- |\n'
  query '
    . as $rows | ("reservation", "score", "raid") as $api
    | ($rows | values("\($api)-d")) as $v
    | ($rows | map(select(.name == "\($api)-d")) | last.latency) as $latency
    | if $v == null then "| \($api) | \($latency) | 使えない | - | - | - |"
      else "| \($api) | \($latency) | \($v.step | ms) | \($v.d | ms) | \($v.width | ms) | \($v.width_d | ms) |" end' "$dir/rows.jsonl"
  printf '\n## 理屈の値との比較\n\n'
  echo "値は、回ごとの値の中央値。かっこの中は、理屈の値と、そこからのずれ。理屈の値は、段の幅だけを遅延 + 中央値の d から、ほかを遅延 + d から計算する。"
  echo
  echo "±${theory_percent}% に入るかを判定に使うのは、名前が -10、-50、-100 で終わる段階の段の幅と、-50、-100 で終わる段階の、最初に送った時刻からの平均と、最初の送信から最後の応答まで。件数/秒は、いちばん速い回だけを、上限の判定に使う。ほかは記録だけ。"
  echo
  echo "平均は、それぞれが送った時刻からの応答の時間の平均。送る時刻がばらつくと、遅れて送った人の分だけ小さくなるので、判定には、その回で最初に送った時刻から、それぞれの応答までの平均を使う。"
  echo
  echo "最大は、それぞれが送った時刻からの応答の時間の最大。着いた順に進むと、遅れて送った人が最後に終わり、ばらついた分だけ小さくなる。最大に関わる判定 (1 段がそろうか、遅延を増やしたとき、2 つの限定アイテム、在庫が 50 のときも) には、最初の送信から最後の応答までを使う。1 段は、それを N で割った値。"
  printf '\n| 段階 | N | 遅延 (ms) | 段の幅 (ms) | 1 段 (ms) | 平均 (ms) | 最初に送った時刻からの平均 (ms) | 最大 (ms) | 最初の送信から最後の応答まで (ms) | 件数/秒 |\n'
  echo "| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |"
  query '
    def compared($value; $theory): "\($value | ms) (\($theory | ms)、\(ratio($value; $theory)))";
    . as $rows
    | $names | split("\n")[] | . as $name
    | ($rows | map(select(.name == $name)) | last) as $row
    | select($row.mode != "sustained")
    | ($rows | values($name)) as $v
    | ($rows | values("\($row.api)-d")) as $hold
    | if $v == null or $hold == null then "| \($name) | \($row.vus) | \($row.latency) | 使えない | - | - | - | - | - | - |"
      else
        ($row.latency + $hold.d) as $step
        # 分けた限定アイテムは、同時に進む
        | ($row.vus / $row.items) as $n
        | "| \($name) | \($row.vus) | \($row.latency) | \(if $row.items > 1 then "-" else compared($v.width; $row.latency + $hold.width_d) end) | \(compared($v.step; $step / $row.items)) | \(compared($v.mean; ($n + 1) / 2 * $step)) | \(compared($v.mean_from_first; ($n + 1) / 2 * $step)) | \(compared($v.max; $n * $step)) | \(compared($v.makespan; $n * $step)) | \(compared($v.rps; 1000 / $step * $row.items)) |"
      end' "$dir/rows.jsonl"
  printf '\n## 測ったすべての段階\n\n'
  echo "\`retry\` は、割り込まれた段階の測り直し。1 段の範囲は、最初の送信から最後の応答まで ÷ N の、いちばん小さい回と大きい回。送る時刻のばらつきは、最初に送った人と最後に送った人の差。接続は、負荷用のポートで受け付けた数で、かっこの中は、送る側の人数 (GET を送る 1 人を含む)。GET の 499 は、応答を書き終える前に切れた GET /v1/users/me の件数。どちらも判定に使う。"
  printf '\n| 段階 | 回 | 1 段の範囲 (ms) | 送る時刻のばらつき (ms) | /metrics の件数 | 接続 (本) | GET の 499 | load average | CPU: サーバー | PostgreSQL | 道具 | Docker のほか | Mac のほか | 問題 | 割り込み |\n'
  echo "| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |"
  query '.[]
    | (if .values.step_min == null then "-" else "\(.values.step_min | ms)〜\(.values.step_max | ms)" end) as $range
    | (if .values.spread == null then "-" else .values.spread | ms end) as $spread
    | "| \(.name) | \(.run) | \($range) | \($spread) | \(.metrics_count) | \(.connections) (\(.expected_connections)) | \(.aborted_probes) | \(.load) | \(.cpu.server)% | \(.cpu.db)% | \(.cpu.tool)% | \(.cpu.other | ms)% | \(.cpu.mac)% | \(.problems + .timing | length) | \(if .disturbed then "あり" else "なし" end) |"
  ' "$dir/rows.jsonl"
  cat << END

## 読み方

- 競合用のワーカーより多く送ると、行のロックを待つのはワーカーの数までで、残りはサーバーのキューで待つ。どちらも 1 件ずつ進むので、理屈の値は変わらない
- 競合用のワーカーは、競合を作る API が共有する。1 つの行にワーカーの数 (16) 以上が集中すると、ワーカーが埋まり、別の行や、ほかの競合の API もキューで待つ。2 つの限定アイテムに半分ずつ送る段階では、これは見えない
- 在庫が 50 の段階では、409 が書き込みと確定をしないので、その分 d が短い。最初の送信から最後の応答までは、在庫が足りるときより必ず少し短くなる
- 最初の 1 件がロックを取るまでの時間 (認証など) は、理屈の値に入れていない。N が小さいほど、1 段が大きく出る
- この Mac では、サーバーと関係なく、タイマーで待つ処理が最大 10ms ほど遅れて起きる。ロックの中で起きると、待っている全員に足される
- 途中の 1 件だけが 1 段ぶん余分に待つようなずれは、±10% に入るので見つからない。間隔の最大を見れば分かるが、上のタイマーの遅れと見分けられないので、判定していない
END
}

# 片付けの中で、コマンドを動かす。docker は INT を自分で受けるので、こちらで無視しても、もう一度
# Ctrl-C を押すと途中で終わる。プロセスのグループを分け、届かせない
run_shielded() {
  local code=0
  set -m
  "$@" < /dev/null &
  set +m
  wait "$!" || code=$?
  return "$code"
}

cleanup() {
  local status=$? pid
  # 片付けの途中で止められると、遅延の設定とコンテナが残る。出力を tee などに渡していると、
  # Ctrl-C で渡した先が先に終わり、表示しただけで SIGPIPE で止まりうる
  trap '' INT TERM HUP PIPE
  # 無視すると、表示は失敗に変わる。それで止まらないようにする
  set +e
  # bash 3.2 では、未定義の変数で止まったときに、終了コードが 0 になることがある
  if [ "$finished" = false ] && [ "$status" -eq 0 ]; then
    status=1
  fi
  # 止まる前に出せなかった行が bash に残っていると、次に書くファイルや $() に混ざるので、捨てる
  echo -n > /dev/null
  # 道具は SIGTERM では終わらないことがあり、docker run を先に止めようとすると待ち続ける
  run_shielded docker rm --force "$tool_name" > /dev/null 2>&1
  for pid in $(jobs -pr); do
    kill -TERM "$pid" 2> /dev/null
    wait "$pid" 2> /dev/null
  done
  # docker run がコンテナを作る途中だったときのために、もう一度消す
  run_shielded docker rm --force "$tool_name" > /dev/null 2>&1
  if ! run_shielded docker ps --all --quiet --filter "name=^/$tool_name\$" > "$dir/leftover.txt" 2>&1 ||
    [ -s "$dir/leftover.txt" ]; then
    echo "k6 のコンテナが残っているか、調べられない。消すには: docker rm --force $tool_name" >&2
    [ "$status" -ne 0 ] || status=1
  fi
  # サブシェルで動かし、失敗しても終了コードを選べるようにする
  (reset_state) || {
    echo "設定と記録を初期状態に戻せない。サーバーが動いているときに、POST /admin/reset を送る" >&2
    [ "$status" -ne 0 ] || status=1
  }
  exit "$status"
}

main() {
  local name columns retries judgement verdict
  if [ "$#" -ne 0 ]; then
    echo "使い方: scripts/verify-contention.sh" >&2
    exit 1
  fi
  rounds="${VERIFY_CONTENTION_ROUNDS:-20}"
  if ! [[ "$rounds" =~ ^[1-9][0-9]?$ ]]; then
    echo "VERIFY_CONTENTION_ROUNDS は 1〜99 の整数にする: $rounds" >&2
    exit 1
  fi
  # 投入した自己ベストの最大の 1000000 より高い点から始める
  score_base=2000000

  started_at="$(date '+%Y-%m-%d %H:%M:%S %z')"
  dir="tmp/logs/verify-contention/$(date +%Y%m%d-%H%M%S)"
  mkdir -p "$dir"
  admin_address="$(docker compose port server 19090)"
  server="$(docker compose ps --quiet server)"
  db="$(docker compose ps --quiet db)"
  # 直接呼ぶと、作業ツリーと違うソースから作ったサーバーを測りうるので、動いているものを記録する
  server_image="$(docker inspect --format '{{.Image}}' "$server")"
  server_image_created="$(docker image inspect --format '{{.Created}}' "$server_image")" || server_image_created=不明
  network="$(docker inspect --format '{{range $name, $_ := .NetworkSettings.Networks}}{{println $name}}{{end}}' "$server" | head -n 1)"
  tool_name="ghost-node-contention-$$"

  # 取得の通信と展開が、測定に重ならないようにする
  docker pull --quiet "$k6_image"
  require_idle

  finished=false
  trap cleanup EXIT
  # 書かないと、Ctrl-C で止めたときに、終了コードが 0 になることがある
  trap 'exit 130' INT
  trap 'exit 143' TERM
  trap 'exit 129' HUP
  trap 'exit 141' PIPE
  reset_state

  # 繰り返しの中のコマンドに、一覧を標準入力として読ませないように、3 番で読む
  while read -r -u 3 -a columns; do
    measure first "${columns[@]}"
  done 3<<< "$stages"
  retries="$(query '. as $rows | group_by(.name)[] | last | select(.disturbed) | .name' "$dir/rows.jsonl")"
  while read -r -u 3 -a columns; do
    if grep --quiet --line-regexp --fixed-strings -- "${columns[0]}" <<< "$retries"; then
      measure retry "${columns[@]}"
    fi
  done 3<<< "$stages"

  while IFS= read -r name; do
    [ -z "$name" ] || fail "$name に、割り込みと問題のない値がない"
  done <<< "$(query unusable "$dir/rows.jsonl")"
  query 'judgements | tojson' "$dir/rows.jsonl" > "$dir/judgements.jsonl"
  while IFS= read -r judgement; do
    [ -z "$judgement" ] || fail "$judgement"
  done <<< "$(jq --raw-output 'select(.ok | not) | "「\(.name)」を満たさない。\(.detail)"' "$dir/judgements.jsonl")"

  if [ -s "$dir/failures.txt" ]; then
    verdict=不合格
  elif [ -n "${VERIFY_CONTENTION_ROUNDS:-}" ]; then
    verdict="繰り返しの回数を変えたので、判定しない"
  else
    verdict=合格
  fi
  write_summary "$verdict" > "$dir/summary.md"
  cat "$dir/summary.md"
  echo
  echo "記録: $dir"
  finished=true
  if [ "$verdict" != 合格 ]; then
    exit 1
  fi
}

cd "$(dirname "${BASH_SOURCE[0]}")/.."

# source で読むと、測らずに関数だけを使える
if [ "${BASH_SOURCE[0]}" = "$0" ]; then
  main "$@"
fi
