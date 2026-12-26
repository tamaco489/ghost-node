"""Schemathesis が送る前の準備と、定義の型で表せない動きの除外。schemathesis.toml が読み込む。

準備では、サーバーの状態を、いつも同じ値に戻す。前に送ったものに頼らず、1 つのエンドポイントだけを
流しても同じ結果になるようにするため。
除外は、検査を丸ごと止めずに、定義の説明に書いてある条件に当たるリクエストの不合格だけを落とす。
DOC: https://schemathesis.readthedocs.io/en/stable/reference/hooks/
"""

import os
from datetime import datetime, timezone

import requests
import schemathesis
from schemathesis.core.parameters import ParameterLocation
from schemathesis.core.result import Ok
from schemathesis.openapi.checks import RejectedPositiveData

LOAD_URL = os.environ["GHOST_API_LOAD_URL"]
ADMIN_URL = os.environ["GHOST_API_ADMIN_URL"]

# マスターのイベントと限定アイテムの期間の中で、お知らせが公開されている時刻
NOW = "2026-12-24T12:00:00+09:00"

# USER は schemathesis.toml のトークンのユーザー。OTHER_USER はルームを先に作る
USER = 123
OTHER_USER = 124
# 管理用の API で変えるユーザー。定義の例と同じ
CHANGED_USER = 125

MATERIAL = 3001
CONSUMABLE = 4001

# パスの変数と、実在する ID。item_uid と room_id は、準備の応答から足す
EXISTING_IDS = {
    "item_id": 1001,
    "gacha_id": 1,
    "quest_id": 10,
    "limited_item_id": 1,
    "guild_id": 1,
    "raid_id": 1,
    "event_id": 1,
    "user_id": CHANGED_USER,
}
MAX_ID = 9223372036854775807

# パスに含まれる文字列と、先に初期化する共有の状態。
# ランキングは 1 万行を書き直すので戻さない。
# 自己ベストは残るが、応答の形は変わらない
SHARED_STATES = {
    "/limited-items/": "limited_items",
    "/guilds/": "guilds",
    "/friends/": "friend_requests",
    "/raids/": "raids",
    "/rooms": "rooms",
    "/receipts/": "receipts",
    "/admin/users/": "limited_items",
}

# ユーザーの状態で応答が変わるエンドポイントの、パスに含まれる文字列
USER_STATE_PARTS = (
    "/users/me",
    "/items/{item_uid}/",
    "/presents/",
    "/synthesis",
    "/gacha/",
    "/login-bonus",
    "/quests/",
    "/purchases",
    "/donations",
)

FAULT_TARGETS = ("database", "payment", "room_allocator", "store")
PROPORTIONAL_ENDPOINTS = (
    "GET /v1/users/me/histories",
    "POST /v1/presents/receive-all",
    "POST /v1/synthesis/bulk",
)
# 行をロックしたまま待つので、max_ms が 200 までのエンドポイント
LOCKING_ENDPOINTS = (
    "POST /v1/limited-items/{limited_item_id}/reservations",
    "POST /v1/limited-items/{limited_item_id}/purchases",
    "POST /v1/guilds/{guild_id}/join",
    "POST /v1/guilds/{guild_id}/donations",
    "POST /v1/raids/{raid_id}/attacks",
    "POST /v1/rankings/{event_id}/scores",
    "POST /v1/rooms/{room_id}/join",
)

DATE_TIME_NAMES = {
    "now",
    "sale_starts_at",
    "sale_ends_at",
    "access_token_expires_at",
    "refresh_token_expires_at",
    "updated_at",
    "created_at",
    "expires_at",
    "started_at",
}

session = requests.Session()
# 1 回だけ調べる、マスターの値
max_stacks = {}
sale_period = {}
# 定義に合うリクエストが成功したエンドポイント
succeeded = set()
# 最後に準備したエンドポイントと、そのときの実在の ID
prepared_label = None
current_ids = {}
# 準備のあとに送ったものが、状態を変えたかもしれないか
state_changed = False


