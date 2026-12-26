# Running the server

[English](./running.md) | [日本語](./running.ja.md)

How the server starts up, how to load the data, and how to use the recipes that measure and verify the server.

## Verification recipes

All of them run on macOS. The durations are rough. "Local DB and server" means the data loaded with `just db-load` and the server started with `just server-up`.

| Recipe                         | What it checks                                                                 | Duration         | Local DB and server                                                                                                                                                                                                  | Details                                                                       |
| ------------------------------ | ------------------------------------------------------------------------------ | ---------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------- |
| `just verify-latency`          | Range and distribution of the injected latency                                 | 5 to 8 minutes   | DB unchanged. The server is recreated if the sources or other inputs changed. Clock, random, and latency settings are reset                                                                                          | [Checking the delays](#checking-the-delays)                                   |
| `just verify-connections`      | Connection reuse, disconnects, limits, and timeouts                            | 2.5 minutes      | DB unchanged. The server is recreated if the sources or other inputs changed. Latency settings are reset                                                                                                             | [Checking how connections behave](#checking-how-connections-behave)           |
| `just verify-ranking-latency`  | The two latency peaks of the top ranking list                                  | 3.5 minutes      | DB unchanged. The server is recreated if the sources or other inputs changed. Clock, random, latency, and fault settings are reset                                                                                   | [Load API](../api/load.md#contention-and-example-requests)                    |
| `just verify-fault-rate`       | Rates and counts of the injected errors and timeouts                           | About 2 minutes  | Both unchanged (starts disposable ones)                                                                                                                                                                              | [Admin API](../api/admin.md#settings-and-responses)                           |
| `just verify-db-load`          | Repeated loading and failed loading                                            | About 2 minutes  | Both unchanged (starts disposable ones)                                                                                                                                                                              | [Loading the data](#loading-the-data)                                         |
| `just verify-user-data`        | Number and distribution of users in the data                                   | About 1 minute   | Both unchanged (starts disposable ones)                                                                                                                                                                              | [Loading the data](#loading-the-data)                                         |
| `just verify-payment-timeout`  | Time until the payment timeout (504) is returned                               | About 3 minutes  | Purchase records and history of user 191 remain, and all `Idempotency-Key` records are deleted. The server is recreated if the sources or other inputs changed. Clock, random, latency, and fault settings are reset | [Load API](../api/load.md#endpoints)                                          |
| `just verify-metrics`          | Counts, durations, injected faults, and accepted connections in `GET /metrics` | About 2 minutes  | DB unchanged. The server is recreated if the sources or other inputs changed. Clock, random, latency, and fault settings are reset. Containers that were not running before it started are removed when it ends      | [Checking the metrics](#checking-the-metrics)                                 |
| `just verify-per-unit-latency` | How the latency grows with the page number or count                            | About 30 minutes | Both unchanged (starts disposable ones)                                                                                                                                                                              | [Load API](../api/load.md#endpoints)                                          |
| `just verify-same-seed`        | Same draw results with a fixed seed and clock                                  | 仮               | Both unchanged (starts disposable ones)                                                                                                                                                                              | [Checking that draws are reproducible](#checking-that-draws-are-reproducible) |

### Sending from the Mac

When requests are sent at the same time from the Mac to a container, a delay of about 200 ms can be added to the response time. In 140 runs that each sent 100 requests at the same time over open connections, 19 runs had such a delay, up to about 200 ms. With a new connection for each request, 1 of 140 runs had a delay, up to about 1 second. The delay did not appear in the server's processing time, nor in 140 runs of either kind with the client in a container on the server's network. To measure response times under simultaneous requests, run the client in a container on the same network.

## Startup and connections

At startup, the server reads the master data from PostgreSQL and opens 33 connections (one per worker thread) before it accepts requests. If the data has not been loaded or any connection cannot be opened, it logs the reason and exits. For this reason, load the data with `just db-load all` before the first start. The master data is read only at startup, so restart the server after reloading the data. The server reads where to connect from the following environment variables, and if any are missing, it prints their names and exits. When you run it with `just`, [compose.yaml](../../compose.yaml) sets them.

| Environment variable | Details       |
| -------------------- | ------------- |
| `GHOST_DB_HOST`      | Host          |
| `GHOST_DB_PORT`      | Port          |
| `GHOST_DB_USER`      | User          |
| `GHOST_DB_PASSWORD`  | Password      |
| `GHOST_DB_NAME`      | Database name |

If PostgreSQL stops after startup, the server keeps running. A request that uses a lost connection gets a 500, and the server reconnects before the next use of that connection.

## Loading the data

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

`just verify-db-load` checks that repeated loads always give the same state and that a failed load leaves the database unchanged. It uses a disposable PostgreSQL and a copy of the repository, so your own database is not touched. It loads the data many times and measures how long that takes, so do not run other heavy work at the same time. The results are saved in `tmp/logs/verify-db-load/`, and the command exits with 1 if anything does not match. It runs on a Mac.

Run `just verify-user-data` to check that the generated users have the intended counts and distributions. It starts a separate, disposable PostgreSQL and server, so the running server and the data you have loaded do not change. The access tokens of 2500 of the 50000 users have expired, and 500 of those users can refresh them. You can compare these numbers with the 401 responses counted by a load testing tool. The results are saved in `tmp/logs/verify-user-data/`, and the exit code is 1 if any value does not match.

## Checking the delays

This checks that the delays set with `/admin/latency` for `GET /v1/master/items/{item_id}`, measured from outside, have the configured range and distribution, that the same seed gives the same sequence, and that the values in `GET /metrics` match. Run it on macOS. Load the data with `just db-load all` first.

```sh
just verify-latency
```

It first builds the server from the current source and starts it. If the source or other inputs have changed, the running server is recreated, so open connections are dropped and settings changed through `/admin/`, such as faults, return to their initial state. When it ends, even if you stop it partway, the clock, random number, and latency settings return to their initial state. The data does not change.

The check takes 5 to 8 minutes. During the check, do not run other heavy work or send requests to the server from elsewhere. The results are kept in `tmp/logs/verify-latency/`.

In containers on the Mac used for development (Apple M5, OrbStack), delays of 50 milliseconds or more can be 0 to about 10 milliseconds longer than configured. Take this into account when you read the results of a load testing tool.

- Confirmed in a container: a timer alone, without the server, is up to about 10 milliseconds late. The 1 and 5 millisecond waits were up to about 4 milliseconds late (5 runs, each waiting 1, 5, 50, 100, 250, and 500 milliseconds 40 times)
- Confirmed separately on the Mac itself: a timer outside a container is also up to about 10 milliseconds late. When set to avoid timer coalescing, where the OS groups timers together, it is less than 0.1 milliseconds late (100 milliseconds, 150 times each with a normal timer and with that setting)
- Assumed: the lateness in containers is affected by the same behavior
- Unknown: why a response is occasionally more than 12.5 milliseconds late

## Checking how connections behave

This checks that connection reuse, disconnects, the connection limit (4096 on the load port), and the idle timeout (120 seconds with nothing sent) work as designed, and that the connection counts in `GET /metrics` match. Run it on macOS. Load the data with `just db-load all` first.

```sh
just verify-connections
```

It first builds the server from the current source and starts it. If the source or other inputs have changed, the running server is recreated, so open connections are dropped and settings changed through `/admin/`, such as latency, faults, and the clock, return to their initial state. Even when the server is not recreated, the latency settings return to their initial state. The data does not change.

The check takes about two and a half minutes. The client runs in a container, so you do not need to install any tools. During the check, do not run other heavy work or connect to the load port from elsewhere. The results are kept in `tmp/logs/verify-connections/`.

## Checking the metrics

On macOS, `just verify-metrics` checks that the request counts, durations, injected fault counts, and total number of accepted connections in `GET /metrics` match the requests that were sent. Load the data first, as described above. It starts PostgreSQL and the server, sends requests for about 2 minutes, and fails if any request or connection count differs by even one. Containers that were not running before it started are removed when it ends. A server that was already running is kept, but if the source or other inputs have changed, it is recreated from the image of the current working tree. Even if it is not recreated, its clock, random, latency, and fault settings return to their initial state. The check fails if the user with ID 1 is in a room, so delete the rooms first with `rooms` in `/admin/reset` or with `just db-load` (either one deletes all rooms). oha runs in a container, so you do not need to install it. The results are kept in `tmp/logs/verify-metrics/`. During the check, do not run other heavy work or send other requests to the server.

## Checking that draws are reproducible

Run `just verify-same-seed` to check that the draw results are the same every time when the seed and the clock are fixed and requests are sent in the same order. It sends 1000 gacha, quest, and synthesis requests in order over one connection, repeats this 6 times, and compares the response bodies with the first run. The results must match when the requests are sent again, after the server restarts, with calls to endpoints that make no draws in between, and with a different latency range, and must change when the seed changes. Times whose names end in `_at` and `item_uid` are not compared.

To reduce the waiting time, only the run with a different latency range uses the default latency; the other 5 runs set it to 0 to 20 milliseconds (starting a quest has no latency by default). Bulk synthesis alone adds 1 millisecond per synthesis. The recipe also checks, from both the settings and the measured waiting times, that the short latency is in effect. It does not directly compare two runs that both use the default latency. The restart, the seed change, and the calls in between are also checked only with the short latency.

It starts a separate, disposable PostgreSQL and server, so the running server and the data you have loaded do not change. The results are saved in `tmp/logs/verify-same-seed/`, and the exit code is not 0 if any value does not match. The recipe alone does not show whether the results match on another CPU. Run it on each and compare the `result.tsv` files with `cmp`.
