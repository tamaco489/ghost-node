#!/usr/bin/env bash
# scripts/ci-changes.sh と scripts/ci-tidy.sh の選び方を、期待の表と比べる。
# 比べるのは、選ばれるジョブ、テスト、検査するファイル。
# 余計に動くときも、足りないときも失敗にする。
# 使い捨ての git リポジトリで動かし、ビルドはしない。
# ジョブ、レシピ、スクリプト、共有のファイルを足したら、下の表にも 1 行足す。
# scripts/、.github/workflows/、just/ のファイルには、それだけを変える行が要る。
# なければ失敗にする。
# レシピのファイルについて、次のことも確かめる。
#   PR の CI が呼ぶレシピが、just/ の領域のファイルだけで動く
#   領域のファイルに、PR の CI が呼ばないレシピがない
#   justfile には、import の一覧、設定、default、up、down だけがある
#   just/ のすべてのファイルを justfile が読み込み、設定は justfile だけにある
# just/lint.just の ci-changes-test から呼ぶ。
# 使い方: scripts/ci-changes-test.sh
set -euo pipefail

if [ "$#" -ne 0 ]; then
  echo "使い方: scripts/ci-changes-test.sh" >&2
  exit 1
fi

source_dir="$(cd "$(dirname "$0")/.." && pwd)"
# 消さずに残す。OS の一時ファイルの片付けに任せる
work="$(mktemp -d)"
mkdir "$work/repo"
cd "$work/repo"

# 手元の設定 (フック、署名、差分の表示) に左右されないようにする
export GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1
export GIT_AUTHOR_NAME=test GIT_AUTHOR_EMAIL=test@example.invalid
export GIT_COMMITTER_NAME=test GIT_COMMITTER_EMAIL=test@example.invalid
export GITHUB_OUTPUT="$work/output" GITHUB_STEP_SUMMARY="$work/summary"

git init --quiet
mkdir -p scripts tests/scenario/support
cp "$source_dir"/scripts/ci-{changes,tidy,lib}.sh scripts/
# clang-tidy は動かさず、渡されたファイルだけを見る
# shellcheck disable=SC2016 # $@ は、書き出したスクリプトが展開する
printf '#!/usr/bin/env bash\nshift\necho "tidy: ${*:-すべて}"\n' > scripts/toolchain-run.sh
chmod +x scripts/toolchain-run.sh
for module in admin app auth db friend metrics server sim; do
  mkdir -p "libs/$module/src" "libs/$module/include/ghost/$module"
  # ファイルごとに中身を変え、移動を見分けられるようにする
  echo "// $module" > "libs/$module/src/$module.cpp"
  echo "// $module のテスト" > "libs/$module/src/$module.test.cpp"
  echo "add_subdirectory($module)" >> libs/CMakeLists.txt
done
echo "// db の結合テスト" > libs/db/src/connection.integration.test.cpp
# モジュールの間で共有する、テストの補助
mkdir -p libs/test_support/src libs/test_support/include/ghost/test_support
echo "// test_support" > libs/test_support/src/database.cpp
printf 'if(BUILD_TESTING)\n  add_subdirectory(test_support)\nendif()\n' >> libs/CMakeLists.txt
touch tests/scenario/{main,health.test}.cpp tests/scenario/support/client.cpp
# 今あるスクリプト、workflow、レシピのファイルは、中身を空にして置く。
# ないと、変えたときに、足したファイルとして数える
listed="$(git -C "$source_dir" ls-files --cached --others --exclude-standard -- scripts .github/workflows just)"
while IFS= read -r path; do
  mkdir -p "$(dirname "$path")"
  touch "$path"
done <<< "$listed"
# 消す行だけが使う、仮のファイル。
# 今あるファイルを使うと、それを本当に消したときに、行が合わなくなる
touch scripts/{tidy-gone,verify-gone}.sh scripts/verify-gone.js .github/workflows/claude-gone.yaml just/gone.just

# ヘッダー $1 を作り、残りのファイルに「#include "$2"」を足す
add_header() {
  local header="$1" name="$2" reader
  shift 2
  echo "// $header" >> "$header"
  for reader in "$@"; do
    echo "#include \"$name\"" >> "$reader"
  done
}

add_header libs/auth/include/ghost/auth/auth.hpp ghost/auth/auth.hpp libs/auth/src/auth.cpp
# 同じモジュールの .cpp が、ほかのヘッダーを経由して読む
add_header libs/auth/include/ghost/auth/detail.hpp ghost/auth/detail.hpp libs/auth/include/ghost/auth/auth.hpp
add_header libs/auth/include/ghost/auth/test_api.hpp ghost/auth/test_api.hpp libs/auth/src/auth.cpp
add_header libs/auth/src/test_worker.hpp test_worker.hpp libs/auth/src/auth.test.cpp
add_header libs/auth/src/worker_test.hpp worker_test.hpp libs/auth/src/auth.test.cpp
# 同じモジュールの .cpp が読まない。admin は、ほかのヘッダーを経由して読む
add_header libs/db/include/ghost/db/ids.hpp ghost/db/ids.hpp \
  libs/friend/src/friend.cpp libs/admin/include/ghost/admin/ids.hpp
add_header libs/admin/include/ghost/admin/ids.hpp ghost/admin/ids.hpp libs/admin/src/admin.cpp
add_header libs/db/include/ghost/db/unused.hpp ghost/db/unused.hpp
add_header libs/test_support/include/ghost/test_support/clock.hpp ghost/test_support/clock.hpp \
  libs/auth/src/auth.test.cpp
add_header tests/scenario/support/users.hpp support/users.hpp tests/scenario/health.test.cpp
git add .
base="$(git commit-tree -m base "$(git write-tree)")"
git update-ref --no-deref HEAD "$base"

