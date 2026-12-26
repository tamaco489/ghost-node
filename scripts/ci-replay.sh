#!/usr/bin/env bash
# マージ済みの PR に、今の選び方を当てはめる。
# 今の選び方は、scripts/ci-changes.sh と scripts/ci-tidy.sh が持つ。
# 動くジョブとテストを表示する。
# clang-tidy と clang-query が検査する .cpp の数も表示する。
# 選び方を変えたときに、手元で使う。
# リポジトリの外の使い捨てのコピーで動かし、ビルドはしない。
# 使い方: scripts/ci-replay.sh <マージコミット> ...
set -euo pipefail

if [ "$#" -lt 1 ]; then
  echo "使い方: scripts/ci-replay.sh <マージコミット> ..." >&2
  exit 1
fi

cd "$(dirname "$0")/.."

# 消さずに残す。OS の一時ファイルの片付けに任せる
work="$(mktemp -d)"
git clone --quiet --shared --no-checkout . "$work/repo"
mkdir "$work/scripts"
cp scripts/ci-{changes,tidy,lib}.sh "$work/scripts/"
printf '#!/usr/bin/env bash\nshift\necho "tidy: $#"\n' > "$work/scripts/toolchain-run.sh"
chmod +x "$work/scripts/toolchain-run.sh"

cd "$work/repo"
export GITHUB_EVENT_NAME=pull_request
for commit in "$@"; do
  git checkout --quiet --force --detach "$commit"
  # HEAD とその親の差分は変わらないので、スクリプトだけを今のものに入れ替える
  cp "$work"/scripts/*.sh scripts/
  export GITHUB_OUTPUT="$work/output" GITHUB_STEP_SUMMARY="$work/summary"
  : > "$GITHUB_OUTPUT"
  : > "$GITHUB_STEP_SUMMARY"
  scripts/ci-changes.sh > /dev/null
  tidy="$(scripts/ci-tidy.sh)"
  tidied="$(sed -n 's/^tidy: //p' <<< "$tidy")"
  if [ "$tidied" = 0 ]; then
    tidied="すべて ($(git ls-files -- 'libs/*.cpp' 'tests/*.cpp' | wc -l | tr -d ' '))"
  fi
  echo "== $(git show --no-patch --format='%h %s' HEAD)"
  # 動かないものは省く。「_modules」が空なら、すべて
  grep --invert-match -E '=false$|_modules=$' "$GITHUB_OUTPUT" | paste -s -d ' ' - || echo "動くジョブなし"
  echo "clang-tidy の .cpp: ${tidied:-0}"
  sed -n '/原因:$/,$p' "$GITHUB_STEP_SUMMARY" | grep '^- ' || true
done
