# 管理用の API

[English](./admin.md) | [日本語](./admin.ja.md)

管理用のポートで受けるエンドポイントと、設定の項目、呼び出しの例です。

## エンドポイント

| エンドポイント                               | ポート | 内容                                                                                                                                                                                                                                                                                                                                                                                      |
| -------------------------------------------- | ------ | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `GET /metrics`                               | 管理用 | 負荷用のポートのリクエストの件数と時間、接続の数、注入した障害の件数を、Prometheus のテキスト形式で返します                                                                                                                                                                                                                                                                               |
| `PUT /admin/clock`                           | 管理用 | サーバーの現在時刻を変えます。`mode` は、`now` で止める `fixed`、`advance_seconds` だけ進めて動かし続ける `offset`、実時間に戻す `real` です。変えたあとの時刻を返します                                                                                                                                                                                                                  |
| `PUT /admin/random`                          | 管理用 | 乱数を `seed` (0〜2^53 − 1 の整数) の初めからにします。204 を返します                                                                                                                                                                                                                                                                                                                     |
| `PUT /admin/latency`                         | 管理用 | 負荷用のエンドポイント 1 つの、遅延 (`min_ms`〜`max_ms`) と、応答せずに接続を切る率 (`reset_rate`) を変えます。変えたあとの設定を返します                                                                                                                                                                                                                                                 |
| `PUT /admin/faults`                          | 管理用 | 呼び出し先 (`target`) 1 つの、遅延 (`latency_ms`)、失敗の率 (`error_rate`)、タイムアウトの率 (`timeout_rate`)、必ず失敗させる次の回数 (`fail_next`) を変えます。変えたあとの設定を返し、`fail_next` は残りの回数です                                                                                                                                                                      |
| `PUT /admin/limited-items/{limited_item_id}` | 管理用 | 限定アイテム 1 つの、在庫 (`stock_total`)、価格 (`price_paid_gems`)、販売期間 (`sale_starts_at`、`sale_ends_at`) を変えます。`clear_records` が `true` なら、予約と購入の記録も消します。変えたあとの値を返します                                                                                                                                                                         |
| `PUT /admin/raids/{raid_id}`                 | 管理用 | レイド 1 つの最大 HP (`max_hp`、1〜10^15) と残り HP (`current_hp`、0〜`max_hp`) を設定します。どちらも必須で、攻撃の記録も消します。変えたあとの状態を、`GET /v1/raids/{raid_id}` と同じ形で返します。残り HP が 1 以上なら、討伐の記録のない `active` にし、0 なら、サーバーの現在時刻で、討伐者なしの `defeated` にします。レイドがなければ 404 (`raid_not_found`) を返します           |
| `PUT /admin/users/{user_id}`                 | 管理用 | ユーザーのトークンの期限 (`access_token_expires_at`、`refresh_token_expires_at`)、通貨 (`wallet`)、スタミナ (`stamina`)、所持品 (`inventory`)、プレゼント (`presents`)、ログインボーナスの状態 (`last_login_bonus_date`、`login_bonus_consecutive_days`)、進行中のクエスト (`quest_in_progress`)、限定アイテムの予約と購入の状態 (`limited_items`) を変えます。変えたあとの状態を返します |
| `GET /admin/tokens`                          | 管理用 | ユーザーのアクセストークンとリフレッシュトークン、その期限を、`user_id` の昇順に `data` で返します。`pagination` も付きます。クエリは `status` (`valid`、`expired`、`all`。既定は `all`)、`page` (1 以上。既定 1)、`page_size` (1〜10000。既定 1000) です                                                                                                                                 |
| `POST /admin/reset`                          | 管理用 | `targets` に書いたもの (`limited_items`、`guilds`、`friend_requests`、`raids`、`rankings`、`rooms`、`receipts`、`idempotency`、`clock`、`random`、`latency`、`faults`) を初期状態に戻します。`targets` か本文を省くと、すべてを戻します。204 を返します                                                                                                                                   |
| `GET /admin/state`                           | 管理用 | 今の設定を変えずに返します。`clock`、`seed` (最後に設定したシード。既定は 42)、`faults` (すべての呼び出し先)、`latencies` (既定から変えたエンドポイントだけ。なければ空) を返します。それぞれの形は `PUT /admin/clock`、`PUT /admin/faults`、`PUT /admin/latency` の応答と同じです。いつも 200 を返します                                                                                 |

## 設定と応答

エラーの応答の形と、共通のエラーは、[負荷用の API](./load.ja.md) と同じです。