failed=0
total=0
# それだけを変える行があるファイル。1 行に 1 つ
covered=$'\n'

# $GITHUB_OUTPUT の項目 $1 の値を value に入れる
read_output() {
  value="$(sed -n "s/^$1=//p" "$GITHUB_OUTPUT")"
}

# true の項目だけを、空白区切りで actual に入れる。
# テストは「unit=<モジュール>,...」か「unit=all」にする
read_jobs() {
  local key asan=false expected_asan=false modules
  actual=""
  for key in cpp unit integration tsan image server_check ci go lint api yaml; do
    read_output "$key"
    if [ "$value" != true ]; then
      continue
    fi
    case "$key" in
      unit | integration | tsan)
        read_output "${key}_modules"
        modules="${value:-all}"
        actual="$actual $key=${modules// /,}"
        ;;
      *) actual="$actual $key" ;;
    esac
    case "$key" in
      unit | integration) expected_asan=true ;;
    esac
  done
  actual="${actual# }"
  read_output asan
  asan="$value"
  if [ "$asan" != "$expected_asan" ]; then
    actual="$actual (asan=$asan が、unit と integration に合わない)"
  fi
}

# 今の HEAD で ci-tidy.sh を動かし、検査するファイルを tidied に入れる
read_tidied() {
  local output status=0
  output="$(scripts/ci-tidy.sh 2>&1)" || status=$?
  if [ "$status" -ne 0 ]; then
    tidied="ci-tidy.sh の終了コード $status: $output"
    return 0
  fi
  if [[ "$output" != *"tidy: "* ]]; then
    tidied="なし"
    return 0
  fi
  tidied="${output##*tidy: }"
}

# 今の HEAD で 2 つのスクリプトを動かし、期待と比べる。
# $1: 名前
# $2: 動くジョブとテスト
# $3: clang-tidy が検査するファイル
compare() {
  local status=0
  : > "$GITHUB_OUTPUT"
  : > "$GITHUB_STEP_SUMMARY"
  scripts/ci-changes.sh > "$work/log" 2>&1 || status=$?
  read_jobs
  if [ "$status" -ne 0 ]; then
    cat "$work/log" >&2
    actual="ci-changes.sh の終了コード $status"
  fi

  read_tidied

  total=$((total + 1))
  if [ "$actual" != "$2" ] || [ "$tidied" != "$3" ]; then
    failed=$((failed + 1))
    printf 'NG: %s\n  期待: %s\n  結果: %s\n  期待する tidy: %s\n  結果の tidy:   %s\n' \
      "$1" "$2" "$actual" "$3" "$tidied" >&2
  fi
}

# 作業ツリーの変更から、PR のマージコミットを作り、HEAD にする
commit_pull_request() {
  local tree head merge
  git add --all
  tree="$(git write-tree)"
  head="$(git commit-tree -p "$base" -m pr "$tree")"
  merge="$(git commit-tree -p "$base" -p "$head" -m merge "$tree")"
  git update-ref --no-deref HEAD "$merge"
}

# ファイルを変えた PR のマージコミットを作って比べる。
# $1 から $3 は compare と同じ。
# 残りは変えるファイルで、次のどれかの形で書く。
#   <パス>              1 行足す
#   <パス>+=<足す行>    その行を足す
#   -<パス>             消す
check() {
  local name="$1" jobs="$2" tidy="$3" change path line
  shift 3
  if [ "$#" -eq 1 ]; then
    covered="$covered$1"$'\n'
  fi
  for change in "$@"; do
    path="${change%%+=*}"
    line="# x"
    if [ "$path" != "$change" ]; then
      line="${change#*+=}"
    fi
    if [[ "$path" == -* ]]; then
      rm -f "${path#-}"
      continue
    fi
    mkdir -p "$(dirname "$path")"
    printf '%s\n' "$line" >> "$path"
  done
  commit_pull_request
  compare "$name" "$jobs" "$tidy"
  # 次の行のために、最初の状態に戻す
  git update-ref --no-deref HEAD "$base"
  git read-tree --reset -u "$base"
}

export GITHUB_EVENT_NAME=pull_request
every="cpp unit=all integration=all tsan=all image server_check ci go lint api yaml"
# YAML の検査は、読むファイルだけで動く
every_but_yaml="${every% yaml}"
# CI の動かし方だけを変えたときに、動くことだけを確かめるテストと .cpp
smoke="unit=metrics:test integration=db:test tsan=metrics:test"
smoke_tidy="libs/metrics/src/metrics.cpp"
# justfile と、PR の CI が呼ぶレシピのファイルを変えたとき
recipe="cpp $smoke image server_check ci go lint api yaml"
scenario="tests/scenario/health.test.cpp tests/scenario/main.cpp tests/scenario/support/client.cpp"

# 期待の表。次の順に書く。
#   名前
#   動くジョブとテスト
#   clang-tidy が検査するファイル
#   変えるファイル

# 機能の PR
check "新しいモジュールを足す機能" \
  "cpp unit=present,admin,app integration=present,admin,app image" \
  "libs/admin/src/admin.cpp libs/app/src/app.cpp libs/present/src/list.cpp libs/present/src/list.test.cpp $scenario" \
  "libs/CMakeLists.txt+=add_subdirectory(present)" libs/present/CMakeLists.txt \
  libs/present/include/ghost/present/list.hpp \
  'libs/present/src/list.cpp+=#include "ghost/present/list.hpp"' libs/present/src/list.test.cpp \
  libs/app/src/app.cpp libs/admin/src/admin.cpp tests/scenario/CMakeLists.txt \
  tests/scenario/support/users.hpp docs/api/load.md docs/api/load.ja.md .claude/rules/cpp/test.md