def send(method, url, body=None, user=None):
    """準備のリクエストを送り、本文を返す。失敗したら例外にして、照合を止める。"""
    headers = {"Authorization": f"Bearer user-{user}"} if user else {}
    response = session.request(method, url, json=body, headers=headers, timeout=10)
    if not response.ok:
        raise RuntimeError(f"準備に失敗した: {method} {url} {body}: {response.status_code} {response.text}")
    return response.json() if response.content else None


def clear_faults():
    for target in FAULT_TARGETS:
        body = {"target": target, "latency_ms": {"min": 0, "max": 0}, "error_rate": 0, "fail_next": 0}
        if target == "payment":
            body["timeout_rate"] = 0
        send("PUT", f"{ADMIN_URL}/admin/faults", body)


def prepare_server(schema):
    """最初の 1 件の前に、遅延と障害を 0 にし、時刻を止め、マスターの値を読む。"""
    send("POST", f"{ADMIN_URL}/admin/reset", {})
    fix_clock()
    # 決済とストアの失敗の既定は、0 ではない
    clear_faults()
    for path, item in schema.raw_schema["paths"].items():
        for method in item:
            endpoint = f"{method.upper()} {path}"
            if not path.startswith("/v1/") or method not in ("get", "post", "put", "delete", "patch"):
                continue
            body = {"endpoint": endpoint, "min_ms": 0, "max_ms": 0, "reset_rate": 0}
            if endpoint in PROPORTIONAL_ENDPOINTS:
                body["per_unit_ms"] = 0
            send("PUT", f"{ADMIN_URL}/admin/latency", body)
    for item in send("GET", f"{LOAD_URL}/v1/master/items")["data"]:
        max_stacks[item["id"]] = item["max_stack"]
    sale_period.update(send("PUT", f"{ADMIN_URL}/admin/limited-items/1", {}))


def user_state(label):
    """エンドポイント label が成功する、ユーザーの状態。"""
    state = {
        "wallet": {"paid_gems": 1_000_000, "free_gems": 1_000_000, "coins": 1_000_000_000},
        "stamina": {"current": 100, "updated_at": NOW},
        "inventory": [{"item_id": MATERIAL, "quantity": 999}, {"item_id": CONSUMABLE, "quantity": 99}],
        "presents": [
            {"reward": {"type": "item", "item_id": MATERIAL, "quantity": 1}},
            {"reward": {"type": "coins", "item_id": None, "quantity": 1}},
        ],
        "last_login_bonus_date": None,
        "quest_in_progress": {"quest_id": EXISTING_IDS["quest_id"], "started_at": NOW},
    }
    if label.endswith("/start"):
        state["quest_in_progress"] = None
    if label.endswith("/purchases") and "/limited-items/" in label:
        state["limited_items"] = [{"limited_item_id": 1, "status": "reserved"}]
    return state


def reset(*targets):
    send("POST", f"{ADMIN_URL}/admin/reset", {"targets": targets})


def fix_clock():
    send("PUT", f"{ADMIN_URL}/admin/clock", {"mode": "fixed", "now": NOW})


def shared_states(label):
    return [target for part, target in SHARED_STATES.items() if part in label]


def prepare_load(label):
    """負荷用の label に送る直前の状態を作り、パスに使える実在の ID を返す。"""
    ids = dict(EXISTING_IDS)
    reset("idempotency", "random", *shared_states(label))
    if any(part in label for part in USER_STATE_PARTS):
        user = send("PUT", f"{ADMIN_URL}/admin/users/{USER}", user_state(label))
        ids["item_uid"] = next(slot["item_uid"] for slot in user["inventory"] if slot["item_id"] == CONSUMABLE)
    if label.endswith("/donations"):
        send("POST", f"{LOAD_URL}/v1/guilds/1/join", user=USER)
    if "/rooms/" in label:
        ids["room_id"] = send("POST", f"{LOAD_URL}/v1/rooms", {}, user=OTHER_USER)["id"]
    return ids


