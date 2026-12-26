#!/usr/bin/env bash
# シードと時刻を固定して同じ順に送ると、抽選の結果が毎回同じになるかを確かめる。
# 使い捨ての PostgreSQL とサーバーを、実行ごとに違う名前、ボリューム、
# ポートで動かす。手元のサーバーと DB には触れない。
# ガチャ 500 件、クエストの開始と完了が 125 件ずつ、合成 250 件を、
# 決まった順に並べる。1 本の接続で順に送る。
# これを 6 回行い、応答の本文を比べる。
# 名前が _at で終わる時刻と item_uid は除く。
#   1. 同じシードの 2 回と、サーバーを起動し直したあとで、一致すること
#   2. シードを変えると、ガチャ、クエストの完了、合成のどれも変わること
#   3. 抽選を使わない API を挟んでも、遅延の幅を変えても、1 回目と一致すること
# 待つ時間を減らすため、遅延を 0〜20 ミリ秒に設定して 5 回送る。
# 最後の 1 回だけは、既定の遅延で送って 1 回目と比べる。
# 既定の遅延のまま 2 回送ったときの一致は、直接は比べない。
# 再起動、シードの変更、抽選を使わない API を挟む回も、短い遅延だけで確かめる。
# 失敗ばかりで抽選が行われないまま一致しても、合格にしない。
# そのために、毎回、すべてが 200 で、接続が 1 本なことを確かめる。
# API ごとの抽選の数が足りることも確かめる。
# 遅延の指定が効いているかも、設定の値と、測った待ち時間の両方で確かめる。
# どれかが外れたら、続きを送らずに 1 で終わる。
# どう終わっても、ここで作ったものを消す。
# コンテナ、ネットワーク、ボリューム、イメージがある。
# 記録 (summary.md、送ったもの、応答) を残す。
# 場所は tmp/logs/verify-same-seed/<日時>/。
# すべて合格したときだけ、そこに result.tsv を書く。環境で変わる値は入れない。
# arm64 と x64 のそれぞれで動かし、次のコマンドが 0 で終われば、一致している。
# cmp <一方の result.tsv> <もう一方の result.tsv>
# Mac と Linux で動く。
# SQL の生成は手元の Go で動き、just db-load と同じ db/generated/ に書く。
# just/verify.just の verify-same-seed から呼ぶ。
# .github/workflows/ci-same-seed.yaml が、x64 で使う。
# 使い方: scripts/verify-same-seed.sh
set -euo pipefail

# admin、fail、show を使う
# shellcheck source=scripts/verify-latency.sh disable=SC1091
source "$(dirname "${BASH_SOURCE[0]}")/verify-latency.sh"

readonly user_id=163
readonly fixed_now="2026-12-24T03:00:00Z"
# 既定のシード (42) とは違う値にする。
# 同じにすると、シードの設定が効かなくても気付けない
readonly seed=1
readonly other_seed=2
readonly default_seed=42
# 当たりの数の下限。シードによる偏りでは下回らない値にする
# クエストの完了 125 件のうち、素材が 1 つ以上出た件数。平均は 100 件を超える
readonly min_finish_with_drops=75
# 合成 350 回のうち、成功と失敗のそれぞれ。平均は約 170 回
readonly min_synthesis_each=50
# ガチャ 2750 回で出たアイテムの種類。ガチャ 1 の候補は 10 種類
readonly min_gacha_kinds=5
# シードを変えたときに、API ごとに、応答が変わる件数の下限 (%)
readonly min_changed_percent=10
# 短い遅延で送るときの幅 (ミリ秒)。まとめて合成だけは、1 回ごとの遅延も設定する
# クエストの開始は、既定では遅延がないので、この設定で長くなる
readonly short_min_ms=0
readonly short_max_ms=20
readonly short_per_unit_ms=1
# 既定の遅延の最小 (ミリ秒)。
# 既定ならどの応答もこれより早く返らず、縮めれば早く返るものがある
# libs/app/src/endpoints.cpp の値に合わせる。まとめて合成は、3 回分
readonly default_min_gacha_ms=30
readonly default_min_finish_ms=10
readonly default_min_single_ms=50
readonly default_min_bulk_ms=90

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

