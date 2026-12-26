// 購入を 1 件ずつか同時に送るか、2 つの GET を交互に送る。
// 送った 1 件ごとに、時間とステータスを残す。
// scripts/verify-payment-timeout.sh が、k6 のコンテナに標準入力で渡す。
// 条件は、引数で渡す。
// 1 件ごとに、応答の時間、ステータス、エラーのコードを ghost_request に残す。
// 判定は、呼ぶ側が行う。
// MODE は次のどれか。
//   serial: 購入を COUNT 件、順に送る
//   burst: 購入を COUNT 件、1 件ごとに新しくつないで同時に送る
//   probe: GET /v1/health と GET /v1/users/me を、交互に COUNT 件ずつ送る
// serial と probe は 1 本の接続で、応答を待ってから次を送る。
// DOC: https://grafana.com/docs/k6/latest/javascript-api/k6-http/params/
// DOC: https://grafana.com/docs/k6/latest/using-k6/scenarios/executors/per-vu-iterations/
import http from "k6/http";
import exec from "k6/execution";
import { Trend } from "k6/metrics";

const request = new Trend("ghost_request", true);

const MODE = __ENV.MODE;
const COUNT = Number(__ENV.COUNT);
const URL = "http://server:18080";
const HEADERS = { Authorization: `Bearer user-${__ENV.USER_ID}` };

export const options = {
  scenarios: {
    [MODE]: {
      executor: "per-vu-iterations",
      exec: MODE,
      vus: MODE === "burst" ? COUNT : 1,
      iterations: 1,
      maxDuration: "5m",
    },
  },
};

function errorCode(response) {
  if (response.status === 0) {
    return "send_failed";
  }
  if (response.status >= 200 && response.status <= 299) {
    return "ok";
  }
  try {
    return String(response.json("error.code"));
  } catch {
    return "unreadable";
  }
}

// 応答を 1 件残す。
// duration は、接続ができて送る直前から、応答を受け取り終わるまで。
// 送れないか、応答を最後まで受け取れないと、ステータスは 0 になる
// DOC: https://grafana.com/docs/k6/latest/javascript-api/k6-http/response/
function record(label, response, tags) {
  request.add(response.timings.duration, {
    label,
    code: errorCode(response),
    status_code: String(response.status),
    ...tags,
  });
}

function purchase(number) {
  const response = http.post(
    `${URL}${__ENV.PURCHASE_PATH}`,
    JSON.stringify({ product_id: __ENV.PRODUCT_ID }),
    {
      headers: {
        ...HEADERS,
        "Content-Type": "application/json",
        "Idempotency-Key": __ENV.KEY || `${__ENV.KEY_PREFIX}-${number}`,
      },
      redirects: 0,
      timeout: "10s",
    },
  );
  record(String(number), response, { body: String(response.body) });
}

export function serial() {
  for (let number = 1; number <= COUNT; number++) {
    purchase(number);
  }
}

export function burst() {
  purchase(exec.vu.idInTest);
}

export function probe() {
  for (let i = 0; i < COUNT; i++) {
    for (const path of ["/v1/health", "/v1/users/me"]) {
      // 認証が要らないほうは、Authorization を読まない
      const params = { headers: HEADERS, redirects: 0, timeout: "5s" };
      record(path, http.get(`${URL}${path}`, params), {});
    }
  }
}

// 標準出力には、--out json の行だけを出す
export function handleSummary() {
  return {};
}
