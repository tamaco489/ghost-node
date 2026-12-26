#!/usr/bin/env bash
# clang-tidy を、.clang-tidy の CustomChecks が動く引数を付けて呼ぶ。
# この引数がないと、CustomChecks の検査は、警告もなく飛ばされる。
# run-clang-tidy には、この引数を渡す方法がないので、間に挟む。
# scripts/tidy-run.sh が、run-clang-tidy の -clang-tidy-binary に渡す。
# 使い方: scripts/tidy-clang.sh <clang-tidy の引数> ...
# DOC: https://releases.llvm.org/22.1.0/tools/clang/tools/extra/docs/clang-tidy/QueryBasedCustomChecks.html
set -euo pipefail

if [ "$#" -lt 1 ]; then
  echo "使い方: scripts/tidy-clang.sh <clang-tidy の引数> ..." >&2
  exit 1
fi

exec clang-tidy --experimental-custom-checks "$@"