check "機能の実装だけ" "cpp unit=friend integration=friend image" "libs/friend/src/friend.cpp" \
  libs/friend/src/friend.cpp
check "ヘッダーだけ" "cpp unit=auth integration=auth image" \
  "libs/auth/src/auth.cpp libs/auth/src/auth.test.cpp" libs/auth/include/ghost/auth/auth.hpp
check "ほかのヘッダーを経由して読むヘッダー" "cpp unit=auth integration=auth image" \
  "libs/auth/src/auth.cpp libs/auth/src/auth.test.cpp" libs/auth/include/ghost/auth/detail.hpp
check "ほかのモジュールだけが読むヘッダー" "cpp unit=db integration=db tsan=db image" \
  "libs/admin/src/admin.cpp libs/db/src/connection.integration.test.cpp libs/db/src/db.cpp libs/db/src/db.test.cpp libs/friend/src/friend.cpp" \
  libs/db/include/ghost/db/ids.hpp
check "どこからも読まれないヘッダー" "cpp unit=db integration=db tsan=db image" "すべて" \
  libs/db/include/ghost/db/unused.hpp
check "ヘッダーを消す" "cpp unit=db integration=db tsan=db image" \
  "libs/db/src/connection.integration.test.cpp libs/db/src/db.cpp libs/db/src/db.test.cpp" \
  -libs/db/include/ghost/db/unused.hpp
check "2 つのモジュールと文書" "cpp unit=auth,friend integration=auth,friend image" \
  "libs/auth/src/auth.cpp libs/auth/src/auth.test.cpp libs/friend/src/friend.cpp" \
  libs/friend/src/friend.cpp libs/auth/include/ghost/auth/auth.hpp docs/a.md
check "モジュールの CMakeLists.txt" "cpp unit=friend integration=friend image" \
  "libs/friend/src/friend.cpp libs/friend/src/friend.test.cpp" libs/friend/CMakeLists.txt
check "main.cpp" "cpp unit=app integration=app image api" "libs/app/src/main.cpp" libs/app/src/main.cpp
check "モジュールの .cpp を消す" "cpp unit=friend integration=friend image" "なし" -libs/friend/src/friend.cpp
# 移動元のモジュールに依存するテストも動かす
check "ファイルを、ほかのモジュールに移す" "cpp unit=auth,friend integration=auth,friend image" \
  "libs/friend/src/auth.cpp" \
  -libs/auth/src/auth.cpp "libs/friend/src/auth.cpp+=$(cat libs/auth/src/auth.cpp)"

# TSan でも動かす土台
check "server の実装" "cpp unit=server integration=server tsan=server image" "libs/server/src/server.cpp" \
  libs/server/src/server.cpp
check "sim の実装と、機能" "cpp unit=friend,sim integration=friend,sim tsan=sim image" \
  "libs/friend/src/friend.cpp libs/sim/src/sim.cpp" libs/friend/src/friend.cpp libs/sim/src/sim.cpp

# テストだけ
check "単体テストだけ" "cpp unit=auth:test integration=auth:test" "libs/auth/src/auth.test.cpp" \
  libs/auth/src/auth.test.cpp
check "結合テストだけ" "cpp unit=db:test integration=db:test tsan=db:test" \
  "libs/db/src/connection.integration.test.cpp" libs/db/src/connection.integration.test.cpp
check "テスト用のヘッダーだけ" "cpp unit=auth:test integration=auth:test" "libs/auth/src/auth.test.cpp" \
  libs/auth/src/test_worker.hpp
check "テストか分からない src/ のヘッダー" "cpp unit=auth integration=auth image" \
  "libs/auth/src/auth.cpp libs/auth/src/auth.test.cpp" libs/auth/src/worker_test.hpp
check "公開ヘッダーは、名前が test_ でもテスト用にしない" "cpp unit=auth integration=auth image" \
  "libs/auth/src/auth.cpp libs/auth/src/auth.test.cpp" libs/auth/include/ghost/auth/test_api.hpp
check "実装とテスト" "cpp unit=auth integration=auth image" \
  "libs/auth/src/auth.cpp libs/auth/src/auth.test.cpp" libs/auth/src/auth.cpp libs/auth/src/auth.test.cpp
check "テストの補助の実装" "cpp unit=test_support integration=test_support" "libs/test_support/src/database.cpp" \
  libs/test_support/src/database.cpp
check "テストの補助のヘッダー" "cpp unit=test_support integration=test_support" \
  "libs/auth/src/auth.test.cpp libs/test_support/src/database.cpp" \
  libs/test_support/include/ghost/test_support/clock.hpp
check "テストの補助の CMakeLists.txt" "cpp unit=test_support integration=test_support" \
  "libs/test_support/src/database.cpp" libs/test_support/CMakeLists.txt
check "テストの補助と機能" "cpp unit=friend,test_support integration=friend,test_support image" \
  "libs/friend/src/friend.cpp libs/test_support/src/database.cpp" \
  libs/friend/src/friend.cpp libs/test_support/src/database.cpp
check "シナリオテストだけ" "cpp" "tests/scenario/health.test.cpp" tests/scenario/health.test.cpp
check "シナリオテストの共通のヘッダー" "cpp" "$scenario" tests/scenario/support/users.hpp
check "tests/ のほかのファイル" "cpp unit=all integration=all tsan=all" "すべて" tests/new/a.test.cpp
check "シナリオテストの Compose" "yaml" "なし" tests/scenario/compose.yaml
check "定義とサーバーの照合" "yaml" "なし" tests/api/compose.yaml tests/api/schemathesis.toml tests/api/hooks.py

