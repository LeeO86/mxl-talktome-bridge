// A TalkToMe browser client that sends a camera, for feed_video_return.py. It runs in the Playwright image
// and takes orders over HTTP on port 9000: /<order>?name=value answers JSON.
//   open?name=&password=&kind=feed|commentary&source=file|page   log in and select the camera
//   camera?on=1|0, resize?width=&height=, state, screenshot?file=, close
// source=page: the picture and the sound come from the page itself: the test picture of ttb-flow-tool, a
// white field and a tone in the first 200 ms of every second (UTC). source=file: Chromium reads
// $CAMERA_FILE as its camera.
const { chromium } = require("playwright");
const http = require("node:http");
const fs = require("node:fs");
const BASE = process.env.TALKTOME_URL;
const FPS = Number(process.env.CAMERA_FPS || 15);

// Runs in the page before its own scripts.
function fakeDevices(fps) {
  const bars = ["#fff", "#ff0", "#0ff", "#0f0", "#f0f", "#f00", "#00f", "#808080"];
  const canvas = document.createElement("canvas");
  canvas.width = 1280;
  canvas.height = 720;
  const g = canvas.getContext("2d");
  const on = () => Date.now() % 1000 < 200;
  let ticks = 0;
  function draw() {
    const [w, h] = [canvas.width, canvas.height];
    g.fillStyle = "#000";
    g.fillRect(0, 0, w, h);
    bars.forEach((c, i) => { g.fillStyle = c; g.fillRect((i * w) / 8, 0, w / 8 + 1, h / 2); });
    g.fillStyle = "#fff";
    g.fillRect(0, h * 0.9, w * 0.1, h * 0.1);
    g.beginPath();
    g.arc(w * 0.8, h * 0.75, h * 0.15, 0, 7);
    g.fill();
    if (on()) g.fillRect(w * 0.4, h * 0.6, w * 0.2, h * 0.3);
    // Something small moves, so that no two pictures are the same.
    g.fillRect((ticks++ * 8) % (w * 0.3), h * 0.55, 8, 8);
  }
  window.testResize = (w, h) => { canvas.width = w; canvas.height = h; };
  const real = navigator.mediaDevices.getUserMedia.bind(navigator.mediaDevices);
  let audio;
  function sound() {
    if (!audio) {
      const context = new AudioContext({ sampleRate: 48000 });
      const tone = new OscillatorNode(context, { frequency: 1000 });
      const gain = new GainNode(context, { gain: 0 });
      const out = context.createMediaStreamDestination();
      tone.connect(gain).connect(out);
      tone.start();
      // The wall clock of the context's time 0: the smallest seen, the context is only ever behind.
      let zero = Infinity;
      const seen = () => { if (context.state === "running") zero = Math.min(zero, Date.now() / 1000 - context.currentTime); };
      setInterval(seen, 7);
      let done = 0;
      setInterval(() => {
        const second = Math.ceil(Date.now() / 1000 + 0.05);
        if (zero === Infinity || second === done) return;
        done = second;
        gain.gain.setValueAtTime(0.3, second - zero);
        gain.gain.setValueAtTime(0, second + 0.2 - zero);
      }, 100);
      audio = { context, out };
    }
    audio.context.resume();
    return audio.out.stream.getAudioTracks()[0].clone();
  }
  navigator.mediaDevices.getUserMedia = async (constraints) => {
    const tracks = [];
    if (constraints?.audio) tracks.push(sound());
    if (constraints?.video) {
      const track = canvas.captureStream(0).getVideoTracks()[0];
      // A picture on every 1/fps of the second, so that one is taken just when the field gets white.
      let last = 0;
      const timer = setInterval(() => {
        const now = Math.floor((Date.now() / 1000) * fps + 1e-6);
        if (track.readyState === "ended") clearInterval(timer);
        if (now === last) return;
        last = now;
        draw();
        track.requestFrame();
      }, 1);
      tracks.push(track);
    }
    return tracks.length ? new MediaStream(tracks) : real(constraints);
  };
}

