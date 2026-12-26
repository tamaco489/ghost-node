#!/usr/bin/env python3
"""reviewer-readonly.py の試験。リポジトリのルートで python3 .claude/hooks/reviewer_readonly_test.py を実行する。"""

import json
import os
import subprocess
import sys

HOOK = os.path.join(os.path.dirname(os.path.abspath(__file__)), "reviewer-readonly.py")

BLOCKED = r"""
git push origin feature/x
git -C . commit -m 'x'
git checkout -- a.go
git branch -D x
git tag v1
git worktree add ../x
sed -i '' 's/a/b/' f
echo x > f
cat a >> b
go test ./... &> out.txt
/bin/rm f
FOO=1 rm f
ls | xargs rm
ls | tee out
find . -name '*.go' -delete
find . -name '*.go' -exec rm {} +
bash -c 'touch x'
for f in a b; do rm "$f.txt" c; done
mkdir -p /tmp/x && rm go.mod
cp a /tmp/../Users/x
touch "a b.txt"
cd /tmp/x && cd /Users/me/repo && touch a
npx prettier --write .
go run golang.org/x/tools/cmd/goimports@latest -w .
go generate ./...
gh pr merge 1
gh issue comment 1 --body x
gh api -X PATCH repos/o/r/issues/1 -f state=closed
gh api repos/o/r/issues -f title=x
curl -X POST https://example.com
cd "$(git rev-parse --show-toplevel)" && git commit -m x
cd /tmp/x && cd "$(git rev-parse --show-toplevel)" && touch a
git -C "$PWD" commit -m y
echo x > "$PWD/a.go"
(cd /tmp/x && ls); git stash
cd /tmp/x && git -C /Users/me/repo stash
go work sync
gh pr checkout 1
gh -R o/r pr merge 1
gh api graphql -f query='mutation { x }'
curl -d x=1 https://example.com
curl -o a.txt https://example.com
perl -pi -e 's/a/b/' f
cp /tmp/a src/b
cd src && git stash
clang-format -i src/a.cpp
clang-format-21 -i src/a.cpp
clang-tidy --fix src/a.cpp
run-clang-tidy -fix
just db-load
just db-gen
just fmt
just --fmt
scripts/db-load.sh
bash scripts/db-load.sh
scripts/heavy.sh scripts/db-load.sh all
bash scripts/heavy.sh scripts/db-load.sh all
scripts/heavy.sh bash scripts/db-load.sh all
FOO=1 scripts/heavy.sh rm f
scripts/heavy.sh git stash
ls && scripts/heavy.sh docker compose down -v
cd /tmp/rev && scripts/db-load.sh
cd /tmp/rev && COMPOSE_PROJECT_NAME=ghost-node scripts/db-load.sh
COMPOSE_PROJECT_NAME=review scripts/db-load.sh
docker compose down -v
docker compose -f compose.yaml down --volumes
docker system prune -f
docker volume rm x
docker push x
docker buildx build --push .
golangci-lint fmt
golangci-lint run --fix
gofmt -w .
go -C tools/sqlgen mod tidy
go mod tidy
go fix ./...
zizmor --fix .github/workflows
gh actions-lock
gh workflow run x
git diff --output=a.txt
"""