# モジュールの一覧
check "モジュールの一覧のコメントと空行も変える" "cpp unit=present integration=present image" "なし" \
  "libs/CMakeLists.txt+=add_subdirectory(present)" "libs/CMakeLists.txt+=# 説明" "libs/CMakeLists.txt+="
check "モジュールを一覧から消す" "cpp unit=friend integration=friend image" \
  "libs/friend/src/friend.cpp libs/friend/src/friend.test.cpp" \
  -libs/CMakeLists.txt "libs/CMakeLists.txt+=$(grep -v '(friend)' libs/CMakeLists.txt)"
check "モジュールの一覧のほかの行" "cpp unit=all integration=all tsan=all image" "すべて" \
  "libs/CMakeLists.txt+=add_subdirectory(present)" "libs/CMakeLists.txt+=add_compile_options(-O2)"
check "モジュールの一覧の、テストの補助の行" "cpp unit=all integration=all tsan=all image" "すべて" \
  -libs/CMakeLists.txt "libs/CMakeLists.txt+=$(grep -v '(test_support)' libs/CMakeLists.txt)"
check "モジュールの一覧の、引数の多い行" "cpp unit=all integration=all tsan=all image" "すべて" \
  "libs/CMakeLists.txt+=add_subdirectory(present EXCLUDE_FROM_ALL)"

# データベースと Go
check "マスターの CSV" "image server_check go" "なし" db/master/items.csv
check "テーブルの定義" "integration=all image server_check go" "なし" db/schema/01_users.sql
check "テーブルの定義と機能" "cpp unit=friend integration=all image server_check go" \
  "libs/friend/src/friend.cpp" db/schema/01_users.sql libs/friend/src/friend.cpp
check "db/ のほかのファイル" "unit=all integration=all tsan=all image server_check go" "なし" db/new/a.sql
check "Go の実装" "image server_check go" "なし" tools/sqlgen/main.go
check "Go のテスト" "go" "なし" tools/sqlgen/main_test.go
check "Go の internal のテストのデータ" "go" "なし" tools/sqlgen/internal/user/testdata/users.golden.sql
check "Go のテストの補助" "go" "なし" tools/sqlgen/internal/testutil/csv.go
check "Go の検査の設定" "go yaml" "なし" .golangci.yaml
check "Compose" "integration=all image server_check yaml" "なし" compose.yaml

# すべてのモジュールに関わるもの
check "直下の CMakeLists.txt" "cpp unit=all integration=all tsan=all image" "すべて" CMakeLists.txt
check "cmake/ と機能" "cpp unit=all integration=all tsan=all image" "すべて" \
  libs/friend/src/friend.cpp cmake/a.cmake
check "CMakePresets.json" "cpp unit=all integration=all tsan=all image" "すべて" CMakePresets.json
check "Dockerfile" "cpp unit=all integration=all tsan=all image server_check" "すべて" Dockerfile
check ".dockerignore" "image server_check" "なし" .dockerignore
check ".clang-tidy" "cpp yaml" "すべて" .clang-tidy
check ".clang-format" "cpp yaml" "なし" .clang-format

# レシピ、スクリプト、workflow
check "検証用のスクリプトと機能" "cpp unit=friend integration=friend image lint" "libs/friend/src/friend.cpp" \
  scripts/verify-new.sh libs/friend/src/friend.cpp
check "検証用のレシピ" "ci" "なし" just/verify.just
check "PR の CI が呼ばないレシピ" "ci" "なし" just/local.just
check "PR の CI が呼ばないレシピと機能" "cpp unit=friend integration=friend image ci" "libs/friend/src/friend.cpp" \
  just/local.just libs/friend/src/friend.cpp
check "PR の CI が呼ぶレシピを、手元用に移す" "$recipe" "$smoke_tidy" just/cpp.just just/local.just
check "PR の CI が呼ぶレシピと機能" "cpp unit=all integration=all tsan=all image server_check ci go lint api yaml" "すべて" \
  just/test.just libs/friend/src/friend.cpp
check "C++ のレシピ" "$recipe" "$smoke_tidy" just/cpp.just
check "テストのレシピ" "$recipe" "$smoke_tidy" just/test.just
check "Go のレシピ" "$recipe" "$smoke_tidy" just/go.just
check "API の定義のレシピ" "$recipe" "$smoke_tidy" just/api.just
check "検査のレシピ" "$recipe" "$smoke_tidy" just/lint.just
check "データベースのレシピ" "$recipe" "$smoke_tidy" just/db.just
check "サーバーのレシピ" "$recipe" "$smoke_tidy" just/server.just
# 一覧にない名前では、すべてを動かす
check "知らないレシピのファイル" "$every" "すべて" just/new.just
check "レシピのファイルを消す" "$every" "すべて" -just/gone.just justfile
check "レシピのファイルの名前を変える" "$every" "すべて" -just/db.just just/data.just justfile
check "手元用のレシピのファイルの名前を変える" "$every" "すべて" -just/local.just just/mac.just justfile
check "k6 の台本 (決済のタイムアウト)" "" "なし" scripts/verify-payment-timeout.js
check "検証用のスクリプト" "lint" "なし" scripts/verify-latency.sh
check "k6 の台本 (競合)" "" "なし" scripts/verify-contention.js
check "範囲 for の寿命の検査を確かめるコード" "cpp" "なし" scripts/verify-range-for.cpp
check "範囲 for の寿命の検査を確かめるスクリプト" "cpp lint" "なし" scripts/verify-range-for.sh
check "justfile" "$recipe" "$smoke_tidy" justfile

