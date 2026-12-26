# シェル、workflow、YAML の検査と、フックなどの試験のレシピ。
# PR の CI が呼ぶものだけを書く。justfile が読み込む。
# just/local.just と just/verify.just のレシピには依存させない。
# DOC: https://just.systems/man/en/imports.html

# CI のジョブとテストの選び方を、期待の表と比べる
[group('lint')]
ci-changes-test:
    scripts/ci-changes-test.sh

# フックの試験を動かす
[group('lint')]
hooks-test:
    python3 .claude/hooks/reviewer_readonly_test.py

# YAML を yamllint で検査する (書式は見ない。まだコミットしていないファイルも含む)
[group('lint')]
yaml-lint:
    scripts/yaml-lint.sh

# シェルのファイルを shellcheck で検査する (まだコミットしていないファイルも含む)
[group('lint')]
shell-lint:
    shellcheck $(git ls-files --cached --others --exclude-standard '*.sh')

# workflow の構文を actionlint で検査する
[group('lint')]
workflow-lint:
    actionlint

# workflow の安全性を zizmor で検査する (--strict-collection: 読めないファイルを飛ばさずに失敗させる)
[group('lint')]
workflow-audit:
    zizmor --strict-collection .github/workflows

# action が lockfile で固定され、タグの中身が変わっていないかを確かめる
[group('lint')]
actions-lock-check:
    gh actions-lock --verify
