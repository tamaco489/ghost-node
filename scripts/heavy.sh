#!/usr/bin/env bash
# 重いコマンドを、Mac 全体で同時に 1 本だけ動かす。
# 先の 1 本があれば、終わるまで待つ。
# lockf がない環境 (CI の Linux) では、ロックを取らずにそのまま動かす。
# justfile、local.just、verify.just のレシピから呼ぶ。
# 呼ぶレシピは、ビルド、テスト、静的解析、
# SQL の生成と投入、サーバーの起動、測定。
# 使い方: scripts/heavy.sh <コマンド> [引数 ...]
set -euo pipefail

if [ "$#" -lt 1 ]; then
  echo "使い方: scripts/heavy.sh <コマンド> [引数 ...]" >&2
  exit 1
fi

# ロックを持つ処理の中から呼ばれたら、そのまま動かす。
# 自分を待って止まらないようにするため
if [ -n "${GHOST_HEAVY_LOCK_HELD:-}" ] || ! command -v lockf > /dev/null; then
  exec "$@"
fi

# macOS がユーザーごとに用意する、本人だけが読み書きできる場所。
# 環境変数で変わらないので、どの worktree とシェルからも同じになる。
# TMPDIR はシェルによって違い、/tmp はほかのユーザーも書ける
# DOC: https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man3/confstr.3.html
cache_dir="$(getconf DARWIN_USER_CACHE_DIR)"
lock_file="${cache_dir%/}/ghost-node-heavy.lock"

# 動いている処理の情報を、ロックのファイルから読んで表示する。
# 読めなくても、待つことには影響しない
show_holder() {
  local pid="" started="" place="" running=""
  {
    IFS= read -r pid
    IFS= read -r started
    IFS= read -r place
    IFS= read -r running
  } < "$lock_file" || true

  echo "ほかの重い処理が動いているので、終わるまで待っている (下は、待ち始めたときに動いていたもの)" >&2
  if [ -z "$running" ]; then
    echo "  動いている処理の情報は、まだ読めない" >&2
    return
  fi
  echo "  コマンド: $running" >&2
  echo "  場所: $place" >&2
  echo "  始めた時刻: $started" >&2
  if ! kill -0 "$pid" 2> /dev/null; then
    echo "  この処理は終わったが、そこから起動した処理が残っている。調べるには: lsof '$lock_file'" >&2
  fi
}

# ロックは、開いたファイルに付く。
# このあと exec するコマンドと、その子が 9 番を引き継ぎ、すべて終わると外れる。
# コマンドだけが強制終了されても、残った子が動く間は次を始めない。
# ファイルは消さない。
# 消すと、待っている処理と新しい処理が、別のファイルをロックする
exec 9>> "$lock_file"

status=0
lockf -s -t 0 9 || status=$?
if [ "$status" -eq 75 ]; then
  show_holder
  # lockf に待たせると、CPU を 1 コア使い切る。
  # 記述子を渡したときは、待つ間ずっとそうなる。
  # 自分で間を空けて試す。待っている処理が複数あるとき、始まる順番は決まらない
  while [ "$status" -eq 75 ]; do
    sleep 2
    status=0
    lockf -s -t 0 9 || status=$?
  done
  if [ "$status" -eq 0 ]; then
    echo "順番が来たので始める: $*" >&2
  fi
fi
if [ "$status" -ne 0 ]; then
  echo "ロックを取れない (lockf の終了コード: $status): $lock_file" >&2
  exit "$status"
fi

# exec しても PID は変わらないので、$$ はコマンドの PID になる
printf '%s\n' "$$" "$(date '+%Y-%m-%d %H:%M:%S')" "$PWD" "${*//$'\n'/ }" > "$lock_file"

# exec で置き換え、シグナルと終了コードを、そのままコマンドとやり取りさせる
export GHOST_HEAVY_LOCK_HELD=1
exec "$@"