check "ジョブを選ぶスクリプト" "ci lint" "なし" scripts/ci-changes.sh
check "共通の関数" "cpp ci lint" "$smoke_tidy" scripts/ci-lib.sh
check "期待の表" "ci lint" "なし" scripts/ci-changes-test.sh
check "当てはめのスクリプト" "ci lint" "なし" scripts/ci-replay.sh
check "PR の静的解析" "cpp ci lint" "$smoke_tidy" scripts/ci-tidy.sh
check "道具のイメージの保存" "cpp $smoke ci lint" "$smoke_tidy" scripts/ci-toolchain-image.sh

check "道具のコンテナ" "cpp unit=all integration=all tsan=all lint" "すべて" scripts/toolchain-run.sh
check "ビルド" "$smoke lint" "なし" scripts/build.sh
check "重い処理のロック" "cpp $smoke image server_check go lint" "$smoke_tidy" scripts/heavy.sh
check "静的解析" "cpp lint" "すべて" scripts/tidy.sh
check "静的解析の組の分け方" "cpp lint" "すべて" scripts/tidy-run.sh
check "clang-tidy の引数" "cpp lint" "すべて" scripts/tidy-clang.sh
check "書式" "cpp lint" "なし" scripts/format.sh

check "テストの選び方" "unit=all integration=all tsan=all lint" "なし" scripts/test-labeled.sh
check "結合テストの起動" "integration=all lint" "なし" scripts/test-db.sh
check "シナリオテストの起動" "lint" "なし" scripts/test-scenario.sh
check "定義とサーバーの照合の起動" "lint" "なし" scripts/test-api.sh

# CI の動かし方のファイルのほかも変えた PR。
# C++ のコードかビルドの設定が混ざれば、すべてを動かす
check "ビルドと道具のイメージの保存と文書" "cpp $smoke ci lint" "$smoke_tidy" \
  scripts/build.sh scripts/ci-toolchain-image.sh docs/README.md .claude/rules/cpp/test.md
check "ビルドと、ジョブを選ぶスクリプト" "$smoke ci lint" "なし" scripts/build.sh scripts/ci-changes.sh
check "道具のイメージの保存と Go" "cpp $smoke image server_check ci go lint" "$smoke_tidy" \
  scripts/ci-toolchain-image.sh tools/sqlgen/main.go
check "道具のイメージの保存と書式の設定" "cpp $smoke ci lint yaml" "$smoke_tidy" scripts/ci-toolchain-image.sh .clang-format
check "道具のイメージの保存と静的解析の設定" "cpp $smoke ci lint yaml" "すべて" scripts/ci-toolchain-image.sh .clang-tidy
check "道具のイメージの保存と機能" "cpp unit=all integration=all tsan=all image ci lint" "すべて" \
  scripts/ci-toolchain-image.sh libs/friend/src/friend.cpp
check "ビルドとモジュールのテスト" "cpp unit=all integration=all tsan=all lint" "libs/auth/src/auth.test.cpp" \
  scripts/build.sh libs/auth/src/auth.test.cpp
check "道具のイメージの保存と、消した .cpp" "cpp unit=all integration=all tsan=all image ci lint" "すべて" \
  scripts/ci-toolchain-image.sh -libs/friend/src/friend.cpp
check "道具のイメージの保存とシナリオテスト" "cpp unit=all integration=all tsan=all ci lint" "すべて" \
  scripts/ci-toolchain-image.sh tests/scenario/health.test.cpp
check "道具のイメージの保存と、シナリオテストの Compose" "cpp $smoke ci lint yaml" "$smoke_tidy" \
  scripts/ci-toolchain-image.sh tests/scenario/compose.yaml
check "道具のイメージの保存と cmake/" "cpp unit=all integration=all tsan=all image ci lint" "すべて" \
  scripts/ci-toolchain-image.sh cmake/a.cmake
check "道具のイメージの保存と CMakePresets.json" "cpp unit=all integration=all tsan=all image ci lint" "すべて" \
  scripts/ci-toolchain-image.sh CMakePresets.json
check "道具のイメージの保存と Dockerfile" "cpp unit=all integration=all tsan=all image server_check ci lint" "すべて" \
  scripts/ci-toolchain-image.sh Dockerfile
check "道具のイメージの保存と、テーブルの定義" "cpp unit=all integration=all tsan=all image server_check ci go lint" "$smoke_tidy" \
  scripts/ci-toolchain-image.sh db/schema/01_users.sql
check "道具のイメージの保存と、テストの選び方" "cpp unit=all integration=all tsan=all ci lint" "$smoke_tidy" \
  scripts/ci-toolchain-image.sh scripts/test-labeled.sh
check "道具のイメージの保存と、結合テストの起動" "cpp unit=all integration=all tsan=all ci lint" "$smoke_tidy" \
  scripts/ci-toolchain-image.sh scripts/test-db.sh
check "道具のイメージの保存と静的解析" "cpp $smoke ci lint" "すべて" scripts/ci-toolchain-image.sh scripts/tidy.sh
check "action の固定と ci-cpp" "cpp unit=all integration=all tsan=all image server_check ci go lint api yaml" "すべて" \
  .github/workflows/actions.lock .github/workflows/ci-cpp.yaml
# 道具のコンテナは、テストの実行環境を決めるので、すべてを動かす
check "ビルドと道具のコンテナ" "cpp unit=all integration=all tsan=all lint" "すべて" \
  scripts/build.sh scripts/toolchain-run.sh

check "サーバーの確認" "image server_check lint" "なし" scripts/server-check.sh
check "サーバーのイメージとデータの投入" "image server_check ci lint" "なし" scripts/ci-server-image.sh
check "PostgreSQL の起動" "image server_check lint" "なし" scripts/db-up.sh
check "データの投入" "image server_check lint" "なし" scripts/db-load.sh
check "SQL の生成" "image server_check go lint" "なし" scripts/db-gen.sh
check "SQL の生成の確認" "go lint" "なし" scripts/db-gen-check.sh

