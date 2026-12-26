# ghost-node

負荷テストツールの標的にする HTTP サーバー。C++ で作る。
振る舞いが分かっている対象にして、負荷テストツールが正しく測れているかを確かめる物差しにする。

個人の検証用で、本番では運用しない。本物の認証、外部サービスとの連携、TLS、リアルタイム通信 (WebSocket、UDP) は作らない。

## 前提

| 項目         | 内容                                                                                                                                                                              |
| ------------ | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 言語         | C++20。DB に入れる SQL を生成するツール (`tools/sqlgen/`) は Go、API の定義を検査するスクリプトは Python 3.14 系                                                                  |
| ビルド       | CMake + Ninja。コンパイラーは Clang。コンパイルの結果は ccache で再利用する                                                                                                       |
| ライブラリ   | JSON は nlohmann/json、DB の接続は libpq                                                                                                                                          |
| 依存の入れ方 | libpq と libcurl は OS のパッケージ、残りは CMake の FetchContent                                                                                                                 |
| 通信         | HTTP/1.1 の REST と JSON                                                                                                                                                          |
| DB           | PostgreSQL 18.7                                                                                                                                                                   |
| 動かす環境   | Linux のコンテナ。Mac でも Docker Compose で動かし、直接は動かさない                                                                                                              |
| テスト       | GoogleTest。HTTP のクライアントは libcurl                                                                                                                                         |
| 検査         | C++ は clang-format と clang-tidy (範囲 for の寿命も、`CustomChecks` で検査する)、Go は golangci-lint、シェルは shellcheck、ワークフローは actionlint と zizmor、YAML は yamllint |
| 負荷の測定   | 負荷の測定の道具は oha 1.17.0 と k6 2.4.0。どちらもコンテナで動かす                                                                                                               |
| API の定義   | OpenAPI 3.1.2 を手で書く。形式の検査 (PR) は openapi-spec-validator 0.9.0、サーバーとの照合 (`main`) は Schemathesis 4.36.5、表示は Swagger UI 5.36.0 (コンテナ)                  |
| CI           | `ubuntu-26.04` の上で、手元と同じ Dockerfile のイメージを使う。Go は `setup-go` で入れる。ccache とイメージは `actions/cache` に残す。action は lockfile で固定する               |
| ポート       | 負荷用 18080、管理用 19090、Swagger UI 18081 (`127.0.0.1` だけで開く)                                                                                                             |
| コマンド     | `justfile` にまとめる                                                                                                                                                             |

**この表にない技術は、まだ決まっていない。** 勝手に選ばず、ユーザーに確かめる。決まったらこの表を更新する。

## 規約とドキュメントの場所

規約は `.claude/rules/` にある。**このファイルには規約を再掲しない。** 規約を足したらこの表にも足す。

- 「常に」の規約は、毎回読み込まれる
- それ以外は `paths` に合うファイルを Read で開いたときに読み込まれる。新しいファイルを作る前や、シェルで編集する前は、対象の規約を Read で開く

