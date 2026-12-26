#!/usr/bin/env bash
# GitHub Actions の x64 のランナーに just を入れる。
# 続くステップで使えるようにする。
# .github/workflows/ の次のファイルから呼ぶ。
#   ci-cpp.yaml
#   ci-go.yaml
#   ci-lint.yaml
#   ci-same-seed.yaml
# 手元では使わない。
# 使い方: scripts/install-just.sh
set -euo pipefail

if [ "$#" -ne 0 ]; then
  echo "使い方: scripts/install-just.sh" >&2
  exit 1
fi

# バージョンとハッシュは一緒に変える。
# ハッシュは、リリースの SHA256SUMS に書いてある
# DOC: https://github.com/casey/just/releases/tag/1.60.0
version=1.60.0
sha256=c8f0c3c43a4ad4061857a491dce23427f2828f24cff2ebb6dd8d8024ba79a131

archive="$RUNNER_TEMP/just.tar.gz"
bin="$RUNNER_TEMP/just-bin"

curl --fail --silent --show-error --location --proto '=https' --retry 3 \
  --output "$archive" \
  "https://github.com/casey/just/releases/download/$version/just-$version-x86_64-unknown-linux-musl.tar.gz"
echo "$sha256  $archive" | sha256sum --check --strict

mkdir -p "$bin"
tar -xzf "$archive" -C "$bin" just
"$bin/just" --version
echo "$bin" >> "$GITHUB_PATH"
