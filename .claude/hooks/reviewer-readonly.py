#!/usr/bin/env python3
"""レビュー用エージェント (名前が -reviewer で終わる) の Bash から、書き込みのコマンドを止める。

うっかりを防ぐもので、安全の境界ではない。python3 -c、スクリプトの中の書き込み、変数に入れた作業場所のパスは見分けられない。
直したら python3 .claude/hooks/reviewer_readonly_test.py を実行する。
"""

import json
import os
import re
import sys

TMP = re.compile(r"(?:/private)?/(?:tmp|var/folders)/")
REPOSITORY = re.compile(r"\$\{?(?:PWD|OLDPWD|HOME|CLAUDE_PROJECT_DIR)\b|\$\((?:pwd|git)\b")
SEPARATOR = re.compile(r"(&&|\|\||[;|\n()`]|\$\(|(?<![>&])&(?![>&]))")
DB_SCRIPT = "DB かファイルを書き換えるスクリプト"
JUST_WRITES = re.compile(r"db-.*|gen|gen-.*|generate|generate-.*|fmt|format|fix|tidy|deploy|release|push|clean")
KEYWORDS = {"if", "then", "else", "elif", "do", "while", "until", "!", "{", "}", "time", "command", "sudo", "nohup", "env", "exec"}
FILE_COMMANDS = {"rm", "rmdir", "mv", "touch", "mkdir", "chmod", "chown", "truncate", "tee", "patch"}
COPY_COMMANDS = {"cp", "ln", "install", "rsync"}
GIT_WRITES = {
    "merge-base",
    "add", "am", "apply", "checkout", "cherry-pick", "clean", "commit", "merge", "mv", "pull", "rebase",
    "reset", "restore", "revert", "rm", "switch", "update-index", "update-ref",
}
GH_WRITES = {
    "create", "edit", "merge", "close", "comment", "ready", "delete", "rerun", "review", "run", "reopen",
    "cancel", "set", "enable", "disable", "upload", "update-branch", "checkout",
}


def is_temporary(path):
    """一時ディレクトリか、変数で始まるパス。変数の中身は分からないため、作業場所を指すもの以外は一時ディレクトリとみなす。"""
    if ".." in path or REPOSITORY.match(path):
        return False
    return path.startswith("$") or bool(TMP.match(path)) or path in ("/dev/null", "/dev/stdout", "/dev/stderr", "/dev/tty")


def simplify(command):
    """引用符と heredoc の中身を、コマンドとして読まないようにする。"""
    command = command.replace("\\\n", " ")
    command = re.sub(r"<<-?\s*(['\"]?)(\w+)\1([^\n]*)\n.*?\n\s*\2(?=\n|$)", r"\3", command, flags=re.S)

    command = re.sub(r"\$\(mktemp[^()]*\)", "$MKTEMP", command)

    def unquote(match):
        body = match.group(0)[1:-1]
        if REPOSITORY.match(body):
            return "/REPOSITORY"
        if is_temporary(body):
            return re.sub(r"[^\w$./{}-]", "_", body)
        return body if re.fullmatch(r"[\w$./{}:@=+~%,*-]+", body) else "Q"

    command = re.sub(r"'[^']*'|\"(?:\\.|[^\"\\])*\"", unquote, command)
    command = re.sub(r"(?m)(^|\s)#.*$", r"\1", command)
    return re.sub(r"\d?>&\d|\d?>&-", " ", command)


def check_git(args, in_tmp):
    while args and args[0].startswith("-"):
        if args[0] == "-C" and len(args) > 1:
            in_tmp = is_temporary(args[1]) or (in_tmp and not args[1].startswith("/"))
        args = args[2:] if args[0] in ("-C", "-c") else args[1:]
    if not args:
        return None
    sub, rest = args[0], args[1:]
    if sub == "push":
        return "git push"
    if in_tmp:
        return None
    if any(a.startswith("--output=") and not is_temporary(a[9:]) for a in rest):
        return "ファイルへの書き出し"
    if sub == "apply" and {"--check", "--stat", "--numstat"} & set(rest):
        return None
    if sub in ("add", "clean", "rm", "mv", "commit") and ("--dry-run" in rest or (sub != "commit" and "-n" in rest)):
        return None
    if sub in GIT_WRITES:
        return "git " + sub
    first = rest[0] if rest else ""
    if sub == "stash" and first not in ("list", "show"):
        return "git stash"
    if sub == "worktree" and first != "list":
        return "git worktree"
    if sub == "remote" and first not in ("", "-v", "show", "get-url"):
        return "git remote"
    if sub == "tag" and rest and not first.startswith(("-l", "--list", "-n", "--contains", "--points-at", "--merged", "--sort")):
        return "git tag"
    if sub == "branch" and rest and (not first.startswith("-") or re.match(r"-[dDmMcCfu]|--(delete|move|copy|force|set-upstream|unset)", first)):
        return "git branch"
    if sub == "config" and not re.match(r"--get|--list|-l$|get$|list$", first) and len(rest) != 1:
        return "git config"
    return None


