#!/usr/bin/env bash
# docs/api/ の OpenAPI の定義の形式を、openapi-spec-validator で確かめる。
# キーの重複は、scripts/api-check-keys.py で確かめる。
# パスとメソッドがサーバーの登録と一致するかは、
# scripts/api-check-routes.py で確かめる。
# サーバーは起動しない。
# 使い捨ての Python のコンテナに、ハッシュで固定した依存を毎回入れる。
# そのため、ネットワークが要る。
# 固定したものの変え方は .claude/rules/deps/update.md にある。
# just/api.just の api-check から呼ぶ。.github/workflows/ci-lint.yaml が使う。
# 使い方: scripts/api-check.sh
set -euo pipefail

if [ "$#" -ne 0 ]; then
  echo "使い方: scripts/api-check.sh" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

# DOC: https://hub.docker.com/_/python
readonly image="python:3.14.11-slim-trixie@sha256:6d1ef73b35eb9aa9e2e268517bc82e2e8ec7a74dbac397b46c70b020331084d0"

# 「./」を付け、「-」で始まる名前がオプションとして読まれないようにする。
# 定義がないときは「*.openapi.yaml」がそのまま渡る。
# そのときは、ファイルがないという失敗になる
files=()
for path in docs/api/*.openapi.yaml; do
  files+=("./${path##*/}")
done

# コンテナには、定義の場所と、検査に使うファイルだけを見せる。
# --only-binary: 配布元のビルドのコードを動かさない。
# --schema 3.1: 省くと、定義に書いたバージョンの検査になる。
# そのため、3.1 でない定義も通る。
# openapi-spec-validator は、失敗したファイルで止まる。
# そのため、1 つずつ渡し、最後まで確かめてから失敗で終わる
# DOC: https://pip.pypa.io/en/stable/topics/secure-installs/
# DOC: https://openapi-spec-validator.readthedocs.io/en/latest/cli.html
# shellcheck disable=SC2016 # $ で始まるものは、コンテナの中のシェルが展開する
docker run --rm \
  --mount "type=bind,source=$PWD/docs/api,target=/api,readonly" \
  --mount "type=bind,source=$PWD/scripts/api-check-requirements.txt,target=/check/requirements.txt,readonly" \
  --mount "type=bind,source=$PWD/scripts/api-check-keys.py,target=/check/keys.py,readonly" \
  --mount "type=bind,source=$PWD/scripts/api-check-routes.py,target=/check/routes.py,readonly" \
  --mount "type=bind,source=$PWD/libs/app/src/main.cpp,target=/check/main.cpp,readonly" \
  --workdir /api \
  "$image" \
  sh -c '
    pip install --quiet --no-cache-dir --disable-pip-version-check --root-user-action=ignore \
      --require-hashes --only-binary :all: --requirement /check/requirements.txt || exit 1
    status=0
    python /check/keys.py "$@" || status=1
    for file in "$@"; do
      openapi-spec-validator --schema 3.1 --validation-errors all "$file" || status=1
    done
    python /check/routes.py /check/main.cpp ./load.openapi.yaml ./admin.openapi.yaml || status=1
    exit "$status"
  ' sh "${files[@]}"
