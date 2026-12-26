#!/usr/bin/env bash
# リポジトリの YAML を yamllint で検査する。
# 対象は *.yaml、*.yml、.clang-format、.clang-tidy。
# まだコミットしていないファイルも含む。
# 見るルールは .yamllint.yaml にある。書式は Prettier に任せるので見ない。
# clang-tidy は、.clang-tidy のキーの重複や構文の誤りを表示しても、
# 終了コード 0 で終わる。
# 使い捨ての Python のコンテナに、ハッシュで固定した依存を毎回入れる。
# そのため、ネットワークが要る。
# 固定したものの変え方は .claude/rules/deps/update.md にある。
# just/lint.just の yaml-lint から呼ぶ。.github/workflows/ci-lint.yaml が使う。
# 使い方: scripts/yaml-lint.sh
set -euo pipefail

if [ "$#" -ne 0 ]; then
  echo "使い方: scripts/yaml-lint.sh" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

# DOC: https://hub.docker.com/_/python
readonly image="python:3.14.11-slim-trixie@sha256:6d1ef73b35eb9aa9e2e268517bc82e2e8ec7a74dbac397b46c70b020331084d0"
readonly config=.yamllint.yaml

if [ ! -f "$config" ]; then
  echo "$config がない" >&2
  exit 1
fi

# <() で読むと、git が失敗しても 0 件に見えるので、ファイルに書いてから読む
list="$(mktemp)"
trap 'rm -f "$list"' EXIT
git ls-files --cached --others --exclude-standard -z -- \
  '*.yaml' '*.yml' '*.clang-format' '*.clang-tidy' > "$list"

# コンテナには、検査するファイルだけを見せる。
# 直下をそのまま見せると、.env も読める。
# 「./」を付け、「-」で始まる名前がオプションとして読まれないようにする
files=()
mounts=()
while IFS= read -r -d '' path; do
  files+=("./$path")
  mounts+=(--mount "type=bind,source=$PWD/$path,target=/repo/$path,readonly")
done < "$list"
if [ "${#files[@]}" -eq 0 ]; then
  echo "検査する YAML がない" >&2
  exit 1
fi

echo "yamllint で ${#files[@]} 個のファイルを検査する"
# --only-binary: 配布元のビルドのコードを動かさない。
# --strict: 警告も失敗にする。
# --config-file: 省くと、設定がないときに既定のルールで動く
# DOC: https://pip.pypa.io/en/stable/topics/secure-installs/
# DOC: https://yamllint.readthedocs.io/en/v1.38.0/quickstart.html
# shellcheck disable=SC2016 # $ で始まるものは、コンテナの中のシェルが展開する
docker run --rm \
  "${mounts[@]}" \
  --mount "type=bind,source=$PWD/$config,target=/check/config.yaml,readonly" \
  --mount "type=bind,source=$PWD/scripts/yaml-lint-requirements.txt,target=/check/requirements.txt,readonly" \
  --workdir /repo \
  "$image" \
  sh -c '
    pip install --quiet --no-cache-dir --disable-pip-version-check --root-user-action=ignore \
      --require-hashes --only-binary :all: --requirement /check/requirements.txt || exit 1
    exec yamllint --strict --config-file /check/config.yaml "$@"
  ' sh "${files[@]}"