def check_gh(args):
    while args and args[0] in ("-R", "--repo"):
        args = args[2:]
    if not args:
        return None
    if args[0] == "actions-lock":
        return None if "--verify" in args else "lockfile の書き込み"
    if args[0] == "api":
        text = " ".join(args)
        method = re.search(r"(?:-X|--method)[ =]?(\w+)", text)
        if method:
            return None if method.group(1).upper() == "GET" else "gh api の書き込み"
        return "gh api の書き込み" if re.search(r" (?:-f|-F|--field|--raw-field|--input)\b", text) and "graphql" not in args else None
    return "gh の書き込み" if len(args) > 1 and args[1] in GH_WRITES else None


def check_docker(args):
    words = [a for a in args if not a.startswith("-")]
    if words[:1] == ["push"] or "--push" in args:
        return "イメージの push"
    if "prune" in words or words[:2] in (["volume", "rm"], ["login"], ["logout"]):
        return "docker の削除か設定の変更"
    if words[:1] == ["compose"] and "down" in words and {"-v", "--volumes"} & set(args):
        return "ボリュームの削除"
    if words[:1] == ["compose"] and "rm" in words:
        return "docker の削除か設定の変更"
    return None


def check_tools(name, args, in_tmp):
    text = " ".join(args)
    if name == "docker":
        return check_docker(args)
    if re.fullmatch(r"db-.*\.sh", name):
        return DB_SCRIPT
    if name in ("make", "just"):
        if {"-n", "--dry-run", "--show", "--list", "--summary"} & set(args):
            return None
        if "--fmt" in args:
            return None if "--check" in args or in_tmp else "書式の書き込み"
        targets = [a for i, a in enumerate(args) if not a.startswith("-") and "=" not in a and (i == 0 or args[i - 1] not in ("-C", "-f", "-d"))]
        return "ファイルか DB を書き換えるコマンド" if any(JUST_WRITES.fullmatch(t.split("::")[-1]) for t in targets) else None
    if name == "curl":
        local = re.search(r"localhost|127\.0\.0\.1", text)
        write = re.search(r"(?:-X|--request)[ =]?(POST|PUT|PATCH|DELETE)", text) or re.search(r"(^| )(-d|--data[\w-]*|-F|--form[\w-]*|-T|--upload-file)\b", text)
        if write and not local and not {"-G", "--get"} & set(args):
            return "外への書き込み"
        output = re.search(r"(?:^| )(?:-\w*o|--output)[ =](\S+)", text)
        saves = output and not is_temporary(output.group(1)) and (output.group(1).startswith("/") or not in_tmp)
        return "ファイルへの書き出し" if saves or ("-O" in args and not in_tmp) else None
    if in_tmp:
        return None
    if name == "go":
        while args and args[0] == "-C":
            if len(args) > 1 and is_temporary(args[1]):
                return None
            args = args[2:]
        if (
            ("mod" in args and "tidy" in args and "-diff" not in args)
            or (args and args[0] in ("get", "generate", "fmt"))
            or (args and args[0] == "fix" and "-diff" not in args)
            or args[:2] in (["mod", "edit"], ["mod", "vendor"], ["mod", "init"], ["work", "sync"], ["work", "use"], ["work", "init"])
        ):
            return "go の書き込み"
    if re.match(r"clang-format(-\d+)?$", name) and re.search(r"(^| )(-i|--i)( |$)", text):
        return "書式の書き込み"
    if re.match(r"(run-)?clang-tidy(-\d+)?(\.py)?$", name) and re.search(r"(^| )--?(fix|fix-errors|fix-notes|export-fixes)\b", text):
        return "clang-tidy の書き込み"
    if re.search(r"goimports|gofmt|gofumpt|prettier|golangci-lint|zizmor", name + " " + text):
        if re.search(r"(^| )(-w|--write|--fix)( |=|$)", text) or (name == "golangci-lint" and "fmt" in args and not {"-d", "--diff"} & set(args)):
            return "書式の書き込み"
    return None


def runs_heavy(words):
    """先頭が scripts/heavy.sh か、それを渡したシェルか。"""
    script = words[1] if words[0] in ("sh", "bash", "zsh") and len(words) > 1 else words[0]
    return os.path.basename(script) == "heavy.sh"


