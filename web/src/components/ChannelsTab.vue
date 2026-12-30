<script setup>
// The virtual channels: label, which channels of the IS-05 input flow feed TalkToMe, what happens
// without input, the IS-05 connections, the return flow. Edits stay here until "Apply".
import { computed, reactive, watch } from "vue";
import Pill from "./Pill.vue";
import IdCode from "./IdCode.vue";
import Level from "./Level.vue";
import { api, clone, num } from "../api.js";
import { act, live, loadSettings } from "../store.js";

function base() {
  return (live.settings?.channels || []).map((c) => ({ number: c.number, label: c.label, audio_channels: c.audio_channels.join(","), no_input: c.no_input, video_return_feed_id: c.video_return_feed_id }));
}
// Starts from the loaded settings (the tab may open after they arrived).
const draft = reactive({ channels: base() });
const dirty = computed(() => JSON.stringify(draft.channels) !== JSON.stringify(base()));
// The draft follows the loaded settings until it is edited (then it keeps the edit).
let loaded = JSON.stringify(base());
watch(
  () => live.settings,
  () => {
    if (JSON.stringify(draft.channels) === loaded || !draft.channels.length) draft.channels = clone(base());
    loaded = JSON.stringify(base());
  },
  { immediate: true },
);
const statusOf = (n) => live.status?.channels?.find((c) => c.number === n) || {};
// The channels of VIDEO_RETURN_CHANNELS.
const videos = computed(() => draft.channels.filter((c) => statusOf(c.number).video_return).map((c) => ({ c, v: statusOf(c.number).video_return })));
const stateKind = { running: "ok", connecting: "neutral", waiting: "neutral", no_port: "neutral" };
function feedChoices(c, v) {
  const known = v.feeds.map((f) => ({ id: f.id, name: `${f.name} (${f.id})` }));
  const chosen = c.video_return_feed_id;
  if (chosen && !known.some((f) => f.id === chosen)) known.push({ id: chosen, name: `feed ${chosen} (no video now)` });
  return [{ id: 0, name: "the first one" }, ...known];
}
const portsOn = (n) => (live.status?.ports || []).filter((p) => p.input_channel === n || p.output_channel === n).map((p) => p.label);
const nameOf = (c) => c.label.trim() || `Channel ${c.number}`;
const duplicate = (c) => draft.channels.some((o) => o.number !== c.number && nameOf(o) === nameOf(c));

async function apply() {
  const channels = draft.channels.map((c) => ({
    number: c.number,
    label: c.label,
    audio_channels: String(c.audio_channels).split(",").map((v) => Number(v.trim())).filter(Boolean),
    no_input: c.no_input,
    video_return_feed_id: Number(c.video_return_feed_id),
  }));
  if (await act(() => api.put("/api/v1/settings", { channels }), "Channels saved.")) await loadSettings();
}
</script>

