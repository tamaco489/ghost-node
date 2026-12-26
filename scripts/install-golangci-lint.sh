#!/usr/bin/env bash
# GitHub Actions の x64 のランナーに golangci-lint を入れる。
# 続くステップで使えるようにする。
# .github/workflows/ci-go.yaml から呼ぶ。手元では使わない。
# 使い方: scripts/install-golangci-lint.sh
set -euo pipefail

if [ "$#" -ne 0 ]; then
  echo "使い方: scripts/install-golangci-lint.sh" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

# バージョンは .tool-versions だけに書く。
# 上げたらハッシュも変える。
# 変え忘れると、ハッシュが合わずに失敗する。
# ハッシュは、リリースの checksums.txt の linux-amd64.tar.gz の行に書いてある
# DOC: https://github.com/golangci/golangci-lint/releases
version=$(awk '$1 == "golangci-lint" { print $2 }' .tool-versions)
sha256=9b7fe6a6bf6334b98decf8d86b11415ea7889afdabdd1959fdce23af2a9ebcea

if [ -z "$version" ]; then
  echo ".tool-versions に golangci-lint のバージョンがない" >&2
  exit 1
fi

name="golangci-lint-$version-linux-amd64"
archive="$RUNNER_TEMP/golangci-lint.tar.gz"
bin="$RUNNER_TEMP/golangci-lint-bin"

curl --fail --silent --show-error --location --proto '=https' --retry 3 \
  --output "$archive" \
  "https://github.com/golangci/golangci-lint/releases/download/v$version/$name.tar.gz"
echo "$sha256  $archive" | sha256sum --check --strict

mkdir -p "$bin"
tar -xzf "$archive" -C "$bin" --strip-components=1 "$name/golangci-lint"
"$bin/golangci-lint" version
echo "$bin" >> "$GITHUB_PATH"
