// REST client for the bridge API (README "API") and display helpers.

async function request(path, { method = "GET", body } = {}) {
  const headers = {};
  if (body !== undefined) headers["Content-Type"] = "application/json";
  const resp = await fetch(path, {
    method,
    headers,
    body: body === undefined ? undefined : typeof body === "string" ? body : JSON.stringify(body),
    cache: "no-store",
  });
  const raw = await resp.text();
  let data = raw;
  try {
    data = raw ? JSON.parse(raw) : null;
  } catch {
    data = raw;
  }
  if (!resp.ok) {
    const reason = data && typeof data === "object" ? data.error : String(data || "").slice(0, 200);
    throw new Error(reason || `HTTP ${resp.status}`);
  }
  return data;
}

export const api = {
  get: (path) => request(path),
  post: (path, body) => request(path, { method: "POST", body: body ?? {} }),
  put: (path, body) => request(path, { method: "PUT", body }),
};

/** HTTP status and JSON body of a probe (/livez, /readyz) without throwing; status 0 when it does not answer. */
export async function probe(path) {
  try {
    const resp = await fetch(path, { cache: "no-store" });
    let body = null;
    try {
      body = await resp.json();
    } catch {
      /* not JSON */
    }
    return { status: resp.status, body };
  } catch {
    return { status: 0, body: null };
  }
}

/** The first 8 characters of an id; the whole id goes into a title. */
export const shortId = (id) => (id ? String(id).slice(0, 8) : "–");
export const clone = (v) => JSON.parse(JSON.stringify(v));

export function download(name, text, type = "application/json") {
  const url = URL.createObjectURL(new Blob([text], { type }));
  const a = document.createElement("a");
  a.href = url;
  a.download = name;
  a.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}

/** dBFS as text ("–" for silence). */
export const db = (v) => (v > -119 ? `${Number(v).toFixed(1)} dB` : "–");
export const num = (v, digits = 0) => (Number.isFinite(v) ? Number(v).toFixed(digits) : "–");

/** Port session states as pills. */
export const PORT_STATE = {
  ready: { text: "ready", kind: "ok" },
  connecting: { text: "connecting", kind: "warn" },
  error: { text: "error", kind: "bad" },
  idle: { text: "idle", kind: "neutral" },
};

/** Feed video states as pills. */
export const VIDEO_STATE = {
  running: { text: "running", kind: "ok" },
  slate: { text: "slate (no input)", kind: "warn" },
  error: { text: "error", kind: "bad" },
  idle: { text: "off", kind: "neutral" },
};

export const TARGET_NAME = (t) => t.name || `${t.type} ${t.id}`;
