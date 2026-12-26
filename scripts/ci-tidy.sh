#!/usr/bin/env bash
# PR の変更に関わる .cpp だけを、clang-tidy で検査する。
# 検査するのは、次の .cpp。
#   変えた .cpp
#   変えたヘッダーや CMakeLists.txt と同じモジュールの .cpp
# 次のときは、すべてを検査する。
#   モジュールに割り当てられないファイルを変えたとき
#   PR の差分が分からないとき
# CI の動かし方のファイルは、C++ のコードも変えたときだけ、すべてを検査する。
# それだけを変えたときは、smoke_source の 1 つで、動くことだけを確かめる。
# どのファイルかは、scripts/ci-lib.sh の is_ci_runner が決める。
# ヘッダーを読む、ほかのモジュールの .cpp は、main で検査する。
# ただし、同じモジュールの .cpp が読まないヘッダーは、検査から漏れる。
# そのときは、実際に読む .cpp を検査する。
# 組を渡すと、選んだ .cpp を分けた組のうちの 1 つだけを検査する。
# 選び方は、どの組でも同じ。分けるのは scripts/tidy-run.sh。
# just/cpp.just の tidy-pr から呼ぶ。
# .github/workflows/ci-cpp.yaml が使う。
# 選び方を確かめるために、次のスクリプトも呼ぶ。
#   scripts/ci-changes-test.sh
#   scripts/ci-replay.sh
# 選び方を変えたら、scripts/ci-changes-test.sh の期待の表も直す。
# 使い方: scripts/ci-tidy.sh [<組>/<組の数>]
set -euo pipefail

if [ "$#" -gt 1 ]; then
  echo "使い方: scripts/ci-tidy.sh [<組>/<組の数>]" >&2
  exit 1
fi

shard="${1:-}"
tidy=(scripts/toolchain-run.sh scripts/tidy.sh)
if [ -n "$shard" ]; then
  tidy+=(--shard "$shard")
fi

cd "$(dirname "$0")/.."
# shellcheck source=scripts/ci-lib.sh
source scripts/ci-lib.sh

changed_file=""

summarize() {
  echo "$1"
  # 手元で動かしたときは、概要を書く場所がない
  if [ -n "${GITHUB_STEP_SUMMARY:-}" ]; then
    printf 'clang-tidy%s: %s\n' "${shard:+ ($shard)}" "$1" >> "$GITHUB_STEP_SUMMARY"
  fi
}

check_all() {
  summarize "すべてを検査する ($1)"
  # exec は trap を動かさないので、ここで消す。
  # 一時ファイルを作る前は、消すものがない
  if [ -n "$changed_file" ]; then
    rm -f "$changed_file"
  fi
  exec "${tidy[@]}"
}

if [ "${GITHUB_EVENT_NAME:-}" != pull_request ]; then
  check_all "イベントが pull_request ではない"
fi
# PR の HEAD は、base に PR を取り込んだマージコミット
if ! git rev-parse --quiet --verify 'HEAD^2' > /dev/null; then
  check_all "HEAD がマージコミットではない"
fi

# ファイルに書いてから読む。
# パイプや <() で読むと、git diff が失敗しても 0 件に見える
changed_file="$(mktemp)"
trap 'rm -f "$changed_file"' EXIT
write_changed_files "$changed_file"