def check_segment(segment, in_tmp):
    """1 つのコマンドを調べ、(止める理由, 以後の作業場所が一時ディレクトリか) を返す。"""
    if segment.lstrip().startswith("[["):
        return None, in_tmp
    for target in re.findall(r"(?<![<=-])(?:&|\d)?>{1,2}\|?\s*([^\s<>]+)", segment):
        if not is_temporary(target) and not (in_tmp and not target.startswith("/")):
            return "ファイルへの書き出し", in_tmp
    words = re.sub(r"(?:&|\d)?[<>]{1,2}\|?\s*[^\s<>]+", " ", segment).split()
    # scripts/heavy.sh は、後ろのコマンドをそのまま動かすので、読み飛ばす
    while words and (words[0] in KEYWORDS or re.match(r"\w+=", words[0]) or runs_heavy(words)):
        words = words[1:]
    if words and words[0] == "timeout":
        words = words[2:]
    if words and words[0] == "xargs":
        words = words[1:]
        while words and words[0].startswith("-"):
            words = words[2:] if words[0] in ("-n", "-I", "-P", "-L") else words[1:]
    if not words:
        return None, in_tmp
    name, args = os.path.basename(words[0]), words[1:]
    paths = [a for a in args if not a.startswith("-")]

    def outside(targets):
        return not targets or any(not is_temporary(t) and (t.startswith("/") or not in_tmp) for t in targets)

    if name == "cd":
        target = paths[0] if paths else "~"
        return None, is_temporary(target) or (in_tmp and not target.startswith(("/", "~")) and ".." not in target)
    if name == "git":
        return check_git(args, in_tmp), in_tmp
    if name == "gh":
        return check_gh(args), in_tmp
    if name == "eval" or (name in ("sh", "bash", "zsh") and "-c" in args and not in_tmp):
        return "シェルの入れ子", in_tmp
    if name in ("sh", "bash", "zsh") and paths:
        name, args = os.path.basename(paths[0]), args[args.index(paths[0]) + 1:]
    if name in FILE_COMMANDS and outside(paths[1:] if name in ("chmod", "chown") else paths):
        return "ファイルの変更", in_tmp
    if name in COPY_COMMANDS and outside(paths[-1:]):
        return "ファイルの変更", in_tmp
    if name in ("sed", "perl") and any(re.match(r"-[nErpealsw0]*i|--in-place", a) for a in args) and outside(paths[-1:]):
        return "その場での書き換え", in_tmp
    if name == "find" and outside(paths[:1]):
        if "-delete" in args or re.search(r"-exec(?:dir)? (?:\S*/)?(?:rm|mv|sed -i|touch|chmod)\b", " ".join(args)):
            return "ファイルの変更", in_tmp
    return check_tools(name, args, in_tmp), in_tmp


def find_violation(command, cwd="", project=""):
    in_tmp = bool(TMP.match(cwd + "/")) and not (project and (cwd + "/").startswith(project + "/"))
    if re.search(r"\bgh\s+api\s+graphql\b", command) and re.search(r"\bmutation\b", command):
        return "gh api の書き込み"
    outer = []
    for segment in SEPARATOR.split(simplify(command)):
        if segment in ("(", "$("):
            outer.append(in_tmp)
        elif segment == ")":
            in_tmp = outer.pop() if outer else in_tmp
        reason, in_tmp = check_segment(segment, in_tmp) if not SEPARATOR.fullmatch(segment) else (None, in_tmp)
        # コピーでも、Compose のプロジェクト名が同じなら手元の DB につながる。別の名前を付けたときだけ通す
        if reason == DB_SCRIPT and in_tmp and re.search(r"\bCOMPOSE_PROJECT_NAME=(?!ghost-node\b)\w", command):
            continue
        if reason:
            return reason
    return None


def main():
    raw = sys.stdin.read()
    try:
        data = json.loads(raw)
        if not (data.get("agent_type") or "").endswith("-reviewer"):
            return 0
        reason = find_violation(data["tool_input"]["command"], data.get("cwd") or "", os.environ.get("CLAUDE_PROJECT_DIR", ""))
    except Exception as error:  # フックの不具合で、メインの作業まで止めない
        if "-reviewer" not in raw:
            return 0
        reason = "コマンドを判定できない ({})".format(type(error).__name__)
    if reason:
        print("レビュー用エージェントは書き込みをしない: {}。直すべき点は指摘として報告する。検証に必要なら、一時ディレクトリへのコピーで行う。できなければ、別の書き方で避けずに「未実行」と書き、止まったコマンドを報告する。".format(reason), file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
