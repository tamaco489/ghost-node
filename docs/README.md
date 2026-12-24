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
| Protocol    | REST over HTTP/1.1 with JSON                                      |
| Database    | PostgreSQL 18                                                     |
| Environment | Linux containers (run through Docker Compose, including on macOS) |
| Testing     | GoogleTest, libcurl                                               |
| Linting     | clang-format, clang-tidy, golangci-lint, actionlint, zizmor       |
| CI          | GitHub Actions                                                    |