# ファイル $1 を読む .cpp とヘッダーを readers に入れる。
# 1 行に 1 つずつ書く。
# 探す #include は、次のどれかを起点にしたパスで書いたものだけ。
#   include/
#   src/
#   tests/scenario/
set_readers() {
  local name scope status=0
  readers=""
  case "$1" in
    libs/*/include/*)
      name="${1#libs/*/include/}"
      scope=libs
      ;;
    libs/*/src/*)
      name="${1#libs/*/src/}"
      scope="${1%%/src/*}"
      ;;
    tests/scenario/*)
      name="${1#tests/scenario/}"
      scope=tests/scenario
      ;;
    *) return 0 ;;
  esac
  readers="$(git grep -l -E "^[[:space:]]*#[[:space:]]*include[[:space:]]*[<\"]${name//./\\.}[>\"]" -- "$scope")" ||
    status=$?
  # 1 は、1 件も当たらないこと
  if [ "$status" -gt 1 ]; then
    exit "$status"
  fi
}

# 変えたヘッダー $1 を、選んだ .cpp のどれかが読むかを調べる。
# ほかのヘッダーを経由した場合も、読むとみなす。
# $2 は、選んだ .cpp に当たる正規表現。
# 読まなければ、実際に読む .cpp を patterns に足す
cover_header() {
  local header reader queue="$1" seen=" $1 " sources=()
  # 消したヘッダーには、検査する中身がない
  if [ ! -f "$1" ]; then
    return 0
  fi
  while [ -n "$queue" ]; do
    header="${queue%%$'\n'*}"
    queue="${queue#"$header"}"
    queue="${queue#$'\n'}"
    set_readers "$header"
    while IFS= read -r reader; do
      if [ -z "$reader" ] || [[ "$seen" == *" $reader "* ]]; then
        continue
      fi
      seen="$seen$reader "
      if [[ "$reader" != *.cpp ]]; then
        queue="${queue:+$queue$'\n'}$reader"
        continue
      fi
      if [[ "$reader" =~ $2 ]]; then
        return 0
      fi
      sources+=("$reader")
    done <<< "$readers"
  done
  if [ "${#sources[@]}" -eq 0 ]; then
    check_all "読む .cpp が見つからない: \`$printable\`"
  fi
  patterns+=("${sources[@]}")
}

# 検査する .cpp を選ぶ、git ls-files のパターン。
# 消したファイルは当たらない
patterns=()
count=0
# 動くことだけを確かめるときに検査する .cpp
smoke_source=libs/metrics/src/metrics.cpp
# 変えた、CI の動かし方のファイル
runner=""
while IFS= read -r -d '' path; do
  count=$((count + 1))
  set_printable "$path"
  if cpp_lint_ignores "$path"; then
    continue
  fi
  # 書式の検査だけが読む。
  # scripts/verify-range-for.* は、上で除いている
  case "$path" in
    .clang-format | scripts/format.sh) continue ;;
  esac
  if is_ci_runner "$path"; then
    runner="$printable"
    continue
  fi
  # 正規表現やコマンドで意味を持つ文字を含む名前は、個別に指定しない
  if [ "$path" != "$printable" ]; then
    check_all "名前に使えない文字がある: \`$printable\`"
  fi
  case "$path" in
    libs/*/*.cpp | tests/scenario/*.cpp) patterns+=("$path") ;;
    # テスト用のヘッダーは、テストだけが読む
    libs/*/src/test_*.hpp)
      patterns+=("${path%%/src/*}/*.test.cpp")
      cover_header "$path" "^${path%%/src/*}/.*\.test\.cpp\$"
      ;;
    libs/*/*)
      module="${path#libs/}"
      patterns+=("libs/${module%%/*}/*.cpp")
      if [ "$path" != "libs/${module%%/*}/CMakeLists.txt" ]; then
        cover_header "$path" "^libs/${module%%/*}/"
      fi
      ;;
    tests/scenario/*)
      patterns+=("tests/scenario/*.cpp")
      if [ "$path" != tests/scenario/CMakeLists.txt ]; then
        cover_header "$path" "^tests/scenario/"
      fi
      ;;
    libs/CMakeLists.txt)
      set_listed_modules
      if [ -z "$listed_modules" ]; then
        check_all "モジュールの一覧のほかの行を変えた: \`$printable\`"
      fi
      for module in $listed_modules; do
        patterns+=("libs/$module/*.cpp")
      done
      ;;
    *) check_all "ほかのファイルの結果が変わりうる: \`$printable\`" ;;
  esac
done < "$changed_file"

if [ "$count" -eq 0 ]; then
  check_all "変えたファイルが 0 件"
fi

# C++ のファイルを変えていれば、patterns は空ではない
if [ -n "$runner" ]; then
  if [ "${#patterns[@]}" -gt 0 ] || [ ! -f "$smoke_source" ]; then
    check_all "ほかのファイルの結果が変わりうる: \`$runner\`"
  fi
  patterns=("$smoke_source")
fi

files=()
if [ "${#patterns[@]}" -gt 0 ]; then
  selected="$(git ls-files -- "${patterns[@]}")"
  while IFS= read -r path; do
    if [ -n "$path" ]; then
      files+=("$path")
    fi
  done <<< "$selected"
fi

if [ "${#files[@]}" -eq 0 ]; then
  summarize "検査する .cpp がない"
  exit 0
fi

summarize "${#files[@]} 個の .cpp を検査する"
printf -- '- %s\n' "${files[@]}"
"${tidy[@]}" "${files[@]}"
