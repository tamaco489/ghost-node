#!/usr/bin/env bash
# GitHub Actions の x64 のランナーに、次の道具を入れる。
#   - shellcheck
#   - actionlint
#   - zizmor
#   - gh actions-lock
# 続くステップで使えるようにする。
# .github/workflows/ci-lint.yaml から呼ぶ。
# 手元では使わない。
# 使い方: scripts/install-lint-tools.sh
set -euo pipefail

if [ "$#" -ne 0 ]; then
  echo "使い方: scripts/install-lint-tools.sh" >&2
  exit 1
fi

# バージョンとハッシュは一緒に変える。
# ハッシュは、リリースのファイルの横に表示される
# DOC: https://github.com/koalaman/shellcheck/releases/tag/v0.12.0
shellcheck_version=0.12.0
shellcheck_sha256=11b3672390576d2dc9d7172d52d51a90f917100b07e0f840a1a96bcc6bc9294e
# DOC: https://github.com/rhysd/actionlint/releases/tag/v1.7.12
actionlint_version=1.7.12
actionlint_sha256=8aca8db96f1b94770f1b0d72b6dddcb1ebb8123cb3712530b08cc387b349a3d8
# DOC: https://github.com/zizmorcore/zizmor/releases/tag/v1.33.1
zizmor_version=1.33.1
zizmor_sha256=3e6a301c7a820a2501915f5a9de8c0486da82bdec7965f068477538a98743d43
# DOC: https://github.com/github/gh-actions-lock/releases/tag/v0.5.1
actions_lock_version=0.5.1
actions_lock_sha256=94009f287cfcc046ff371824824c203a8a44c981ca2dac344052744897c29c3a

bin="$RUNNER_TEMP/lint-tools-bin"
mkdir -p "$bin"

# GitHub のリリースのファイル $1 を $3 に保存する。
# ハッシュが $2 と同じかを確かめる
download() {
  curl --fail --silent --show-error --location --proto '=https' --retry 3 \
    --output "$3" "https://github.com/$1"
  echo "$2  $3" | sha256sum --check --strict
}

archive="$RUNNER_TEMP/shellcheck.tar.gz"
name="shellcheck-v$shellcheck_version"
download "koalaman/shellcheck/releases/download/v$shellcheck_version/$name.linux.x86_64.tar.gz" \
  "$shellcheck_sha256" "$archive"
tar -xzf "$archive" -C "$bin" --strip-components=1 "$name/shellcheck"
"$bin/shellcheck" --version

archive="$RUNNER_TEMP/actionlint.tar.gz"
download "rhysd/actionlint/releases/download/v$actionlint_version/actionlint_${actionlint_version}_linux_amd64.tar.gz" \
  "$actionlint_sha256" "$archive"
tar -xzf "$archive" -C "$bin" actionlint
"$bin/actionlint" --version

archive="$RUNNER_TEMP/zizmor.tar.gz"
download "zizmorcore/zizmor/releases/download/v$zizmor_version/zizmor-x86_64-unknown-linux-gnu.tar.gz" \
  "$zizmor_sha256" "$archive"
tar -xzf "$archive" -C "$bin" zizmor
"$bin/zizmor" --version

# gh extension install はハッシュを確かめない。
# そのため、gh が拡張を探す場所に直接置く
# DOC: https://cli.github.com/manual/gh_extension
extension="${XDG_DATA_HOME:-$HOME/.local/share}/gh/extensions/gh-actions-lock"
mkdir -p "$extension"
download "github/gh-actions-lock/releases/download/v$actions_lock_version/linux-amd64" \
  "$actions_lock_sha256" "$extension/gh-actions-lock"
chmod +x "$extension/gh-actions-lock"
"$extension/gh-actions-lock" --version

echo "$bin" >> "$GITHUB_PATH"