設定を変える管理用のエンドポイントは、JSON のオブジェクトを受け取ります。時刻、乱数、遅延、障害の設定は、サーバーを起動し直すまで、全体に効きます。限定アイテム、レイド、ユーザーの変更は PostgreSQL に書くので、起動し直しても残ります。値の誤り、知らない項目、`mode` に合わない項目があれば、何も変えずに 400 を返します。`/admin/latency` の `endpoint` は、`GET /v1/health` のように、[負荷用の API](./load.ja.md) の表のとおりに書きます。`min_ms` と `max_ms` は 0〜60000 の整数です。ただし、行をロックしたまま待つ、限定アイテムの予約と購入、ギルドの加入と寄付、攻撃、スコアの送信、ルームの参加の API では 200 までで、超えると 400 を返します。負荷用のポートにないエンドポイントには 404 を返します。遅延は、成功の応答と 304 だけに掛かります。ただし、`POST /v1/auth/token/refresh` では、`refresh_token_expired` と、ユーザーがいないときの 401 にも掛かります。予約、ギルドの加入、攻撃、スコアの送信、ルームの参加の API では、409 にも掛かります。ギルドの寄付の API では、409 と 422 にも掛かります。限定アイテムの購入の API では、`Idempotency-Key` によるものを除く 409 と 422 にも掛かります。所持品を使う API と消す API では、404 と 422 にも掛かります。合成の 2 つの API では、422 にも掛かります。ガチャの API では、422 の `insufficient_gems` にも掛かります。フレンド申請の API では、409 と 422 にも掛かります。ルームを作る API では、ルームの割り当てを待ったあとの 409 と 503 にも掛かります。クエストの開始では 409 と 422 にも、完了では 409 にも掛かります。レシートの API では、ストアを待ったあとの 409 と 503 と、注入した `database` の失敗の 500 にも掛かります。有償ジェムの購入の API では、決済を待ったあとの 500、502、504 にも掛かります。`reset_rate` はそのエンドポイントへのすべてのリクエストに掛かります。`/admin/clock` の `now` は、時差を付けた 1970〜8999 年の日時です。`advance_seconds` は 0〜315360000 で、`offset` を繰り返すと足し合わせます。進めたあとの時刻が 8999 年を超えるときも 400 を返します。

`/admin/latency` には、次の決まりもあります。

- **必須の項目**: `endpoint`、`min_ms`、`max_ms` は必須です。`per_unit_ms` と `reset_rate` (0〜1) は省け、省くと今の値を変えません。`min_ms` が `max_ms` より大きいと 400 を返します。
- **遅延が掛からない成功の応答**: `GET /v1/rankings/{event_id}` では、集計し直す 1 件だけに掛かり、キャッシュを返すときには掛かりません。`POST /v1/login-bonus` では、その日の初回だけに掛かります。`Idempotency-Key` の再送に前回の応答を返すときにも掛かりません。
- **切断の数え方**: `reset_rate` による切断は、メトリクスの `ghost_node_fault_injections_total{target="connection",kind="reset"}` で数えます。リクエストの件数では `status="499"` になります。