# 項目 $1 の整数 $3 が、$2 以上かを確かめる
check_at_least() {
  record "$1" "$2 以上" "$3" "$([ "$3" -ge "$2" ] && echo true || echo false)"
}

# 送る 1000 件をタブ区切りで出す。
# 番号、種類、抽選の回数、メソッド、パス、本文の順。
# 乱数、時刻、環境の値を使わず、番号だけから決める。
# 変えたら、write_order の説明も直す
make_plan() {
  awk 'BEGIN {
    OFS = "\t"
    recipe_count = split("1 3 5 6 7 8 9 10 11 12", recipes, " ")
    split("gacha start synthesis gacha finish gacha synthesis gacha", pattern, " ")
    for (block = 0; block < 125; block++) {
      quest = "/v1/quests/" (10 + block % 20)
      for (i = 1; i <= 8; i++) {
        kind = pattern[i]
        if (kind == "gacha") {
          count = (gacha++ % 2 == 0 ? 1 : 10)
          print ++number, kind, count, "POST", "/v1/gacha/1/draws", "{\"count\":" count "}"
        } else if (kind == "synthesis") {
          recipe = recipes[synthesis % recipe_count + 1]
          # 10 種類のレシピを 1 周するごとに数える。
          # 5 周に 1 周は、3 回ずつまとめて合成する
          if (int(synthesis / recipe_count) % 5 == 4) {
            print ++number, kind, 3, "POST", "/v1/synthesis/bulk", "{\"recipe_id\":" recipe ",\"count\":3}"
          } else {
            print ++number, kind, 1, "POST", "/v1/synthesis", "{\"recipe_id\":" recipe "}"
          }
          synthesis++
        } else {
          print ++number, kind, (kind == "finish" ? 1 : 0), "POST", quest "/" kind, ""
        }
      }
    }
  }'
}

# $1 の 2 件ごとに、抽選を使わない API を 1 件挟んだものを出す。
# 挟んだものの種類は extra
add_extras() {
  awk '
    BEGIN {
      OFS = "\t"
      count = split("/v1/health /v1/master/items/1001 /v1/users/me /v1/users/me/stamina /v1/users/me/histories?page=1", paths, " ")
    }
    { print }
    NR % 2 == 0 { print "-", "extra", 0, "GET", paths[extra++ % count + 1], "" }' "$1"
}

# 送る前のユーザーの状態。
# 全件が成功し、素材が枠の上限 (999) を超えて切り捨てられない量にする。
# 素材は、1 つのレシピで最大 875 個使い、クエストで 1 種類あたり最大 28 個増える
make_user_state() {
  awk -v now="$fixed_now" 'BEGIN {
    printf "{\"access_token_expires_at\":\"2099-01-01T00:00:00Z\","
    printf "\"wallet\":{\"free_gems\":400000,\"paid_gems\":1000000,\"coins\":100000000},"
    printf "\"stamina\":{\"current\":100000,\"updated_at\":\"%s\"},", now
    printf "\"presents\":[],\"quest_in_progress\":null,\"inventory\":["
    for (i = 1; i <= 11; i++) {
      printf "%s{\"item_id\":%d,\"quantity\":900},{\"item_id\":%d,\"quantity\":900}", (i > 1 ? "," : ""), 3000 + i, 3030 + i
    }
    print "]}"
  }'
}

# $1 の一覧を、curl の設定ファイルにする。
# next のあとに引き継がれるのは、fail-early だけ
# DOC: https://curl.se/docs/manpage.html#-K
# DOC: https://curl.se/docs/manpage.html#-:
make_curl_config() {
  awk -F '\t' -v base="http://$load_address" -v user="$user_id" '
    # 付けないと、途中の送信に失敗しても、最後が成功すれば終了コードが 0 になる
    BEGIN { print "fail-early" }
    {
      if (NR > 1) print "next"
      print "silent"
      print "show-error"
      print "noproxy = \"*\""
      print "max-time = 10"
      print "request = \"" $4 "\""
      print "url = \"" base $5 "\""
      print "header = \"Authorization: Bearer user-" user "\""
      if ($4 == "POST") {
        body = $6
        gsub(/"/, "\\\"", body)
        print "data = \"" body "\""
      }
      print "write-out = \"\\n%{http_code} %{num_connects} %{time_pretransfer} %{time_starttransfer}\\n\""
    }' "$1"
}

