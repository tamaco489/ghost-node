# Administration API

[English](./admin.md) | [日本語](./admin.ja.md)

How the endpoints served on the administration port and their settings behave, with example requests.

## Endpoints

The paths, fields, ranges, and status codes are in the OpenAPI definition, [admin.openapi.yaml](./admin.openapi.yaml). The descriptions in the definition are in Japanese. See the [Load API](./load.md#endpoints) for how to read it in a browser.

## Settings and responses

The format of error responses and the common errors are the same as in the [Load API](./load.md).

The clock, random number, latency, and fault settings apply to the whole server until it restarts. Changes to limited items, raids, and users are written to PostgreSQL, so they remain after a restart. An invalid value or an unknown field returns 400 and changes nothing.

In `/admin/latency`, write `endpoint` as the method and path in the [definition](./load.openapi.yaml) of the Load API, such as `GET /v1/health`. The delay applies only to successful responses and 304, except that for `POST /v1/auth/token/refresh` it also applies to `refresh_token_expired` and to the 401 returned when there is no such user, and for the reservation, guild join, attack, score, and room join endpoints it also applies to 409, for the guild donation endpoint it also applies to 409 and 422, for the endpoint that buys a limited item it also applies to 409 and 422 except those caused by `Idempotency-Key`, and for the endpoint that uses an inventory entry it also applies to 404 and 422, for the endpoint that deletes one it also applies to 404, and for the two synthesis endpoints it also applies to 422, and for the gacha endpoint it also applies to the 422 `insufficient_gems`, and for the friend request endpoint it also applies to 409 and 422, and for the endpoint that creates a room it also applies to 409 and 503 after waiting for the room allocation, and for starting a quest it also applies to 409 and 422, and for finishing one it also applies to 409. For the receipt endpoint it also applies to 409 and 503 after waiting for the store, and to the 500 of an injected `database` failure. For the endpoint that buys paid gems it also applies to 500, 502, and 504 after waiting for the payment. `reset_rate` applies to every request to that endpoint.

`/admin/latency` also has the following rules.

- **Successful responses without the delay**: for `GET /v1/rankings/{event_id}`, the delay applies only to the one request that aggregates, not to cached responses. For `POST /v1/login-bonus`, it applies only to the first request of the day. It also does not apply when a retry with the same `Idempotency-Key` gets the previous response.
- **How closed connections are counted**: connections closed by `reset_rate` are counted in the metric `ghost_node_fault_injections_total{target="connection",kind="reset"}`. In the request counts, they have `status="499"`.

The default delay is 0 for many endpoints. The defaults of the seven endpoints that create contention (limited item reservations and purchases, guild joins and donations, raid attacks, score submissions, and room joins), `GET /v1/rankings/{event_id}`, and `GET /v1/rankings/{event_id}/me` are in the [Load API](./load.md#contention-and-example-requests). For `GET /v1/users/me/histories` it is 5 ms + page number × 2 ms. In `/admin/latency`, this is 5 ms for `min_ms` and `max_ms`, and 2 ms for `per_unit_ms`. The part proportional to the page number is at most 500 ms. For `POST /v1/presents/receive-all` the default is the number of presents to receive × 5 ms. The default is 50 to 150 ms for `POST /v1/synthesis`, and `count` × 30 ms for `POST /v1/synthesis/bulk`. For `POST /v1/login-bonus` the default is 80 ms, and it applies only to the first request of the day. For `POST /v1/gacha/{gacha_id}/draws` the default is 30 to 100 ms. For `POST /v1/quests/{quest_id}/finish` the default is 10 to 30 ms. Even with `per_unit_ms`, the delay set by `/admin/latency` is at most 60 seconds in total.

The values of `target` in `/admin/faults` and their defaults are as follows. `fail_next` takes priority over the rates while any remain.

| `target`         | Delay (ms)  | `error_rate` | `timeout_rate` |
| ---------------- | ----------- | ------------ | -------------- |
| `payment`        | 200 to 800  | 0.02         | 0.005          |
| `store`          | 300 to 1500 | 0.01         | 0              |
| `room_allocator` | 100 to 500  | 0            | 0              |
| `database`       | 0           | 0            | 0              |

The `database` fault applies once to each request that uses PostgreSQL after authentication, as `GET /v1/users/me` and the reservation endpoint do. A failure returns 500 (`internal_error`) without doing that work. The delay is spent after authentication and before that work. It holds neither a connection nor a worker, so other requests do not slow down. The endpoints that reserve and buy a limited item fail before locking the stock row, so they do not wait for the delay inside the lock. The fault does not apply to requests that end with 401 or 400, requests answered from `Idempotency-Key` alone, the 404 of the synthesis and gacha endpoints, of starting and finishing a quest, of sending a score, and of `GET /v1/rankings/{event_id}/me`, endpoints that do not use PostgreSQL, `POST /v1/auth/token/refresh`, or the administration endpoints, and these do not reduce `fail_next` either. It applies only after the room allocation succeeds in `POST /v1/rooms`, after the payment succeeds in `POST /v1/shop/paid-currency/purchases`, and after the store verification succeeds in `POST /v1/shop/receipts/verify`. In `GET /v1/rankings/{event_id}`, it applies only to the one request that aggregates, not to cached responses or 404. Injected failures are counted in the metric `ghost_node_fault_injections_total{target="database",kind="error"}`.

The `room_allocator` fault applies once to each `POST /v1/rooms` request that passes authentication and the body check and whose user is not in a room yet. Its delay is spent outside any transaction, holding neither a connection nor a worker. A failure returns 503 (`room_server_unavailable`) after the delay, without creating a room. The delay of `/admin/latency` is added to this delay. Injected failures are counted in the metric `ghost_node_fault_injections_total{target="room_allocator",kind="error"}`.

The `payment` fault applies once to each `POST /v1/shop/paid-currency/purchases` request that is a new purchase and passes authentication and the checks of the body, the `Idempotency-Key`, and the product. A failure returns 502 (`payment_gateway_error`) after the delay. If the request hits `timeout_rate` or the chosen delay is 3 seconds or longer, the endpoint waits 3 seconds and returns 504 (`payment_gateway_timeout`). With a delay of 3 seconds or longer, it returns 504 even while `fail_next` remains, and `fail_next` is also reduced by 1. The delay of `/admin/latency` is added to this delay. It is not compared with the 3 seconds, so a 504 can take longer than 3 seconds. Injected failures are counted in the metric `ghost_node_fault_injections_total{target="payment",kind="error"}`, and timeouts with `kind="timeout"`.

The `store` fault applies once to each `POST /v1/shop/receipts/verify` request that passes authentication and the body check and whose receipt has not been used yet. A failure returns 503 (`store_unavailable`) after the delay. The delay of `/admin/latency` is added to this delay. Injected failures are counted in the metric `ghost_node_fault_injections_total{target="store",kind="error"}`.

On macOS, run `just verify-fault-rate` to check that the configured error and timeout rates and `fail_next` counts appear as set in the responses and the metrics. It sends 10000 requests several times to each of `payment`, `store`, and `database` with fixed seeds. It also sends 10000 concurrent requests once to `payment` with only `timeout_rate` set, and checks the number of 504 responses. It starts a separate, disposable PostgreSQL and server, so the running server and the data you have loaded do not change. The results are saved in `tmp/logs/verify-fault-rate/`, and the exit code is 1 if any value does not match.

`/admin/reset` restores limited items to the master data loaded with `just db-load` and deletes the reservation and purchase records. It restores guilds by deleting all members, setting `member_count` to 0, and setting `shared_coins` to its initial value; it does not restore `capacity`. It also deletes all friend requests, but keeps the friendships. It deletes all records of used receipts, but does not take back the granted paid gems. It deletes all rooms and their members. A room creation that is not committed yet is not deleted, and the room remains if it is committed after the reset. It does not restore the state of users. It also restores raids to the initial maximum HP in the master data, with the full remaining HP and no attack or defeat records. `rankings` deletes the ranking scores and copies them again from the initial scores loaded with `just db-load`, and also clears the cache of the top list. This writes more than ten thousand rows, so it takes longer than the other targets. For `idempotency`, it deletes all `Idempotency-Key` records, which are used to recognize retried requests. This includes requests still in progress, so even those that would have succeeded are undone and return 500.

Use `quest_in_progress` of `/admin/users` to put load only on finishing a quest, without sending requests to start.

`limited_items` of `/admin/users` also keeps the reserved and sold counts in step; `purchased` counts in both. It locks the stock rows, so it waits for reservations and purchases of the same limited items to finish. Use it to put load only on buying, without sending requests to reserve.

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
