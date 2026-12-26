# ghost-node

[English](./README.md) | [日本語](./README.ja.md)

## About this repository

An HTTP server written in C++ that serves as a target for load testing tools.

Its behavior is known in advance. Putting load on it and comparing the results with what the tool reports shows whether the load testing tool measures correctly.

## Goals

- **Act as a yardstick for measurements**: provide endpoints with four characteristics (fast, slow, failing, and contended) and check that the measured values match the expected ones
- **Learn how servers work**: build and verify sockets, event-driven I/O, HTTP/1.1, transactions, and row locks

## Out of scope

- Production use
- Real authentication and integration with external services
- TLS
- Real-time communication over WebSocket or UDP

## Technologies

| Item             | Details                                                                                        |
| ---------------- | ---------------------------------------------------------------------------------------------- |
| Language         | C++20 (Go for the data-to-SQL tool, Python for API definition checks)                          |
| Build            | CMake, Ninja, Clang, ccache                                                                    |
| Libraries        | nlohmann/json, libpq                                                                           |
| Protocol         | REST over HTTP/1.1 with JSON                                                                   |
| Database         | PostgreSQL 18                                                                                  |
| Environment      | Linux containers (run through Docker Compose, including on macOS)                              |
| Testing          | GoogleTest, libcurl                                                                            |
| Linting          | clang-format, clang-tidy, clang-query, golangci-lint, shellcheck, actionlint, zizmor, yamllint |
| Load measurement | oha, k6                                                                                        |
| API definition   | OpenAPI, openapi-spec-validator, Schemathesis, Swagger UI                                      |
| CI               | GitHub Actions                                                                                 |

## Usage

You need Docker, [just](https://just.systems/), and Go at the version in [.tool-versions](../.tool-versions). Go generates the SQL that is loaded into PostgreSQL. It is used to load the data before running the server, by the scenario tests (`just test-scenario`), by the check against the API definitions (`just test-api`), and by [some of the verification recipes](./usage/running.md#verification-recipes). First, copy `.env.example` to `.env` and set `POSTGRES_PASSWORD`.

```sh
just build        # build
just test-unit    # run the unit tests
just db-up        # start PostgreSQL
just db-load all  # load the data (once, before the first start)
just up           # start PostgreSQL and the server, and wait until they accept connections
just down         # stop both (data is kept)
```

The server listens on `127.0.0.1:18080` for load and on `127.0.0.1:19090` for administration. Run `just server-logs` to see its logs. Run `just` to list the other commands.

On macOS, heavy commands such as builds, tests, and data loading run one at a time. If one is already running, even in another working copy, the next command shows what it is and waits for it to finish before starting. The container that runs the build tools is limited to 4 CPU cores (this does not cover building the server image, or the server and database used in tests), and compilation results are kept in `~/Library/Caches/ghost-node/ccache` and shared between working copies.

## Documentation

| Document                                                  | Contents                                                                                             |
| --------------------------------------------------------- | ---------------------------------------------------------------------------------------------------- |
| [Running the server](./usage/running.md)                  | Startup details, environment variables, loading the data, recipes that measure and verify the server |
| [Load API](./api/load.md)                                 | Behavior of the load API, common errors, `curl` examples                                             |
| [Load API definition](./api/load.openapi.yaml)            | Paths, fields, and status codes of the load API (OpenAPI, descriptions in Japanese)                  |
| [Administration API](./api/admin.md)                      | Behavior of the administration API and its settings, default values, `curl` examples                 |
| [Administration API definition](./api/admin.openapi.yaml) | Paths, fields, and status codes of the administration API (OpenAPI, descriptions in Japanese)        |

## Asking Claude

Claude can be asked to work from the GitHub web UI. Only the repository owner can start it.

- **`@claude` in a comment**: write `@claude` in a comment on an issue or a pull request, and Claude answers questions and reviews. It accepts fixes only on an open pull request whose branch is in this repository and is named `<type>/issue-<number>/<name>`. It adds commits to that branch.
- **Automatic implementation**: set an issue to In progress, and Claude implements it and opens a draft pull request. If it cannot, it comments the reason on the issue and moves it back to Todo. Issues whose title starts with `[main]` are not implemented.
- **Where Claude can make changes**: only `libs/`, `tests/`, `db/`, `tools/`, `scripts/`, and `docs/`.
- **Before merging**: Claude does not run the build, lint, or tests. Check a pull request from an automatic implementation locally before merging it.
