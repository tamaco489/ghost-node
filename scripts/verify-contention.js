// 1 つの行を取り合う API に、リクエストを送る。
// 全員が同じ時刻に 1 件ずつ送ることを繰り返すか、同時 VUS 件で続けて送る。
// scripts/verify-contention.sh がこのファイルを k6 のコンテナに標準入力で渡す。
// 条件は、引数で渡す。
// 1 件ごとに、応答の時間とステータスを ghost_request に残す。
// まとめは、呼ぶ側が計算する。
// DOC: https://grafana.com/docs/k6/latest/javascript-api/k6-execution/
// DOC: https://grafana.com/docs/k6/latest/using-k6/scenarios/executors/per-vu-iterations/
import http from "k6/http";
import exec from "k6/execution";
import { sleep } from "k6";
import { Trend } from "k6/metrics";

const request = new Trend("ghost_request", true);

const API = __ENV.API;
const VUS = Number(__ENV.VUS);
const COUNT = Number(__ENV.COUNT);
const INTERVAL_MS = Number(__ENV.INTERVAL_MS);
const ITEMS = Number(__ENV.ITEMS);
const STOCK = Number(__ENV.STOCK);
const SCORE_BASE = Number(__ENV.SCORE_BASE);
const LEAD_MS = Number(__ENV.LEAD_MS);
const LOAD_URL = __ENV.LOAD_URL;
const ADMIN_URL = __ENV.ADMIN_URL;

// 予約の記録を消し始めるのは、送る時刻のこれだけ前
const PREPARE_MS = 300;
// 1〜1000 のユーザーは、トークンの期限が切れない
const TOKEN_USERS = 1000;

const ROUNDS_MODE = __ENV.MODE !== "sustained";

function scenarios() {
  if (!ROUNDS_MODE) {
    return {
      sustained: {
        executor: "shared-iterations",
        exec: "sustained",
        vus: VUS,
        iterations: COUNT,
        maxDuration: "5m",
      },
    };
  }
  const result = {
    burst: {
      executor: "per-vu-iterations",
      exec: "burst",
      vus: VUS,
      iterations: COUNT,
      maxDuration: "10m",
    },
  };
  if (API === "reservation") {
    result.clear = {
      executor: "per-vu-iterations",
      exec: "clear",
      vus: 1,
      iterations: COUNT,
      maxDuration: "10m",
    };
  }
  if (__ENV.MODE === "probe") {
    result.probe = {
      executor: "constant-vus",
      exec: "probe",
      vus: 1,
      duration: `${LEAD_MS + COUNT * INTERVAL_MS}ms`,
    };
  }
  return result;
}

export const options = { scenarios: scenarios() };

export function setup() {
  return { start: Date.now() + LEAD_MS };
}

function errorCode(response) {
  try {
    return String(response.json("error.code"));
  } catch {
    return "unreadable";
  }
}

// 応答を 1 件残す。http_req_duration と同じく、接続を張る時間を含まない
function record(kind, response, tags) {
  let code = "ok";
  if (response.status < 200 || response.status > 299) {
    code = response.status === 0 ? "send_failed" : errorCode(response);
  } else if (kind === "post" && API === "score") {
    // 自己ベストが変わらないと、書き込みがなく、ロックを持つ時間が短くなる
    code = response.json("updated") === true ? "ok" : "not_updated";
  }
  request.add(response.timings.duration, {
    kind,
    code,
    status_code: String(response.status),
    // 0 より大きければ、この 1 件で接続を張り直している
    connecting: String(response.timings.connecting),
    ...tags,
  });
}

function post(user, item, sequence) {
  const params = { headers: { Authorization: `Bearer user-${user}` } };
  switch (API) {
    case "reservation":
      return http.post(
        `${LOAD_URL}/v1/limited-items/${item}/reservations`,
        null,
        params,
      );
    case "score":
      return http.post(
        `${LOAD_URL}/v1/rankings/1/scores`,
        JSON.stringify({ score: SCORE_BASE + sequence }),
        params,
      );
    case "raid":
      return http.post(
        `${LOAD_URL}/v1/raids/1/attacks`,
        JSON.stringify({ damage: 1 }),
        params,
      );
    default:
      throw new Error(`知らない API: ${API}`);
  }
}

// VU ごとの接続を、測る前に張っておく
function connect() {
  http.get(`${LOAD_URL}/v1/health`);
}

function sleepUntil(time) {
  const left = time - Date.now();
  if (left > 0) {
    sleep(left / 1000);
  }
}

// 送る時刻の前に、予約の記録を消す。
// 同じユーザーが、もう一度予約できるようにするため
export function clear(data) {
  const round = exec.vu.iterationInScenario;
  const target = data.start + round * INTERVAL_MS;
  sleepUntil(target - PREPARE_MS);
  for (let item = 1; item <= ITEMS; item++) {
    const response = http.put(
      `${ADMIN_URL}/admin/limited-items/${item}`,
      JSON.stringify({ stock_total: STOCK, clear_records: true }),
    );
    record("clear", response, {
      round: String(round),
      item: String(item),
      late: String(Date.now() > target),
    });
  }
}

export function burst(data) {
  const round = exec.vu.iterationInScenario;
  const target = data.start + round * INTERVAL_MS;
  // 送る時刻まで全員が待つので、同じ回の番号は、重ならずに 0〜VUS - 1 になる
  const slot = exec.scenario.iterationInTest - round * VUS;
  const item = (slot % ITEMS) + 1;
  if (round === 0) {
    connect();
  }
  // 前の回が、次の準備を始める時刻までに終わらなければ、重なっている
  const late = Date.now() > target - PREPARE_MS;
  sleepUntil(target);
  record("post", post(slot + 1, item, round), {
    round: String(round),
    item: String(item),
    late: String(late),
  });
}

export function sustained() {
  if (exec.vu.iterationInScenario === 0) {
    connect();
  }
  const sequence = exec.scenario.iterationInTest;
  const response = post((sequence % TOKEN_USERS) + 1, 1, sequence);
  record("post", response, { round: "0", item: "1", late: "false" });
}

export function probe() {
  // 1 件目は接続を張るので、残さない
  const first = exec.vu.iterationInScenario === 0;
  const response = http.get(`${LOAD_URL}/v1/users/me`, {
    headers: { Authorization: `Bearer user-${TOKEN_USERS}` },
  });
  if (!first || response.status !== 200) {
    record("probe", response, { round: "0", item: "0", late: "false" });
  }
  sleep(0.01);
}

// 標準出力には、--out json の行だけを出す
export function handleSummary() {
  return {};
}