ALLOWED = r"""
git diff main...HEAD -- a
git diff --stat && git log --oneline -5
git merge-base main HEAD
git tag -l 'v*'
git branch --show-current
git branch -a --contains HEAD
git stash list
git worktree list
git fetch origin main
git config --get remote.origin.url
git apply --check /tmp/a.patch
git show HEAD:a.go > "$TMPDIR/a.go"
git grep -n 'rm -f' origin/main
grep -rn 'git push' .claude
grep -n "a > b" f
awk '$1 > 3' f
for f in .claude/agents/*.md; do grep -qx "name: $(basename "$f" .md)" "$f" || echo "$f"; done
tail -c1 f | od -An -tx1
ls 2>/dev/null
go run golang.org/x/tools/cmd/goimports@latest -l .
golangci-lint run ./...
npx prettier --check a.md
bash -n scripts/a.sh
bash scripts/check.sh
shellcheck scripts/a.sh
claude plugin validate .claude/agents
docker compose config -q
gh pr view 1
gh run list --limit 5
gh api repos/o/r/pulls/1 --jq .title
gh api --paginate "repos/o/r/releases?per_page=100"
gh api -X GET search/code -f q=x
curl -s -o /dev/null -w '%{http_code}' https://example.com
curl -X POST http://localhost:8080/a
go test ./... > /tmp/rev/out.txt 2>&1
cd /tmp/rev && sed -i '' 's/a/b/' a.go && git add -A && git commit -m x
git -C /tmp/rev checkout -b x
echo x > /dev/stderr
perl -MList::Util=sum -ne 'print' f
cd /tmp/rev && bash -c 'ls'
cd "$(mktemp -d)" && touch a
cd $(mktemp -d) && touch a
git add -n .
git clean -n
[[ $a > 3 ]] && echo x
curl -o /tmp/a.html https://example.com
curl -sL https://example.com -o "$W/a.html"
touch "$W/a b.txt"
mkdir -p /tmp/rev && cp -R src /tmp/rev/
dir=$(mktemp -d); cp -R src "$dir"; rm -f "$dir/a.cpp"
clang-format --dry-run -Werror src/a.cpp
clang-tidy src/a.cpp
cd /tmp/rev && clang-format -i a.cpp
cmake -S . -B build
just --list
just test-unit
scripts/heavy.sh just test-unit
scripts/heavy.sh scripts/toolchain-run.sh scripts/test-labeled.sh asan unit
bash -n scripts/heavy.sh
shellcheck scripts/heavy.sh
scripts/heavy.sh
cd /tmp/rev && COMPOSE_PROJECT_NAME=review scripts/heavy.sh scripts/db-load.sh x
just --fmt --check
docker build --check -f Dockerfile .
docker build -t ghost-node-review .
docker run -d --rm --name c postgres:18.7-trixie
docker exec c psql -U postgres -c 'DELETE FROM t'
docker stop c
docker compose config --quiet
docker compose up --wait
cd /tmp/rev && export COMPOSE_PROJECT_NAME=review; scripts/db-load.sh x; docker compose stop
cd /tmp/rev && COMPOSE_PROJECT_NAME=review scripts/db-load.sh x
docker compose logs --no-color
trivy config --misconfig-scanners dockerfile .
go -C tools/sqlgen test ./...
go mod tidy -diff
go fix -diff ./...
golangci-lint fmt --diff
actionlint
zizmor .github/workflows
gh actions-lock --verify
"""


def run(command, agent="cpp-reviewer", raw=None):
    data = raw or json.dumps({"tool_name": "Bash", "agent_type": agent, "cwd": "/Users/me/repo", "tool_input": {"command": command}})
    return subprocess.run([sys.executable, "-I", HOOK], input=data, text=True, capture_output=True).returncode


def main():
    cases = [(c, 2, {}) for c in BLOCKED.strip().split("\n")] + [(c, 0, {}) for c in ALLOWED.strip().split("\n")]
    cases += [
        ("cat > /tmp/a.txt <<'E'\nrm x\ngit push\nE\nls", 0, {}),
        ("cat > a.txt <<'E'\nx\nE", 2, {}),
        ("# 差分 > 確認\ngit diff  # a > b\nls", 0, {}),
        ("git push origin feature/x", 0, {"agent": "cpp-maintainer"}),
        ("git push origin feature/x", 0, {"agent": None}),
        ("読めない入力 (メイン)", 0, {"raw": "x"}),
        ("読めない入力 (レビュー)", 2, {"raw": '{"agent_type":"a-reviewer"}'}),
    ]
    failed = [(c, want) for c, want, options in cases if run(c, **options) != want]
    for command, want in failed:
        print("NG: {} べきコマンド: {}".format("止める" if want else "通す", command))
    print("{} 件中 {} 件が失敗".format(len(cases), len(failed)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
