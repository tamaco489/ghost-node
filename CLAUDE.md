# ghost-node

負荷テストツール (loadgen) の標的にする、ゲームサーバーの模擬 API。C++ で作る。
振る舞いが分かっている対象にして、loadgen が正しく測れているかを確かめる物差しにする。

個人の検証用で、本番では運用しない。本物の認証、外部サービスとの連携、TLS、リアルタイム通信 (WebSocket、UDP) は作らない。

## 前提

| 項目     | 内容                                                       |
| -------- | ---------------------------------------------------------- |
| 言語     | C++20。マスターの CSV を SQL に変換するスクリプトだけは Go |
| 通信     | HTTP/1.1 の REST と JSON                                   |
| DB       | PostgreSQL 18.7 (Docker Compose で動かす)                  |
| テスト   | GoogleTest。HTTP のクライアントは libcurl                  |
| ポート   | 負荷用 18080、管理用 19090                                 |
| コマンド | `justfile` にまとめる                                      |

**この表にない技術 (ビルドの道具、JSON や DB 接続のライブラリなど) はまだ決まっていない。** 勝手に選ばず、ユーザーに確かめる。決まったらこの表を更新する。

## 規約

規約は `.claude/rules/` にあり、すべて読み込まれる。**このファイルには規約を再掲しない。** 規約を足したらこの表にも足す。

| ファイル                         | 内容                                                         |
| -------------------------------- | ------------------------------------------------------------ |
| `.claude/rules/code/comments.md` | コードのコメントの書き方 (出典の `DOC:`)                     |
| `.claude/rules/code/justfile.md` | justfile とシェルの書き方 (長い処理は `scripts/` に切り出す) |
| `.claude/rules/github/labels.md` | ラベルの一覧                                                 |

## 禁止事項

- `main` へ直接コミット・push しない
- コミットと push は、毎回ユーザーの承認を得てから行う。ファイルの修正の承認を、コミットの承認とみなさない
- `rm -rf` を使わない。ファイルの削除は `rm -f` を使う
- フックや署名を飛ばさない (`--no-verify`、`--no-gpg-sign`)
- パスワードやトークンなどの機密情報を、コード、ログ、ドキュメントに書かない。`.env` をコミットしない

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
