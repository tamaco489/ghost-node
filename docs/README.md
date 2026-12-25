# ghost-node

[English](./README.md) | [日本語](./README.ja.md)

## About this repository

An HTTP server written in C++ that serves as a target for load testing tools.

Its behavior is known in advance. Putting load on it and comparing the results with what the tool reports shows whether the load testing tool measures correctly.

> [!NOTE]
> This project is under development. The only endpoints are the ones in the table under [Usage](#usage).

## Goals

- **Act as a yardstick for measurements**: provide endpoints with four characteristics (fast, slow, failing, and contended) and check that the measured values match the expected ones
- **Learn how servers work**: build and verify sockets, event-driven I/O, HTTP/1.1, transactions, and row locks

## Out of scope

- Production use
- Real authentication and integration with external services
- TLS
- Real-time communication over WebSocket or UDP

## Technologies

| Item        | Details                                                           |
| ----------- | ----------------------------------------------------------------- |
| Language    | C++20 (Go only for the tool that converts data to SQL)            |
| Build       | CMake, Ninja, Clang                                               |
| Libraries   | nlohmann/json, libpq                                              |
| Protocol    | REST over HTTP/1.1 with JSON                                      |
| Database    | PostgreSQL 18                                                     |
| Environment | Linux containers (run through Docker Compose, including on macOS) |
| Testing     | GoogleTest, libcurl                                               |
| Linting     | clang-format, clang-tidy, golangci-lint, actionlint, zizmor       |
| CI          | GitHub Actions                                                    |

## Usage

You need Docker, [just](https://just.systems/), and Go at the version in [.tool-versions](../.tool-versions). Go is used to load the data before running the server, and by the scenario tests (`just test-scenario`). First, copy `.env.example` to `.env` and set `POSTGRES_PASSWORD`.

```sh
just build        # build
just test-unit    # run the unit tests
just db-up        # start PostgreSQL
just db-load all  # load the data (once, before the first start)
just up           # start PostgreSQL and the server, and wait until they accept connections
just down         # stop both (data is kept)
```

The server listens on `127.0.0.1:18080` for load and on `127.0.0.1:19090` for administration. Run `just server-logs` to see its logs. Run `just` to list the other commands.

At startup, the server reads the master data from PostgreSQL and opens 33 connections (one per worker thread) before it accepts requests. If the data has not been loaded or any connection cannot be opened, it logs the reason and exits. For this reason, load the data with `just db-load all` before the first start. The master data is read only at startup, so restart the server after reloading the data. The server reads where to connect from the following environment variables, and if any are missing, it prints their names and exits. When you run it with `just`, [compose.yaml](../compose.yaml) sets them.

| Environment variable | Details       |
| -------------------- | ------------- |
| `GHOST_DB_HOST`      | Host          |
| `GHOST_DB_PORT`      | Port          |
| `GHOST_DB_USER`      | User          |
| `GHOST_DB_PASSWORD`  | Password      |
| `GHOST_DB_NAME`      | Database name |

If PostgreSQL stops after startup, the server keeps running. A request that uses a lost connection gets a 500, and the server reconnects before the next use of that connection.

| Endpoint                                                | Port           | Details                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                        |
| ------------------------------------------------------- | -------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `GET /v1/health`                                        | Load           | Returns `{"status":"ok"}`                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                      |
| `GET /v1/master/version`                                | Load           | Returns the master data version (12 characters) as `version` and the time it was loaded as `updated_at`. Needs no authentication, and the response comes from the data read at startup, without using PostgreSQL                                                                                                                                                                                                                                                                                                                                                                                                                                               |
| `GET /v1/master/items`                                  | Load           | Returns all items in `data`, in ascending order of ID, in the same shape as one item below. There is no paging. The `ETag` is the master data version in double quotes. If `If-None-Match` matches (any one of multiple values, or `*`), it returns 304 with the same `ETag` and no body. The response comes from the data read at startup, without using PostgreSQL                                                                                                                                                                                                                                                                                           |
| `GET /v1/master/items/{item_id}`                        | Load           | Returns one item of the master data as JSON. The response comes from the data read at startup, without using PostgreSQL. Returns 400 if `item_id` is not an integer of 1 or greater, and 404 if there is no such item                                                                                                                                                                                                                                                                                                                                                                                                                                          |
| `GET /v1/master/quests`                                 | Load           | Returns all quests in `data`, in ascending order of ID. Each has `id`, `name`, `stamina_cost`, and `drops` (`item_id`, `probability` from 0 to 1, `min_quantity`, and `max_quantity`). It has no `ETag`. The response comes from the data read at startup, without using PostgreSQL                                                                                                                                                                                                                                                                                                                                                                            |
| `GET /v1/notices`                                       | Load           | Returns the published notices in `data`, newest first (in descending order of ID for the same time). Each has `id`, `title`, `body`, and `published_at`. A notice is published once the server's current time reaches `published_at`. The `ETag` is the first 12 digits of the SHA-256 of the response body in double quotes, and if `If-None-Match` matches, it returns 304 with the same `ETag` and no body. Needs no authentication, and there is no paging. The response comes from the data read at startup, without using PostgreSQL                                                                                                                     |
| `GET /v1/events`                                        | Load           | Returns the events being held in `data`, in ascending order of start time (then of ID). Each has `id`, `name`, `type` (`ranking`, `raid`, or `limited_sale`), `starts_at`, and `ends_at`. An event is held from `starts_at` until just before `ends_at` by the server's current time, and `data` is empty if there are none. It has no `ETag`. Needs no authentication, and there is no paging. The response comes from the data read at startup, without using PostgreSQL                                                                                                                                                                                     |
| `GET /v1/users/me`                                      | Load           | Returns the profile of the user the token belongs to (`id`, `name`, `level`, and `created_at`) as JSON. Send the token as `Authorization: Bearer user-{user_id}`. Returns 401 (`unauthorized`) if the header is missing or malformed or there is no such user, and 401 (`token_expired`) if the token has expired                                                                                                                                                                                                                                                                                                                                              |
| `GET /v1/users/me/wallet`                               | Load           | Returns the currencies of the user the token belongs to (`paid_gems`, `free_gems`, and `coins`). The token and the 401 responses are the same as for `GET /v1/users/me`                                                                                                                                                                                                                                                                                                                                                                                                                                                                                        |
| `GET /v1/users/me/stamina`                              | Load           | Returns the stamina of the user the token belongs to. `current` includes the recovery up to the current time of the server: 1 every `recover_interval_seconds` (300 seconds), never above `max` (100) through time alone. `next_recover_at` is when the next 1 recovers, or `null` if `current` is 100 or more. The token and the 401 responses are the same as for `GET /v1/users/me`                                                                                                                                                                                                                                                                         |
| `GET /v1/users/me/histories`                            | Load           | Returns the history of the user the token belongs to (`id`, `type`, `summary`, and `created_at`) in `data`, newest first, with `pagination`. Query: `type` (`gacha`, `paid_currency_purchase`, `limited_item_purchase`, or `synthesis`; all if omitted), `page` (1 or greater; default 1), and `page_size` (1 to 100; default 20). Later pages are slower                                                                                                                                                                                                                                                                                                      |
| `GET /v1/users/me/inventory`                            | Load           | Returns the inventory of the user the token belongs to (`item_uid`, `item_id`, `quantity`, and `acquired_at`) in `data`, in ascending order of `item_id` and then `item_uid`, with `pagination`. Query: `category` (`weapon`, `armor`, `material`, or `consumable`; all if omitted), `page` (1 or greater; default 1), and `page_size` (1 to 100; default 20)                                                                                                                                                                                                                                                                                                  |
| `POST /v1/auth/token/refresh`                           | Load           | Sets the access token to expire 24 hours after the server's current time, and returns `access_token` and `expires_at`. Returns 400 for an invalid body, 401 (`unauthorized`) for a malformed token or unknown user, and 401 (`refresh_token_expired`) for an expired token                                                                                                                                                                                                                                                                                                                                                                                     |
| `GET /v1/limited-items/{limited_item_id}`               | Load           | Returns the price (`price_paid_gems`), stock (`stock_total`), number reserved (`reserved_count`, including purchased ones), number sold (`sold_count`), number left (`remaining`, the stock minus the number reserved), and sale period (`sale_starts_at` and `sale_ends_at`) of one limited item, with `id`, `item_id`, and `my_status`, the state of the user of the token (`none`, `reserved`, or `purchased`). It also returns items outside their sale period. Authentication is the same as for `GET /v1/users/me`. Returns 400 if `limited_item_id` is not an integer of 1 or more, and 404 (`limited_item_not_found`) if there is no such limited item |
| `POST /v1/limited-items/{limited_item_id}/reservations` | Load           | Reserves one limited item for the user of the token, and returns 201 with `reservation_id`, `limited_item_id`, and `reserved_at`. Each user can reserve an item once and cannot cancel. Authentication is the same as for `GET /v1/users/me`. Returns 400 if `limited_item_id` is not an integer of 1 or more, and 404 (`limited_item_not_found`) if there is no such limited item. Returns 409 when it is outside the sale period (`not_on_sale`), already reserved (`already_reserved`), or out of stock (`out_of_stock`), checked in this order                                                                                                             |
| `GET /v1/guilds/{guild_id}`                             | Load           | Returns the state of one guild: `id`, `name`, `capacity`, `member_count`, `members`, and `shared_coins`. `members` has `user_id`, `name`, and `joined_at`, in ascending order of `joined_at` then `user_id`, up to the first 100. Authentication is the same as for `GET /v1/users/me`. Returns 400 if `guild_id` is not an integer of 1 or more, and 404 (`guild_not_found`) if there is no such guild                                                                                                                                                                                                                                                        |
| `POST /v1/guilds/{guild_id}/join`                       | Load           | Makes the user of the token join the guild, and returns 200 with `guild_id`, `member_count`, `capacity`, and `joined_at`. A user can be in only one guild and cannot leave. Authentication is the same as for `GET /v1/users/me`. Returns 400 if `guild_id` is not an integer of 1 or more, and 404 (`guild_not_found`) if there is no such guild. Returns 409 when the user is already in a guild (`already_in_guild`) or the guild is full (`guild_full`), checked in this order                                                                                                                                                                             |
| `POST /v1/rooms`                                        | Load           | Creates a room whose owner and first member is the user of the token, and returns 201 with `id`, `owner_user_id`, `capacity`, `members`, `server_address` (such as `game-07.example.internal:7777`), and `created_at`. `capacity` in the body is an integer from 2 to 8 (default 4), and an empty body is the same as `{}`. Authentication is the same as for `GET /v1/users/me`. Returns 400 for an invalid body, 409 (`already_in_room`) if the user is already in a room, and 503 (`room_server_unavailable`) if the room allocation fails                                                                                                                  |
| `GET /v1/rooms/{room_id}`                               | Load           | Returns the state of one room in the same form as the response of `POST /v1/rooms`. `members` has `user_id`, `name`, and `joined_at`, in ascending order of `joined_at` then `user_id`. Authentication is the same as for `GET /v1/users/me`. Returns 400 if `room_id` is not an integer of 1 or more, and 404 (`room_not_found`) if there is no such room                                                                                                                                                                                                                                                                                                     |
| `POST /v1/rooms/{room_id}/join`                         | Load           | Makes the user of the token join the room, and returns 200 with the state of the room. A user can be in only one room and cannot leave. Authentication is the same as for `GET /v1/users/me`. Returns 400 if `room_id` is not an integer of 1 or more, and 404 (`room_not_found`) if there is no such room. Returns 409 when the user is already in a room (`already_in_room`) or the room is full (`room_full`), checked in this order                                                                                                                                                                                                                        |
| `GET /metrics`                                          | Administration | Returns the request counts, request durations, and connection counts of the load port, in the Prometheus text format                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           |
| `PUT /admin/clock`                                      | Administration | Sets the server's current time. `mode` is `fixed` (stops at `now`), `offset` (moves forward by `advance_seconds` and keeps running), or `real` (returns to real time). Returns the new time                                                                                                                                                                                                                                                                                                                                                                                                                                                                    |
| `PUT /admin/random`                                     | Administration | Restarts the random numbers from `seed` (an integer from 0 to 2^53 − 1). Returns 204                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           |
| `PUT /admin/latency`                                    | Administration | Sets the delay (`min_ms` to `max_ms`) and the rate of closing the connection without a response (`reset_rate`) for one load endpoint. Returns the new settings                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                 |
| `PUT /admin/faults`                                     | Administration | Sets the delay (`latency_ms`), the failure rate (`error_rate`), the timeout rate (`timeout_rate`), and how many of the next calls must fail (`fail_next`) for one call target (`target`). Returns the new settings, where `fail_next` is the remaining count                                                                                                                                                                                                                                                                                                                                                                                                   |
| `PUT /admin/limited-items/{limited_item_id}`            | Administration | Sets the stock (`stock_total`), price (`price_paid_gems`), and sale period (`sale_starts_at` and `sale_ends_at`) of one limited item. If `clear_records` is `true`, also deletes its reservation and purchase records. Returns the new values                                                                                                                                                                                                                                                                                                                                                                                                                  |
| `PUT /admin/users/{user_id}`                            | Administration | Sets when the tokens of a user expire (`access_token_expires_at` and `refresh_token_expires_at`). Returns the new state                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                        |
| `GET /admin/tokens`                                     | Administration | Returns the access token and refresh token of each user, with their expiry times, in `data` in ascending order of `user_id`, with `pagination`. Query: `status` (`valid`, `expired`, or `all`; default `all`), `page` (1 or greater; default 1), and `page_size` (1 to 10000; default 1000)                                                                                                                                                                                                                                                                                                                                                                    |
| `POST /admin/reset`                                     | Administration | Restores what `targets` lists (`limited_items`, `guilds`, `rooms`, `clock`, `random`, `latency`, and `faults`) to its initial state. Without `targets` or without a body, restores all of them. Returns 204                                                                                                                                                                                                                                                                                                                                                                                                                                                    |
| `GET /admin/state`                                      | Administration | Returns the current settings without changing them: `clock`, `seed` (the last seed set; default 42), `faults` (every call target), and `latencies` (only the endpoints changed from their defaults; empty if none). Each item has the same form as the response of `PUT /admin/clock`, `PUT /admin/faults`, or `PUT /admin/latency`. Always returns 200                                                                                                                                                                                                                                                                                                        |

Other paths return 404. In the metrics, a request whose connection closed before the response was fully written is counted with `status="499"`.

The administration endpoints that change settings take a JSON object. The clock, random number, latency, and fault settings apply to the whole server until it restarts. Changes to limited items and users are written to PostgreSQL, so they remain after a restart. An invalid value, an unknown field, or a field that does not match `mode` returns 400 and changes nothing. In `/admin/latency`, write `endpoint` as it appears in the table above, such as `GET /v1/health`; an endpoint that does not exist on the load port returns 404. The delay applies only to successful responses and 304, except that for `POST /v1/auth/token/refresh` it also applies to `refresh_token_expired` and to the 401 returned when there is no such user, and for the reservation, guild join, and room join endpoints it also applies to 409. `reset_rate` applies to every request to that endpoint. For `/admin/clock`, `now` is a date and time with a UTC offset, in the years 1970 to 8999. `advance_seconds` is from 0 to 315360000, and repeated `offset` requests add up.

The default delay is 0 for most endpoints. For `GET /v1/users/me/histories` it is 5 ms + page number × 2 ms. In `/admin/latency`, this is 5 ms for `min_ms` and `max_ms`, and 2 ms for `per_unit_ms`. The part proportional to the page number is at most 500 ms. `per_unit_ms` (an integer from 0 to 1000) can be set only for this endpoint; for any other endpoint it returns 400.

`GET /v1/users/me/histories` and `GET /v1/users/me/inventory` use the same authentication and 401 responses as `GET /v1/users/me`. `pagination` has `page`, `page_size`, and `total_count` (the count after filtering). A page beyond the last returns 200 with an empty `data`. An unknown `type` or `category`, a value out of range, or a repeated parameter returns 400.

The values of `target` in `/admin/faults` and their defaults are as follows. Omitted fields are left unchanged. `latency_ms` needs both `min` and `max`, each an integer from 0 to 60000. `error_rate` and `timeout_rate` are from 0 to 1, and a sum above 1 returns 400. Only `payment` accepts `timeout_rate`; for the other targets, it returns 400 even if it is 0. `fail_next` is from 0 to 10^9, and takes priority over the rates while any remain.

| `target`         | Delay (ms)  | `error_rate` | `timeout_rate` |
| ---------------- | ----------- | ------------ | -------------- |
| `payment`        | 200 to 800  | 0.02         | 0.005          |
| `store`          | 300 to 1500 | 0.01         | 0              |
| `room_allocator` | 100 to 500  | 0            | 0              |
| `database`       | 0           | 0            | 0              |

`payment` and `store` have settings and responses, but no endpoint uses them yet. The `database` fault applies once to each request that uses PostgreSQL after authentication, as `GET /v1/users/me` and the reservation endpoint do. A failure returns 500 (`internal_error`) without doing that work. The delay is spent after authentication and before that work. It holds neither a connection nor a worker, so other requests do not slow down. The reservation endpoint fails before locking the stock row, so it does not wait for the delay inside the lock. The fault does not apply to requests that end with 401 or 400, endpoints that do not use PostgreSQL, `POST /v1/auth/token/refresh`, or the administration endpoints, and these do not reduce `fail_next` either. In `POST /v1/rooms`, it applies only after the room allocation succeeds. Injected failures are counted in the metric `ghost_node_fault_injections_total{target="database",kind="error"}`.

The `room_allocator` fault applies once to each `POST /v1/rooms` request that passes authentication and the body check and whose user is not in a room yet. Its delay is spent outside any transaction, holding neither a connection nor a worker. A failure returns 503 (`room_server_unavailable`) without creating a room. Injected failures are counted in the metric `ghost_node_fault_injections_total{target="room_allocator",kind="error"}`.

`/admin/limited-items` and `/admin/users` leave omitted fields unchanged, including those omitted inside `wallet`, and return 404 if the target does not exist. `stock_total` is an integer from 0 to 10^9, `price_paid_gems` and the three fields of `wallet` are integers from 0 to 10^15, `current` of `stamina` is an integer from 0 to 10^9, and dates and times need a UTC offset and must be in the years 1970 to 8999; anything else returns 400. A change that would make the sale start at or after its end returns 400, and one that would make the stock smaller than the number of reservations returns 409. `/admin/reset` restores limited items to the master data loaded with `just db-load` and deletes the reservation and purchase records. It restores guilds by deleting all members, setting `member_count` to 0, and setting `shared_coins` to its initial value; it does not restore `capacity`. It deletes all rooms and their members. A room creation that is not committed yet is not deleted, and the room remains if it is committed after the reset. It does not restore the state of users.

`stamina` needs both `current` and `updated_at`, the time from which recovery is calculated. The `stamina` in the response is the stored value. `GET /v1/users/me/stamina` returns the value with the recovery up to now.

`/admin/state` lists `faults` and `latencies` in ascending order of `target` and `endpoint`. `fail_next` in `faults` is the remaining count. Reading does not decrease it or advance the random numbers, so the results of the same seed stay the same.

`/admin/tokens` splits users by the expiry of the access token: a user is expired if the server's current time is at or after it, and valid otherwise. The time is read once per request. Each item has `user_id`, `access_token` (`user-{user_id}`), `access_token_expires_at`, `refresh_token` (`refresh-{user_id}`), and `refresh_token_expires_at`, with times in UTC to the millisecond. `pagination` has `page`, `page_size`, and `total_count`. A page beyond the last returns 200 with an empty `data`. An unknown `status`, a value out of range, or a repeated parameter returns 400.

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

`POST /v1/auth/token/refresh` takes the refresh token in the body, without `Authorization`. It shortens access token expirations, which are in 2099 for valid tokens in the loaded data, to 24 hours from now. Load the data again after a load test that includes refreshes.

```sh
curl -X POST -d '{"refresh_token":"refresh-123"}' http://127.0.0.1:18080/v1/auth/token/refresh
```

`POST /v1/limited-items/{limited_item_id}/reservations` makes every user compete for a single stock row. The injected delay is spent while holding the lock on that row, so reservations of the same limited item run one at a time, and responses slow down in proportion to the number waiting. This delay defaults to 10 milliseconds, and its maximum is 200 milliseconds. Other load endpoints do not wait for this lock. Neither does `GET /v1/limited-items/{limited_item_id}` for the same item; it returns the values as of the reservations committed so far.

```sh
curl -X POST -H 'Authorization: Bearer user-123' http://127.0.0.1:18080/v1/limited-items/1/reservations
```

`POST /v1/guilds/{guild_id}/join` makes every user compete for the row of one guild, which has a capacity. It waits while holding the lock on that row, before checking whether the user is already in a guild and whether the guild is full, and also waits on 409. It does not wait on 400, 401, and 404. Its default delay is 10 milliseconds and its maximum is 200 milliseconds. `GET /v1/guilds/{guild_id}` does not lock the row and has no default delay.

```sh
curl -H 'Authorization: Bearer user-123' http://127.0.0.1:18080/v1/guilds/1
curl -X POST -H 'Authorization: Bearer user-123' http://127.0.0.1:18080/v1/guilds/1/join
```

`POST /v1/rooms` waits for the room allocation (`room_allocator` in `/admin/faults`, 100 to 500 milliseconds by default) without holding a connection or a worker, so other requests do not slow down. It does not call the allocation, and does not wait, if the user is already in a room. If the user joins another room during the wait, it returns 409 (`already_in_room`) without creating a room. `POST /v1/rooms/{room_id}/join` makes users compete for the row of one room, which has a capacity. It waits while holding the lock on that row, before checking whether the user is already in a room and whether the room is full, and also waits on 409. It does not wait on 400, 401, and 404. Its default delay is 5 milliseconds and its maximum is 200 milliseconds. `GET /v1/rooms/{room_id}` does not lock the row and has no default delay.

```sh
curl -X POST -H 'Authorization: Bearer user-123' -d '{"capacity":2}' http://127.0.0.1:18080/v1/rooms
curl -H 'Authorization: Bearer user-123' http://127.0.0.1:18080/v1/rooms/1
curl -X POST -H 'Authorization: Bearer user-124' http://127.0.0.1:18080/v1/rooms/1/join
```

### Loading the data

Start PostgreSQL, load the data, and then start the server. Loading fails without changing anything while the server is running, so stop a running server with `just server-down` first.

```sh
just db-up        # start PostgreSQL
just db-load all  # recreate the tables and load the data
just server-up    # start the server (and PostgreSQL, if it is not running)
```

`just db-load` drops and recreates the tables of the chosen target. If it fails because of an SQL error, the database returns to its previous state. If you interrupt it, run it again. Use `all` the first time. Shared tables are mainly the ones in which multiple users compete for the same rows.

Every target resets the shared tables to their initial state. `master` leaves the user tables unchanged. If user data refers to an ID that is missing from the master data, or exceeds a quantity limit, loading fails without changing anything and reports what does not match and how many rows are affected. In that case, run `just db-load all`, which also resets the user data.

| Target   | Tables recreated                |
| -------- | ------------------------------- |
| `all`    | All tables                      |
| `master` | Master tables and shared tables |
| `users`  | User tables and shared tables   |

## Asking Claude

Claude can be asked to work from the GitHub web UI. Only the repository owner can start it.

- **`@claude` in a comment**: write `@claude` in a comment on an issue or a pull request, and Claude answers questions and reviews. It accepts fixes only on an open pull request whose branch is in this repository and is named `<type>/issue-<number>/<name>`. It adds commits to that branch.
- **Automatic implementation**: set an issue to In progress, and Claude implements it and opens a draft pull request. If it cannot, it comments the reason on the issue and moves it back to Todo. Issues whose title starts with `[main]` are not implemented.
- **Where Claude can make changes**: only `libs/`, `tests/`, `db/`, `tools/`, `scripts/`, and `docs/`.
- **Before merging**: Claude does not run the build, lint, or tests. Check a pull request from an automatic implementation locally before merging it.
