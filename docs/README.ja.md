# ghost-node

[English](./README.md) | [日本語](./README.ja.md)

## このリポジトリについて

負荷テストツールの標的にするための、HTTP サーバーです。C++ で作ります。

振る舞いがあらかじめ分かっているサーバーに負荷をかけ、ツールの測った値と比べることで、負荷テストツールが正しく測れているかを確かめます。

> [!NOTE]
> 開発の途中です。今あるエンドポイントは、「使い方」の表にあるものだけです。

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

## 使い方

Docker と [just](https://just.systems/)、[.tool-versions](../.tool-versions) に書いたバージョンの Go が要ります。Go は、サーバーを動かす前にデータを入れるときと、シナリオテスト (`just test-scenario`) で使います。最初に `.env.example` を `.env` にコピーし、`POSTGRES_PASSWORD` に値を書きます。

```sh
just build        # ビルド
just test-unit    # 単体テスト
just db-up        # PostgreSQL を起動する
just db-load all  # データを入れる (最初に 1 回)
just up           # PostgreSQL とサーバーを起動し、接続できるまで待つ
just down         # 両方を止める (データは残る)
```

サーバーは、負荷用の `127.0.0.1:18080` と管理用の `127.0.0.1:19090` で待ち受けます。ログは `just server-logs` で見られます。ほかのコマンドは `just` で一覧を見られます。

サーバーは、起動のときにマスターを PostgreSQL から読み、接続を 33 本 (ワーカーのスレッドごとに 1 本) 開いてから、受け付けを始めます。データが入っていないか、接続を 1 本でも開けなければ、理由をログに出して終わります。そのため、最初に `just db-load all` でデータを入れておく必要があります。マスターは起動のときにだけ読むので、データを入れ直したら、サーバーを起動し直します。接続先は次の環境変数で受け取り、足りないものがあれば、その名前を出して終わります。`just` で動かすときは、[compose.yaml](../compose.yaml) が渡します。

| 環境変数            | 内容               |
| ------------------- | ------------------ |
| `GHOST_DB_HOST`     | ホスト             |
| `GHOST_DB_PORT`     | ポート             |
| `GHOST_DB_USER`     | ユーザー           |
| `GHOST_DB_PASSWORD` | パスワード         |
| `GHOST_DB_NAME`     | データベースの名前 |

起動したあとに PostgreSQL が止まっても、サーバーは動き続けます。切れた接続を使ったリクエストには 500 を返し、同じ接続を次に使う前につなぎ直します。

| エンドポイント                                          | ポート | 内容                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                         |
| ------------------------------------------------------- | ------ | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `GET /v1/health`                                        | 負荷用 | `{"status":"ok"}` を返します                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                 |
| `GET /v1/master/version`                                | 負荷用 | マスターのバージョン (12 文字) を `version`、投入した時刻を `updated_at` で返します。認証は要らず、起動のときに読んだものを返し、PostgreSQL は使いません                                                                                                                                                                                                                                                                                                                                                                                                                                                                                     |
| `GET /v1/master/items`                                  | 負荷用 | アイテムを全件、ID の昇順で `data` に入れて返します。1 件の形は下のアイテムを 1 件返す API と同じで、ページングはしません。`ETag` はマスターのバージョンを引用符で囲んだ値です。`If-None-Match` が一致すれば (複数の値のどれか 1 つ、または `*`)、同じ `ETag` を付けた本文のない 304 を返します。起動のときに読んだものを返し、PostgreSQL は使いません                                                                                                                                                                                                                                                                                       |
| `GET /v1/master/items/{item_id}`                        | 負荷用 | アイテムのマスターを 1 件、JSON で返します。起動のときに読んだものを返し、PostgreSQL は使いません。`item_id` が 1 以上の整数でなければ 400、アイテムがなければ 404 を返します                                                                                                                                                                                                                                                                                                                                                                                                                                                                |
| `GET /v1/master/quests`                                 | 負荷用 | クエストを全件、ID の昇順で `data` に入れて返します。1 件は `id`、`name`、`stamina_cost`、`drops` (`item_id`、0〜1 の `probability`、`min_quantity`、`max_quantity`) を持ちます。`ETag` は付けません。起動のときに読んだものを返し、PostgreSQL は使いません                                                                                                                                                                                                                                                                                                                                                                                  |
| `GET /v1/notices`                                       | 負荷用 | 公開中のお知らせを、公開時刻の新しい順 (同じなら ID の降順) で `data` に入れて返します。1 件は `id`、`title`、`body`、`published_at` を持ちます。公開時刻がサーバーの現在時刻以前なら公開中です。`ETag` は応答の本文の SHA-256 の先頭 12 桁を引用符で囲んだ値で、`If-None-Match` が一致すれば、同じ `ETag` を付けた本文のない 304 を返します。認証は要らず、ページングはしません。起動のときに読んだものを返し、PostgreSQL は使いません                                                                                                                                                                                                      |
| `GET /v1/events`                                        | 負荷用 | 開催中のイベントを、開始時刻の昇順 (同じなら ID の昇順) で `data` に入れて返します。1 件は `id`、`name`、`type` (`ranking`、`raid`、`limited_sale`)、`starts_at`、`ends_at` を持ちます。サーバーの現在時刻が `starts_at` 以後で `ends_at` より前なら開催中で、なければ `data` は空です。`ETag` は付けません。認証は要らず、ページングはしません。起動のときに読んだものを返し、PostgreSQL は使いません                                                                                                                                                                                                                                       |
| `GET /v1/users/me`                                      | 負荷用 | トークンのユーザーのプロフィール (`id`、`name`、`level`、`created_at`) を JSON で返します。トークンは `Authorization: Bearer user-{user_id}` の形で送ります。ヘッダーがない、形式が違う、ユーザーがいないときは 401 (`unauthorized`)、期限が切れているときは 401 (`token_expired`) を返します                                                                                                                                                                                                                                                                                                                                                |
| `GET /v1/users/me/wallet`                               | 負荷用 | トークンのユーザーの通貨 (`paid_gems`、`free_gems`、`coins`) を返します。トークンの送り方と 401 は `GET /v1/users/me` と同じです                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             |
| `GET /v1/users/me/stamina`                              | 負荷用 | トークンのユーザーのスタミナを返します。`current` は、サーバーの現在時刻までの回復を計算した値です。`recover_interval_seconds` (300 秒) ごとに 1 回復し、時間では `max` (100) を超えません。`next_recover_at` は次に 1 回復する時刻で、`current` が 100 以上なら `null` です。トークンの送り方と 401 は `GET /v1/users/me` と同じです                                                                                                                                                                                                                                                                                                        |
| `GET /v1/users/me/histories`                            | 負荷用 | トークンのユーザーの履歴 (`id`、`type`、`summary`、`created_at`) を、新しい順に `data` で返します。`pagination` も付きます。クエリは `type` (`gacha`、`paid_currency_purchase`、`limited_item_purchase`、`synthesis`。省くとすべて)、`page` (1 以上。既定 1)、`page_size` (1〜100。既定 20) です。後ろのページほど遅くなります                                                                                                                                                                                                                                                                                                               |
| `GET /v1/users/me/inventory`                            | 負荷用 | トークンのユーザーの所持品 (`item_uid`、`item_id`、`quantity`、`acquired_at`) を、`item_id`、`item_uid` の昇順に `data` で返します。`pagination` も付きます。クエリは `category` (`weapon`、`armor`、`material`、`consumable`。省くとすべて)、`page` (1 以上。既定 1)、`page_size` (1〜100。既定 20) です                                                                                                                                                                                                                                                                                                                                    |
| `DELETE /v1/users/me/inventory/{item_uid}`              | 負荷用 | トークンのユーザーの所持品 1 つを、`quantity` ごと消します。204 を返します                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                   |
| `POST /v1/items/{item_uid}/use`                         | 負荷用 | トークンのユーザーの所持品を、本文の `quantity` (1〜99) の数だけ使い、スタミナを回復します。`item_uid`、`remaining_quantity`、`stamina` を返します。残りが 0 になった所持品は消えます                                                                                                                                                                                                                                                                                                                                                                                                                                                        |
| `GET /v1/users/me/presents`                             | 負荷用 | トークンのユーザーの、まだ受け取っていないプレゼント (`id`、`reward`、`message`、`created_at`、`expires_at`) を、新しい順 (同じ時刻なら ID の降順) に `data` で返します。`pagination` も付きます。期限が切れたものは返しません。クエリは `page` (1 以上。既定 1) と `page_size` (1〜100。既定 20) です                                                                                                                                                                                                                                                                                                                                       |
| `POST /v1/presents/receive-all`                         | 負荷用 | トークンのユーザーのプレゼントを、古い順に最大 100 件受け取り、所持品と通貨に加えます。`received_count`、`remaining_count`、`rewards` を返します                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             |
| `POST /v1/auth/token/refresh`                           | 負荷用 | アクセストークンの期限を、サーバーの現在時刻の 24 時間後にし、`access_token` と `expires_at` を返します。本文の誤りは 400、形式が違うかユーザーがいないときは 401 (`unauthorized`)、期限切れは 401 (`refresh_token_expired`) です                                                                                                                                                                                                                                                                                                                                                                                                            |
| `GET /v1/limited-items/{limited_item_id}`               | 負荷用 | 限定アイテムの価格 (`price_paid_gems`)、在庫 (`stock_total`)、予約数 (`reserved_count`。購入済みを含む)、販売数 (`sold_count`)、残り (`remaining`。在庫 − 予約数)、販売期間 (`sale_starts_at`、`sale_ends_at`) を、`id`、`item_id`、トークンのユーザーの状態 `my_status` (`none`、`reserved`、`purchased`) と一緒に返します。販売期間の外でも返します。認証は `GET /v1/users/me` と同じです。`limited_item_id` が 1 以上の整数でなければ 400、限定アイテムがなければ 404 (`limited_item_not_found`) を返します                                                                                                                               |
| `POST /v1/limited-items/{limited_item_id}/reservations` | 負荷用 | 限定アイテムを、トークンのユーザーに 1 つ予約し、201 で `reservation_id`、`limited_item_id`、`reserved_at` を返します。予約は 1 人 1 つまでで、取り消せません。認証は `GET /v1/users/me` と同じです。`limited_item_id` が 1 以上の整数でなければ 400、限定アイテムがなければ 404 (`limited_item_not_found`) を返します。販売期間の外 (`not_on_sale`)、予約済み (`already_reserved`)、在庫切れ (`out_of_stock`) は、この順に確かめて 409 を返します                                                                                                                                                                                           |
| `POST /v1/limited-items/{limited_item_id}/purchases`    | 負荷用 | トークンのユーザーが予約した限定アイテムを、有償のジェム (`paid_gems`) で買い、200 で `limited_item_id`、加えた所持品 `item` (`item_uid`、`item_id`、`quantity`、`acquired_at`)、支払ったあとの残高 `wallet` (`paid_gems`、`free_gems`、`coins`) を返します。認証は `GET /v1/users/me` と同じです。`limited_item_id` が 1 以上の整数でなければ 400、限定アイテムがなければ 404 (`limited_item_not_found`) を返します。販売期間の外 (`not_on_sale`)、予約していない (`not_reserved`)、購入済み (`already_purchased`) は 409、有償のジェムの不足 (`insufficient_gems`) は 422 で、この順に確かめます。`Idempotency-Key` ヘッダーを付けられます |
| `GET /v1/guilds/{guild_id}`                             | 負荷用 | ギルド 1 つの状態として、`id`、`name`、`capacity`、`member_count`、`members`、`shared_coins` を返します。`members` は `user_id`、`name`、`joined_at` を持ち、`joined_at`、`user_id` の昇順で、先頭の 100 人までです。認証は `GET /v1/users/me` と同じです。`guild_id` が 1 以上の整数でなければ 400、ギルドがなければ 404 (`guild_not_found`) を返します                                                                                                                                                                                                                                                                                     |
| `POST /v1/guilds/{guild_id}/join`                       | 負荷用 | トークンのユーザーをギルドに加入させ、200 で `guild_id`、`member_count`、`capacity`、`joined_at` を返します。1 人が入れるギルドは 1 つで、抜けられません。認証は `GET /v1/users/me` と同じです。`guild_id` が 1 以上の整数でなければ 400、ギルドがなければ 404 (`guild_not_found`) を返します。加入済み (`already_in_guild`)、定員に達している (`guild_full`) は、この順に確かめて 409 を返します                                                                                                                                                                                                                                            |
| `POST /v1/guilds/{guild_id}/donations`                  | 負荷用 | トークンのユーザーのコインから、本文の `coins` をギルドの共有のコインに寄付し、200 で `guild_id`、`donated_coins`、`shared_coins` (寄付したあと)、`coins` (寄付したあとのユーザーのコイン) を返します。`coins` は 1〜1000000 の整数で、知らない項目は断ります。認証は `GET /v1/users/me` と同じです。`guild_id` が 1 以上の整数でないか、本文が正しくなければ 400 (`invalid_parameter`)、ギルドがなければ 404 (`guild_not_found`) を返します。メンバーでない (`not_a_member`) ときは 409、コインが足りない (`insufficient_coins`) ときは 422 を、この順に確かめて返します                                                                    |
| `POST /v1/friends/requests`                             | 負荷用 | トークンのユーザーから、本文の `target_user_id` のユーザーにフレンド申請を送り、201 で `request_id`、`target_user_id`、`status` (`pending`)、`created_at` を返します。認証は `GET /v1/users/me` と同じです。`target_user_id` が 1 以上の整数でないか、自分なら 400 を返します。相手がいなければ 404 (`user_not_found`)、すでにフレンドなら 409 (`already_friends`)、すでに申請していれば 409 (`already_requested`)、相手のフレンドと受け取った申請の合計が 50 以上なら 422 (`friend_limit_reached`) を、この順に確かめて返します                                                                                                             |
| `GET /v1/raids/{raid_id}`                               | 負荷用 | レイド 1 つの状態を JSON で返します。`id`、`name`、`max_hp`、`current_hp`、`status` (`active` か `defeated`)、`defeated_at`、`defeated_by_user_id` を持ち、討伐されていなければ後ろの 2 つは `null` です。認証は `GET /v1/users/me` と同じです。`raid_id` が 1 以上の整数でなければ 400、レイドがなければ 404 (`raid_not_found`) を返します。行はロックしません                                                                                                                                                                                                                                                                              |
| `POST /v1/raids/{raid_id}/attacks`                      | 負荷用 | トークンのユーザーとして、レイドを攻撃します。本文は `{"damage":n}` で、`n` は 1〜100000 です。200 で `raid_id`、`damage_dealt`、`current_hp`、`defeated` (この攻撃で討伐したか) を返します。残り HP を超えるダメージは、残り HP に切り捨てます。`raid_id` か本文の誤りは 400、レイドがなければ 404 (`raid_not_found`)、討伐済みは 409 (`raid_defeated`) を返します                                                                                                                                                                                                                                                                          |
| `POST /v1/rankings/{event_id}/scores`                   | 負荷用 | 本文の `score` (0〜999999999 の整数) を、トークンのユーザーのスコアとして送り、200 で `event_id`、`best_score`、`updated` を返します。自己ベストより高いときだけ、自己ベストと達成した時刻を変えます。初めてのスコアは 0 点でも登録します。認証は `GET /v1/users/me` と同じです。`event_id` が 1 以上の整数でないか、本文が正しくなければ 400、種類が `ranking` のイベントがなければ 404 (`event_not_found`) を返します。開催の期間 (開始から終了の直前まで) の外は 409 (`event_not_active`) を返します                                                                                                                                      |
| `GET /v1/rankings/{event_id}/me`                        | 負荷用 | トークンのユーザーの `event_id`、`rank`、`score`、`total_participants` を返します。順位は毎回数え、スコアの高い順、達成した時刻の早い順、`user_id` の小さい順で、自分より上の人数に 1 を足した値です。スコアを送っていなければ、`rank` と `score` は `null` です。認証、400、404 はスコアの送信と同じです                                                                                                                                                                                                                                                                                                                                    |
| `POST /v1/rooms`                                        | 負荷用 | トークンのユーザーが作成者になり、自動で参加するルームを作り、201 で `id`、`owner_user_id`、`capacity`、`members`、`server_address` (`game-07.example.internal:7777` の形)、`created_at` を返します。本文の `capacity` は 2〜8 の整数で、既定は 4 です。空の本文は `{}` と同じです。認証は `GET /v1/users/me` と同じです。本文の誤りには 400、すでにルームにいれば 409 (`already_in_room`)、ルームの割り当てに失敗すると 503 (`room_server_unavailable`) を返します                                                                                                                                                                          |
| `GET /v1/rooms/{room_id}`                               | 負荷用 | ルーム 1 つの状態を、`POST /v1/rooms` の応答と同じ形で返します。`members` は `user_id`、`name`、`joined_at` を持ち、`joined_at`、`user_id` の昇順です。認証は `GET /v1/users/me` と同じです。`room_id` が 1 以上の整数でなければ 400、ルームがなければ 404 (`room_not_found`) を返します                                                                                                                                                                                                                                                                                                                                                     |
| `POST /v1/rooms/{room_id}/join`                         | 負荷用 | トークンのユーザーをルームに参加させ、200 でルームの状態を返します。1 人が入れるルームは 1 つで、抜けられません。認証は `GET /v1/users/me` と同じです。`room_id` が 1 以上の整数でなければ 400、ルームがなければ 404 (`room_not_found`) を返します。参加済み (`already_in_room`)、定員に達している (`room_full`) は、この順に確かめて 409 を返します                                                                                                                                                                                                                                                                                         |
| `GET /metrics`                                          | 管理用 | 負荷用のポートのリクエストの件数と時間、接続の数を、Prometheus のテキスト形式で返します                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                      |
| `PUT /admin/clock`                                      | 管理用 | サーバーの現在時刻を変えます。`mode` は、`now` で止める `fixed`、`advance_seconds` だけ進めて動かし続ける `offset`、実時間に戻す `real` です。変えたあとの時刻を返します                                                                                                                                                                                                                                                                                                                                                                                                                                                                     |
| `PUT /admin/random`                                     | 管理用 | 乱数を `seed` (0〜2^53 − 1 の整数) の初めからにします。204 を返します                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                        |
| `PUT /admin/latency`                                    | 管理用 | 負荷用のエンドポイント 1 つの、遅延 (`min_ms`〜`max_ms`) と、応答せずに接続を切る率 (`reset_rate`) を変えます。変えたあとの設定を返します                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                    |
| `PUT /admin/faults`                                     | 管理用 | 呼び出し先 (`target`) 1 つの、遅延 (`latency_ms`)、失敗の率 (`error_rate`)、タイムアウトの率 (`timeout_rate`)、必ず失敗させる次の回数 (`fail_next`) を変えます。変えたあとの設定を返し、`fail_next` は残りの回数です                                                                                                                                                                                                                                                                                                                                                                                                                         |
| `PUT /admin/limited-items/{limited_item_id}`            | 管理用 | 限定アイテム 1 つの、在庫 (`stock_total`)、価格 (`price_paid_gems`)、販売期間 (`sale_starts_at`、`sale_ends_at`) を変えます。`clear_records` が `true` なら、予約と購入の記録も消します。変えたあとの値を返します                                                                                                                                                                                                                                                                                                                                                                                                                            |
| `PUT /admin/raids/{raid_id}`                            | 管理用 | レイド 1 つの最大 HP (`max_hp`、1〜10^15) と残り HP (`current_hp`、0〜`max_hp`) を設定します。どちらも必須で、攻撃の記録も消します。変えたあとの状態を、`GET /v1/raids/{raid_id}` と同じ形で返します。残り HP が 1 以上なら、討伐の記録のない `active` にし、0 なら、サーバーの現在時刻で、討伐者なしの `defeated` にします                                                                                                                                                                                                                                                                                                                  |
| `PUT /admin/users/{user_id}`                            | 管理用 | ユーザーのトークンの期限 (`access_token_expires_at`、`refresh_token_expires_at`)、`wallet`、`stamina`、`inventory`、`presents` を変えます。変えたあとの状態を返します                                                                                                                                                                                                                                                                                                                                                                                                                                                                        |
| `GET /admin/tokens`                                     | 管理用 | ユーザーのアクセストークンとリフレッシュトークン、その期限を、`user_id` の昇順に `data` で返します。`pagination` も付きます。クエリは `status` (`valid`、`expired`、`all`。既定は `all`)、`page` (1 以上。既定 1)、`page_size` (1〜10000。既定 1000) です                                                                                                                                                                                                                                                                                                                                                                                    |
| `POST /admin/reset`                                     | 管理用 | `targets` に書いたもの (`limited_items`、`guilds`、`friend_requests`、`raids`、`rankings`、`rooms`、`idempotency`、`clock`、`random`、`latency`、`faults`) を初期状態に戻します。`targets` か本文を省くと、すべてを戻します。204 を返します                                                                                                                                                                                                                                                                                                                                                                                                  |
| `GET /admin/state`                                      | 管理用 | 今の設定を変えずに返します。`clock`、`seed` (最後に設定したシード。既定は 42)、`faults` (すべての呼び出し先)、`latencies` (既定から変えたエンドポイントだけ。なければ空) を返します。それぞれの形は `PUT /admin/clock`、`PUT /admin/faults`、`PUT /admin/latency` の応答と同じです。いつも 200 を返します                                                                                                                                                                                                                                                                                                                                    |

ほかのパスには 404 を返します。応答を書き終える前に接続が切れたリクエストは、メトリクスでは `status="499"` で数えます。

設定を変える管理用のエンドポイントは、JSON のオブジェクトを受け取ります。時刻、乱数、遅延、障害の設定は、サーバーを起動し直すまで、全体に効きます。限定アイテムとユーザーの変更は PostgreSQL に書くので、起動し直しても残ります。値の誤り、知らない項目、`mode` に合わない項目があれば、何も変えずに 400 を返します。`/admin/latency` の `endpoint` は、`GET /v1/health` のように、上の表のとおりに書きます。負荷用のポートにないエンドポイントには 404 を返します。遅延は、成功の応答と 304 だけに掛かります。ただし、`POST /v1/auth/token/refresh` では、`refresh_token_expired` と、ユーザーがいないときの 401 にも掛かります。予約、ギルドの加入、攻撃、スコアの送信、ルームの参加の API では、409 にも掛かります。限定アイテムの購入の API では、`Idempotency-Key` によるものを除く 409 と 422 にも掛かります。所持品を使う API と消す API では、404 と 422 にも掛かります。`reset_rate` はそのエンドポイントへのすべてのリクエストに掛かります。`/admin/clock` の `now` は、時差を付けた 1970〜8999 年の日時です。`advance_seconds` は 0〜315360000 で、`offset` を繰り返すと足し合わせます。

遅延の既定値は、ほとんどのエンドポイントで 0 です。`GET /v1/users/me/histories` の既定は「5 ミリ秒 + ページ番号 × 2 ミリ秒」で、`/admin/latency` では、`min_ms` と `max_ms` が 5 ミリ秒、`per_unit_ms` が 2 ミリ秒に当たります。ページ番号に比例する分は、最大 500 ミリ秒です。`POST /v1/presents/receive-all` の既定は「受け取る件数 × 5 ミリ秒」で、遅延は全体で最大 60 秒です。`per_unit_ms` (0〜1000 の整数) は、この 2 つのエンドポイントだけに指定できます。ほかに指定すると 400 を返します。

所持品を使う API と消す API の認証と 401 も、`GET /v1/users/me` と同じです。所持品がないか、ほかのユーザーのものなら、どちらも 404 (`item_not_found`) を返します。使う API は、消費アイテム (`consumable`) でなければ 422 (`item_not_usable`)、数が足りなければ 422 (`insufficient_quantity`) を返します。スタミナは、使うと最大値を超えられます。

プレゼントの 2 つの API の認証と 401 も、`GET /v1/users/me` と同じです。まとめて受け取ると、所持品、通貨、プレゼントを 1 つのトランザクションで変えます。`max_stack` を超える分は切り捨て、プレゼントは受け取り済みにします。`max_stack` が 1 のアイテムは、1 個ずつ別の所持品になります。`rewards` は、実際に加えた数を種類と `item_id` ごとに合計したもので、切り捨てた分は含みません。待つ長さは、受け取る前に数えた件数で決めます。同じユーザーが同時に送ると、待った長さより少ない件数 (0 件を含む) を返すことがあります。

`GET /v1/users/me/histories` と `GET /v1/users/me/inventory` の認証と 401 は、`GET /v1/users/me` と同じです。この 2 つと `GET /v1/users/me/presents` のページの扱いは同じです。`pagination` には `page`、`page_size`、`total_count` (絞り込んだあとの件数。期限が切れたプレゼントは除く) があります。最後のページを超えると、空の `data` で 200 を返します。知らない `type` と `category`、範囲外の値、同じ引数の重複には 400 を返します。

`/admin/faults` の `target` と既定値は次のとおりです。省いた項目は変えません。`latency_ms` は `min` と `max` の両方を書き、どちらも 0〜60000 の整数です。`error_rate` と `timeout_rate` は 0〜1 で、合計が 1 を超えると 400 を返します。`timeout_rate` を書けるのは `payment` だけで、ほかの対象では 0 でも 400 を返します。`fail_next` は 0〜10^9 で、残っている間は率より優先します。

| `target`         | 遅延 (ミリ秒) | `error_rate` | `timeout_rate` |
| ---------------- | ------------- | ------------ | -------------- |
| `payment`        | 200〜800      | 0.02         | 0.005          |
| `store`          | 300〜1500     | 0.01         | 0              |
| `room_allocator` | 100〜500      | 0            | 0              |
| `database`       | 0             | 0            | 0              |

`payment` と `store` は、設定と応答だけがあり、使うエンドポイントはまだありません。`database` の障害は、`GET /v1/users/me` と予約の API のように、認証のあとに PostgreSQL を使う処理をするリクエストに、1 件につき 1 回だけ掛かります。失敗すると、その処理をせずに、500 (`internal_error`) を返します。遅延は、認証のあと、その処理の前に待ちます。待つ間は接続もワーカーも使わないので、ほかのリクエストは遅くなりません。予約と購入の API では、在庫の行をロックする前に失敗するので、ロックの中の遅延を待ちません。401 と 400 で終わるリクエスト、`Idempotency-Key` だけで応答が決まるリクエスト、PostgreSQL を使わないエンドポイント、`POST /v1/auth/token/refresh`、管理用のエンドポイントには掛からず、`fail_next` も減りません。`POST /v1/rooms` では、ルームの割り当てに成功したあとだけに掛かります。注入した失敗は、メトリクスの `ghost_node_fault_injections_total{target="database",kind="error"}` で数えます。

`room_allocator` の障害は、認証と本文の検査を通り、まだルームにいないユーザーの `POST /v1/rooms` に、1 件につき 1 回だけ掛かります。遅延はトランザクションの外で待ち、待つ間は接続もワーカーも使いません。失敗すると、ルームを作らずに 503 (`room_server_unavailable`) を返します。注入した失敗は、メトリクスの `ghost_node_fault_injections_total{target="room_allocator",kind="error"}` で数えます。

`/admin/limited-items` と `/admin/users` は、省いた項目を変えません。`wallet` の中で省いた項目も変えません。`stock_total` は 0〜10^9、`price_paid_gems` と `wallet` の 3 つの項目は 0〜10^15、`stamina` の `current` は 0〜10^9 の整数、日時は時差を付けた 1970〜8999 年の値で、外れると 400 を返します。対象がなければ 404 を返します。販売の開始が終了と同じか後になる変更には 400、在庫が予約数より少なくなる変更には 409 を返します。`/admin/reset` は、限定アイテムを `just db-load` で入れたマスターの値に戻し、予約と購入の記録を消します。ギルドは、メンバーをすべて消し、`member_count` を 0、`shared_coins` を初期値に戻します。`capacity` は戻しません。フレンド申請もすべて消しますが、フレンドの関係は変えません。ルームは、参加者と一緒にすべて消します。まだ確定していない作成は消さず、初期化のあとに確定したルームは残ります。ユーザーの状態は戻しません。レイドも、マスターの最大 HP の初期値に戻し、残り HP を満タンにして、攻撃と討伐の記録を消します。`rankings` は、ランキングのスコアを消し、`just db-load` で入れた初期のスコアから写し直します。1 万件を超える行を書くので、ほかの対象より時間が掛かります。`idempotency` では、再送を見分けるための `Idempotency-Key` の記録をすべて消します。処理中のものも消すので、その処理は取り消され、500 を返します。

`inventory` を書くと、そのユーザーの所持品をすべて消し、書いたものだけにします。`[]` で空になります。要素は `item_id` と `quantity` で、`quantity` は 1 からアイテムの `max_stack` までです。`max_stack` が 2 以上のアイテムは 1 回だけ書けます。外れると 400、マスターにない `item_id` には 422 (`unknown_reference`) を返します。

`presents` も同じように、そのユーザーのプレゼントを、受け取ったものも含めてすべて置き換えます。要素の `reward` は必須で、`type` (`item`、`free_gems`、`coins`)、`item_id` (`item` のほかは `null`)、`quantity` (1〜10^9。`max_stack` が 1 のアイテムは 100 まで) を書きます。省けるのは `message`、`created_at` (省くと今の時刻)、`expires_at` (省くと期限なし) です。応答には、期限が切れたものも含めて、まだ受け取っていないものだけが入ります。

`stamina` には、`current` と、回復の計算の起点の `updated_at` の両方が要ります。応答の `stamina` は、保存した値です。今までの回復を計算した値は、`GET /v1/users/me/stamina` で見られます。

`/admin/state` は、`faults` を `target` の昇順に、`latencies` を `endpoint` の昇順に並べます。`faults` の `fail_next` は残りの回数です。読んでも残りの回数は減らず、乱数の列も進まないので、同じシードの結果は変わりません。

`/admin/tokens` は、アクセストークンの期限でユーザーを分けます。サーバーの現在時刻が期限以後なら期限切れ、そうでなければ有効です。時刻はリクエストごとに 1 回だけ読みます。1 件には `user_id`、`access_token` (`user-{user_id}`)、`access_token_expires_at`、`refresh_token` (`refresh-{user_id}`)、`refresh_token_expires_at` があり、日時は UTC のミリ秒までです。`pagination` には `page`、`page_size`、`total_count` があります。最後のページを超えると、空の `data` で 200 を返します。知らない `status`、範囲外の値、同じ引数の重複には 400 を返します。

```sh
curl -X PUT -d '{"mode":"fixed","now":"2026-12-24T12:00:00+09:00"}' http://127.0.0.1:19090/admin/clock
curl -X PUT -d '{"seed":42}' http://127.0.0.1:19090/admin/random
curl -X PUT -d '{"endpoint":"GET /v1/health","min_ms":100,"max_ms":200}' http://127.0.0.1:19090/admin/latency
curl -X PUT -d '{"target":"database","error_rate":0.1}' http://127.0.0.1:19090/admin/faults
curl -X PUT -d '{"stock_total":50,"clear_records":true}' http://127.0.0.1:19090/admin/limited-items/1
curl -X PUT -d '{"access_token_expires_at":"2020-01-01T00:00:00Z"}' http://127.0.0.1:19090/admin/users/123
curl -X PUT -d '{"wallet":{"paid_gems":3000},"stamina":{"current":10,"updated_at":"2026-12-24T12:00:00+09:00"}}' http://127.0.0.1:19090/admin/users/123
curl 'http://127.0.0.1:19090/admin/tokens?status=valid&page=1&page_size=100'
curl http://127.0.0.1:19090/admin/state
curl -X POST http://127.0.0.1:19090/admin/reset
```

`POST /v1/auth/token/refresh` には、`Authorization` を付けず、本文でリフレッシュトークンを送ります。使うと、投入したデータでは 2099 年までのアクセストークンの期限が、24 時間後に縮みます。更新を混ぜた負荷のあとは、データを入れ直します。

```sh
curl -X POST -d '{"refresh_token":"refresh-123"}' http://127.0.0.1:18080/v1/auth/token/refresh
```

`POST /v1/limited-items/{limited_item_id}/reservations` は、全員が 1 つの在庫の行を取り合う競合を作ります。在庫の行をロックしたまま、注入した遅延を待つので、同じ限定アイテムの予約と購入は、合わせて 1 件ずつ進み、応答は待っている件数に比例して遅くなります。この遅延の既定は 10 ミリ秒で、上限は 200 ミリ秒です。同じ限定アイテムの予約と購入のほかに、このロックを待つ負荷用のエンドポイントはありません。同じ限定アイテムを読む `GET /v1/limited-items/{limited_item_id}` も待たず、確定した予約までの値を返します。

```sh
curl -X POST -H 'Authorization: Bearer user-123' http://127.0.0.1:18080/v1/limited-items/1/reservations
```

`POST /v1/limited-items/{limited_item_id}/purchases` は、予約と同じ在庫の行を取り合い、1 つのトランザクションで、ジェムの消費、所持品の追加、購入の記録、販売数、履歴を書きます。在庫の行をロックした直後、ほかを確かめる前に、注入した遅延を待ちます。409 と 422 でも待ち、400、401、404 では待ちません。既定は 20 ミリ秒で、上限は 200 ミリ秒です。行は、在庫、ユーザーの順にロックします。購入だけの負荷を掛けるときは、先に予約し、`PUT /admin/users/{user_id}` でジェムを足しておきます。

`Idempotency-Key` は省けます。付けるときは、空白を除く ASCII の印字文字で 1〜64 文字にし、外れると 400 を返します。キーはユーザーごとに 24 時間覚えます。成功した購入を同じキーで再送すると、買い直さずに、前回と同じ本文を返します。同じキーの処理が終わっていなければ 409 (`idempotency_key_in_use`)、同じキーを別の限定アイテムなど違うリクエストに使うと 422 (`idempotency_key_mismatch`) を返します。この 3 つは、在庫の行のロックも遅延も待ちません。失敗した購入のキーは残らないので、同じキーで送り直せます。

```sh
curl -X POST -H 'Authorization: Bearer user-123' -H 'Idempotency-Key: purchase-1' http://127.0.0.1:18080/v1/limited-items/1/purchases
```

`POST /v1/guilds/{guild_id}/join` は、全員が定員のある 1 つのギルドの行を取り合う競合を作ります。ギルドの行をロックしたまま、加入済みか、定員に達しているかを確かめる前に、注入した遅延を待ちます。409 でも待ち、400、401、404 では待ちません。既定は 10 ミリ秒で、上限は 200 ミリ秒です。`GET /v1/guilds/{guild_id}` は行をロックせず、既定の遅延もありません。

`POST /v1/guilds/{guild_id}/donations` は、全員がギルドの共有のコインの 1 つの行を取り合う競合を作ります。ギルドの行をロックしたまま、メンバーか、コインが足りるかを確かめる前に、注入した遅延を待ちます。409 と 422 でも待ち、400、401、404 では待ちません。既定は 5 ミリ秒で、上限は 200 ミリ秒です。行は、ギルド、ユーザーの順にロックします。

`POST /v1/friends/requests` は、相手の状態によって、失敗の種類が変わります。相手のユーザーの行をロックしてから確かめるので、同じ相手に同時に申請しても、上限の 50 を超えません。同じ相手に集中させると、一般用のワーカーが行のロックを待ち、DB を使うほかの API も待つことがあります。互いに申請すると、別の申請として、それぞれ 201 を返します。自動ではフレンドになりません。承認と拒否の API はなく、送った申請は `POST /admin/reset` で消します。ユーザー 1 は、`just db-load` で入れたデータでフレンドが 50 人いるので、フレンドでないユーザーからの申請は、いつも 422 になります。

`POST /v1/rankings/{event_id}/scores` は、全員がイベントごとの 1 つの行を取り合う競合を作ります。`ranking_events` のイベントの行をロックした直後、ほかを確かめる前に、注入した遅延を待つので、同じイベントへのスコアの送信は 1 件ずつ進みます。409 でも待ちますが、400、401、404 では待ちません。既定は 3 ミリ秒で、上限は 200 ミリ秒です。`GET /v1/rankings/{event_id}/me` はロックせず、毎回自分より上の人数を数えるので、参加者の数に比例して遅くなります。既定の遅延は 20〜50 ミリ秒で、成功の応答だけに掛かります。

```sh
curl -H 'Authorization: Bearer user-123' http://127.0.0.1:18080/v1/guilds/1
curl -X POST -H 'Authorization: Bearer user-123' http://127.0.0.1:18080/v1/guilds/1/join
curl -X POST -H 'Authorization: Bearer user-123' -d '{"target_user_id":456}' http://127.0.0.1:18080/v1/friends/requests
```

`POST /v1/raids/{raid_id}/attacks` は、全員が 1 つの行を更新し続ける競合を作ります。予約と違い、HP が 0 になるまで書き込みが成功し続けます。レイドの行をロックしたまま、注入した遅延を待ちます。討伐済みのときも待ちます。この遅延の既定は 5 ミリ秒で、上限は 200 ミリ秒です。攻撃ごとに、実際に減らした HP を 1 行記録します。

```sh
curl -X POST -H 'Authorization: Bearer user-123' -d '{"damage":100}' http://127.0.0.1:18080/v1/raids/1/attacks
curl -X PUT -d '{"max_hp":1000,"current_hp":1000}' http://127.0.0.1:19090/admin/raids/1
curl -X POST -H 'Authorization: Bearer user-123' -d '{"score":1500}' http://127.0.0.1:18080/v1/rankings/1/scores
curl -H 'Authorization: Bearer user-123' http://127.0.0.1:18080/v1/rankings/1/me
```

`POST /v1/rooms` は、ルームの割り当て (`/admin/faults` の `room_allocator`。既定は 100〜500 ミリ秒) を、接続もワーカーも使わずに待つので、ほかのリクエストは遅くなりません。すでにルームにいれば、割り当てを呼ばず、待ちません。待つ間にほかのルームに参加したときは、ルームを作らずに 409 (`already_in_room`) を返します。`POST /v1/rooms/{room_id}/join` は、定員のある 1 つのルームの行を取り合う競合を作ります。ルームの行をロックしたまま、参加済みか、定員に達しているかを確かめる前に、注入した遅延を待ちます。409 でも待ち、400、401、404 では待ちません。既定は 5 ミリ秒で、上限は 200 ミリ秒です。`GET /v1/rooms/{room_id}` は行をロックせず、既定の遅延もありません。

```sh
curl -X POST -H 'Authorization: Bearer user-123' -d '{"capacity":2}' http://127.0.0.1:18080/v1/rooms
curl -H 'Authorization: Bearer user-123' http://127.0.0.1:18080/v1/rooms/1
curl -X POST -H 'Authorization: Bearer user-124' http://127.0.0.1:18080/v1/rooms/1/join
```

### データの入れ方

PostgreSQL の起動、データの投入、サーバーの起動の順に実行します。サーバーが動いていると、投入は何も変えずに失敗します。動いているときは、先に `just server-down` で止めます。

```sh
just db-up        # PostgreSQL を起動する
just db-load all  # テーブルを作り直し、データを入れる
just server-up    # サーバーを起動する (PostgreSQL も、動いていなければ起動する)
```

`just db-load` は、選んだ対象のテーブルを消して作り直します。SQL の誤りで失敗したときは、投入の前の状態に戻ります。途中で止めたときは、もう一度実行します。最初は `all` を使います。共有のテーブルは、複数のユーザーが同じ行を取り合うテーブルなどです。

どの対象でも、共有のテーブルは初期状態に戻ります。`master` は、ユーザーのテーブルを変えません。ユーザーのデータが、マスターにない ID を指すか、数量の上限を超えるときは、投入は何も変えずに失敗し、合わない所と件数を出します。そのときは `just db-load all` を実行します (ユーザーのデータも初期状態に戻ります)。

| 対象     | 作り直すテーブル           |
| -------- | -------------------------- |
| `all`    | すべて                     |
| `master` | マスターと、共有のテーブル |
| `users`  | ユーザーと、共有のテーブル |

## Claude への頼み方

GitHub の画面から、Claude に作業を頼めます。使えるのは、リポジトリの持ち主だけです。

- **コメントでの `@claude`**: Issue と PR の会話のコメントに `@claude` と書くと、質問とレビューに答えます。修正は、開いている PR のうち、ブランチがこのリポジトリにあり、名前が `<種別>/issue-<番号>/<名前>` の形のものでだけ受けます。そのブランチにコミットを積みます。
- **自動実装**: Issue を In progress にすると、実装して draft の PR を作ります。できないときは、理由を Issue にコメントして Todo に戻します。題名が `[main]` で始まる Issue は実装しません。
- **変えられる場所**: `libs/`、`tests/`、`db/`、`tools/`、`scripts/`、`docs/` だけです。
- **マージの前**: Claude はビルド、lint、テストを動かしません。自動実装の PR は、手元で確かめてからマージしてください。
