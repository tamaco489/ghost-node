#!/usr/bin/env bash
# ランキングの上位の一覧の遅延が、二山に分かれるかを確かめる。
# キャッシュを返す速い応答と、集計し直す遅い応答がある。
# 動いているサーバーの GET /v1/rankings/{event_id} に、curl で送る。
#   1. 1 秒に 10 件ほどを 1500 件続けて送る。
#      遅い応答の間隔、割合、分布、2 つの山の位置と、
#      集計した時刻の古さを確かめる
#   2. キャッシュが切れた直後に 20 件を同時に送り、待つのが 1 件だけかを確かめる
# 3 分半ほどかかる。始める前にほかの重い処理を見つけたら、測らずに 1 で終わる。
# 始めたあとに見つけたら、最後まで測るが、合格にせず、1 で終わる。
# 時刻、乱数、遅延、障害の設定は、初期状態に戻す。
# 戻すのは、始める前と、終わったときと、途中で止めたとき。
# DB は変えない。スコアが初期の値と違うときは、測らずに 1 で終わる。
# 生の値とまとめ (summary.md) を残す。
# 場所は tmp/logs/verify-ranking-latency/<日時>/。
# Mac で動かす。直接呼ぶと、サーバーをビルドし直さず、動いているものを測る。
# just/verify.just の verify-ranking-latency から呼ぶ。
# 使い方: scripts/verify-ranking-latency.sh
set -euo pipefail

# admin、sample_load、write_conditions、stats、fail、cleanup を使う。
# リポジトリの直下にも移る
# shellcheck source=scripts/verify-latency.sh
source "$(dirname "${BASH_SOURCE[0]}")/verify-latency.sh"

readonly event_id=1
readonly steady_count=1500
readonly burst_count=20
# 速い応答の上限と、遅い応答の下限 (ms)。下限は、注入する遅延の既定の値。
# この間に値があれば不合格
readonly fast_max_ms=50
readonly slow_min_ms=300
# 山の位置の上限 (ms)。速い山は p50、遅い山は最大で見る。
# 山が 2 つに分かれていても、どちらかが全体に遅ければ不合格にする。
# 速い応答は 3ms 前後になる。
# 遅い応答は、注入する 300ms に集計の SQL の時間を足した値になる。
# これに、ほかの処理による揺れの余裕を足して決めた。
# 不合格を合格にするために広げない
readonly fast_p50_max_ms=10
readonly slow_max_ms=400
# キャッシュの期限と、遅い応答の間隔の上限 (秒)
readonly lifetime=30
readonly interval_max=30.6