check "just を入れる" "cpp $smoke image server_check ci go lint api yaml" "$smoke_tidy" scripts/install-just.sh
check "golangci-lint を入れる" "go lint" "なし" scripts/install-golangci-lint.sh
check "API の定義の検査" "lint api" "なし" scripts/api-check.sh
check "API の定義のキーの重複の検査" "api" "なし" scripts/api-check-keys.py
check "API の定義の一覧の検査" "api" "なし" scripts/api-check-routes.py
check "API の定義の検査の依存" "api" "なし" scripts/api-check-requirements.txt
check "検査の道具を入れる" "lint" "なし" scripts/install-lint-tools.sh
check "YAML の検査" "lint yaml" "なし" scripts/yaml-lint.sh
check "YAML の検査の依存" "yaml" "なし" scripts/yaml-lint-requirements.txt
check "YAML の検査の設定" "yaml" "なし" .yamllint.yaml
check "道具のバージョン" "go" "なし" .tool-versions

check "ci-cpp" "cpp unit=all integration=all tsan=all image server_check ci lint yaml" "すべて" \
  .github/workflows/ci-cpp.yaml
check "ci-lint" "ci lint api yaml" "なし" .github/workflows/ci-lint.yaml
check "ci-go" "ci go lint yaml" "なし" .github/workflows/ci-go.yaml
check "同じシードの確認の workflow" "ci lint yaml" "なし" .github/workflows/ci-same-seed.yaml
check "action の固定" "cpp $smoke image server_check ci go lint api" "$smoke_tidy" .github/workflows/actions.lock
check "Claude の実装" "lint yaml" "なし" .github/workflows/claude-implement.yaml
check "Claude の返答" "lint yaml" "なし" .github/workflows/claude-mention.yaml
check "検査の workflow と機能" "cpp unit=friend integration=friend image ci lint api yaml" "libs/friend/src/friend.cpp" \
  .github/workflows/ci-lint.yaml scripts/install-lint-tools.sh libs/friend/src/friend.cpp
check "スキルのスクリプト" "lint" "なし" .claude/skills/a/scripts/a.sh
check "actionlint の設定" "lint yaml" "なし" .github/actionlint.yaml
check "フックの判定" "lint" "なし" .claude/hooks/reviewer-readonly.py
check "フックの試験" "lint" "なし" .claude/hooks/reviewer_readonly_test.py
check "Claude への指示" "" "なし" .github/claude/mention/settings.json
check "Issue のひな形" "yaml" "なし" .github/ISSUE_TEMPLATE/config.yml
check "PR のひな形" "" "なし" .github/PULL_REQUEST_TEMPLATE/a.txt

# 足したファイルは、表に行があるかを ci のジョブで確かめる
check "足したスクリプト" "$every_but_yaml" "すべて" scripts/new.sh
check "足した workflow" "ci lint yaml" "なし" .github/workflows/claude-new.yaml

# 消したファイルは、表に行が残っていないかを ci のジョブで確かめる
check "スクリプトを消す" "cpp ci lint" "すべて" -scripts/tidy-gone.sh
check "シェルではないスクリプトを消す" "ci" "なし" -scripts/verify-gone.js
check "workflow を消す" "ci lint yaml" "なし" -.github/workflows/claude-gone.yaml
check "検証用のシェルを消す" "lint" "なし" -scripts/verify-gone.sh

# 表に行がないファイルを見つける。
# 検証用のシェルは、上の 1 つで代表する。
# k6 の台本 (verify-*.js) などは 1 本ずつ書く
while IFS= read -r path; do
  case "$path" in
    scripts/verify-*.sh) continue ;;
  esac
  total=$((total + 1))
  if [[ "$covered" != *$'\n'"$path"$'\n'* ]]; then
    failed=$((failed + 1))
    echo "NG: $path だけを変える行が、表にない" >&2
  fi
done <<< "$listed"

# 文書と、知らないファイル
check "文書だけ" "" "なし" docs/README.md docs/README.ja.md .claude/agents/a.md
check "API の定義だけ" "api yaml" "なし" docs/api/load.openapi.yaml
check "API の定義と文書" "api yaml" "なし" docs/api/admin.openapi.yaml docs/api/admin.md docs/api/admin.ja.md
check "API の定義と機能" "cpp unit=friend integration=friend image api yaml" "libs/friend/src/friend.cpp" \
  docs/api/load.openapi.yaml libs/friend/src/friend.cpp
check "docs/api/ の Markdown" "" "なし" docs/api/load.md
check "Swagger UI の Compose" "yaml" "なし" docs/api/compose.yaml
check "知らないファイル" "cpp unit=all integration=all tsan=all image server_check go lint api" "すべて" new/file
check "モジュールの名前に使えない文字" "cpp unit=all integration=all tsan=all image" "すべて" 'libs/Fr;end/a.cpp'
# shellcheck disable=SC2016 # 展開されないことを確かめる
check "ファイルの名前に使えない文字" "cpp unit=friend integration=friend image" "すべて" \
  'libs/friend/src/a`$(id)`.cpp'
check "変えたファイルがない" "$every" "すべて"

# 概要に、外から来た名前をそのまま出さない
check "改行と Markdown を含む名前" "cpp unit=all integration=all tsan=all image server_check go lint api" "すべて" \
  $'new/a`\n# b<img>'
