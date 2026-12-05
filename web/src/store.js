// Shared UI state: the bridge status (WebSocket /api/v1/events, four times a second, polled every
// 2 s while the socket is down), info, NMOS, environment, settings and readiness, and the actions
// every tab uses.
import { reactive } from "vue";
import { api, probe } from "./api.js";

export const live = reactive({
  info: null, // GET /api/v1/info
  status: null, // GET /api/v1/status, newest from the WebSocket
  nmos: null, // GET /api/v1/nmos
  environment: [], // GET /api/v1/environment
  settings: null, // GET /api/v1/settings
  ready: null, // GET /readyz
  connected: false,
  everConnected: false,
  error: "", // API unreachable
  actionError: "", // the last failed action (banner)
  notice: "", // the last action's result worth showing (banner)
});

/** Runs an action; a failure goes to the error banner. Returns the result (true for an empty answer), or undefined. */
export async function act(fn, notice = "") {
  try {
    const result = await fn();
    live.actionError = "";
    if (notice) live.notice = typeof notice === "function" ? notice(result) : notice;
    return result ?? true;
  } catch (e) {
    live.actionError = e.message;
    return undefined;
  }
}

export async function loadSettings() {
  live.settings = await api.get("/api/v1/settings");
}

let socket = null;
let pollTimer = null;
let slowTimer = null;
let stopped = false;

async function pollStatus() {
  try {
    live.status = await api.get("/api/v1/status");
    live.error = "";
  } catch (e) {
    live.error = `The bridge does not answer: ${e.message}`;
  }
}

async function pollSlow() {
  live.ready = await probe("/readyz");
  try {
    live.nmos = await api.get("/api/v1/nmos");
  } catch {
    /* shown as missing */
  }
}

function connect() {
  if (stopped) return;
  const url = `${location.protocol === "https:" ? "wss" : "ws"}://${location.host}/api/v1/events`;
  socket = new WebSocket(url);
  socket.onopen = () => {
    live.connected = true;
    live.everConnected = true;
    live.error = "";
  };
  socket.onmessage = (e) => {
    try {
      live.status = JSON.parse(e.data);
    } catch {
      /* ignore a broken frame */
    }
  };
  socket.onclose = () => {
    live.connected = false;
    if (!stopped) setTimeout(connect, 1000);
  };
}

export async function startLive() {
  stopped = false;
  try {
    live.info = await api.get("/api/v1/info");
    live.environment = await api.get("/api/v1/environment");
    await loadSettings();
  } catch (e) {
    live.error = `The bridge does not answer: ${e.message}`;
  }
  await pollStatus();
  await pollSlow();
  connect();
  pollTimer = setInterval(() => {
    if (!live.connected) pollStatus();
  }, 2000);
  slowTimer = setInterval(pollSlow, 5000);
}

export function stopLive() {
  stopped = true;
  clearInterval(pollTimer);
  clearInterval(slowTimer);
  socket?.close();
}

/** POST /api/v1/ports/{id}/talk */
export const talk = (id, action) => act(() => api.post(`/api/v1/ports/${encodeURIComponent(id)}/talk`, { action }));

/** The value of an environment setting. */
export const envValue = (name) => live.environment.find((e) => e.name === name)?.value ?? "";
