---
paths:
  - "tools/sqlgen/go.{mod,sum}"
  - "**/.tool-versions"
  - "**/Dockerfile*"
  - "**/compose*.{yml,yaml}"
  - "cmake/**/*"
  - ".github/workflows/actions.lock"
  - "scripts/install-*.sh"
---

# 依存の更新の規約

## 対象

- Go、コンテナのイメージ、C++ のライブラリ、GitHub Actions の action、検査の道具のバージョンを上げること
- イメージの固定は `.claude/rules/container/docker.md`、action の固定は `.claude/rules/github-actions/common.md`、Go のバージョンは `.claude/rules/go/sqlgen.md` も読む

更新を自動で知らせる道具は決まっていない。ここには、どの道具でも成り立つ決まりだけを書く。

## 特性

- 同じバージョンが、複数の場所に書かれている。一部だけを上げても、CI は通ることがある
- コンテナのイメージと、vcpkg、Conan、CMake で入れる C++ のライブラリには、GitHub の脆弱性の通知が届かない。通知がないことを、安全の根拠にしない

## 守ること

### 上げる前

- 今のバージョンと新しいバージョンの間の、すべてのリリースノートを読む。飛ばしたバージョンの破壊的変更も対象にする
- 使っている機能、設定、既定値に変更が当たるかを、`git grep` で使っている場所を挙げて確かめる
- 公開から 3 日たっていないバージョンを使わない。乗っ取られたバージョンが、取り下げられるまで待つため。脆弱性への対応は除く
- 脆弱性への対応では、直っている一番低いバージョンを確かめる。関係のない更新を混ぜない

### そろえる場所

最初に `git grep -nF '<前のバージョン>'` で、全体を探す。

| 上げるもの                                      | そろえる場所                                                                                                                                                          |
| ----------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Go                                              | `tools/sqlgen/go.mod`、`.tool-versions`                                                                                                                               |
| PostgreSQL                                      | `compose.yaml` のタグとダイジェスト、`CLAUDE.md` の前提の表、規約の検証と URL。メジャーを上げるときは、`docs/README.md` と `docs/README.ja.md`、コードの出典の URL も |
| コンパイラー、clang-format、clang-tidy          | `Dockerfile`、`.clang-tidy` の出典の URL                                                                                                                              |
| 土台のイメージ                                  | `Dockerfile` の先頭の `FROM` のタグとダイジェスト                                                                                                                     |
| GoogleTest                                      | `cmake/GhostUnitTest.cmake` の URL とハッシュ、出典の URL                                                                                                             |
| nlohmann/json                                   | `cmake/GhostJson.cmake` の URL とハッシュ、出典の URL                                                                                                                 |
| action                                          | workflow の `uses:` と出典の URL、`.github/workflows/actions.lock`                                                                                                    |
| CI の `just`                                    | `scripts/install-just.sh` のバージョン、ハッシュ、出典の URL                                                                                                          |
| golangci-lint                                   | `.tool-versions` のバージョン、`scripts/install-golangci-lint.sh` のハッシュ                                                                                          |
| shellcheck、actionlint、zizmor、gh actions-lock | `scripts/install-lint-tools.sh` のバージョン、ハッシュ、出典の URL。actionlint は `.github/actionlint.yaml` と `.github/workflows/claude-implement.yaml` のコメントも |
| gh-flow                                         | `.github/workflows/claude-implement.yaml` の `PLUGINS_SHA`                                                                                                            |
| oha、k6                                         | 使っている `scripts/verify-*.sh` のタグとダイジェスト、出典の URL。複数の台本で使うときは、すべて同じバージョンとダイジェストにする。`CLAUDE.md` の前提の表も         |
| OpenAPI、Swagger UI、Python                     | `CLAUDE.md` の前提の表                                                                                                                                                |
| openapi-spec-validator、Schemathesis            | `CLAUDE.md` の前提の表                                                                                                                                                |
| CI のランナー                                   | すべての workflow の `runs-on`、`.github/actionlint.yaml`、`CLAUDE.md` の前提の表、GitHub Actions の規約                                                              |

### 上げ方

- `go.sum` と `actions.lock` を手で編集しない。それぞれの道具で作り直す
- 1 つの PR では、1 つの目的の更新だけを扱う。更新に伴うコードの修正は、同じ PR に入れる
- 手元の shellcheck、actionlint、zizmor は、`scripts/install-lint-tools.sh` と同じバージョンにする。違うと、手元で通っても CI で指摘が出ることがある
- PostgreSQL のメジャーを上げると、前のボリュームでは起動しない。ボリュームを消す前に、ユーザーに確かめる
- 上げられないと分かったら、バージョンを書いた行のコメントに、理由と、上げられるようになる条件を書く

## 検証

| 確認すること | コマンド                          | ファイルの変更 |
| ------------ | --------------------------------- | -------------- |
| 書き残し     | `git grep -nF '<前のバージョン>'` | なし           |
| 差分の範囲   | `git diff --stat origin/main`     | なし           |

- 変えたものに関係する領域の規約の「検証」も、すべて実行する
- 差分の lock のファイルに、頼まれていない更新がないかを見る

## 公式ドキュメント

- 上げるもののリリースノートと、移行の手順。必ず読む
- [Go のリリースの履歴](https://go.dev/doc/devel/release) と [脆弱性の一覧](https://pkg.go.dev/vuln/): Go を上げるとき
- [PostgreSQL のバージョンの決まり](https://www.postgresql.org/support/versioning/) と [リリースノート](https://www.postgresql.org/docs/18/release.html): PostgreSQL を上げるとき
- [GoogleTest のリリース](https://github.com/google/googletest/releases) と [curl の脆弱性の一覧](https://curl.se/docs/security.html): テストのライブラリを上げるとき
- [nlohmann/json のリリース](https://github.com/nlohmann/json/releases): JSON のライブラリを上げるとき
- [GitHub Advisory Database](https://github.com/advisories): 脆弱性に対応するとき
