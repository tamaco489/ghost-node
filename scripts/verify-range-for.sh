#!/usr/bin/env bash
# 次の 4 つを確かめる。
# - .clang-tidy の custom-range-for-lifetime が、
#   scripts/verify-range-for.cpp の誤りの行だけを見つける
# - ヘッダーの中の誤りも見つける
# - scripts/tidy-run.sh が、誤り、条件の構文の誤り、コンパイルの誤りで失敗する
# - scripts/tidy-run.sh の組に、漏れと重なりがない
# 検査を動かす引数が抜けても、clang-tidy は成功するため、CI で毎回動かす。
# just/cpp.just の verify-range-for から、ビルドの道具が入ったコンテナの中で呼ぶ。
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

# ファイル $2 以降の compile_commands.json を、ディレクトリ $1 に作る
write_database() {
  local directory="$1" file separator=""
  shift
  {
    echo '['
    for file in "$@"; do
      printf '%s{"directory": "%s", "command": "clang++ -std=c++20 -c %s",\n"file": "%s"\n}\n' \
        "$separator" "$directory" "$file" "$file"
      separator=","
    done
    echo ']'
  } > "$directory/compile_commands.json"
}

# clang-tidy は、検査するファイルに近い .clang-tidy を読む
mkdir "$work/broken-query" "$work/libs" "$work/shards"
cp .clang-tidy "$work/.clang-tidy"
sed 's/match cxxForRangeStmt(/match cxxForRangeStmt((/' .clang-tidy > "$work/broken-query/.clang-tidy"
echo 'int main() { return 0; }' > "$work/ok.cpp"
echo 'int main() { return 0; }' > "$work/broken-query/ok.cpp"
echo 'int main() { return missing; }' > "$work/broken.cpp"
# .clang-tidy の HeaderFilterRegex に当たる場所に、誤りのあるヘッダーを置く
cat > "$work/libs/probe.hpp" <<'EOF'
#include <vector>
struct Probe {
  const std::vector<int>& values() const;
};
Probe make_probe();
inline void probe() {
  for (const int& x : make_probe().values()) {
  }
}
EOF
echo '#include "libs/probe.hpp"' > "$work/probe.cpp"
write_database "$work" "$cases" "$work/ok.cpp" "$work/broken.cpp" "$work/broken-query/ok.cpp" "$work/probe.cpp"

failed=0

# $1: 名前、$2: 期待する結果 (success か failure)
# $3: 出力にある文字、$4: 組、$5: 調べるファイル
expect() {
  local result=success
  scripts/tidy-run.sh "$work" "$4" "^$5\$" > "$work/log" 2>&1 || result=failure
  if [ "$result" != "$2" ] || ! grep --quiet --fixed-strings -- "$3" "$work/log"; then
    failed=1
    echo "NG: $1 (結果: $result)" >&2
    cat "$work/log" >&2
  fi
}

expect "範囲 for の誤りがあれば失敗する" failure "[custom-range-for-lifetime" 1/1 "$cases"
if grep -F 'clang-diagnostic-error' "$work/log" >&2; then
  failed=1
  echo "NG: 確かめるコードがコンパイルできない" >&2
fi
expected="$(grep -n '// NG$' "$cases" | cut -d : -f 1)"
actual="$(sed -n 's/^.*verify-range-for\.cpp:\([0-9]*\):[0-9]*: .*\[custom-range-for-lifetime.*$/\1/p' "$work/log" | sort -n -u)"
if [ "$actual" != "$expected" ]; then
  failed=1
  printf 'NG: 見つけた行が違う\n期待:\n%s\n結果:\n%s\n' "$expected" "$actual" >&2
fi

expect "誤りがなければ成功する" success "組 1/1 の 1 個" 1/1 "$work/ok.cpp"
expect "ヘッダーの中の誤りで失敗する" failure "libs/probe.hpp:7:" 1/1 "$work/probe.cpp"
expect "条件の構文の誤りで失敗する" failure "[clang-tidy-config" 1/1 "$work/broken-query/ok.cpp"
expect "コンパイルの誤りで失敗する" failure "clang-diagnostic-error" 1/1 "$work/broken.cpp"
expect "当たるファイルがなければ失敗する" failure "検査するファイルがない" 1/1 "$work/none.cpp"
expect "空の組は成功する" success "組 2/3 に入るファイルはない" 2/3 "$work/ok.cpp"

# 組に分ける前と、すべての組を合わせたものを比べる。
# 重なりがあれば、行が増えて一致しない
files=()
for name in a b c d e f g; do
  files+=("$work/shards/$name.cpp")
done
write_database "$work/shards" "${files[@]}"
for index in 1 2 3; do
  scripts/tidy-run.sh --list "$work/shards" "$index/3" '/shards/' > "$work/shards/$index"
  if [ ! -s "$work/shards/$index" ]; then
    failed=1
    echo "NG: 7 個を 3 つに分けたのに、組 $index が空" >&2
  fi
done
if ! diff <(printf '%s\n' "${files[@]}") <(sort "$work/shards/"[123]) >&2; then
  failed=1
  echo "NG: 組に、漏れか重なりがある" >&2
fi

if [ "$failed" -ne 0 ]; then
  exit 1
fi
echo "範囲 for の寿命の検査と、失敗の扱いと、組の分け方は、期待どおり"