| ファイル                                        | 内容                                                        | 読み込まれるとき                                                                                                                                                 |
| ----------------------------------------------- | ----------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `.claude/rules/common/working.md`               | 作業の範囲、承認、検証、報告                                | 常に                                                                                                                                                             |
| `.claude/rules/common/subagents.md`             | エージェントの使い分けと、レビューの流れ                    | 常に                                                                                                                                                             |
| `.claude/rules/common/writing.md`               | 日本語の書き方とファイルの書式                              | 常に                                                                                                                                                             |
| `.claude/rules/code/comments.md`                | コードのコメントの書き方 (出典の `DOC:`)                    | 常に                                                                                                                                                             |
| `.claude/rules/code/justfile.md`                | justfile とシェルの書き方                                   | 常に                                                                                                                                                             |
| `.claude/rules/github/labels.md`                | ラベルの一覧                                                | 常に                                                                                                                                                             |
| `.claude/rules/cpp/common.md`                   | C++ の寿命、資源、並行処理、時刻と乱数、エラー              | `libs/`、`tests/`、CMake の設定、`.clang-tidy`、`.clang-format`                                                                                                  |
| `.claude/rules/cpp/network.md`                  | ソケット、イベントループ、HTTP                              | `libs/`                                                                                                                                                          |
| `.claude/rules/cpp/postgresql.md`               | サーバーからの SQL、トランザクション、接続、時刻の渡し方    | `libs/`、`db/schema/`                                                                                                                                            |
| `.claude/rules/cpp/test.md`                     | GoogleTest、libcurl、サニタイザー、API の定義との照合       | `tests/`、`libs/` の `*.test.cpp`、`libs/test_support/`、`scripts/test-*.sh`、`cmake/GhostUnitTest.cmake`                                                        |
| `.claude/rules/go/sqlgen.md`                    | SQL を生成するツール                                        | `tools/sqlgen/`、`db/master/`、`.golangci.yaml`                                                                                                                  |
| `.claude/rules/db/schema.md`                    | テーブル、制約、索引の定義                                  | `db/schema/`                                                                                                                                                     |
| `.claude/rules/db/load.md`                      | psql での作り直しとデータの投入                             | `db/`、`scripts/db-*.sh`                                                                                                                                         |
| `.claude/rules/container/docker.md`             | Dockerfile、`.dockerignore`、Compose、PostgreSQL のコンテナ | `Dockerfile`、`.dockerignore`、`compose.yaml` (`tests/` と `docs/api/` のものも)                                                                                 |
| `.claude/rules/github-actions/common.md`        | 権限、action の固定、外から来る値                           | `.github/workflows/`、`.github/actions/`、`.github/actionlint.yaml`                                                                                              |
| `.claude/rules/github-actions/ci.md`            | CI の環境、テスト、キャッシュ                               | `ci-*.yaml`、`scripts/ci-*.sh`                                                                                                                                   |
| `.claude/rules/github-actions/cd.md`            | 配るときの権限と順番                                        | `cd-*.yaml`                                                                                                                                                      |
| `.claude/rules/github-actions/claude-action.md` | Claude を動かす workflow の起動、許可、トークン             | `claude-*.yaml`、`.github/claude/`                                                                                                                               |
| `.claude/rules/deps/update.md`                  | 依存のバージョンの上げ方と、そろえる場所                    | `go.mod`、`go.sum`、`.tool-versions`、`Dockerfile`、`compose.yaml`、`cmake/`、`actions.lock`、`scripts/install-*.sh`、`scripts/api-check*`、`scripts/yaml-lint*` |
| `.claude/rules/claude/general.md`               | `CLAUDE.md`、権限、フック                                   | `CLAUDE.md`、`.mcp.json`、`.claude/settings*.json`、`.claude/gh-flow.json`、`.claude/hooks/`                                                                     |
| `.claude/rules/claude/rules.md`                 | 規約の書き方                                                | `.claude/rules/`                                                                                                                                                 |
| `.claude/rules/claude/agents.md`                | エージェントの書き方とレビューの流れ                        | `.claude/agents/`、`.claude/hooks/reviewer*`                                                                                                                     |
| `.claude/rules/claude/skills.md`                | スキルの書き方                                              | `.claude/skills/`                                                                                                                                                |
| `.claude/rules/claude/retrospective.md`         | スキルの振り返り                                            | `.claude/skills/`                                                                                                                                                |
| `.claude/rules/docs/writing.md`                 | README と `docs/` の書き方                                  | `docs/`、README                                                                                                                                                  |

`docs/` は規約ではなく現状の説明を持つ。**構成や前提を変えたら一緒に更新する。** 英語 (`.md`) と日本語 (`.ja.md`) の両方をそろえる。API の定義 (`.openapi.yaml`) は日本語の 1 つだけで、英語版は作らない。