def prepare_admin(label, is_first):
    """管理用の label に送る直前の状態を作り、パスに使える実在の ID を返す。"""
    if is_first:
        # 前のエンドポイントが変えた設定を戻す
        reset("clock", "random", "latency", "faults")
        # GET /admin/state の latencies を、空でなくする
        send("PUT", f"{ADMIN_URL}/admin/latency", {"endpoint": "GET /v1/health", "min_ms": 0, "max_ms": 1})
    if is_first or label == "PUT /admin/clock":
        # offset は、今の時刻に足し合わせる
        fix_clock()
    if is_first or label == "PUT /admin/faults":
        # 省いた率は、今の値で補われる
        clear_faults()
    states = shared_states(label)
    if states:
        reset(*states)
    if "/users/" in label:
        send("PUT", f"{ADMIN_URL}/admin/users/{CHANGED_USER}", user_state(label))
    return dict(EXISTING_IDS)


def is_positive(case):
    return case.meta is None or case.meta.generation.mode.is_positive


@schemathesis.hook
def before_call(context, case, kwargs):
    global prepared_label, state_changed
    label = case.operation.label
    if not max_stacks:
        prepare_server(case.operation.schema)
    # 準備するのは、次のときだけ。
    # エンドポイントの最初の 1 件。
    # 前のリクエストが状態を変えたかもしれないとき。
    # 変わったまま送ると、定義に合わない値を誤って受け取ることがある。
    # そのときも、前の成功のせいで 404、409、422 になる。
    # その結果、断ったものとみなされる。
    # 知らないクエリを付けたものや、Content-Type だけを変えたものも、
    # 成功して状態を変えることがある。
    # そのため、定義に合う値かどうかでは決めない
    is_first = label != prepared_label
    if is_first or state_changed:
        current_ids.clear()
        current_ids.update(prepare_load(label) if " /v1/" in label else prepare_admin(label, is_first))
        prepared_label = label
    # 応答がないと after_call は呼ばれない。
    # 先に印を付け、断られたときに消す。
    # 405 を見るために、エンドポイントと違うメソッドで送ることもある。
    # そのため、送るメソッドで決める
    state_changed = case.method.upper() != "GET"
    # 定義に合う ID のうち、奇数は実在するものに置き換えて成功の応答を見る。
    # 偶数はそのまま送り、ないときの応答を見る。
    # 最大値は、範囲の端を確かめるので置き換えない
    if case.meta is None or case.meta.is_negative_at(ParameterLocation.PATH):
        return
    for name, value in case.path_parameters.items():
        if name in current_ids and str(value).isascii() and str(value).isdigit():
            if int(value) % 2 == 1 and int(value) != MAX_ID:
                case.path_parameters[name] = current_ids[name]


@schemathesis.hook
def after_call(context, case, response):
    global state_changed
    if 400 <= response.status_code < 500:
        state_changed = False
    if is_positive(case) and 200 <= response.status_code < 300:
        succeeded.add(case.operation.label)


@schemathesis.hook
def teardown(context, schema):
    """選んだエンドポイントのどれかで、成功の応答を 1 回も見ていなければ失敗にする。

    応答の形を確かめないまま合格になるため。1 件も送られなかったエンドポイントも、ここで見つける。
    """
    selected = {result.ok().label for result in schema.get_all_operations() if isinstance(result, Ok)}
    missing = sorted(selected - succeeded)
    if missing:
        raise RuntimeError(f"成功の応答を 1 回も確かめていない: {', '.join(missing)}")


def error_code(response):
    try:
        return response.json()["error"]["code"]
    except (ValueError, KeyError, TypeError):
        return None


def parse_time(text):
    """日時か日付を読む。読めなければ None を返す。"""
    try:
        time = datetime.fromisoformat(text)
    except (TypeError, ValueError):
        return None
    return time if time.tzinfo else time.replace(tzinfo=timezone.utc)


def is_out_of_range(text):
    """サーバーが受け取る、UTC の 1970〜8999 年の外か。"""
    time = parse_time(text)
    if time is None:
        return False
    try:
        return not 1970 <= time.astimezone(timezone.utc).year <= 8999
    except OverflowError:
        # UTC にすると、0 年か 10000 年になる
        return True


def times_in(value, names):
    """本文の中の、names の項目の文字列をすべて返す。"""
    if isinstance(value, list):
        for item in value:
            yield from times_in(item, names)
    elif isinstance(value, dict):
        for name, item in value.items():
            if name in names and isinstance(item, str):
                yield item
            yield from times_in(item, names)