# エンドポイント $1 を短い遅延に設定する。
# /admin/state にそのとおりに出るはずの設定を、expected に足す。
# $2: 1 回ごとの遅延。指定できないエンドポイントでは null
shorten_delay() {
  local range="\"endpoint\":\"$1\",\"min_ms\":$short_min_ms,\"max_ms\":$short_max_ms"
  if [ "$2" != null ]; then
    range="$range,\"per_unit_ms\":$2"
  fi
  admin PUT /admin/latency "{$range}" 200
  expected="$expected\"endpoint\":\"$1\",\"max_ms\":$short_max_ms,\"min_ms\":$short_min_ms,\"per_unit_ms\":$2"$'\n'
}

# 送る前の状態にそろえ、シードと遅延が期待どおりかを /admin/state で確かめる。
# $1: シード、$2: 遅延を縮めるなら short、既定のままなら default、
# $3: 設定を残すファイルの名前
prepare() {
  local expected="" actual
  admin POST /admin/reset '' 204
  admin PUT /admin/clock "{\"mode\":\"fixed\",\"now\":\"$fixed_now\"}" 200
  admin PUT /admin/random "{\"seed\":$1}" 204
  if [ "$2" = short ]; then
    # /admin/state と同じ、エンドポイントの昇順に並べる
    shorten_delay 'POST /v1/gacha/{gacha_id}/draws' null
    shorten_delay 'POST /v1/quests/{quest_id}/finish' null
    shorten_delay 'POST /v1/quests/{quest_id}/start' null
    shorten_delay 'POST /v1/synthesis' null
    shorten_delay 'POST /v1/synthesis/bulk' "$short_per_unit_ms"
  fi
  admin PUT "/admin/users/$user_id" "$user_state" 200
  admin GET /admin/state '' 200
  cp "$dir/admin-response.txt" "$dir/$3.state.json"
  # 既定から変えたエンドポイントだけが出る。1 つもなければ、grep は 1 で終わる
  actual="$(grep -oE '"endpoint":"[^"]*"(,"(max_ms|min_ms|per_unit_ms)":[a-z0-9]+)*' "$dir/$3.state.json")" || true
  if [ "$actual" != "${expected%$'\n'}" ] || ! grep --quiet '"latencies":\[' "$dir/$3.state.json" ||
    ! grep --quiet "\"seed\":$1[,}]" "$dir/$3.state.json"; then
    echo "$3: シードか遅延の設定が、期待 (シード $1、遅延 $2) と違う: $dir/$3.state.json" >&2
    cat "$dir/$3.state.json" >&2
    exit 1
  fi
}

# 応答の本文から、比べない値を * に変える。
# ここにない値と、形の違う値は、そのまま残して比べる
# 本文は解釈せず、文字列のまま比べる。
# 項目の順番や数の書き方の違いも、差として見つかる
mask() {
  LC_ALL=C sed -E \
    -e 's/"item_uid":[0-9]+/"item_uid":"*"/g' \
    -e 's/("[A-Za-z0-9_]*_at":)"[^"\\]*"/\1"*"/g' "$1"
}

# $1 の応答の、種類ごとの件数と抽選の数を、「名前 値」で出す。$2: 送ったもの
tally() {
  awk -F '\t' '
    function number_of(name) {
      if (!match(body, "\"" name "\":[0-9]+")) return -1
      return substr(body, RSTART + length(name) + 3, RLENGTH - length(name) - 3) + 0
    }
    FNR == NR { draws[FNR] = $3; next }
    $3 == 200 { ok[$2]++ }
    {
      body = $4
      if ($2 == "gacha") {
        drawn = gsub(/"rarity":/, "&", body)
        gacha += drawn
        if (drawn != draws[FNR]) mismatch++
        while (match(body, /"item_id":[0-9]+/)) {
          item = substr(body, RSTART, RLENGTH)
          if (!(item in seen)) { seen[item] = 1; kinds++ }
          body = substr(body, RSTART + RLENGTH)
        }
      } else if ($2 == "synthesis") {
        if (body ~ /"success":true/) { won = 1; lost = 0 }
        else if (body ~ /"success":false/) { won = 0; lost = 1 }
        else { won = number_of("success_count"); lost = number_of("failure_count") }
        if (won < 0 || lost < 0 || won + lost != draws[FNR]) { mismatch++; next }
        success += won
        failure += lost
      } else if ($2 == "finish" && body ~ /"drops":\[[{]/) {
        drops++
      }
    }
    END {
      printf "ok_gacha %d\nok_start %d\nok_finish %d\nok_synthesis %d\nok_extra %d\n", ok["gacha"], ok["start"], ok["finish"], ok["synthesis"], ok["extra"]
      printf "gacha %d\nkinds %d\ndrops %d\nsuccess %d\nfailure %d\nmismatch %d\n", gacha, kinds, drops, success, failure, mismatch
    }' "$2" "$1"
}

count_of() {
  awk -v name="$1" '$1 == name { print $2 }' "$dir/$run.counts.txt"
}

# 直前に送った回の、パス $1 (正規表現) の応答を見る。
# 最も早く返ったものの時間 (ミリ秒) を出す。
# $2: 送ったもの。リクエストを送る直前から、応答の最初のバイトまでを測る
fastest_ms() {
  awk -v pattern="$1" '
    FNR == NR { split($0, field, "\t"); path[FNR] = field[5]; next }
    FNR % 2 == 0 && path[FNR / 2] ~ pattern {
      ms = ($4 - $3) * 1000
      if (!count++ || ms < fastest) fastest = ms
    }
    END { if (!count) exit 1; printf "%.3f", fastest }' "$2" "$dir/$run.raw.txt"
}

# 直前に送った回の遅延が、指定どおりに効いていたかを確かめる。
# $1: short か default、$2: 送ったもの、
# $3: 名前、$4: パス (正規表現)、$5: 既定の遅延の最小
# クエストの開始は、既定の遅延がなく、この方法で見分けられない。
# /admin/state の値だけで確かめる
check_delay() {
  local fastest matched expectation="$5ms 以上"
  fastest="$(fastest_ms "$4" "$2")"
  if [ "$1" = short ]; then
    expectation="$5ms 未満"
  fi
  matched="$(awk -v mode="$1" -v limit="$5" -v value="$fastest" \
    'BEGIN { print ((mode == "short") == (value + 0 < limit + 0) ? "true" : "false") }')"
  record "$run: $3で最も早い応答 (遅延は $1)" "$expectation" "${fastest}ms" "$matched"
}

# 1 回分を送り、応答を $1.tsv に残す。
# 中身は、番号、種類、ステータス、比べない値を除いた本文。
# $2: 送るもの、$3: シード、$4: 遅延 (prepare を参照)、
# $5: 抽選を使わない API の件数
send_all() {
  local plan="$2" status=0 started=$SECONDS connections
  run="$1"
  echo "$run: シード $3 で送る"
  prepare "$3" "$4" "$run"
  make_curl_config "$plan" > "$dir/$run.curl.txt"
  # 裏で動かして wait で待つ。
  # 前で動かすと、スクリプトだけに届いた SIGTERM が、終わるまで効かない
  curl --disable --config "$dir/$run.curl.txt" > "$dir/$run.raw.txt" 2> "$dir/$run.curl-error.txt" &
  wait "$!" || status=$?
  if [ "$status" -ne 0 ]; then
    echo "$run: 送信に失敗した (curl の終了コード $status)" >&2
    cat "$dir/$run.curl-error.txt" >&2
    exit "$status"
  fi
  # 1 件が、本文と、ステータス、接続の数、2 つの時刻の、2 行になる
  awk '
    FNR == NR { split($0, field, "\t"); label[FNR] = field[1] "\t" field[2]; total = FNR; next }
    FNR % 2 == 1 { body = $0; next }
    $0 !~ /^[0-9][0-9][0-9] [0-9]+ [0-9.]+ [0-9.]+$/ || FNR / 2 > total { exit }
    { printf "%s\t%s\t%s\n", label[++received], $1, body }
    END { if (received != total || FNR != total * 2) exit 1 }' "$plan" "$dir/$run.raw.txt" > "$dir/$run.all.tsv" || {
    echo "$run: 応答の数か形が、送ったものと合わない: $dir/$run.raw.txt" >&2
    exit 1
  }
  mask "$dir/$run.all.tsv" | awk -F '\t' '$2 != "extra"' > "$dir/$run.tsv"
  connections="$(awk 'NR % 2 == 0 { sum += $2 } END { print sum + 0 }' "$dir/$run.raw.txt")"
  tally "$dir/$run.all.tsv" "$plan" > "$dir/$run.counts.txt"

  check_equal "$run: 接続の数" 1 "$connections"
  check_equal "$run: ガチャの 200 の件数" 500 "$(count_of ok_gacha)"
  check_equal "$run: クエストの開始の 200 の件数" 125 "$(count_of ok_start)"
  check_equal "$run: クエストの完了の 200 の件数" 125 "$(count_of ok_finish)"
  check_equal "$run: 合成の 200 の件数" 250 "$(count_of ok_synthesis)"
  check_equal "$run: 抽選を使わない API の 200 の件数" "$5" "$(count_of ok_extra)"
  check_equal "$run: 頼んだ回数と違う数を抽選した応答" 0 "$(count_of mismatch)"
  check_equal "$run: ガチャの抽選の数" 2750 "$(count_of gacha)"
  check_at_least "$run: ガチャで出たアイテムの種類" "$min_gacha_kinds" "$(count_of kinds)"
  check_at_least "$run: 素材が出たクエストの完了" "$min_finish_with_drops" "$(count_of drops)"
  check_at_least "$run: 合成の成功" "$min_synthesis_each" "$(count_of success)"
  check_at_least "$run: 合成の失敗" "$min_synthesis_each" "$(count_of failure)"
  check_delay "$4" "$plan" ガチャ '^/v1/gacha/' "$default_min_gacha_ms"
  check_delay "$4" "$plan" クエストの完了 '/finish$' "$default_min_finish_ms"
  check_delay "$4" "$plan" "1 回ずつの合成" '^/v1/synthesis$' "$default_min_single_ms"
  check_delay "$4" "$plan" まとめて合成 '^/v1/synthesis/bulk$' "$default_min_bulk_ms"
  echo "| $run | $3 | $4 | $5 | $((SECONDS - started)) |" >> "$dir/runs.txt"
  if [ -s "$dir/failures.txt" ]; then
    echo "$run: 抽選か遅延が期待どおりではないので、続きを送らない。200 でない応答 (先頭の 5 件):" >&2
    awk -F '\t' '$3 != 200 && n++ < 5' "$dir/$run.all.tsv" >&2
    exit 1
  fi
}

# $1 と $2 の応答を行ごとに比べ、違う行を $2.diff.txt に残す。
# 種類ごとの件数は count_changed で数える
compare() {
  awk -F '\t' '
    # NR と比べると、1 つ目が空のときに、2 つ目を 1 つ目とみなす。
    # すると、比べないまま通る
    FILENAME == ARGV[1] { line[FNR] = $0; total = FNR; next }
    # == だけでは、数に見える行が数として比べられうるので、文字列にする
    (line[FNR] "") != ($0 "") { print $2 "\t" line[FNR]; print $2 "\t" $0 }
    END { if (total != 1000 || FNR != 1000) exit 1 }' "$dir/$1.tsv" "$dir/$2.tsv" > "$dir/$2.diff.txt" || {
    echo "$1 と $2 の応答が、どちらも 1000 件、ではない" >&2
    exit 1
  }
}

# 直前に compare した $1 の、種類 $2 (空ならすべて) の、違う応答の件数
count_changed() {
  awk -F '\t' -v kind="$2" 'kind == "" || $1 == kind { n++ } END { print n / 2 }' "$dir/$1.diff.txt"
}

check_same() {
  compare "$first" "$1"
  check_equal "$2: 1 回目と違う応答" 0 "$(count_changed "$1" "")"
}

check_changed() {
  local kind total
  compare "$first" "$1"
  for kind in gacha finish synthesis; do
    total="$(awk -F '\t' -v kind="$kind" '$2 == kind { n++ } END { print n }' "$dir/$1.tsv")"
    check_at_least "シードを変える: 1 回目と違う $kind の応答 ($total 件のうち)" \
      "$(((total * min_changed_percent + 99) / 100))" "$(count_changed "$1" "$kind")"
  done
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

# ホストのポートは Docker が選ぶので、起動し直すと変わることがある
read_addresses() {
  load_address="$(docker compose port server 18080)"
  # verify-latency.sh の admin が使う
  # shellcheck disable=SC2034
  admin_address="$(docker compose port server 19090)"
}

# 使い捨ての DB とサーバーを起動し、データを入れる
start_project() {
  local status server image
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
  read_addresses
  server="$(docker compose ps --quiet server)"
  image="$(docker inspect --format '{{.Image}}' "$server")"
  server_platform="$(docker image inspect --format '{{.Os}}/{{.Architecture}}' "$image")"
}

# サーバーのプロセスを起動し直し、メモリーの中の設定が既定に戻ったことを確かめる
restart_server() {
  local restarted_seed=なし
  echo "サーバーを起動し直す"
  docker compose stop server
  docker compose start --wait --wait-timeout 60 server
  read_addresses
  admin GET /admin/state '' 200
  if [[ "$(cat "$dir/admin-response.txt")" =~ \"seed\":([0-9]+) ]]; then
    restarted_seed="${BASH_REMATCH[1]}"
  fi
  check_equal "起動し直した直後のシード" "$default_seed" "$restarted_seed"
}

# 個人の情報 (ホスト名、ユーザー名、IP) は書かない
write_environment() {
  local changes
  changes="$(git status --porcelain | awk '{ printf "%s%s", (NR > 1 ? "、" : ""), $NF }')"
  cat << EOF
| 項目 | 値 |
| --- | --- |
| 始めた日時 | $started_at |
| かかった時間 | $SECONDS 秒 |
| 動かした環境 | $(uname -s -m) |
| サーバーのイメージの環境 | $server_platform |
| Docker | Engine $(docker version --format '{{.Server.Version}}') |
| curl | $(curl --version | awk 'NR == 1 { print $2 }') |
| 作業ツリーの HEAD | $(git rev-parse HEAD) |
| 作業ツリーの変更 | ${changes:-なし} |
| DB | 使い捨ての PostgreSQL に、\`scripts/db-load.sh all\` で入れたデータ |
| 固定した時刻 | $fixed_now |
| ユーザー | $user_id |
EOF
}

write_order() {
  cat << 'EOF'
番号だけから決め、乱数、時刻、環境の値を使わない。次の 8 件を 125 回繰り返す。

1. ガチャ、クエストの開始、合成、ガチャ、クエストの完了、ガチャ、合成、ガチャの順に送る
2. ガチャは 1 で、`count` は 1 と 10 を交互にする
3. クエストは 10〜29 を順に回し、開始したものを同じ組の中で完了する
4. 合成のレシピは 1、3、5〜12 を順に回す。5 周に 1 周は、`count` が 3 の `/v1/synthesis/bulk` にする

抽選を使わない API は、2 件ごとに 1 件、ヘルスチェック、アイテムのマスター、ユーザー、スタミナ、履歴の順に挟む。
EOF
  echo
  echo "送った 1000 件は \`plan.tsv\` (SHA-256: \`$plan_sum\`)、始める前のユーザーの状態は \`user-state.json\`。"
}

# まとめを書く。$1: 判定
write_report() {
  printf '# 同じシードの抽選の結果\n\n## 判定\n\n%s\n' "$1"
  if [ -s "$dir/failures.txt" ]; then
    echo
    sed 's/^/- /' "$dir/failures.txt"
  fi
  if [ -s "$dir/result.tsv" ]; then
    echo
    echo "ほかの環境と比べるファイルは \`result.tsv\` (SHA-256: \`$(sum_of "$dir/result.tsv")\`)。"
  fi
  printf '\n## 条件\n\n'
  write_environment
  printf '\n## 並び\n\n'
  write_order
  printf '\n## 送った回\n\n'
  echo "遅延の short は、抽選を使う API とクエストの開始を ${short_min_ms}〜$short_max_ms ミリ秒に設定し、まとめて合成だけは 1 回ごとに $short_per_unit_ms ミリ秒を足した。default は既定のまま。クエストの開始は、既定では遅延がない。"
  printf '\n| 回 | シード | 遅延 | 挟んだ件数 | かかった秒数 |\n| --- | --- | --- | --- | --- |\n'
  cat "$dir/runs.txt"
  printf '\n## 比べた値\n\n'
  echo "応答の本文は、名前が \`_at\` で終わる時刻と \`item_uid\` を除き、文字列のまま比べた。違う応答は、\`<回>.diff.txt\` に 1 回目と交互に並ぶ。"
  printf '\n| 確認 | 期待 | 実際 | 判定 |\n| --- | --- | --- | --- |\n'
  cat "$dir/checks.txt"
  printf '\n## 確かめていないこと\n\n'
  echo "- ほかの CPU の結果との一致。\`result.tsv\` を \`cmp\` で比べる"
  echo "- 既定の遅延のまま 2 回送ったときの一致。既定の遅延で送るのは 1 回だけで、短い遅延の 1 回目と比べた"
  echo "- 既定の遅延での、再起動、シードの変更、抽選を使わない API を挟む回。短い遅延でだけ確かめた"
  echo "- 複数の接続から同時に送ったとき"
  echo "- 断ったリクエストや、注入した障害を挟んだとき"
}

sum_of() {
  shasum -a 256 "$1" | awk '{ print $1 }'
}

# ほかの環境と比べるファイルを書く。環境で変わる値を入れない
write_result() {
  echo "# シード ${seed}、時刻 ${fixed_now}、ユーザー $user_id"
  echo "# plan.tsv $plan_sum"
  echo "# user-state.json $state_sum"
  cat "$dir/$first.tsv"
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

  # 途中で止めたときは、投入か送信がまだ動いている。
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
    echo "使い方: scripts/verify-same-seed.sh" >&2
    exit 1
  fi

  dir="tmp/logs/verify-same-seed/$(date +%Y%m%d-%H%M%S)"
  mkdir -p "$dir"
  # 1 行も書かないことがあるので、先に作る
  touch "$dir/failures.txt" "$dir/runs.txt" "$dir/checks.txt"
  finished=false
  started_at="$(date '+%Y-%m-%d %H:%M:%S %z')"
  server_platform=不明
  first=same-a

  make_plan > "$dir/plan.tsv"
  add_extras "$dir/plan.tsv" > "$dir/plan-extras.tsv"
  make_user_state > "$dir/user-state.json"
  user_state="$(cat "$dir/user-state.json")"
  plan_sum="$(sum_of "$dir/plan.tsv")"
  state_sum="$(sum_of "$dir/user-state.json")"

  project="ghost-node-seed-$(openssl rand -hex 6)"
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

  start_project
  send_all "$first" "$dir/plan.tsv" "$seed" short 0
  send_all same-b "$dir/plan.tsv" "$seed" short 0
  restart_server
  send_all restarted "$dir/plan.tsv" "$seed" short 0
  send_all other-seed "$dir/plan.tsv" "$other_seed" short 0
  send_all extras "$dir/plan-extras.tsv" "$seed" short 500
  send_all default-latency "$dir/plan.tsv" "$seed" default 0

  check_same same-b "同じシードの 2 回目"
  check_same restarted "サーバーを起動し直したあと"
  check_changed other-seed
  check_same extras "抽選を使わない API を挟む"
  check_same default-latency "遅延の幅を変える (既定に戻す)"

  if [ ! -s "$dir/failures.txt" ]; then
    # 書きかけのファイルを、合格の結果として残さない
    write_result > "$dir/result.tmp"
    mv "$dir/result.tmp" "$dir/result.tsv"
  fi
  finished=true
  if [ -s "$dir/failures.txt" ]; then
    exit 1
  fi
}

# source で読むと、送らずに関数だけを使える
if [ "${BASH_SOURCE[0]}" = "$0" ]; then
  main "$@"
fi
