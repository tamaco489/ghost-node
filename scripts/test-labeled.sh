#!/usr/bin/env bash
# CMake のプリセットを指定してビルドし、CTest のラベル $2 のテストを動かす。
# ラベルは、unit か integration。
# モジュールを渡すと、そのコードをリンクするテストだけをビルドして動かす。
# 「<モジュール>:test」は、そのモジュール自身のテストだけにする。
# 依存するモジュールのテストは除く。
# 依存は、CMake が作った Ninja のビルドのグラフから求める。
# 次のときは、そのラベルのテストをすべて動かす。
#   モジュールを渡さないとき
#   グラフにないモジュールを渡したとき
#   グラフを読めないとき
# ビルドの道具が入ったコンテナの中で呼ぶ。
# unit は、just/test.just の test-unit と test-unit-tsan から呼ぶ。
# integration は、scripts/test-db.sh から呼ぶ。
# integration は DB が要るので、手元では just test-db を使う。
# 使い方: scripts/test-labeled.sh <プリセット> <ラベル> ["<モジュール> ..."]
# DOC: https://ninja-build.org/manual.html#_extra_tools
set -euo pipefail

if [ "$#" -lt 2 ] || [ "$#" -gt 3 ]; then
  echo "使い方: scripts/test-labeled.sh <プリセット> <ラベル> [\"<モジュール> ...\"]" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

preset="$1"
label="$2"
selection="${3:-}"
read -r -a modules <<< "${selection//$'\n'/ }"

cmake --preset "$preset"
build_dir="build/$preset"

# ラベル $label のテストのターゲット。
# ghost_tests.txt は、cmake/GhostUnitTest.cmake が書く。
# 1 行が「<ラベル> <ターゲット>」
tests="$(awk -v label="$label" '$1 == label { print $2 }' "$build_dir/ghost_tests.txt")"
if [ -z "$tests" ]; then
  echo "ラベル $label のテストが、1 つも登録されていない" >&2
  exit 1
fi
mapfile -t candidates <<< "$tests"

# 渡したターゲットをビルドし、そのテストが CTest に登録されたかを確かめる。
# 登録されないテストには、ラベルが付かない。
# -L で選ぶと、失敗せずに外れてしまう
build_tests() {
  local target labels
  scripts/build.sh "$preset" "$@"
  labels="$(ctest --preset "$preset" -L "^$label\$" --print-labels)"
  for target in "$@"; do
    if ! grep --quiet --line-regexp -- " *$target" <<< "$labels"; then
      echo "ビルドしたのに、CTest に登録されていないテスト: $target" >&2
      exit 1
    fi
  done
}

# ほかのラベルのテストはビルドしない。シナリオテストなどが当たる
run_all() {
  echo "ラベル $label のテスト ${#candidates[@]} 個を、すべて動かす: $1"
  build_tests "${candidates[@]}"
  exec ctest --preset "$preset" -L "^$label\$"
}

if [ "${#modules[@]}" -eq 0 ]; then
  run_all "モジュールの指定がない"
fi

# パイプや <() で読むと、失敗が 0 件に見えるので、変数に入れてから使う
if ! sources="$(ninja -C "$build_dir" -t inputs all)"; then
  run_all "ビルドのグラフを読めない"
fi
for module in "${modules[@]}"; do
  if ! grep --quiet --fixed-strings -- "$PWD/libs/${module%:test}/" <<< "$sources"; then
    run_all "ビルドのグラフにないモジュール: $module"
  fi
done

# 1 行が「<テストのターゲット><タブ><入力のファイル>」
if ! inputs="$(ninja -C "$build_dir" -t multi-inputs "${candidates[@]}")"; then
  run_all "テストの依存を求められない"
fi

selected=()
for candidate in "${candidates[@]}"; do
  for module in "${modules[@]}"; do
    # モジュールの名前は、英小文字、数字、_ だけ。
    # 正規表現にそのまま入れてよい
    case "$module" in
      *:test) pattern="^$candidate"$'\t'"$PWD/libs/${module%:test}/.*\.test\.cpp\$" ;;
      *) pattern="^$candidate"$'\t'"$PWD/libs/$module/" ;;
    esac
    if grep --quiet -- "$pattern" <<< "$inputs"; then
      selected+=("$candidate")
      break
    fi
  done
done

echo "変えたモジュール: ${modules[*]}"
if [ "${#selected[@]}" -eq 0 ]; then
  # モジュールがグラフにあることは確かめたので、選び間違いではない。
  # 「:test」なら、そのモジュール自身のテストがないだけ。
  # 依存する側にはありうる
  echo "選んだ範囲に $label のテストはない。何もビルドしていない"
  exit 0
fi
echo "動かすテスト (${#candidates[@]} 個のうち ${#selected[@]} 個):"
printf -- '- %s\n' "${selected[@]}"

build_tests "${selected[@]}"
# ビルドしていないテストも、CTest に <ターゲット>_NOT_BUILT として残る。
# それにはラベルがない。
# ターゲットの名前のラベルで選び、選んでいないテストを除く。
# 前のビルドで残ったものも除ける。
# ただし、別の実行ファイルに同じ名前のテストがあると、残ったものも動く。
# CTest が両方のラベルを付けるため
pattern="$(IFS='|'; echo "${selected[*]}")"
ctest --preset "$preset" -L "^$label\$" -L "^($pattern)\$"