def has_duplicates(values):
    values = list(values)
    return len(values) != len(set(values))


# ここから下は、定義に合うのに 400 になる条件。どれも、定義の説明に書いてある


def breaks_latency_rule(body, path_parameters):
    endpoint = body["endpoint"]
    return (
        body["min_ms"] > body["max_ms"]
        or (endpoint in LOCKING_ENDPOINTS and body["max_ms"] > 200)
        or ("per_unit_ms" in body and endpoint not in PROPORTIONAL_ENDPOINTS)
    )


def breaks_fault_rule(body, path_parameters):
    latency = body.get("latency_ms", {"min": 0, "max": 0})
    # 省いた率は、準備で 0 にしてある
    return (
        latency["min"] > latency["max"]
        or body.get("error_rate", 0) + body.get("timeout_rate", 0) > 1
        or ("timeout_rate" in body and body["target"] != "payment")
    )


def breaks_limited_item_rule(body, path_parameters):
    starts_at = parse_time(body.get("sale_starts_at", sale_period["sale_starts_at"]))
    ends_at = parse_time(body.get("sale_ends_at", sale_period["sale_ends_at"]))
    return starts_at is not None and ends_at is not None and starts_at >= ends_at


def breaks_raid_rule(body, path_parameters):
    return body["current_hp"] > body["max_hp"]


def breaks_present_rule(present):
    reward = present["reward"]
    item_id = reward["item_id"]
    return (
        (reward["type"] == "item") != (item_id is not None)
        or (max_stacks.get(item_id) == 1 and reward["quantity"] > 100)
        or "\0" in present.get("message", "")
    )


def breaks_user_rule(body, path_parameters):
    inventory = body.get("inventory", [])
    # 日付を省くと、今の値で確かめる。準備で消してあるのは、CHANGED_USER だけ
    keeps_date = "last_login_bonus_date" not in body and path_parameters.get("user_id") != CHANGED_USER
    has_date = keeps_date or body.get("last_login_bonus_date") is not None
    return (
        any(slot["quantity"] > max_stacks.get(slot["item_id"], MAX_ID) for slot in inventory)
        or has_duplicates(slot["item_id"] for slot in inventory if max_stacks.get(slot["item_id"], 2) > 1)
        or any(breaks_present_rule(present) for present in body.get("presents", []))
        or (body.get("login_bonus_consecutive_days") == 0 and has_date)
        or has_duplicates(item["limited_item_id"] for item in body.get("limited_items", []))
        or any(is_out_of_range(text) for text in times_in(body, {"last_login_bonus_date"}))
    )


def breaks_friend_rule(body, path_parameters):
    return body["target_user_id"] == USER


RULES = {
    "PUT /admin/latency": breaks_latency_rule,
    "PUT /admin/faults": breaks_fault_rule,
    "PUT /admin/limited-items/{limited_item_id}": breaks_limited_item_rule,
    "PUT /admin/raids/{raid_id}": breaks_raid_rule,
    "PUT /admin/users/{user_id}": breaks_user_rule,
    "POST /v1/friends/requests": breaks_friend_rule,
}


def is_documented_rejection(case, response):
    """定義に合うリクエストへの 400 が、定義の説明に書いてある条件によるものか。"""
    if response.status_code != 400 or error_code(response) != "invalid_parameter":
        return False
    if not isinstance(case.body, dict):
        return False
    if case.operation.label.split(" ")[1].startswith("/admin/"):
        if any(is_out_of_range(text) for text in times_in(case.body, DATE_TIME_NAMES)):
            return True
    rule = RULES.get(case.operation.label)
    return rule is not None and rule(case.body, case.path_parameters)


@schemathesis.hook
def filter_failure(context, failure, case, response):
    """False を返した不合格だけを落とす。"""
    if case.meta is None:
        return True
    if isinstance(failure, RejectedPositiveData):
        return not is_documented_rejection(case, response)
    # 空や / を含む値では、パスがほかの形になり、エンドポイントまで届かない
    if case.meta.is_negative_at(ParameterLocation.PATH) and error_code(response) == "route_not_found":
        return False
    return True
