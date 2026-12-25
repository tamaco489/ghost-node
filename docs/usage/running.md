# Running the server

[English](./running.md) | [日本語](./running.ja.md)

How the server starts up, how to load the data, and how to check the metrics.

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

## Checking the metrics

On macOS, `just verify-metrics` checks that the request counts, durations, and injected fault counts in `GET /metrics` match the requests that were sent. Load the data first, as described above. It starts PostgreSQL and the server, sends requests for about 2 minutes, and fails if any count differs by even one. Containers that were not running before it started are removed when it ends. A server that was already running is kept, but it is recreated from the image of the current working tree, and its clock, random, latency, and fault settings return to their initial state. The check fails if the user with ID 1 is in a room, so delete the rooms first with `rooms` in `/admin/reset` or with `just db-load` (either one deletes all rooms). oha runs in a container, so you do not need to install it. The results are kept in `tmp/logs/verify-metrics/`. During the check, do not run other heavy work or send other requests to the server.
