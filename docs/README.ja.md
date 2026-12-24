# ghost-node

[English](./README.md) | [日本語](./README.ja.md)

## このリポジトリについて

負荷テストツールの標的にするための、HTTP サーバーです。C++ で作ります。

振る舞いがあらかじめ分かっているサーバーに負荷をかけ、ツールの測った値と比べることで、負荷テストツールが正しく測れているかを確かめます。

> [!NOTE]
> 設計の段階で、サーバーの実装はまだありません。

## 目的

- **測定の物差しにする**: 速い、遅い、失敗する、競合する、の 4 つの特性を持つエンドポイントを用意し、期待どおりの値が測れるかを確かめる
- **サーバー側の仕組みを学ぶ**: ソケット、イベント駆動の入出力、HTTP/1.1、トランザクションと行ロックを、実際に作って確かめる

## 対象外

- 本番での運用
- 本物の認証と、外部サービスとの連携
- TLS
- WebSocket や UDP でのリアルタイム通信

## 使う技術

| 項目       | 内容                                                        |
| ---------- | ----------------------------------------------------------- |
| 言語       | C++20 (データを SQL に変換するツールだけは Go)              |
| ビルド     | CMake、Ninja、Clang                                         |
| ライブラリ | nlohmann/json、libpq                                        |
| 通信       | HTTP/1.1 の REST と JSON                                    |
| DB         | PostgreSQL 18                                               |
| 動かす環境 | Linux のコンテナ (macOS でも、Docker Compose で動かします)  |
| テスト     | GoogleTest、libcurl                                         |
| 検査       | clang-format、clang-tidy、golangci-lint、actionlint、zizmor |
| CI         | GitHub Actions                                              |

## 動かし方

Docker と [just](https://just.systems/) が要ります。最初に `.env.example` を `.env` にコピーし、`POSTGRES_PASSWORD` に値を書きます。

```sh
just build      # ビルド
just test-unit  # 単体テスト
just up         # PostgreSQL とサーバーを起動
just down       # 両方を止める (データは残る)
```

サーバーはまだ雛形で、起動するとすぐに終了します。ほかのコマンドは `just` で一覧を見られます。

## Claude への頼み方

GitHub の画面から、Claude に作業を頼めます。使えるのは、リポジトリの持ち主だけです。

- **コメントでの `@claude`**: Issue と PR の会話のコメントに `@claude` と書くと、質問とレビューに答えます。修正は、開いている PR のうち、ブランチがこのリポジトリにあり、名前が `<種別>/issue-<番号>/<名前>` の形のものでだけ受けます。そのブランチにコミットを積みます。
- **自動実装**: Issue を In progress にすると、実装して draft の PR を作ります。できないときは、理由を Issue にコメントして Todo に戻します。題名が `[main]` で始まる Issue は実装しません。
- **変えられる場所**: `libs/`、`tests/`、`db/`、`tools/`、`scripts/`、`docs/` だけです。
- **マージの前**: Claude はビルド、lint、テストを動かしません。自動実装の PR は、手元で確かめてからマージしてください。
