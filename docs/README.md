# ghost-node

[English](./README.md) | [日本語](./README.ja.md)

## About this repository

An HTTP server written in C++ that serves as a target for load testing tools.

Its behavior is known in advance. Putting load on it and comparing the results with what the tool reports shows whether the load testing tool measures correctly.

> [!NOTE]
> This project is in the design phase. The server is not implemented yet.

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

## Running it

You need Docker and [just](https://just.systems/). First, copy `.env.example` to `.env` and set `POSTGRES_PASSWORD`.

```sh
just build      # build
just test-unit  # run the unit tests
just up         # start PostgreSQL and the server
just down       # stop both (data is kept)
```

The server is still a skeleton and exits right after it starts. Run `just` to list the other commands.

## Asking Claude

Claude can be asked to work from the GitHub web UI. Only the repository owner can start it.

- **`@claude` in a comment**: write `@claude` in a comment on an issue or a pull request, and Claude answers questions and reviews. It accepts fixes only on an open pull request whose branch is in this repository and is named `<type>/issue-<number>/<name>`. It adds commits to that branch.
- **Automatic implementation**: set an issue to In progress, and Claude implements it and opens a draft pull request. If it cannot, it comments the reason on the issue and moves it back to Todo. Issues whose title starts with `[main]` are not implemented.
- **Where Claude can make changes**: only `libs/`, `tests/`, `db/`, `tools/`, `scripts/`, and `docs/`.
- **Before merging**: Claude does not run the build, lint, or tests. Check a pull request from an automatic implementation locally before merging it.
