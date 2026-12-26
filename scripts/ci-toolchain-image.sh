#!/usr/bin/env bash
# 道具のイメージを書き出す (save)、または読み込む (load)。
# 置き場所は $RUNNER_TEMP/toolchain-image.tar。
# 読み込めたら、続くステップの scripts/toolchain-run.sh がそのイメージを使う。
# そのときは、ビルドしない。
# .github/workflows/ci-cpp.yaml から呼ぶ。
# 手元では使わない。
# 使い方: scripts/ci-toolchain-image.sh <load|save>
set -euo pipefail

usage="使い方: scripts/ci-toolchain-image.sh <load|save>"

if [ "$#" -ne 1 ]; then
  echo "$usage" >&2
  exit 1
fi

archive="$RUNNER_TEMP/toolchain-image.tar"
image=ghost-node-toolchain:local

# 失敗したら Dockerfile からビルドする。
# 壊れたキャッシュで、すべての PR が止まらないようにするため
load_image() {
  if ! docker load --input "$archive" || ! docker image inspect "$image" >/dev/null; then
    echo "::warning::道具のイメージを読み込めないので、Dockerfile からビルドする。壊れたキャッシュは上書きされないので、gh cache delete <キー> で消す (キーは Restore the toolchain image のログにある)。消さなくても、週が変わって main に push すればキーが新しくなる"
    return 0
  fi
  echo "GHOST_TOOLCHAIN_PREBUILT=1" >>"$GITHUB_ENV"
}

case "$1" in
  load) load_image ;;
  save) docker save --output "$archive" "$image" ;;
  *)
    echo "$usage" >&2
    exit 1
    ;;
esac