# awk で使う関数。
# seconds は、UTC の日時 (2026-01-02T03:04:05.678Z) を 1970 年からの秒にする
# macOS の awk には mktime がない
# DOC: https://howardhinnant.github.io/date_algorithms.html#days_from_civil
# shellcheck disable=SC2016 # $ は awk が読む
readonly awk_seconds='
  function seconds(text, y, m, d, era, yoe, doy) {
    y = substr(text, 1, 4) + 0; m = substr(text, 6, 2) + 0; d = substr(text, 9, 2) + 0
    if (m <= 2) y--
    era = int(y / 400); yoe = y - era * 400
    doy = int((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5) + d - 1
    return (era * 146097 + yoe * 365 + int(yoe / 4) - int(yoe / 100) + doy - 719468) * 86400 \
      + substr(text, 12, 2) * 3600 + substr(text, 15, 2) * 60 + substr(text, 18, length(text) - 18)
  }'

# 読み込んだ cleanup からも呼ばれる。障害の設定も集計に掛かるので、一緒に戻す
# targets を省くと、予約やギルドなどの DB の記録も初期状態に戻る
reset_settings() {
  admin POST /admin/reset '{"targets":["clock","random","latency","faults"]}' 204
}

# 初期のスコアと違う行があれば、測らない。
# スコアを変えると、集計の時間の条件が変わる
require_initial_scores() {
  local changed
  read -r participants changed <<< "$(docker compose exec -T db psql --no-psqlrc -v ON_ERROR_STOP=1 \
    -h 127.0.0.1 -U ghost_node -d ghost_node -At -F ' ' -c "
      WITH now AS (SELECT user_id, best_score, achieved_at FROM ranking_scores WHERE event_id = $event_id),
        initial AS (SELECT user_id, best_score, achieved_at FROM ranking_initial_scores WHERE event_id = $event_id)
      SELECT (SELECT count(*) FROM now),
        (SELECT count(*) FROM ((TABLE now EXCEPT TABLE initial) UNION ALL (TABLE initial EXCEPT TABLE now)) AS d)" \
    < /dev/null)"
  if [ "${changed:-}" != 0 ] || [ "$participants" = 0 ]; then
    echo "ランキングのスコアが初期の値ではないので、測らない (参加者 ${participants:-不明}、違う行 ${changed:-不明})。" >&2
    echo "just db-load all か、POST /admin/reset の rankings で、初期の値に戻す" >&2
    exit 1
  fi
}

# 裏で送ったものが終わるのを待ってから、設定を戻す。
# 待つのは、curl の --max-time の 5 秒まで
# 待たないと、終わったあとも送信が残り、重い処理のロックも外れない
finish() {
  local status=$?
  # 片付けの途中で止められると、設定が残る。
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
  wait
  # 続きの cleanup が、画面に出せないだけで終わらないようにする
  set +e
  # cleanup は、直前の終了コードを読む
  (exit "$status")
  cleanup
}

# 1 件を送り、$1.raw.txt に 1 行足す。空白で区切り、次の順に書く。
# 番号、送る前の時刻、受けたあとの時刻、curl の終了コード、ステータス、
# 送る直前、最初のバイト、集計した時刻。
# 本文が途中で切れても、ステータスは 200 になる
# $2: 番号。失敗しても止めず、判定で数える
send_one() {
  local started ended result code=0 aggregated_at=-
  local pattern='"aggregated_at":"([^"]+)"'
  started="$(date +%s.%N)"
  result="$(curl --disable --silent --show-error --noproxy '*' --max-time 5 \
    --header 'Authorization: Bearer user-123' \
    --write-out '\n%{http_code} %{time_pretransfer} %{time_starttransfer}' \
    "http://$load_address/v1/rankings/$event_id" 2>> "$dir/curl-errors.txt")" || code=$?
  ended="$(date +%s.%N)"
  if [[ "$result" =~ $pattern ]]; then
    aggregated_at="${BASH_REMATCH[1]}"
  fi
  echo "$2 $started $ended $code ${result##*$'\n'} $aggregated_at" >> "$dir/$1.raw.txt"
}

# $1.raw.txt を番号の順に並べ、
# 最後まで読めた 200 の応答だけを $1.rows.txt に書く。
# 形は「番号 送る前の時刻 受けたあとの時刻 ミリ秒 集計した時刻」。
# 時刻は 1970 年からの秒
# ほかの応答は $1.errors.txt に書く。$1.txt は stats に渡す「番号 ミリ秒」。
# $2: 送った件数
convert() {
  local errors received
  : > "$dir/$1.errors.txt"
  sort -n "$dir/$1.raw.txt" | awk -v errors="$dir/$1.errors.txt" "$awk_seconds"'
    $4 != 0 || $5 != 200 || $8 == "-" { print > errors; next }
    { printf "%d %.3f %.3f %.3f %.3f\n", $1, $2, $3, ($7 - $6) * 1000, seconds($8) }' > "$dir/$1.rows.txt"
  awk '{ print $1, $4 }' "$dir/$1.rows.txt" > "$dir/$1.txt"
  errors="$(awk 'END { print NR }' "$dir/$1.errors.txt")"
  received="$(awk 'END { print NR }' "$dir/$1.rows.txt")"
  if [ "$errors" -ne 0 ] || [ "$received" -ne "$2" ]; then
    fail "$1 の $2 件のうち、最後まで読めて、集計した時刻のある 200 の応答は $received 件"
  fi
  if [ "$received" -eq 0 ]; then
    echo "$1 で 1 件も測れない。応答は $dir/$1.errors.txt にある" >&2
    exit 1
  fi
}

# サーバーの時計が Mac の時計よりどれだけ進んでいるかを、秒で出す。
# 形は「差 誤差の上限」
# Docker の仮想マシンの時計は、Mac の時計とずれることがある
clock_offset() {
  local before after state
  before="$(date +%s.%N)"
  state="$(curl --disable --silent --show-error --fail --noproxy '*' --max-time 5 \
    "http://$admin_address/admin/state")" || return
  after="$(date +%s.%N)"
  sed -n 's/.*"now":"\([^"]*\)".*/\1/p' <<< "$state" | awk -v before="$before" -v after="$after" "$awk_seconds"'
    { found = 1; printf "%.4f %.4f\n", seconds($1) - (before + after) / 2, (after - before) / 2 }
    END { if (!found) exit 1 }'
}

# キャッシュが切れて 0.3 秒たつまで待つ。$1: 集計した時刻、$2: 時計の差
wait_expiry() {
  local now
  while true; do
    now="$(date +%s.%N)"
    if [ "$(awk -v now="$now" -v at="$1" -v offset="$2" -v life="$lifetime" \
      'BEGIN { print (now + offset - at >= life + 0.3 ? "yes" : "no") }')" = yes ]; then
      return
    fi
    sleep 0.2
  done
}

# 2 つの山の間に値がないかを確かめる
judge_gap() {
  local between
  between="$(awk -v low="$fast_max_ms" -v high="$slow_min_ms" '
    $2 > low && $2 < high { n++; if (n <= 5) printf "%s%d 件目 %sms", (n > 1 ? "、" : ""), $1, $2 }
    END { if (n > 5) printf "、ほか %d 件", n - 5 }' "$dir/$1.txt")"
  if [ -n "$between" ]; then
    fail "$1 に、${fast_max_ms}ms を超え ${slow_min_ms}ms 未満の値がある: $between"
  fi
}

# steady の 2 つの山の位置を確かめる。
# 「速い山の p50 遅い山の最大」を peaks.txt に書く。
# 山に値がなければ - にし、不合格にする。
# burst は 20 件を同時に送るので、混み合う分が入り、使わない
judge_peaks() {
  local fast slow
  LC_ALL=C sort -n -k 2,2 "$dir/steady.txt" | awk -v low="$fast_max_ms" -v high="$slow_min_ms" '
    $2 <= low { fast[++n] = $2 }
    $2 >= high { slow = $2 }
    END { print (n ? fast[int((n + 1) / 2)] : "-"), (slow == "" ? "-" : slow) }' > "$dir/peaks.txt"
  read -r fast slow <<< "$(cat "$dir/peaks.txt")"
  if ! awk -v value="$fast" -v max="$fast_p50_max_ms" 'BEGIN { exit !(value != "-" && value + 0 <= max + 0) }'; then
    fail "steady の速い山の p50 が ${fast}ms で、上限の ${fast_p50_max_ms}ms 以下ではない"
  fi
  if ! awk -v value="$slow" -v max="$slow_max_ms" 'BEGIN { exit !(value != "-" && value + 0 <= max + 0) }'; then
    fail "steady の遅い応答の最大が ${slow}ms で、上限の ${slow_max_ms}ms 以下ではない"
  fi
}

# steady の遅い応答を slow.txt に書き、間隔、件数、集計の回数を確かめる。
# 形は「番号 ミリ秒 集計した時刻 前との間隔 送る間隔 待つ間に送った件数」。
# $1: 始める前にキャッシュにあった、集計した時刻
# 間隔は、サーバーが集計した時刻で比べる。
# 送った時刻は、curl の起動の時間でずれるため、参考にする
judge_slow() {
  local line
  awk -v slow="$slow_min_ms" '
    { start[NR] = $2 }
    $4 >= slow { n++; row[n] = NR; id[n] = $1; end[n] = $3; ms[n] = $4; at[n] = $5 }
    END {
      for (i = 1; i <= n; i++) {
        during = 0
        for (j = row[i] + 1; j <= NR && start[j] < end[i]; j++) during++
        # 最後の 1 件のあとは送らないので、数えない
        printf "%d %.3f %.3f %s %s %s\n", id[i], ms[i], at[i], (i > 1 ? sprintf("%.3f", at[i] - at[i - 1]) : "-"), \
          (i > 1 ? sprintf("%.3f", start[row[i]] - start[row[i - 1]]) : "-"), (row[i] < NR ? during : "-")
      }
    }' "$dir/steady.rows.txt" > "$dir/slow.txt"
  # 空白で区切り、次の順に出す。
  # 件数、全体の件数、送った秒数、1 秒の件数、送る間隔の最大、件数の下限、
  # 件数の上限
  awk -v life="$lifetime" -v max="$interval_max" '
    FILENAME == ARGV[1] { slow++; next }
    { if (n++) { gap = $2 - last; if (gap > most) most = gap } else first = $2; last = $2 }
    END {
      span = last - first
      printf "%d %d %.1f %.2f %.3f %d %d\n", slow, n, span, (span > 0 ? (n - 1) / span : 0), most, \
        int(span / max), int(span / life) + 1
    }' "$dir/slow.txt" "$dir/steady.rows.txt" > "$dir/rate.txt"
  # 遅い応答の集計でも、始める前の集計でもない時刻があれば、ほかから送られている
  awk -v life="$lifetime" -v max="$interval_max" -v first="$1" '
    FILENAME == ARGV[1] {
      if ($4 != "-" && ($4 < life || $4 > max))
        printf "steady の %d 件目の遅い応答が、前の集計から %s 秒で出た (合格は %s〜%s 秒)\n", $1, $4, life, max
      if ($6 == "0") printf "steady の %d 件目の遅い応答を待つ間に、次を送っていない\n", $1
      known[$3] = 1; next
    }
    FILENAME == ARGV[2] {
      if ($3 < 120) printf "steady を続けて送ったのが %s 秒で、120 秒より短い\n", $3
      if ($1 < $6 || $1 > $7) printf "steady の遅い応答が %d 件で、%d〜%d 件ではない\n", $1, $6, $7
      next
    }
    $5 != first && !($5 in known) { known[$5] = 1; other++ }
    END { if (other) printf "steady に、遅い応答のどれとも合わない集計が %d 回ある。ほかからも送られている\n", other }
  ' "$dir/slow.txt" "$dir/rate.txt" "$dir/steady.rows.txt" > "$dir/slow-failures.txt"
  while IFS= read -r line; do
    fail "$line"
  done < "$dir/slow-failures.txt"
}

# 受けたときに、集計した時刻が古すぎないかを確かめる。$1: 時計の差、$2: 差の誤差
# 上限は、期限と、遅い応答の時間の最大に、次の 2 つを足す。
# どちらも、サーバーが正しくても古く見える分
#   送る間隔の最大: 集計は、切れたあとの最初の 1 件が届いてから始まる。
#     届くまでの分だけ、始まりが遅れる。
#     集計を待つ間に返る前のキャッシュも、その分だけ古くなる
#   時計の差の誤差: 受けた時刻は Mac、集計した時刻はサーバーの時計で測る。
#     差は、往復の時間の分だけ正しく測れない。測る間に差が変わった分も入る
# 次の形で age.txt に書く。
# 「最大の古さ 番号 上限 送る間隔を足さない上限 それを超えた件数」
judge_age() {
  local oldest number limit
  awk -v offset="$1" -v error="$2" -v life="$lifetime" -v slow="$slow_min_ms" '
    FNR == NR { gap = $5; next }
    {
      age[++n] = $3 + offset - $5; id[n] = $1
      if (n == 1 || age[n] > oldest) { oldest = age[n]; number = $1 }
      if ($4 >= slow && $3 - $2 > longest) longest = $3 - $2
    }
    END {
      strict = life + longest + error
      for (i = 1; i <= n; i++) if (age[i] > strict) over++
      printf "%.3f %d %.3f %.3f %d\n", oldest, number, strict + gap, strict, over
    }' "$dir/rate.txt" "$dir/steady.rows.txt" > "$dir/age.txt"
  read -r oldest number limit _ <<< "$(cat "$dir/age.txt")"
  if awk -v age="$oldest" -v limit="$limit" 'BEGIN { exit !(age > limit) }'; then
    fail "steady の $number 件目の aggregated_at が、受けたときに $oldest 秒前で、上限の $limit 秒より古い"
  fi
}

# 同時に送った burst のうち、待ったのが集計し直した 1 件だけかを確かめる。
# $1: 切れた集計の時刻
# burst-result.txt に、空白で区切り、次の順に書く。
# 待った件数、新しい集計を返した件数、切れた集計を返した件数、送り始めの幅、
# 集計し直した件数
judge_burst() {
  local waited fresh stale aggregated
  awk -v old="$1" -v low="$fast_max_ms" -v high="$slow_min_ms" '
    { if (NR == 1 || $2 < first) first = $2; if ($2 > last) last = $2 }
    $4 > low { waited++ }
    $5 > old { fresh++ }
    $5 == old { stale++ }
    $4 >= high && $5 > old { aggregated++ }
    END { printf "%d %d %d %.3f %d\n", waited, fresh, stale, last - first, aggregated }' "$dir/burst.rows.txt" > "$dir/burst-result.txt"
  read -r waited fresh stale _ aggregated <<< "$(cat "$dir/burst-result.txt")"
  if [ "$waited" -ne 1 ]; then
    fail "同時に送った $burst_count 件のうち、待った (${fast_max_ms}ms を超えた) のが 1 件ではない: $waited 件"
  fi
  if [ "$fresh" -ne 1 ] || [ "$stale" -ne $((burst_count - 1)) ]; then
    fail "同時に送った $burst_count 件のうち、新しい集計を返したのが 1 件、切れた集計を返したのが $((burst_count - 1)) 件、ではない: $fresh 件と $stale 件"
  fi
  if [ "$aggregated" -ne 1 ]; then
    fail "同時に送った $burst_count 件のうち、${slow_min_ms}ms 以上待って新しい集計を返したのが 1 件ではない: $aggregated 件"
  fi
}

# まとめを書く。
# $1: 判定、$2 と $3: 時計の差と誤差、$4: burst を送り始めたときの、
# 切れてからの秒数
write_summary() {
  local name
  echo "## 判定"
  echo
  echo "$1"
  if [ -s "$dir/failures.txt" ]; then
    echo
    sed 's/^/- /' "$dir/failures.txt"
  fi
  printf '\n## 測った条件\n\n'
  write_conditions
  echo "| 送り先 | \`GET /v1/rankings/$event_id\` (\`limit\` は既定の 100) |"
  echo "| 参加者の数 | $participants (すべて初期のスコア) |"
  echo "| 時刻、遅延、障害 | 初期状態 (実時間、遅延は $slow_min_ms ms、障害なし) |"
  echo "| サーバーと Mac の時計の差 | $2 秒 (誤差は $3 秒まで) |"
  printf '\n測るサーバーと DB のほかに動いていたもの。\n\n'
  echo "| いつ | load average | ほかのコンテナの CPU の合計 | CPU が最大のプロセス | 重い処理 |"
  echo "| --- | --- | --- | --- | --- |"
  cat "$dir/load.txt"
  printf '\n## 測った値 (ms)\n\n'
  echo "値は \`time_starttransfer - time_pretransfer\`。steady は続けて送ったもの、burst は同時に送ったもの。"
  printf '\n| 測定 | 件数 | 最小 | p50 | p99 | 最大 | 平均 |\n| --- | --- | --- | --- | --- | --- | --- |\n'
  for name in steady burst; do
    stats "$dir/$name.txt" | awk -v name="$name" '{ printf "| %s | %s | %s | %s | %s | %s | %s |\n", name, $1, $2, $3, $4, $5, $6 }'
  done
  printf '\n## 分布 (件数)\n\n'
  echo "合格は、${fast_max_ms}ms を超え ${slow_min_ms}ms 未満の値が、steady にない。"
  printf '\n| 区間 | steady | burst |\n| --- | --- | --- |\n'
  awk -v low="$fast_max_ms" -v high="$slow_min_ms" '
    function bin(ms) {
      if (ms > low && ms < high) return 5
      if (ms < high) return ms < 5 ? 1 : ms < 10 ? 2 : ms < 20 ? 3 : 4
      return ms < high + 10 ? 6 : ms < high + 50 ? 7 : 8
    }
    FNR == 1 { file++ }
    { count[file, bin($2)]++ }
    END {
      split("5ms 未満|5ms 以上 10ms 未満|10ms 以上 20ms 未満|20ms 以上 " low "ms 以下|" low "ms を超え " high "ms 未満|" \
        high "ms 以上 " high + 10 "ms 未満|" high + 10 "ms 以上 " high + 50 "ms 未満|" high + 50 "ms 以上", name, "|")
      for (i = 1; i <= 8; i++) printf "| %s | %d | %d |\n", name[i], count[1, i], count[2, i]
    }' "$dir/steady.txt" "$dir/burst.txt"
  printf '\n## 山の位置 (steady、ms)\n\n'
  printf '| 確認 | 上限 | 実際 |\n| --- | --- | --- |\n'
  awk -v fast="$fast_p50_max_ms" -v slow="$slow_max_ms" '{
    printf "| 速い山の p50 | %s | %s |\n| 遅い応答の最大 | %s | %s |\n", fast, $1, slow, $2 }' "$dir/peaks.txt"
  printf '\n## 遅い応答の間隔と割合\n\n'
  echo "合格は、集計の間隔が ${lifetime}.0〜$interval_max 秒。送る間隔は参考の値。"
  printf '\n| 番号 | 値 (ms) | 集計の間隔 (秒) | 送る間隔 (秒) | 待つ間に送った件数 |\n| --- | --- | --- | --- | --- |\n'
  awk '{ printf "| %s | %s | %s | %s | %s |\n", $1, $2, $4, $5, $6 }' "$dir/slow.txt"
  echo
  awk '{ printf "%s 秒の間に %d 件 (1 秒に %s 件、送る間隔の最大は %s 秒) を送り、遅い応答は %d 件 (%.3f%%)。合格は %d〜%d 件。\n",
    $3, $2, $4, $5, $1, $1 * 100 / $2, $6, $7 }' "$dir/rate.txt"
  printf '\n## aggregated_at の古さ\n\n'
  awk '{
    printf "受けたときの古さの最大は %s 秒 (%d 件目)。合格は %s 秒以下で、期限、遅い応答の時間、時計の差の誤差、送る間隔の最大の合計。\n", $1, $2, $3
    printf "送る間隔を足さない %s 秒を超えたのは %d 件 (判定に使わない)。\n", $4, $5
  }' "$dir/age.txt"
  printf '\n## 切れた直後に同時に送った %d 件\n\n' "$burst_count"
  awk -v late="$4" -v low="$fast_max_ms" -v high="$slow_min_ms" -v count="$burst_count" '{
    printf "切れてから %s 秒後に送り始め、%s 秒の間にすべてを送り始めた。\n\n", late, $4
    printf "| 確認 | 期待 | 実際 |\n| --- | --- | --- |\n"
    printf "| 待った (%dms を超えた) 件数 | 1 | %d |\n", low, $1
    printf "| 新しい集計を返した件数 | 1 | %d |\n", $2
    printf "| 切れた集計を返した件数 | %d | %d |\n", count - 1, $3
    printf "| %dms 以上待って新しい集計を返した件数 | 1 | %d |\n", high, $5
  }' "$dir/burst-result.txt"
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
  local i first_at last_at clock offset error offset_after error_after late busy_when verdict passed
  if [ "$#" -ne 0 ]; then
    echo "使い方: scripts/verify-ranking-latency.sh" >&2
    exit 1
  fi

  started_at="$(date '+%Y-%m-%d %H:%M:%S %z')"
  dir="tmp/logs/verify-ranking-latency/$(date +%Y%m%d-%H%M%S)"
  mkdir -p "$dir"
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
  require_initial_scores

  finished=false
  trap finish EXIT
  # 書かないと、Ctrl-C で止めたときに、終了コードが 0 になることがある
  trap 'exit 130' INT
  trap 'exit 143' TERM
  reset_settings
  # 1 行で書くと、失敗しても止まらない
  clock="$(clock_offset)"
  read -r offset error <<< "$clock"

  # キャッシュがないと、集計の終わりを待つ応答が 2 つの山の間に入る。
  # そのため、先に 1 件で作る
  send_one warmup 1
  convert warmup 1
  first_at="$(awk '{ print $5 }' "$dir/warmup.rows.txt")"

  echo "steady: 1 秒に 10 件ほどで、$steady_count 件を送る"
  for ((i = 1; i <= steady_count; i++)); do
    # 裏で送り、遅い応答を待つ間も次を送る
    send_one steady "$i" &
    sleep 0.1
  done
  wait
  convert steady "$steady_count"
  sample_load "steady のあと"

  last_at="$(awk '$5 > last { last = $5 } END { printf "%.3f", last }' "$dir/steady.rows.txt")"
  echo "burst: キャッシュが切れるのを待ち、$burst_count 件を同時に送る"
  wait_expiry "$last_at" "$offset"
  for ((i = 1; i <= burst_count; i++)); do
    send_one burst "$i" &
  done
  wait
  convert burst "$burst_count"
  clock="$(clock_offset)"
  read -r offset_after error_after <<< "$clock"
  sample_load 終わり

  # 測る間に時計の差が変わった分も、誤差に入れる
  error="$(awk -v a="$offset" -v b="$offset_after" -v x="$error" -v y="$error_after" \
    'BEGIN { d = a - b; if (d < 0) d = -d; printf "%.4f", d + (x > y ? x : y) }')"
  judge_gap steady
  judge_peaks
  judge_slow "$first_at"
  judge_age "$offset" "$error"
  judge_burst "$last_at"
  late="$(awk -v at="$last_at" -v offset="$offset" -v life="$lifetime" '
    NR == 1 || $2 < first { first = $2 } END { printf "%.3f", first + offset - at - life }' "$dir/burst.rows.txt")"

  # 始める前に見つけたときは測らないので、ここに残るのは、始めたあとのものだけ
  busy_when="$(awk -F ' [|] ' '/ あり [|]$/ { sub(/^[|] /, "", $1); printf "%s%s", (n++ ? "、" : ""), $1 }' "$dir/load.txt")"
  decide_verdict "$busy_when"
  if [ -n "$busy_when" ]; then
    verdict="${verdict}。途中で重い処理があったので、測り直しが要る ($busy_when)"
  fi
  write_summary "$verdict" "$offset" "$error" "$late" > "$dir/summary.md"
  finished=true
  cat "$dir/summary.md"
  echo
  echo "記録: $dir"
  if [ "$passed" = false ]; then
    exit 1
  fi
}

# source で読むと、測らずに関数だけを使える
if [ "${BASH_SOURCE[0]}" = "$0" ]; then
  main "$@"
fi
