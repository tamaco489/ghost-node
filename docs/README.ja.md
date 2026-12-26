# ghost-node

[English](./README.md) | [日本語](./README.ja.md)

## このリポジトリについて

負荷テストツールの標的にするための、HTTP サーバーです。C++ で作ります。

振る舞いがあらかじめ分かっているサーバーに負荷をかけ、ツールの測った値と比べることで、負荷テストツールが正しく測れているかを確かめます。

## 目的

- **測定の物差しにする**: 速い、遅い、失敗する、競合する、の 4 つの特性を持つエンドポイントを用意し、期待どおりの値が測れるかを確かめる
- **サーバー側の仕組みを学ぶ**: ソケット、イベント駆動の入出力、HTTP/1.1、トランザクションと行ロックを、実際に作って確かめる

## 対象外

- 本番での運用
- 本物の認証と、外部サービスとの連携
- TLS
- WebSocket や UDP でのリアルタイム通信

## 使う技術

| 項目       | 内容                                                                                           |
| ---------- | ---------------------------------------------------------------------------------------------- |
| 言語       | C++20 (データを SQL に変換するツールは Go、API の定義の検査は Python)                          |
| ビルド     | CMake、Ninja、Clang、ccache                                                                    |
| ライブラリ | nlohmann/json、libpq                                                                           |
| 通信       | HTTP/1.1 の REST と JSON                                                                       |
| DB         | PostgreSQL 18                                                                                  |
| 動かす環境 | Linux のコンテナ (macOS でも、Docker Compose で動かします)                                     |
| テスト     | GoogleTest、libcurl                                                                            |
| 検査       | clang-format、clang-tidy、clang-query、golangci-lint、shellcheck、actionlint、zizmor、yamllint |
| 負荷の測定 | oha、k6                                                                                        |
| API の定義 | OpenAPI、openapi-spec-validator、Schemathesis、Swagger UI                                      |
| CI         | GitHub Actions                                                                                 |

## 使い方

Docker と [just](https://just.systems/)、[.tool-versions](../.tool-versions) に書いたバージョンの Go が要ります。Go は、PostgreSQL に入れる SQL を生成するために、サーバーを動かす前にデータを入れるとき、シナリオテスト (`just test-scenario`)、API の定義との照合 (`just test-api`)、[一部の確かめるレシピ](./usage/running.ja.md#確かめるレシピの一覧) で使います。最初に `.env.example` を `.env` にコピーし、`POSTGRES_PASSWORD` に値を書きます。

```sh
just build        # ビルド
just test-unit    # 単体テスト
just db-up        # PostgreSQL を起動する
just db-load all  # データを入れる (最初に 1 回)
just up           # PostgreSQL とサーバーを起動し、接続できるまで待つ
just down         # 両方を止める (データは残る)
```

サーバーは、負荷用の `127.0.0.1:18080` と管理用の `127.0.0.1:19090` で待ち受けます。ログは `just server-logs` で見られます。ほかのコマンドは `just` で一覧を見られます。

macOS では、ビルド、テスト、データの投入などの重いコマンドは、同時に 1 本だけ動きます。別の作業用のコピーも含めて、すでに動いているものがあれば、その内容を表示し、終わるまで待ってから始めます。ビルドの道具を動かすコンテナの CPU は 4 コアまでに抑え (サーバーのイメージのビルドと、テスト用のサーバーと DB は除く)、コンパイルの結果は `~/Library/Caches/ghost-node/ccache` に置いて、作業用のコピーどうしで使い回します。

## ドキュメント

| 文書                                            | 内容                                                               |
| ----------------------------------------------- | ------------------------------------------------------------------ |
| [サーバーの実行](./usage/running.ja.md)         | 起動の詳細、環境変数、データの入れ方、測って確かめるレシピの使い方 |
| [負荷用の API](./api/load.ja.md)                | 負荷用の API の振る舞い、共通のエラー、`curl` の例                 |
| [負荷用の API の定義](./api/load.openapi.yaml)  | 負荷用の API のパス、項目、ステータスコード (OpenAPI)              |
| [管理用の API](./api/admin.ja.md)               | 管理用の API と設定の振る舞い、設定の既定値、`curl` の例           |
| [管理用の API の定義](./api/admin.openapi.yaml) | 管理用の API のパス、項目、ステータスコード (OpenAPI)              |

## Claude への頼み方

GitHub の画面から、Claude に作業を頼めます。使えるのは、リポジトリの持ち主だけです。

- **コメントでの `@claude`**: Issue と PR の会話のコメントに `@claude` と書くと、質問とレビューに答えます。修正は、開いている PR のうち、ブランチがこのリポジトリにあり、名前が `<種別>/issue-<番号>/<名前>` の形のものでだけ受けます。そのブランチにコミットを積みます。
- **自動実装**: Issue を In progress にすると、実装して draft の PR を作ります。できないときは、理由を Issue にコメントして Todo に戻します。題名が `[main]` で始まる Issue は実装しません。
- **変えられる場所**: `libs/`、`tests/`、`db/`、`tools/`、`scripts/`、`docs/` だけです。
- **マージの前**: Claude はビルド、lint、テストを動かしません。自動実装の PR は、手元で確かめてからマージしてください。
