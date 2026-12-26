# GitHub ラベル一覧

Issue と PR に付ける GitHub のラベルと、コミットメッセージの末尾に付けるスコープはこのファイルから選択する。
**Issue と PR のタイトルにはラベルを書かない** (gh-flow の `issue.md`)。ラベルを追加・変更した場合はこのファイルを更新すること。
選び方は gh-flow の `labels.md` に従う。

**このファイルが GitHub 上のラベルの正。** 定義を変更したら `/gh-flow:sync-labels` スキルで GitHub に反映する。
反映は一方向で、GitHub 側の状態をこのファイルへ書き戻さない。

| ラベル   | 色        | 対象スコープ                                                                                                                                                                                                                                                  |
| -------- | --------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `cpp`    | `#3d6bf0` | C++ のコード (サーバー本体、ビルドの設定)、`tests/`、`db/schema/`、ビルドとテストのスクリプト (`scripts/`)                                                                                                                                                    |
| `go`     | `#bc12cc` | Go のコード (マスターの CSV から SQL を生成するツールなど)、`db/master/`                                                                                                                                                                                      |
| `ci`     | `#8ffdfe` | CI と自動化のワークフロー (`.github/workflows/` の `cd-*.yaml` 以外)、`.github/claude/`、`.github/actionlint.yaml`、`scripts/install-*.sh`、`scripts/ci-*.sh`、`scripts/api-check*`、`scripts/yaml-lint*`、`.yamllint.yaml`                                   |
| `cd`     | `#de491d` | CD ワークフロー・デプロイ (`.github/workflows/cd-*.yaml`)                                                                                                                                                                                                     |
| `claude` | `#f49c51` | Claude Code の設定 (`CLAUDE.md`、`.claude/` 配下)                                                                                                                                                                                                             |
| `repo`   | `#0e8a16` | リポジトリ全体 (`README`、`docs/` 配下、`.github/` のほかのファイル、直下の設定ファイル)、`local.just`、`verify.just`、`scripts/db-*.sh`、`scripts/heavy.sh`、`scripts/server-check.sh`、`scripts/verify-*.sh`、`scripts/verify-*.js`、`scripts/verify-*.cpp` |