<template>
  <div class="panel">
    <h3>
      Channels <span class="spacer"></span>
      <button class="btn small secondary" :disabled="!dirty" @click="draft.channels = clone(base())">Discard</button>
      <button class="btn small" :disabled="!dirty" @click="apply">Apply</button>
    </h3>
    <table>
      <thead>
        <tr>
          <th>#</th><th>Label</th><th title="1-based channels of the IS-05 input flow: one (mono) or two (a pair)">Input channels</th><th>Without MXL input</th>
          <th>Talk input (IS-05)</th><th>Feed video (IS-05)</th><th>Return flow</th><th>Return</th><th class="num" title="blocks not read / not written in time">Late in / out</th><th>Ports</th>
        </tr>
      </thead>
      <tbody>
        <tr v-for="c in draft.channels" :key="c.number">
          <td><strong>{{ c.number }}</strong></td>
          <td><input v-model="c.label" :placeholder="`Channel ${c.number}`" /> <Pill v-if="duplicate(c)" text="name used twice" kind="warn" /></td>
          <td><input v-model="c.audio_channels" style="width: 70px" /></td>
          <td>
            <select v-model="c.no_input">
              <option value="silence">send silence</option>
              <option value="pause">pause the producer</option>
            </select>
          </td>
          <td class="nowrap">
            <template v-if="statusOf(c.number).audio_flow_id">
              <IdCode :id="statusOf(c.number).audio_flow_id" />
              <Pill :text="statusOf(c.number).input_open ? 'open' : 'not found'" :kind="statusOf(c.number).input_open ? 'ok' : 'warn'" />
            </template>
            <span v-else class="muted">not connected</span>
          </td>
          <td><IdCode :id="statusOf(c.number).video_flow_id || null" /></td>
          <td class="nowrap">
            <IdCode :id="statusOf(c.number).return_flow_id" />
            <Pill v-if="statusOf(c.number).return_enabled === false" text="off by NMOS" kind="warn" />
          </td>
          <td><Level :value="statusOf(c.number).return_db ?? -120" label="return" /></td>
          <td class="num">{{ num(statusOf(c.number).late_in) }} / {{ num(statusOf(c.number).late_out) }}</td>
          <td class="small">{{ portsOn(c.number).join(", ") || "–" }}</td>
        </tr>
      </tbody>
    </table>
    <p class="note">
      In TalkToMe each channel is the input device <code>MXL n (MXL to TalkToMe)</code>, the output device <code>MXL n (TalkToMe to MXL)</code> and
      the video source <code>MXL n video (MXL)</code>. On the MXL side connect the channel's receivers with IS-05 (NMOS tab); the return flow
      is always written (silence when nobody talks), unless NMOS switched its sender off (<code>master_enable</code> false). "Pause the producer": while the input flow is missing the port does not talk.
    </p>
  </div>
  <div v-if="videos.length" class="panel">
    <h3>Feed video return (TalkToMe to MXL)</h3>
    <table>
      <thead>
        <tr>
          <th>#</th><th>Feed</th><th>State</th><th>Picture</th><th>Flow</th>
          <th class="num" title="from the arrival of a picture to its MXL time">Delay</th>
          <th class="num" title="how much later the feed's sound plays so that it fits the picture, and what is left between them">Sound delay / error</th>
          <th class="num" title="RTP packets lost / pictures dropped / grains not written in time">Lost / dropped / missed</th>
        </tr>
      </thead>
      <tbody>
        <tr v-for="{ c, v } in videos" :key="c.number">
          <td><strong>{{ c.number }}</strong></td>
          <td>
            <select v-model.number="c.video_return_feed_id">
              <option v-for="f in feedChoices(c, v)" :key="f.id" :value="f.id">{{ f.name }}</option>
            </select>
          </td>
          <td><Pill :text="v.state.replace('_', ' ')" :kind="stateKind[v.state] || 'warn'" /> <span class="small muted">{{ v.state === "running" ? v.feed : v.reason }}</span></td>
          <td class="nowrap small">{{ v.source ? `${v.codec} ${v.source}, ${v.fps.toFixed(1)} fps${v.rotation ? `, turned by ${v.rotation}°` : ""}` : "–" }}</td>
          <td class="nowrap"><IdCode :id="v.flow_id" /> <span class="small">{{ v.format }}</span> <Pill v-if="v.enabled === false" text="off by NMOS" kind="warn" /></td>
          <td class="num">{{ v.state === "running" ? `${v.delay_ms.toFixed(0)} ms` : "–" }}</td>
          <td class="num">
            <template v-if="v.sync.active">{{ v.sync.audio_delay_ms.toFixed(0) }} / {{ v.sync.error_ms.toFixed(0) }} ms <Pill v-if="v.sync.limited" text="limit" kind="warn" /></template>
            <template v-else>–</template>
          </td>
          <td class="num">{{ num(v.packets_lost) }} / {{ num(v.frames_dropped) }} / {{ num(v.grains_missed) }}</td>
        </tr>
      </tbody>
    </table>
    <p class="note">
      The video of a TalkToMe feed that the channel's user port gets: assign the feed to the port's TalkToMe user and allow feed video. With several
      feeds the first one stays until it ends, unless one is chosen here (Apply above). Black is written without a picture.
    </p>
  </div>
</template>