: > "$GITHUB_STEP_SUMMARY"
printf 'x\n' > $'a`\n# b<img>'
commit_pull_request
scripts/ci-changes.sh > /dev/null
total=$((total + 1))
# shellcheck disable=SC2016 # バッククォートは、概要に出る文字
if ! grep --quiet --line-regexp --fixed-strings -- '- すべてのテスト: `a????b?img?`' "$GITHUB_STEP_SUMMARY"; then
  failed=$((failed + 1))
  echo "NG: 概要に、原因のファイルが安全な形で出ない" >&2
  cat "$GITHUB_STEP_SUMMARY" >&2
fi

# 動くことだけを確かめるテストか .cpp がなければ、すべてを動かす。
# ないまま選ぶと、何も動かさずに成功する。
# $1: base から消すファイル、$2: 動くジョブとテスト、$3: clang-tidy が検査するファイル
check_without_smoke_target() {
  local original="$base"
  rm -f "$1"
  git add --all
  base="$(git commit-tree -m base "$(git write-tree)")"
  echo "# x" >> scripts/ci-toolchain-image.sh
  commit_pull_request
  compare "$1 がない" "$2" "$3"
  base="$original"
  git update-ref --no-deref HEAD "$base"
  git read-tree --reset -u "$base"
}
check_without_smoke_target libs/metrics/src/metrics.test.cpp \
  "cpp unit=all integration=all tsan=all ci lint" "$smoke_tidy"
check_without_smoke_target libs/db/src/connection.integration.test.cpp \
  "cpp unit=all integration=all tsan=all ci lint" "$smoke_tidy"
check_without_smoke_target libs/metrics/src/metrics.cpp "cpp $smoke ci lint" "すべて"

# 組を渡しても、選び方は変わらず、組だけが scripts/tidy.sh に渡る。
# $1: 名前、$2: scripts/tidy.sh に渡る引数
check_shard() {
  local output
  output="$(scripts/ci-tidy.sh 2/3)"
  total=$((total + 1))
  if [ "${output##*tidy: }" != "$2" ]; then
    failed=$((failed + 1))
    printf 'NG: %s\n  期待: %s\n  結果: %s\n' "$1" "$2" "${output##*tidy: }" >&2
  fi
}
check_shard "すべてを検査する PR の組" "--shard 2/3"
git update-ref --no-deref HEAD "$base"
git read-tree --reset -u "$base"
echo "// x" >> libs/friend/src/friend.cpp
commit_pull_request
check_shard "一部だけを検査する PR の組" "--shard 2/3 libs/friend/src/friend.cpp"
git update-ref --no-deref HEAD "$base"
git read-tree --reset -u "$base"

# main への push。
# 静的解析のジョブが動くときは、すべての .cpp を検査する
export PUSH_BEFORE="$base"
GITHUB_EVENT_NAME=push check "文書だけの push" "" "すべて" \
  docs/README.md docs/api/load.md .claude/rules/cpp/test.md CLAUDE.md
GITHUB_EVENT_NAME=push check "ほかの検査が読む文書の push" "lint yaml" "すべて" \
  docs/README.md .claude/hooks/reviewer-readonly.py .github/ISSUE_TEMPLATE/config.yml
GITHUB_EVENT_NAME=push check "API の定義だけの push" "$every" "すべて" docs/api/load.openapi.yaml
GITHUB_EVENT_NAME=push check "文書と機能の push" "$every" "すべて" docs/README.md libs/friend/src/friend.cpp
GITHUB_EVENT_NAME=push check "文書とレシピの push" "$every" "すべて" docs/README.md just/local.just
GITHUB_EVENT_NAME=push check "変えたファイルがない push" "$every" "すべて"
GITHUB_EVENT_NAME=workflow_dispatch check "ほかのイベント" "$every" "すべて" docs/README.md

# 前の push との差分を確かめられない push
GITHUB_EVENT_NAME=push PUSH_BEFORE="${base//?/0}" check "前の push が、親と違う" "$every" "すべて" docs/README.md
GITHUB_EVENT_NAME=push PUSH_BEFORE="" check "前の push が分からない" "$every" "すべて" docs/README.md
GITHUB_EVENT_NAME=push PUSH_BEFORE='HEAD^1' check "前の push の形が違う" "$every" "すべて" docs/README.md
echo x > new.md
git add new.md
git update-ref --no-deref HEAD "$(git commit-tree -p "$base" -m push "$(git write-tree)")"
GITHUB_EVENT_NAME=push compare "マージコミットではない push" "$every" "すべて"
git update-ref --no-deref HEAD "$base"
git read-tree --reset -u "$base"

# PR とみなせないとき
printf 'x\n' > new.txt
commit_pull_request
compare "PR のマージコミット" "cpp unit=all integration=all tsan=all image server_check go lint api" "すべて"
GITHUB_EVENT_NAME=push compare "main への push" "$every" "すべて"
git update-ref --no-deref HEAD "$base"
compare "マージコミットではない" "$every" "すべて"

