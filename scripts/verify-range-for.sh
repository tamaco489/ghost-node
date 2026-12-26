#!/usr/bin/env bash
# 次の 2 つを確かめる。
# - .clang-query の条件が、scripts/verify-range-for.cpp の誤りの行だけを見つける
# - scripts/tidy-query.sh が、誤り、条件の構文の誤り、コンパイルの誤りで失敗する
# verify.just の verify-range-for から、ビルドの道具が入ったコンテナの中で呼ぶ。
# 使い方: scripts/verify-range-for.sh
set -euo pipefail

if [ "$#" -ne 0 ]; then
  echo "使い方: scripts/verify-range-for.sh" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

# 消さずに残す。使い捨てのコンテナの中に作る
work="$(mktemp -d)"
cases="$PWD/scripts/verify-range-for.cpp"
echo 'int main() { return 0; }' > "$work/ok.cpp"
echo 'int main() { return missing; }' > "$work/broken.cpp"
{
  cat .clang-query
  echo 'match cxxForRangeStmt('
} > "$work/broken-query"
{
  echo '['
  separator=""
  for file in "$cases" "$work/ok.cpp" "$work/broken.cpp"; do
    printf '%s{"directory": "%s", "command": "clang++ -std=c++20 -c %s",\n"file": "%s"\n}\n' \
      "$separator" "$work" "$file" "$file"
    separator=","
  done
  echo ']'
} > "$work/compile_commands.json"

failed=0

status=0
clang-query -p "$work" -f .clang-query "$cases" 2> "$work/errors" > "$work/matches" || status=$?
if [ "$status" -ne 0 ]; then
  cat "$work/errors" "$work/matches" >&2
  echo "NG: clang-query が終了コード $status で終わった" >&2
  exit 1
fi
if grep -E '(^|: )(fatal )?error: ' "$work/errors" >&2; then
  failed=1
  echo "NG: 確かめるコードがコンパイルできない" >&2
fi
expected="$(grep -n '// NG$' "$cases" | cut -d : -f 1)"
actual="$(sed -n 's/^.*verify-range-for\.cpp:\([0-9]*\):[0-9]*: note: "root" binds here$/\1/p' "$work/matches" | sort -n -u)"
if [ "$actual" != "$expected" ]; then
  failed=1
  printf 'NG: 見つけた行が違う\n期待:\n%s\n結果:\n%s\n' "$expected" "$actual" >&2
fi

# $1: 名前、$2: 期待する結果 (success か failure)、$3: 条件のファイル
# $4: 調べるファイル、$5: 出力にある文字
expect() {
  local result=success
  scripts/tidy-query.sh "$work" "$3" "^$4\$" > "$work/log" 2>&1 || result=failure
  if [ "$result" != "$2" ] || ! grep --quiet --fixed-strings -- "$5" "$work/log"; then
    failed=1
    echo "NG: $1" >&2
    cat "$work/log" >&2
  fi
}

expect "誤りがなければ成功する" success .clang-query "$work/ok.cpp" "1 個のファイル"
expect "誤りがあれば失敗する" failure .clang-query "$cases" "binds here"
expect "条件の構文の誤りで失敗する" failure "$work/broken-query" "$work/ok.cpp" "(終了コード 1)"
expect "コンパイルの誤りで失敗する" failure .clang-query "$work/broken.cpp" "error: "

if [ "$failed" -ne 0 ]; then
  exit 1
fi
echo "clang-query の条件と、失敗の扱いは、期待どおり"
