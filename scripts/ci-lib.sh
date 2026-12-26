# shellcheck shell=bash
# PR の差分と、変えたファイルの分類の、共通の関数。
# scripts/ci-changes.sh と scripts/ci-tidy.sh が読み込む。
# 読み込む前に、リポジトリの直下に移っておく。
# 使い方: source scripts/ci-lib.sh

# 変えたファイルのパスを、NUL 区切りでファイル $1 に書く。
# PR の HEAD は、base に PR を取り込んだマージコミット。先に確かめておく
write_changed_files() {
  # --no-renames: 移動元のパスも数える
  git diff --name-only --no-renames -z 'HEAD^1' HEAD > "$1"
}

# ログと概要に出せる形のパスを printable に入れる。
# パスは外から来る値なので、特別な意味に読まれる文字を ? に変える。
# 改行、Markdown、workflow のコマンドになる文字が当たる
set_printable() {
  local LC_ALL=C pattern='[^A-Za-z0-9_./-]'
  # shellcheck disable=SC2034 # 読み込んだ側が使う
  printable="${1//$pattern/?}"
}

# libs/CMakeLists.txt の差分を調べ、結果を listed_modules に入れる。
# add_subdirectory(<モジュール>) の行だけの変更なら、そのモジュールを入れる。
# 複数あれば、空白で区切る。
# ほかの行も変えていれば、空にする。
# コメントと空行の変更は数えない
set_listed_modules() {
  local diff line in_hunk=false
  local blank='^[+-][[:space:]]*(#.*)?$'
  local module='^[+-]add_subdirectory\(([a-z0-9_]+)\)$'
  listed_modules=""
  diff="$(git diff --no-color --no-ext-diff --unified=0 'HEAD^1' HEAD -- libs/CMakeLists.txt)"
  while IFS= read -r line; do
    if [[ "$line" == @@* ]]; then
      in_hunk=true
      continue
    fi
    if [ "$in_hunk" = false ] || [[ "$line" =~ $blank ]]; then
      continue
    fi
    if [[ ! "$line" =~ $module ]]; then
      listed_modules=""
      return 0
    fi
    listed_modules="${listed_modules:+$listed_modules }${BASH_REMATCH[1]}"
  done <<< "$diff"
}

# ファイル $1 が、C++ と Go のどのジョブも読まないものなら 0 を返す。
# 文書、ひな形、Claude の設定などが当たる。
# この中にも、ほかの検査が読むものはある。
#   シェルの検査: .claude/ の *.sh など
#   API の定義の検査: docs/api/ の定義
#   YAML の検査: .github/ISSUE_TEMPLATE/ の *.yml など
# それらを選ぶ関数では、先に当ててから使う。
# case の * は / にも当たる
is_document() {
  case "$1" in
    *.md | docs/* | .claude/* | .gitignore | .env.example) return 0 ;;
    .github/claude/* | .github/ISSUE_TEMPLATE/* | .github/PULL_REQUEST_TEMPLATE/*) return 0 ;;
  esac
  return 1
}

# ファイル $1 が、CI の動かし方だけを決めるものなら 0 を返す。
# PR で C++ のコードもビルドの設定も変えていなければ、
# 小さいモジュールと 1 つの .cpp で、動くことだけを確かめる。
# 入れてよいのは、次の両方に当てはまるもの。
#   コンパイルの設定、検査の中身、結果の判定を決めない
#   少しだけ動かすときも、すべてを動かすときと同じ所を通る
# scripts/build.sh は、ターゲットを省く所と --modules の所を main だけが通る。
# そこの誤りは、PR では見逃す
# 次のものは入れない。
#   scripts/toolchain-run.sh: 接続数の上限など、テストの実行環境を決める。
#     小さいモジュールは、その影響を受けない
#   scripts/test-labeled.sh: すべてを動かすときだけ通る所がある
#   scripts/test-db.sh: 小さいモジュールが使わない DB も用意する
#   scripts/tidy*.sh: 静的解析の中身を変えうる
#   ci-cpp.yaml: 時間の上限と、組の分け方は、すべてを動かさないと確かめられない
is_ci_runner() {
  case "$1" in
    justfile | .github/workflows/actions.lock) return 0 ;;
    # PR の CI が呼ぶレシピ。
    # just/* とは書かない。知らないファイルでは、すべてを動かすため
    just/cpp.just | just/test.just | just/go.just | just/api.just) return 0 ;;
    just/lint.just | just/db.just | just/server.just) return 0 ;;
    scripts/build.sh | scripts/heavy.sh) return 0 ;;
    scripts/ci-toolchain-image.sh | scripts/install-just.sh) return 0 ;;
    # 選び方は、期待の表で確かめる
    scripts/ci-tidy.sh | scripts/ci-lib.sh) return 0 ;;
  esac
  return 1
}

# ファイル $1 を、C++ の書式と静的解析が読まないと分かっていれば 0 を返す。
# ジョブが読むファイルを足したら見直す。case の * は / にも当たる
cpp_lint_ignores() {
  if is_document "$1"; then
    return 0
  fi
  case "$1" in
    .github/workflows/claude-*.yaml | .github/actionlint.yaml) return 0 ;;
    .github/workflows/ci-go.yaml | .golangci.yaml | .tool-versions) return 0 ;;
    db/* | tools/* | compose.yaml | tests/scenario/compose.yaml | tests/api/* | .dockerignore) return 0 ;;
    just/local.just | just/verify.just) return 0 ;;
    scripts/verify-*.sh | scripts/verify-*.js | scripts/verify-*.cpp) return 0 ;;
    scripts/db-*.sh | scripts/server-check.sh | scripts/ci-server-image.sh) return 0 ;;
    scripts/build.sh | scripts/test-*.sh | scripts/install-golangci-lint.sh) return 0 ;;
    scripts/ci-changes.sh | scripts/ci-changes-test.sh | scripts/ci-replay.sh) return 0 ;;
    scripts/api-check.sh | scripts/api-check-*.py | scripts/api-check-requirements.txt) return 0 ;;
    .github/workflows/ci-lint.yaml | .github/workflows/ci-same-seed.yaml) return 0 ;;
    scripts/install-lint-tools.sh) return 0 ;;
    .yamllint.yaml | scripts/yaml-lint.sh | scripts/yaml-lint-requirements.txt) return 0 ;;
  esac
  return 1
}
