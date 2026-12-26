"""API の定義のパスとメソッドの一覧が、サーバーの登録と一致するかを確かめる。サーバーは起動しない。

登録は main.cpp だけに書く。ほかのファイルに書いた登録は、ここでは見つからない。
main.cpp の load.add("GET", "/v1/health", ...) と admin.add(...) を読む。
読めない書き方の登録は、黙って飛ばさずに失敗にする。
管理用の API の定義の LoadEndpoint の一覧も、負荷用の登録と比べる。
scripts/api-check.sh が、コンテナの中で動かす。
使い方: api-check-routes.py <main.cpp> <負荷用の定義> <管理用の定義>
"""

import re
import sys

import yaml

METHODS = ("get", "put", "post", "delete", "options", "head", "patch", "trace")

# コメントと文字列。
# 文字列の中の // をコメントとみなさないように、両方に当てて、コメントだけを消す
TOKEN = re.compile(r'"(?:\\.|[^"\\\n])*"|//[^\n]*|/\*.*?\*/', re.DOTALL)
# 何に対する add でも見つける。
# ROUTE で読めないものは、登録かもしれないので失敗にする
CALL = re.compile(r"(?:\.|->)\s*add\s*\(")
ROUTE = re.compile(
    r'(?<![\w.>:])(load|admin)\s*(?P<call>\.)\s*add\s*\(\s*"(?P<method>[A-Z]+)"\s*,\s*"(?P<path>[^"\\]+)"\s*,'
)


def registered_routes(text):
    """(負荷用、管理用) の "メソッド パス" の一覧と、読めなかった登録の行の番号を返す。"""

    # 行の番号が変わらないように、消したコメントの改行は残す
    def strip(match):
        token = match.group()
        return token if token.startswith('"') else "\n" * token.count("\n") or " "

    text = TOKEN.sub(strip, text)
    routes = {"load": [], "admin": []}
    read = set()
    for route in ROUTE.finditer(text):
        read.add(route.start("call"))
        routes[route[1]].append(f"{route['method']} {route['path']}")
    unread = [text.count("\n", 0, call.start()) + 1 for call in CALL.finditer(text) if call.start() not in read]
    return routes["load"], routes["admin"], unread


def defined_routes(definition):
    return [
        f"{method.upper()} {path}"
        for path, item in definition["paths"].items()
        for method in item
        if method in METHODS
    ]


def differences(label, actual, expected, only_actual, only_expected):
    """2 つの一覧の違いを、出力する行で返す。"""
    for route in sorted(set(actual) - set(expected)):
        yield f"{label}: {route} は、{only_actual}"
    for route in sorted(set(expected) - set(actual)):
        yield f"{label}: {route} は、{only_expected}"


def main():
    if len(sys.argv) != 4:
        sys.exit("使い方: api-check-routes.py <main.cpp> <負荷用の定義> <管理用の定義>")
    source, *definition_paths = sys.argv[1:]
    try:
        with open(source, encoding="utf-8") as file:
            load_routes, admin_routes, unread = registered_routes(file.read())
        definitions = []
        for path in definition_paths:
            with open(path, "rb") as file:
                definitions.append(yaml.safe_load(file))
        load, admin = definitions
        defined = (defined_routes(load), defined_routes(admin))
        endpoints = admin["components"]["schemas"]["LoadEndpoint"]["enum"]
    except (OSError, yaml.YAMLError, KeyError, TypeError, AttributeError, ValueError) as error:
        sys.exit(f"一覧を読み込めない: {error!r}")

    problems = [f"{source}:{line}: 登録を読めない。load.add か admin.add で、始めの 2 つの引数は文字列で書く" for line in unread]
    for label, routes in (("負荷用", load_routes), ("管理用", admin_routes)):
        if not routes:
            problems.append(f"{source}: {label}の登録が 1 つもない")
    for path, actual, routes in zip(definition_paths, defined, (load_routes, admin_routes)):
        problems += differences(path, actual, routes, "サーバーにない", "定義にない")
    problems += differences(
        f"{definition_paths[1]} の LoadEndpoint", endpoints, load_routes, "サーバーにない", "一覧にない"
    )
    if problems:
        sys.exit("\n".join(problems))
    print(f"一覧は、サーバーの登録と一致する (負荷用 {len(load_routes)} 件、管理用 {len(admin_routes)} 件)")


if __name__ == "__main__":
    main()