| ドキュメント                                               | 内容                                                                                               | 更新する条件                                                                                                                                                                   |
| ---------------------------------------------------------- | -------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| [docs/README.ja.md](docs/README.ja.md)                     | リポジトリの説明、目的、対象外、使う技術                                                           | 前提の表を変えたとき、文書を追加・移動したとき                                                                                                                                 |
| [docs/usage/running.ja.md](docs/usage/running.ja.md)       | サーバーの起動の詳細、データの入れ方、確かめるレシピの一覧、遅延と接続の動きとメトリクスの確かめ方 | 起動の手順、環境変数、投入、接続の上限と期限、確かめ方のスクリプトを変えたとき                                                                                                 |
| [docs/api/load.ja.md](docs/api/load.ja.md)                 | 負荷用の API の振る舞い、共通のエラー、呼び出しの例                                                | 負荷用の API を足すか変えたとき、接続の上限と期限、ロックを待つ上限を変えたとき、文書にある確かめ方のスクリプトと Swagger UI の起動の手順を変えたとき                          |
| [docs/api/admin.ja.md](docs/api/admin.ja.md)               | 管理用の API と設定の振る舞い、設定の既定値、呼び出しの例                                          | 管理用の API と設定を変えたとき、負荷用の API の遅延の既定値と、遅延や障害の掛かり方を変えたとき、文書にある確かめ方のスクリプトを変えたとき                                   |
| [docs/api/load.openapi.yaml](docs/api/load.openapi.yaml)   | 負荷用の API の定義 (OpenAPI)                                                                      | 負荷用のパス、項目、範囲、ステータスコード、エラーの `code` を変えたとき、定義の説明に書いた振る舞いを変えたとき                                                               |
| [docs/api/admin.openapi.yaml](docs/api/admin.openapi.yaml) | 管理用の API の定義 (OpenAPI)                                                                      | 管理用のパス、項目、範囲、ステータスコード、エラーの `code` を変えたとき、負荷用の API を足すか消したとき (遅延の対象の一覧があるため)、定義の説明に書いた振る舞いを変えたとき |

README とこのファイルでは、負荷テストの標的にする HTTP サーバーとだけ説明し、題材には触れない。

## 禁止事項

- `main` へ直接コミット・push しない
- コミットと push は、毎回ユーザーの承認を得てから行う。ファイルの修正の承認を、コミットの承認とみなさない。例外は、手元の対話で実装の開始を承認された Issue だけで、`.claude/rules/common/working.md` の「PR の進め方」に従ってマージまで進めてよい
- `rm -rf` を使わない。ファイルの削除は `rm -f` を使う
- フックや署名を飛ばさない (`--no-verify`、`--no-gpg-sign`)
- パスワードやトークンなどの機密情報を、コード、ログ、ドキュメントに書かない。`.env` をコミットしない
- リポジトリは公開されている。自分の IP やメールアドレスなどの個人の情報を、コード、Issue、PR に書かない

## GitHub の運用 (gh-flow)

コミット・Issue・PR は gh-flow プラグインの規約に従う。規約は gh-flow のスキルが実行時に読み込む。

| 作業                      | スキル                           |
| ------------------------- | -------------------------------- |
| コミットから PR まで      | `/gh-flow:smart-commit`          |
| メイン Issue とサブ Issue | `/gh-flow:create-release-issues` |
| リリース PR               | `/gh-flow:create-release-pr`     |
| ラベルの GitHub への反映  | `/gh-flow:sync-labels`           |

- 規約に合わない操作は gh-flow の hooks が拒否する
- ラベルの一覧は `.claude/rules/github/labels.md` に置く
- リリースブランチを使うかは `.claude/gh-flow.json` の `release_branch` で決める。`false` ならリリース PR は使わない
- PR のブランチに push したら、毎回バックグラウンドのエージェントに CI を監視させる。サブエージェントが作業用のコピー (`.claude/worktrees/`) で PR を作ったら、報告を受けたあとに片付ける (gh-flow の `rules/after-push.md`)
- 直下に新しい領域 (ディレクトリ、CI、CD) を追加したら `/gh-flow:setup` を実行する