# workflow $1 の、PR でも動くステップが呼ぶレシピを、1 行に 1 つ出す。
# レシピのファイルを渡すと、レシピの本体から just で呼ぶものを出す。
# main への push だけで動くと分かるジョブとステップは除く。
# 条件を読み取れないものは、PR でも動くとみなす
list_pull_request_recipes() {
  awk '
    function push_only(line) {
      return index(line, "github.event_name == \047push\047") && !index(line, "||")
    }
    /^  [^ #]/ { job = 0; step = 0 }
    /^    if:/ { job = push_only($0) }
    /^      - / { step = 0 }
    /^        if:/ { step = push_only($0) }
    {
      line = $0
      sub(/(^| )#.*/, "", line)
      while (!job && !step && match(line, /(^|[^a-z0-9_.-])just [a-z_][a-z0-9_-]*/)) {
        recipe = substr(line, RSTART, RLENGTH)
        sub(/.*just /, "", recipe)
        print recipe
        line = substr(line, RSTART + RLENGTH)
      }
    }
  ' "$1"
}

# just/local.just と just/verify.just を除いた写しを作る。
# justfile からは、import と設定の行だけを写す。
# default、up、down は、除いたファイルのレシピに依存するので入れない。
# この 2 つのファイルだけの変更では、PR の CI の重いジョブが動かない。
# そのため、PR の CI が呼ぶレシピは、この写しだけで動かなければならない
pull_request="$work/pull-request"
mkdir -p "$pull_request/just"
grep -E '^(import|set|export|unexport)[[:space:]]' "$source_dir/justfile" |
  grep -vE "^import 'just/(local|verify)\.just'" > "$pull_request/justfile"

recipes=""
while IFS= read -r path; do
  if grep --quiet '^  pull_request:' "$source_dir/$path"; then
    recipes="$recipes$(list_pull_request_recipes "$source_dir/$path")"$'\n'
  fi
done < <(grep '^\.github/workflows/.*\.ya\{0,1\}ml$' <<< "$listed")
if [ -z "${recipes//$'\n'/}" ]; then
  failed=$((failed + 1))
  echo "NG: PR の CI が呼ぶレシピを、workflow から読み取れない" >&2
fi

# just/ のファイルを写し、本体から just で呼ぶレシピも集める。
# 読み込んだファイルの設定は、すべてのレシピに効く。
# PR の CI が呼ぶレシピの動きも変わるので、justfile にだけ書く。
# import と mod も、直下を見れば構成が分かるように、justfile にだけ書く
while IFS= read -r path; do
  total=$((total + 1))
  if grep -E '^(set|export|unexport|mod\??)[[:space:]]|^import\??([[:space:]"]|'"'"')' "$source_dir/$path" > "$work/log"; then
    failed=$((failed + 1))
    echo "NG: $path に設定か import がある。justfile に書く" >&2
    cat "$work/log" >&2
  fi
  # 同じ名前があると、justfile を読めない。
  # 重複を許す設定では、直下のレシピが優先され、下の写しと違う動きになる
  total=$((total + 1))
  if grep -E '^(@|alias[[:space:]]+)?(default|up|down)([[:space:]].*)?:' "$source_dir/$path" > "$work/log"; then
    failed=$((failed + 1))
    echo "NG: $path に、justfile のレシピと同じ名前がある" >&2
    cat "$work/log" >&2
  fi
  case "$path" in
    just/local.just | just/verify.just) continue ;;
  esac
  mkdir -p "$(dirname "$pull_request/$path")"
  cp "$source_dir/$path" "$pull_request/$path"
  recipes="$recipes$(list_pull_request_recipes "$source_dir/$path")"$'\n'
done < <(grep '^just/' <<< "$listed")

# just/ のファイルと、justfile が読み込むファイルが同じこと
total=$((total + 1))
if ! diff <(grep '^just/' <<< "$listed" | sort) \
  <(sed -n "s/^import '\(.*\)'\$/\1/p" "$source_dir/justfile" | sort) > "$work/log"; then
  failed=$((failed + 1))
  echo "NG: just/ のファイル (<) と、justfile が読み込むファイル (>) が違う" >&2
  cat "$work/log" >&2
fi

# ほかのレシピがあると、下の確認から漏れる
total=$((total + 1))
if grep -vE "^(import '|(set|export|unexport)[[:space:]]|(default|up|down):|\[|#|[[:space:]]|\$)" \
  "$source_dir/justfile" > "$work/log"; then
  failed=$((failed + 1))
  echo "NG: justfile に、import、設定、default、up、down のほかのものがある。just/ に書く" >&2
  cat "$work/log" >&2
fi

# 依存先がないと、1 つのレシピのためにすべてが読めなくなるので、先に確かめる
total=$((total + 1))
if ! just --justfile "$pull_request/justfile" --summary > "$work/log" 2>&1; then
  failed=$((failed + 1))
  echo "NG: 領域のファイルが、just/local.just、just/verify.just、justfile のレシピに依存しているか、読めない" >&2
  cat "$work/log" >&2
  recipes=""
fi
for recipe in $recipes; do
  total=$((total + 1))
  if ! just --justfile "$pull_request/justfile" --show "$recipe" > "$work/log" 2>&1; then
    failed=$((failed + 1))
    echo "NG: PR の CI か領域のファイルが呼ぶ $recipe が、領域のファイルにない" >&2
    cat "$work/log" >&2
  fi
done

# 領域のファイルに、PR の CI が呼ばないレシピがないこと。
# 手元用のレシピを直しただけで、重いジョブが動くため。
# ほかのレシピの依存先は、呼ばれるものとみなす。
# recipes が空なら、上で失敗にしている
if [ -n "${recipes//$'\n'/}" ]; then
  just --justfile "$pull_request/justfile" --dump --dump-format json > "$work/dump.json"
  names="$(jq -r '(.recipes | keys) - [.recipes[].dependencies[].recipe] | .[]' "$work/dump.json")"
  for recipe in $names; do
    total=$((total + 1))
    if ! grep --quiet --line-regexp --fixed-strings -e "$recipe" <<< "$recipes"; then
      failed=$((failed + 1))
      echo "NG: 領域のファイルの $recipe を、PR の CI が呼ばない。just/local.just に書く" >&2
    fi
  done
fi

if [ "$failed" -ne 0 ]; then
  echo "$total 件のうち $failed 件が、期待と違う" >&2
  exit 1
fi
echo "$total 件すべてが、期待と同じ"
