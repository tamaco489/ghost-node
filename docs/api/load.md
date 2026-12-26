# Load API

[English](./load.md) | [日本語](./load.ja.md)

How the endpoints served on the load port behave, with example requests.

## Endpoints

The paths, fields, ranges, and status codes are in the OpenAPI definition, [load.openapi.yaml](./load.openapi.yaml). The descriptions in the definition are in Japanese.

You can read the definition in a browser with Swagger UI, together with the one for the [Administration API](./admin.md). It needs only Docker and [just](https://just.systems/). The server does not have to be running.

```sh
just api-docs-up    # start Swagger UI
just api-docs-down  # stop it
```

After it starts, open <http://127.0.0.1:18081> and switch between `load` and `admin` in the list at the top. After editing a definition, reload the page. The page has no button for sending requests, because the server does not return CORS headers and the browser could not read the responses.

Paths and methods that are not in the definition return 404, 405, or 501 as in the table below. In the metrics, a request whose connection closed before the response was fully written is counted with `status="499"`.

The body of an error response has the form `{"error":{"code":"...","message":"..."}}`. The errors common to all endpoints are as follows, and they are the same on the administration port.

| Status | `code`                       | Returned when                                                                                                                                                                               |
| ------ | ---------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 400    | `bad_request`                | The request or the percent-encoding in the path is malformed                                                                                                                                |
| 400    | `invalid_parameter`          | For an endpoint that reads the body: the body is not a JSON object, repeats a field name, is nested more than 16 levels deep, or has more than 10000 values (arrays and objects also count) |
| 404    | `route_not_found`            | No path matches                                                                                                                                                                             |
| 405    | `method_not_allowed`         | The path matches, but the method does not. `Allow` lists the methods that can be used                                                                                                       |
| 411    | `length_required`            | The body was sent as chunked. `Content-Length` is required                                                                                                                                  |
| 413    | `body_too_large`             | The body is larger than 1 MiB                                                                                                                                                               |
| 414    | `uri_too_long`               | The request line and headers together exceed 16 KiB, and the request line alone exceeds 8 KiB                                                                                               |
| 431    | `headers_too_large`          | The request line and headers together exceed 16 KiB, and the request line is 8 KiB or less                                                                                                  |
| 500    | `internal_error`             | The request failed, for example because of a PostgreSQL failure (including one injected with `/admin/faults`)                                                                               |
| 501    | `method_not_implemented`     | The method is not a standard one. Returned before 404, even if the path does not exist                                                                                                      |
| 505    | `http_version_not_supported` | The version is not HTTP/1.1                                                                                                                                                                 |

For 400 `bad_request`, 411, 413, 414, 431, and 505, the response has `Connection: close`, and the connection is closed after it. Other errors, such as 400 `invalid_parameter`, do not close it.

Send the token as `Authorization: Bearer user-{user_id}`. The load endpoints ignore unknown fields in the body. The administration endpoints return 400 for them.

If a PostgreSQL row lock cannot be acquired within 5 seconds, the request returns 500 (`internal_error`). Up to 4096 connections can be open on the load port and 64 on the administration port. A connection beyond the limit is closed immediately without a response; those on the load port are counted in the metric `ghost_node_http_connections_rejected_total`. On both ports, a connection is closed if the next request does not arrive within 120 seconds.

Once a request has been fully received and its processing has started, it is processed to the end even if the client disconnects before the response, and only the response is discarded. The closed connection stops counting toward the connection limit immediately, but the request remains, and if it uses a row lock or a worker, it keeps using it until it finishes. There is no limit on the total number of requests in progress, so a client that repeatedly disconnects and reconnects can push it above the connection limit. However, each group of workers has its own queue, and when a queue is full, new requests that use that group return 500 (`internal_error`). After a load that disconnects partway, wait for the remaining requests to finish before starting the next measurement. The number of requests in progress is not shown in `GET /metrics`, but a disconnected request is counted with `status="499"` when its processing finishes, so you can use whether that count has grown by the number of disconnected requests as a guide. Requests cut off before they were fully received are not counted.

`POST /v1/presents/receive-all` changes the inventory, the wallet, and the presents in one transaction. The part above `max_stack` is discarded, and the present still counts as received. Each unit of an item whose `max_stack` is 1 becomes a separate inventory entry. The delay is decided by the number of presents counted before receiving them, so if the same user sends requests at the same time, a response can have fewer presents (even 0) than its delay suggests.

For `POST /v1/login-bonus`, the day changes at midnight in Japan (UTC+9), by the server's current time. If the last day received is today or later, the bonus counts as already received, so moving the clock back does not give it again. `consecutive_days` goes back to 1 if the user did not receive the bonus on the previous day. The reward depends on `consecutive_days` and repeats every 7 days, but `consecutive_days` keeps counting. The present expires after 30 days. A configured delay also applies only to the first request of the day. It is decided by the state read before locking the user, so if the same user sends requests at the same time, a request can wait and still return `received` as `false`. Only one present is added even then.

`POST /v1/shop/receipts/verify` does not wait for the store when it returns 400 for an invalid body, 422, or 409 for a receipt already used. If the store fails, the endpoint returns 503 (`store_unavailable`) after waiting for the response and records nothing, so the same receipt can be sent again. If the same receipt is sent several times at once, only one succeeds, and the others can return 409 after waiting. The delay of `/admin/latency` is added to the response time of the store, so it also applies to 409 and 503 after waiting, and to the 500 of an injected `database` failure.

The recipe IDs for synthesis are in [recipes.csv](../../db/master/recipes.csv), and the materials are in [recipe_materials.csv](../../db/master/recipe_materials.csv). Each attempt succeeds at random with the success rate of the recipe. Materials are taken from the oldest inventory entries, and the part of the created item above `max_stack` is discarded. Materials, coins, the inventory, and the history change in one transaction, and each attempt, including failures, adds one history entry. The delay is spent before this transaction starts. Setting the same seed with `PUT /admin/random` and sending the same requests one at a time in the same order gives the same results.

```sh
curl -X POST -H 'Authorization: Bearer user-123' -d '{"recipe_id":1}' http://127.0.0.1:18080/v1/synthesis
curl -X POST -H 'Authorization: Bearer user-123' -d '{"recipe_id":1,"count":3}' http://127.0.0.1:18080/v1/synthesis/bulk
```

`POST /v1/shop/paid-currency/purchases` checks whether the body differs for the same `Idempotency-Key` before it checks whether the request is in progress, so a different body returns 422, not 409, even while the request is in progress. It does not wait for the payment on 400, 409, 422, the 404 for an unknown product, or a retry. If the payment fails, the endpoint returns 502 (`payment_gateway_error`) after waiting for the response. If the payment does not respond within 3 seconds, it returns 504 (`payment_gateway_timeout`), and if the grant after the payment fails, 500 (`internal_error`). In all these cases it records nothing and deletes the key, so sending the same key again is processed as a new purchase. However, if PostgreSQL cannot be reached to delete the key, the key stays in progress and keeps returning 409. Restarting the server or restoring `idempotency` with `POST /admin/reset` removes it. If the connection closes while waiting, the purchase is still processed to the end. The delay of `/admin/latency` is added to the payment time without being compared with these 3 seconds, so it also applies to 500, 502, and 504.

Finishing a quest removes the quest in progress and adds the materials in one transaction, and writes no history. Each candidate in `drops` of the master data drops with its `probability`, in a quantity chosen evenly from `min_quantity` to `max_quantity`. The part above `max_stack` is discarded.

The draws are decided by the seed of `PUT /admin/random` and the order in which quests are finished. Sending requests one at a time in the same order with the same seed gives the same materials every time. Rejected requests and requests that fail by the `database` fault do not shift the results. When requests are sent at the same time, which request gets which result is not fixed, and the total of the materials can also change.

On macOS, `just verify-payment-timeout` checks that the purchase endpoint turns a payment timeout into a 504 after 3 seconds, and that other requests do not slow down while it waits. It takes about 3 minutes. The client, k6, runs in a container, so you do not need to install it; its image is downloaded on the first run. `jq` is required on the Mac to read its output. The clock, random numbers, latency, and faults return to their initial state before the check and at the end. All idempotency records are deleted, including those of other users. The balance of user 191 is restored, but one purchase record and one history row remain. The results are kept in `tmp/logs/verify-payment-timeout/`. During the check, do not run other heavy work or connect to the load port from elsewhere.

On macOS, run `just verify-per-unit-latency` to check that the delays of `GET /v1/users/me/histories`, `POST /v1/presents/receive-all`, and `POST /v1/synthesis/bulk` grow as configured, in proportion to the page number, the number of presents, and `count`. It sends requests one at a time, fits a line to the median response times, and checks that the slope is within −3% to +20% of the configured value. It also checks that the delay stops growing at the limits on the delay and on the number of presents, the slope when `per_unit_ms` is doubled, and the slope of the 422 for insufficient materials. To check the length of the delay, it uses a control: a delay as long as the value calculated from the settings that does not depend on the number. It alternates between the two, 100 requests each, and checks that the medians for each number differ by no more than ±5 milliseconds and that no response is earlier than the calculated value. It also checks that the median of the control minus the median with the delay set to 0 is at most the calculated value + 15 milliseconds. It starts a separate, disposable PostgreSQL and server, so the running server and the data you have loaded do not change. The results are saved in `tmp/logs/verify-per-unit-latency/`, and the exit code is 1 if any value does not match or if other heavy processes are running.

## Contention and example requests

`POST /v1/auth/token/refresh` takes the refresh token in the body, without `Authorization`. It shortens access token expirations, which are in 2099 for valid tokens in the loaded data, to 24 hours from now. Load the data again after a load test that includes refreshes.

```sh
curl -X POST -d '{"refresh_token":"refresh-123"}' http://127.0.0.1:18080/v1/auth/token/refresh
```

`POST /v1/limited-items/{limited_item_id}/reservations` makes every user compete for a single stock row. The injected delay is spent while holding the lock on that row, so reservations and purchases of the same limited item together run one at a time, and responses slow down in proportion to the number waiting. This delay defaults to 10 milliseconds, and its maximum is 200 milliseconds. No load endpoints other than the reservation and purchase of the same limited item wait for this lock. However, the seven endpoints that create contention (limited item reservations and purchases, guild joins and donations, raid attacks, score submissions, and room joins) share 16 workers. When 16 or more requests concentrate on one row, all of these workers are occupied, so requests for other rows and for the other contention endpoints also wait for a free worker. The remaining endpoints use separate workers and are not affected. `GET /v1/limited-items/{limited_item_id}` for the same item does not wait for this lock either; it returns the values as of the reservations committed so far.

```sh
curl -X POST -H 'Authorization: Bearer user-123' http://127.0.0.1:18080/v1/limited-items/1/reservations
```

`POST /v1/limited-items/{limited_item_id}/purchases` competes for the same stock row as reservations, and writes the payment, the inventory entry, the purchase record, the number sold, and the history in one transaction. Right after locking the stock row, and before checking anything else, it waits for the injected delay. It also waits on 409 and 422, but not on 400, 401, and 404. Its default delay is 20 milliseconds and its maximum is 200 milliseconds. The rows are locked in the order of the stock, then the user. To send only purchases in a load test, reserve the items first and add gems with `PUT /admin/users/{user_id}`.

Sending a successful purchase again with the same `Idempotency-Key` returns the same body as before without buying again. Such a retry, and the 409 and 422 caused by `Idempotency-Key`, wait for neither the lock on the stock row nor the delay. The key of a failed purchase is not kept, so it can be sent again with the same key. Which of 409 and 422 is checked first, and what happens if PostgreSQL cannot be reached to delete the key, are the same as for buying paid gems.

```sh
curl -X POST -H 'Authorization: Bearer user-123' -H 'Idempotency-Key: purchase-1' http://127.0.0.1:18080/v1/limited-items/1/purchases
```

`POST /v1/guilds/{guild_id}/join` makes every user compete for the row of one guild, which has a capacity. It waits while holding the lock on that row, before checking whether the user is already in a guild and whether the guild is full, and also waits on 409. It does not wait on 400, 401, and 404. Its default delay is 10 milliseconds and its maximum is 200 milliseconds. `GET /v1/guilds/{guild_id}` does not lock the row and has no default delay.

`POST /v1/guilds/{guild_id}/donations` makes every user compete for the single row of the shared coins of a guild. It waits while holding the lock on the guild row, before checking membership and coins, and also waits on 409 and 422. It does not wait on 400, 401, and 404. Its default delay is 5 milliseconds and its maximum is 200 milliseconds. The rows are locked in the order of the guild, then the user.

`POST /v1/gacha/{gacha_id}/draws` spends gems, draws, adds the items to the inventory, and writes the history in one transaction. The `database` fault does not apply, and `fail_next` is not reduced, when it returns 404, returns the previous response, or rejects the request because of `Idempotency-Key`.

- **Gems**: each gacha has separate prices for 1 draw and 10 draws.
- **Draws**: set the seed with `/admin/random` and send the same requests one at a time in the same order, and the same items come out. If requests are sent at the same time, which request gets which items can change.
- **Period**: in the loaded data, 1 is open, 2 has not started, and 3 has ended.
- **Delay**: it waits before locking any row, so other requests do not slow down. It waits only on 200 and the 422 `insufficient_gems`, not on other errors or responses to retried requests. On the 500 of an injected `database` failure, it waits only for the delay set in `/admin/faults`.
- **Retries**: the key of a request that did not succeed is not kept and can be used again. Which of 409 and 422 is checked first, and what happens if PostgreSQL cannot be reached to delete the key, are the same as for buying paid gems.

```sh
curl -X POST -H 'Authorization: Bearer user-123' -H 'Idempotency-Key: draw-1' -d '{"count":10}' http://127.0.0.1:18080/v1/gacha/1/draws
```

`POST /v1/friends/requests` fails in different ways depending on the state of the target. It checks after locking the row of the target user, so simultaneous requests to the same target never exceed the limit of 50. When requests concentrate on the same target, the general workers wait for the row lock, and other endpoints that use the database may also have to wait. If two users send requests to each other, both get 201 as separate requests, and they do not become friends automatically. There is no endpoint to accept or reject a request; delete the sent requests with `POST /admin/reset`. User 1 has 50 friends in the data loaded with `just db-load`, so a request from a user who is not one of them always returns 422.

`POST /v1/rankings/{event_id}/scores` makes every user compete for one row per event. Right after locking the event's row in `ranking_events`, and before checking anything else, it waits for the injected delay, so scores for the same event run one at a time. It waits on 409 as well, but not on 400, 401, or 404. The default is 3 milliseconds, and the maximum is 200 milliseconds. `GET /v1/rankings/{event_id}/me` does not lock; it counts the users ahead on every request, so it slows down in proportion to the number of participants. Its default delay is 20 to 50 milliseconds, and it applies to successful responses only.

`GET /v1/rankings/{event_id}` makes two peaks of latency, one fast and one slow. The result of the aggregation is cached for 30 seconds per event. Only one request right after it expires aggregates again and waits for the injected delay (300 milliseconds by default). Other requests get the old cache in the meantime. When there is no cache, as right after the start or a reset, every request waits for the aggregation to finish. None of these waits holds a connection or a worker. If the aggregation fails, only the request that was aggregating returns 500, and if other requests are waiting, one request aggregates again. The expiry follows the time set with `PUT /admin/clock`, and the cache also counts as expired when the time goes back to before the aggregation.

On macOS, `just verify-ranking-latency` checks that the latency splits into these two peaks. Load the data with `just db-load all` first. It first builds the server from the current sources and starts it. If the sources or other inputs changed, it recreates the running server, so open connections are closed and the clock, random, latency, and fault settings return to their initial state. It takes about three and a half minutes, and checks the interval, ratio, and distribution of the slow responses, the position of the two peaks, the age of `aggregated_at`, and how many requests wait when they are sent at the same time right after the cache expires. If the scores differ from their initial values, it exits without measuring. The clock, random, latency, and fault settings return to their initial state before the check, at the end, and when it is interrupted. The results are kept in `tmp/logs/verify-ranking-latency/`. During the check, do not run other heavy work or send requests to the same endpoint from elsewhere.

```sh
curl -H 'Authorization: Bearer user-123' http://127.0.0.1:18080/v1/guilds/1
curl -X POST -H 'Authorization: Bearer user-123' http://127.0.0.1:18080/v1/guilds/1/join
curl -X POST -H 'Authorization: Bearer user-123' -d '{"target_user_id":456}' http://127.0.0.1:18080/v1/friends/requests
```

`POST /v1/raids/{raid_id}/attacks` makes every user update a single row. Unlike a reservation, writes keep succeeding until the HP reaches 0. The injected delay is spent while holding the lock on the raid row, even when the raid is already defeated. Its default is 5 milliseconds, and its maximum is 200 milliseconds. Each attack leaves one record of the HP it actually removed.

```sh
curl -X POST -H 'Authorization: Bearer user-123' -d '{"damage":100}' http://127.0.0.1:18080/v1/raids/1/attacks
curl -X PUT -d '{"max_hp":1000,"current_hp":1000}' http://127.0.0.1:19090/admin/raids/1
curl -X POST -H 'Authorization: Bearer user-123' -d '{"score":1500}' http://127.0.0.1:18080/v1/rankings/1/scores
curl -H 'Authorization: Bearer user-123' http://127.0.0.1:18080/v1/rankings/1/me
curl -H 'Authorization: Bearer user-123' 'http://127.0.0.1:18080/v1/rankings/1?limit=10'
```

`POST /v1/rooms` waits for the room allocation (`room_allocator` in `/admin/faults`, 100 to 500 milliseconds by default) without holding a connection or a worker, so other requests do not slow down. It does not call the allocation, and does not wait, if the user is already in a room. If the user joins another room during the wait, it returns 409 (`already_in_room`) without creating a room. The delay of `/admin/latency` is added to the time of the allocation, so it also applies to 409 and 503 after waiting. `POST /v1/rooms/{room_id}/join` makes users compete for the row of one room, which has a capacity. It waits while holding the lock on that row, before checking whether the user is already in a room and whether the room is full, and also waits on 409. It does not wait on 400, 401, and 404. Its default delay is 5 milliseconds and its maximum is 200 milliseconds. `GET /v1/rooms/{room_id}` does not lock the row and has no default delay.

The `1` in the examples is the ID of the first room created right after loading the data. IDs do not go back to 1 even after `POST /admin/reset` deletes the rooms. After a reset, replace it with the `id` in the response of the creation; otherwise, the requests return 404 (`room_not_found`).

```sh
curl -X POST -H 'Authorization: Bearer user-123' -d '{"capacity":2}' http://127.0.0.1:18080/v1/rooms
curl -H 'Authorization: Bearer user-123' http://127.0.0.1:18080/v1/rooms/1
curl -X POST -H 'Authorization: Bearer user-124' http://127.0.0.1:18080/v1/rooms/1/join
```
