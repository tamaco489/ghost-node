#!/usr/bin/env bash
# ビルドの道具が入ったコンテナの中で、コマンドを実行する。
# リポジトリをマウントするので、ビルドの出力は手元の build/ に残る。
# 呼び出し元は、次のレシピとスクリプト。
#   just/test.just の test-unit、test-unit-tsan
#   just/cpp.just の fmt-check、verify-range-for
#   just/local.just の build、fmt、tidy
#   scripts/test-db.sh
#   scripts/test-scenario.sh
#   scripts/test-api.sh
#   scripts/ci-tidy.sh (レシピ tidy-pr)
# 使い方: scripts/toolchain-run.sh [--network <ネットワーク>] [--env <環境変数の名前>]... [--image-id-file <ファイル>] <コマンド> [引数 ...]
set -euo pipefail

usage="使い方: scripts/toolchain-run.sh [--network <ネットワーク>] [--env <環境変数の名前>]... [--image-id-file <ファイル>] <コマンド> [引数 ...]"

options=(--rm --init)
image_id_file=""
while [ "$#" -ge 2 ]; do
  case "$1" in
    # 使うイメージの ID を書き出す。
    # タグは、ほかの作業用のコピーのビルドで入れ替わりうる
    --image-id-file) image_id_file="$2" ;;
    --network) options+=(--network "$2") ;;
    --env)
      # 値は、プロセスの一覧に出るので受け取らない
      if [[ "$2" == *=* ]]; then
        echo "$usage" >&2
        exit 1
      fi
      options+=(--env "$2")
      ;;
    *) break ;;
  esac
  shift 2
done

if [ "$#" -lt 1 ] || [[ "$1" == -* ]]; then
  echo "$usage" >&2
  exit 1
fi

root="$(cd "$(dirname "$0")/.." && pwd)"

iidfile="$(mktemp)"
trap 'rm -f "$iidfile"' EXIT

# 使うイメージの ID を image に入れる。
# $() で受けると、中のビルドが失敗しても続くので、変数で返す
set_image() {
  # GHOST_TOOLCHAIN_PREBUILT は、scripts/ci-toolchain-image.sh が立てる。
  # 立てるのは、CI がキャッシュからイメージを読み込めたときだけ。
  # 立っているのにイメージがなければ、ここで失敗する
  if [ -n "${GHOST_TOOLCHAIN_PREBUILT:-}" ]; then
    image="$(docker image inspect --format '{{.Id}}' ghost-node-toolchain:local)"
    return 0
  fi
  docker build --target toolchain --tag ghost-node-toolchain:local --iidfile "$iidfile" "$root"
  image="$(cat "$iidfile")"
}

set_image
if [ -n "$image_id_file" ]; then
  echo "$image" > "$image_id_file"
fi

# コンパイルの結果は、ccache で build/.ccache に残す。
# CI は、このディレクトリをキャッシュする。
# 大きさの上限は、GitHub Actions のキャッシュの枠に合わせて小さくする
# DOC: https://ccache.dev/manual/latest.html
ccache_dir=/workspace/build/.ccache
ccache_maxsize=500M

# 手元の Mac だけの設定。CI の Linux では、コアの数に任せる。
# cpus: すべてのコアを使わないように、コンテナの全体に上限を付ける。
# 並列数の環境変数を読まない ninja の直接の実行にも効く。
# 並列数: 上限にそろえる。ビルドと clang-tidy が読む。
# ccache: 保存先を、すべての作業用のコピーで共有する。
# どのコピーも /workspace にマウントするので、パスが同じになり、使い回せる
# DOC: https://docs.docker.com/engine/containers/resource_constraints/
# DOC: https://cmake.org/cmake/help/latest/envvar/CMAKE_BUILD_PARALLEL_LEVEL.html
if [ "$(uname -s)" = Darwin ]; then
  shared_ccache="$HOME/Library/Caches/ghost-node/ccache"
  mkdir -p "$shared_ccache"
  ccache_dir=/ccache
  ccache_maxsize=5Gi
  options+=(
    --cpus 4
    --env CMAKE_BUILD_PARALLEL_LEVEL=4
    --mount "type=bind,source=$shared_ccache,target=$ccache_dir"
  )
fi

# 手元のユーザーで動かし、build/ の持ち主が root になるのを防ぐ。
# nofile: シナリオテストは 500 本の接続を同時に開く。
# Docker の既定が 1024 のことがある
# DOC: https://docs.docker.com/engine/release-notes/29/
# DOC: https://cmake.org/cmake/help/v4.2/envvar/CMAKE_LANG_COMPILER_LAUNCHER.html
docker run "${options[@]}" \
  --ulimit nofile=8192:8192 \
  --user "$(id -u):$(id -g)" \
  --env HOME=/tmp \
  --env CMAKE_CXX_COMPILER_LAUNCHER=ccache \
  --env CCACHE_DIR="$ccache_dir" \
  --env CCACHE_MAXSIZE="$ccache_maxsize" \
  --mount "type=bind,source=$root,target=/workspace" \
  "$image" "$@"