遅延の既定値は、多くのエンドポイントで 0 です。競合を作る 7 つの API (限定アイテムの予約と購入、ギルドの加入と寄付、レイドの攻撃、スコアの送信、ルームの参加) と、`GET /v1/rankings/{event_id}`、`GET /v1/rankings/{event_id}/me` の既定は、[負荷用の API](./load.ja.md#競合と呼び出しの例) にあります。`GET /v1/users/me/histories` の既定は「5 ミリ秒 + ページ番号 × 2 ミリ秒」で、`/admin/latency` では、`min_ms` と `max_ms` が 5 ミリ秒、`per_unit_ms` が 2 ミリ秒に当たります。ページ番号に比例する分は、最大 500 ミリ秒です。`POST /v1/presents/receive-all` の既定は「受け取る件数 × 5 ミリ秒」です。`POST /v1/synthesis` の既定は 50〜150 ミリ秒、`POST /v1/synthesis/bulk` の既定は「`count` × 30 ミリ秒」です。`POST /v1/login-bonus` の既定は 80 ミリ秒で、その日の初回だけに掛かります。`POST /v1/gacha/{gacha_id}/draws` の既定は 30〜100 ミリ秒です。`POST /v1/quests/{quest_id}/finish` の既定は 10〜30 ミリ秒です。`per_unit_ms` (0〜1000 の整数) は、`GET /v1/users/me/histories`、`POST /v1/presents/receive-all`、`POST /v1/synthesis/bulk` だけに指定できます。ほかに指定すると 400 を返します。`per_unit_ms` を使っても、`/admin/latency` の遅延は、合わせて最大 60 秒です。

`/admin/faults` の `target` と既定値は次のとおりです。省いた項目は変えません。`latency_ms` は `min` と `max` の両方を書き、どちらも 0〜60000 の整数で、`min` が `max` より大きいと 400 を返します。`error_rate` と `timeout_rate` は 0〜1 で、合計が 1 を超えると 400 を返します。`timeout_rate` を書けるのは `payment` だけで、ほかの対象では 0 でも 400 を返します。`fail_next` は 0〜10^9 で、残っている間は率より優先します。

| `target`         | 遅延 (ミリ秒) | `error_rate` | `timeout_rate` |
| ---------------- | ------------- | ------------ | -------------- |
| `payment`        | 200〜800      | 0.02         | 0.005          |
| `store`          | 300〜1500     | 0.01         | 0              |
| `room_allocator` | 100〜500      | 0            | 0              |
| `database`       | 0             | 0            | 0              |

`database` の障害は、`GET /v1/users/me` と予約の API のように、認証のあとに PostgreSQL を使う処理をするリクエストに、1 件につき 1 回だけ掛かります。失敗すると、その処理をせずに、500 (`internal_error`) を返します。遅延は、認証のあと、その処理の前に待ちます。待つ間は接続もワーカーも使わないので、ほかのリクエストは遅くなりません。限定アイテムの予約と購入の API では、在庫の行をロックする前に失敗するので、ロックの中の遅延を待ちません。401 と 400 で終わるリクエスト、`Idempotency-Key` だけで応答が決まるリクエスト、次の API の 404 (合成の 2 つ、ガチャ、クエストの開始と完了、スコアの送信、`GET /v1/rankings/{event_id}/me`)、PostgreSQL を使わないエンドポイント、`POST /v1/auth/token/refresh`、管理用のエンドポイントには掛からず、`fail_next` も減りません。`POST /v1/rooms` ではルームの割り当て、`POST /v1/shop/paid-currency/purchases` では決済、`POST /v1/shop/receipts/verify` ではストアの検証に成功したあとだけに掛かります。`GET /v1/rankings/{event_id}` では、集計し直す 1 件だけに掛かり、キャッシュを返すときと 404 には掛かりません。注入した失敗は、メトリクスの `ghost_node_fault_injections_total{target="database",kind="error"}` で数えます。

`room_allocator` の障害は、認証と本文の検査を通り、まだルームにいないユーザーの `POST /v1/rooms` に、1 件につき 1 回だけ掛かります。遅延はトランザクションの外で待ち、待つ間は接続もワーカーも使いません。失敗すると、ルームを作らず、遅延を待ったあとに 503 (`room_server_unavailable`) を返します。`/admin/latency` の遅延は、この遅延に足します。注入した失敗は、メトリクスの `ghost_node_fault_injections_total{target="room_allocator",kind="error"}` で数えます。

`payment` の障害は、認証、本文、`Idempotency-Key`、商品の検査を通った新しい購入の `POST /v1/shop/paid-currency/purchases` に、1 件につき 1 回だけ掛かります。失敗すると、遅延を待ったあとに 502 (`payment_gateway_error`) を返します。`timeout_rate` に当たるか、選ばれた遅延が 3 秒以上なら、3 秒待って 504 (`payment_gateway_timeout`) を返します。遅延が 3 秒以上のときは、`fail_next` が残っていても 504 になり、`fail_next` も 1 減ります。`/admin/latency` の遅延は、この遅延に足します。3 秒とは比べないので、504 は 3 秒より遅く返ることがあります。注入した失敗は `ghost_node_fault_injections_total{target="payment",kind="error"}`、タイムアウトは `kind="timeout"` で数えます。

設定した失敗とタイムアウトの率、`fail_next` の回数が、応答とメトリクスに設定どおりに出るかは、macOS で `just verify-fault-rate` を実行すると確かめられます。`payment`、`store`、`database` に、それぞれ 10000 件を、シードを決めて何度か送ります。`payment` には、`timeout_rate` だけを設定した 10000 件も並行に 1 回送り、504 の件数を確かめます。使い捨ての PostgreSQL とサーバーを別に起動するので、動いているサーバーと、入れたデータは変わりません。結果は `tmp/logs/verify-fault-rate/` に残り、合わない値があると、終了コードが 1 になります。

`store` の障害は、認証と本文の検査を通り、まだ使われていないレシートの `POST /v1/shop/receipts/verify` に、1 件につき 1 回だけ掛かります。失敗すると、遅延を待ったあとに 503 (`store_unavailable`) を返します。`/admin/latency` の遅延は、この遅延に足します。注入した失敗は `ghost_node_fault_injections_total{target="store",kind="error"}` で数えます。

`/admin/limited-items` と `/admin/users` は、省いた項目を変えません。`wallet` の中で省いた項目も変えません。`stock_total` は 0〜10^9、`price_paid_gems` と `wallet` の 3 つの項目は 0〜10^15、`stamina` の `current` は 0〜10^9 の整数、日時は時差を付けた 1970〜8999 年の値で、外れると 400 を返します。対象がなければ 404 を返します。販売の開始が終了と同じか後になる変更には 400、在庫が予約数より少なくなる変更には 409 を返します。`/admin/reset` は、限定アイテムを `just db-load` で入れたマスターの値に戻し、予約と購入の記録を消します。ギルドは、メンバーをすべて消し、`member_count` を 0、`shared_coins` を初期値に戻します。`capacity` は戻しません。フレンド申請もすべて消しますが、フレンドの関係は変えません。使用済みのレシートの記録もすべて消しますが、付与した有償ジェムは戻しません。ルームは、参加者と一緒にすべて消します。まだ確定していない作成は消さず、初期化のあとに確定したルームは残ります。ユーザーの状態は戻しません。レイドも、マスターの最大 HP の初期値に戻し、残り HP を満タンにして、攻撃と討伐の記録を消します。`rankings` は、ランキングのスコアを消し、`just db-load` で入れた初期のスコアから写し直し、上位の一覧のキャッシュも消します。1 万件を超える行を書くので、ほかの対象より時間が掛かります。`idempotency` では、再送を見分けるための `Idempotency-Key` の記録をすべて消します。処理中のものも消すので、成功するはずだった処理も取り消され、500 を返します。

`inventory` を書くと、そのユーザーの所持品をすべて消し、書いたものだけにします。`[]` で空になります。要素は `item_id` と `quantity` で、`quantity` は 1 からアイテムの `max_stack` までです。`max_stack` が 2 以上のアイテムは 1 回だけ書けます。外れると 400、マスターにない `item_id` には 422 (`unknown_reference`) を返します。

`presents` も同じように、そのユーザーのプレゼントを、受け取ったものも含めてすべて置き換えます。要素の `reward` は必須で、`type` (`item`、`free_gems`、`coins`)、`item_id` (`item` のほかは `null`)、`quantity` (1〜10^9。`max_stack` が 1 のアイテムは 100 まで) を書きます。省けるのは `message`、`created_at` (省くと今の時刻)、`expires_at` (省くと期限なし) です。マスターにない `item_id` には 422 (`unknown_reference`) を返します。応答には、期限が切れたものも含めて、まだ受け取っていないものだけが入ります。

`last_login_bonus_date` は日本時間の日付 (`YYYY-MM-DD` の形で、1970〜8999 年) か `null`、`login_bonus_consecutive_days` は 0〜10^9 の整数です。日付だけを書くと、日数は 1 (`null` なら 0) になります。日付があるのに日数が 0 になる変更には、400 を返します。

`quest_in_progress` には、`quest_id` と `started_at` の両方が要ります。進行中のクエストを置き換え、`null` なら消します。マスターにない `quest_id` には 422 (`unknown_reference`) を返します。スタミナは変えません。開始を送らずに、完了だけに負荷をかけるときに使います。

`limited_items` は、`limited_item_id` と `status` (`none`、`reserved`、`purchased`) の配列で、どちらも必須です。書いた限定アイテムだけを変え、予約数と販売数も合わせます。`purchased` は両方に数えます。ジェムと所持品は変えず、販売期間も確かめません。同じ `limited_item_id` を 2 回書くと 400、ない `limited_item_id` には 422 (`unknown_reference`)、予約数が在庫を超える変更には 409 (`out_of_stock`) を返し、何も変えません。応答には、予約済みか購入済みのものだけが、`limited_item_id` の昇順で入ります。在庫の行をロックするので、同じ限定アイテムの予約と購入が終わるのを待ちます。予約を送らずに、購入だけに負荷をかけるときに使います。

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
curl -X PUT -d '{"last_login_bonus_date":"2026-12-23","login_bonus_consecutive_days":2}' http://127.0.0.1:19090/admin/users/123
curl -X PUT -d '{"quest_in_progress":{"quest_id":10,"started_at":"2026-12-24T12:00:00+09:00"}}' http://127.0.0.1:19090/admin/users/123
curl -X PUT -d '{"limited_items":[{"limited_item_id":1,"status":"reserved"}]}' http://127.0.0.1:19090/admin/users/123
curl 'http://127.0.0.1:19090/admin/tokens?status=valid&page=1&page_size=100'
curl http://127.0.0.1:19090/admin/state
curl -X POST http://127.0.0.1:19090/admin/reset
```