let browser, page, errors = [];
const orders = {
  async open({ name, password, kind = "feed", source = "page" }) {
    await orders.close();
    const args = ["--no-sandbox", "--use-fake-ui-for-media-stream", "--use-fake-device-for-media-stream", "--autoplay-policy=no-user-gesture-required"];
    if (source === "file") args.push(`--use-file-for-fake-video-capture=${process.env.CAMERA_FILE}`);
    browser = await chromium.launch({ args });
    const context = await browser.newContext({ ignoreHTTPSErrors: true, permissions: ["microphone", "camera"], viewport: { width: 1200, height: 800 } });
    page = await context.newPage();
    errors = [];
    page.on("pageerror", (e) => errors.push(e.message));
    page.on("dialog", (d) => d.accept());
    if (source === "page") await page.addInitScript(fakeDevices, FPS);
    await page.goto(BASE + "/", { waitUntil: "networkidle" });
    await page.waitForTimeout(800);
    await page.fill("#login-username", name);
    await page.fill("#login-password", password);
    await page.press("#login-password", "Enter");
    page.kind = kind;
    await orders.camera({ on: "1" });
    return { ok: true };
  },
  async camera({ on }) {
    if (page.kind === "commentary") {
      // The list of cameras is filled once the settings of the position are there.
      await page.waitForFunction(() => {
        const select = document.getElementById("commentary-camera-select");
        return select && !document.getElementById("commentary-camera-selector").hidden && [...select.options].some((o) => o.value);
      }, null, { timeout: 15000 });
      await page.evaluate((camera) => {
        const select = document.getElementById("commentary-camera-select");
        select.value = camera ? [...select.options].find((o) => o.value).value : "";
        select.dispatchEvent(new Event("change", { bubbles: true }));
      }, on === "1");
      return { ok: true };
    }
    await page.click("#feed-video-source", { timeout: 15000 });
    const choices = page.locator("#feed-camera-picker button");
    await choices.filter({ hasText: on === "1" ? "Default camera" : "Off" }).first().click({ timeout: 10000 });
    return { ok: true };
  },
  async resize({ width, height }) {
    await page.evaluate(([w, h]) => window.testResize(w, h), [Number(width), Number(height)]);
    return { ok: true };
  },
  async state() {
    if (!page) return { open: false };
    return { open: true, errors, status: await page.evaluate(() => document.getElementById("feed-video-status")?.textContent || "") };
  },
  async screenshot({ file }) {
    await page.screenshot({ path: file });
    return { ok: true };
  },
  // The test picture as a file for source=file: some JPEGs one after the other.
  async record({ file, width = "1280", height = "720" }) {
    const b = await chromium.launch({ args: ["--no-sandbox"] });
    const p = await b.newPage({ viewport: { width: Number(width), height: Number(height) } });
    const frames = [];
    for (let i = 0; i < 8; i++) {
      await p.setContent(`<body style="margin:0;background:#000"><canvas id=c width=${width} height=${height} style="display:block"></canvas>`);
      await p.evaluate((n) => {
        const c = document.getElementById("c"), g = c.getContext("2d"), w = c.width, h = c.height;
        ["#fff", "#ff0", "#0ff", "#0f0", "#f0f", "#f00", "#00f", "#808080"].forEach((k, i) => { g.fillStyle = k; g.fillRect((i * w) / 8, 0, w / 8 + 1, h / 2); });
        g.fillStyle = "#fff";
        g.fillRect(0, h * 0.9, w * 0.1, h * 0.1);
        g.beginPath();
        g.arc(w * 0.8, h * 0.75, h * 0.15, 0, 7);
        g.fill();
        g.fillRect((n * 16) % (w * 0.3), h * 0.55, 8, 8);
      }, i);
      frames.push(await p.screenshot({ type: "jpeg", quality: 95 }));
    }
    await b.close();
    fs.writeFileSync(file, Buffer.concat(frames));
    return { ok: true };
  },
  async close() {
    await browser?.close();
    browser = page = undefined;
    return { ok: true };
  },
};

http.createServer(async (request, response) => {
  const url = new URL(request.url, "http://x");
  const order = orders[url.pathname.slice(1)];
  let body;
  try {
    body = order ? await order(Object.fromEntries(url.searchParams)) : { error: "unknown order" };
  } catch (e) {
    body = { error: String(e.message).slice(0, 500) };
  }
  response.setHeader("content-type", "application/json");
  response.end(JSON.stringify(body));
}).listen(9000);
