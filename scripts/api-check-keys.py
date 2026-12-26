"""YAML のファイルで、同じキーが 2 回書かれていないかを確かめる。

YAML の読み込みは、重複したキーを後の値で上書きし、エラーにしない。openapi-spec-validator も気付けない。
<< で結合した項目を書き直すのは、上書きのための書き方なので、重複とみなさない。
scripts/api-check.sh が、コンテナの中で動かす。
使い方: api-check-keys.py <ファイル> ...
"""

import sys

import yaml


# YAML の仕様では、1 つのマッピングに同じキーを 2 回書けない
# DOC: https://yaml.org/spec/1.2.2/#3213-node-comparison
def duplicate_keys(root):
    """重複したキーを、(行、キー、最初の行) で返す。行は 1 から数える。"""
    # 同じ部分を 2 回以上参照していても、1 回だけ調べる
    seen = set()
    nodes = [root]
    while nodes:
        node = nodes.pop()
        if node is None or id(node) in seen:
            continue
        seen.add(id(node))
        if isinstance(node, yaml.SequenceNode):
            nodes += node.value
        elif isinstance(node, yaml.MappingNode):
            first_lines = {}
            for key, value in node.value:
                nodes += (key, value)
                if not isinstance(key, yaml.ScalarNode):
                    continue
                line = key.start_mark.line + 1
                # OpenAPI のキーは文字列なので、200 と "200" も同じキーとみなす
                if key.value in first_lines:
                    yield line, key.value, first_lines[key.value]
                else:
                    first_lines[key.value] = line


def main():
    paths = sys.argv[1:]
    if not paths:
        sys.exit("使い方: api-check-keys.py <ファイル> ...")
    failed = False
    for path in paths:
        try:
            with open(path, "rb") as file:
                # compose は、結合と上書きをする前の形を返す
                root = yaml.compose(file, Loader=yaml.SafeLoader)
        except (OSError, yaml.YAMLError) as error:
            print(f"{path}: 読み込めない: {error}", file=sys.stderr)
            failed = True
            continue
        for line, key, first_line in sorted(duplicate_keys(root)):
            print(f"{path}:{line}: キー {key!r} が重複している (最初は {first_line} 行目)", file=sys.stderr)
            failed = True
    if failed:
        sys.exit(1)


if __name__ == "__main__":
    main()
