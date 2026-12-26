#!/usr/bin/env bash
# libs/ と tests/ の C++ のコードを整形する。
# check のときは、確かめるだけで直さない。
# just/local.just の fmt と、just/cpp.just の fmt-check から、ビルドの道具が入ったコンテナの中で呼ぶ。
# 使い方: scripts/format.sh <fix|check>
set -euo pipefail

usage="使い方: scripts/format.sh <fix|check>"

if [ "$#" -ne 1 ]; then
  echo "$usage" >&2
  exit 1
fi

case "$1" in
  fix) options=(-i) ;;
  check) options=(--dry-run --Werror) ;;
  *)
    echo "$usage" >&2
    exit 1
    ;;
esac

cd "$(dirname "$0")/.."

find libs tests -type f \( -name '*.cpp' -o -name '*.hpp' \) -print0 \
  | xargs -0 clang-format --style=file --fallback-style=none "${options[@]}"
