<script setup>
// The TalkToMe ports of this bridge (assigned in TalkToMe's admin): session, talk state and talk
// buttons, levels, who the port hears (via which target, at which volume, jitter buffer), feed video.
import { computed } from "vue";
import Pill from "./Pill.vue";
import Level from "./Level.vue";
import { live, talk } from "../store.js";
import { PORT_STATE, VIDEO_STATE, TARGET_NAME, num } from "../api.js";

const ports = computed(() => live.status?.ports || []);
const channelLabel = (n) => {
  const c = live.status?.channels?.find((x) => x.number === n);
  return n ? `${n}${c?.label ? " · " + c.label : ""}` : "–";
};
</script>

<template>
  <div v-if="!ports.length" class="panel empty">
    No ports. In TalkToMe's admin, assign a user (talk and listen) or a feed (send only) to the bridge
    <strong>{{ live.status?.bridge_name }}</strong> and pick its devices <code>MXL n …</code>. Each user port needs a TalkToMe user that only the
    bridge uses.
  </div>
  <div class="cards">
    <div v-for="p in ports" :key="p.id" class="panel">
      <h3>
        {{ p.label }} <span class="muted small">{{ p.kind }} · {{ p.id }}</span>
        <span class="spacer"></span>
        <Pill v-bind="PORT_STATE[p.state] || PORT_STATE.idle" :title="p.error" />
        <Pill v-if="p.kind === 'user'" :text="p.talking ? (p.locked ? 'talking (latched)' : 'talking') : 'not talking'" :kind="p.talking ? 'ok' : 'neutral'" :title="p.talk_sources" />
        <Pill v-else text="feed: always sends" kind="ok" />
      </h3>
      <div v-if="p.error" class="msg err">{{ p.error }}</div>
      <dl class="kv">
        <dt>Talk input</dt>
        <dd>
          <Level :value="p.input_db" label="to TalkToMe" /> channel {{ channelLabel(p.input_channel) }}
          <Pill v-if="p.input_channel && p.input_missing" text="no MXL input" kind="warn" />
        </dd>
        <template v-if="p.kind === 'user'">
          <dt>Return</dt>
          <dd><Level :value="p.output_db" label="from TalkToMe" /> channel {{ channelLabel(p.output_channel) }}</dd>
          <dt>Trigger</dt>
          <dd>{{ p.trigger_mode }}<span v-if="p.talk_sources" class="muted"> · active: {{ p.talk_sources }}</span></dd>
          <dt>Talks to</dt>
          <dd>{{ p.targets.map(TARGET_NAME).join(", ") || "no targets (set them in TalkToMe)" }}</dd>
          <dt>Addressed by</dt>
          <dd>{{ p.addressed_by.join(", ") || "–" }}</dd>
        </template>
        <dt>RTP</dt>
        <dd>{{ num(p.rtp_sent) }} sent · {{ num(p.rtp_received) }} received<span v-if="p.encoder_errors" class="bad"> · {{ p.encoder_errors }} encoder errors</span></dd>
        <dt>Sessions</dt>
        <dd>{{ p.sessions_created }} created<span class="muted small"> (a new one after a TalkToMe restart, a kick or a lost event stream)</span></dd>
      </dl>
      <div v-if="p.kind === 'user'" class="actions">
        <button class="btn small" :class="{ secondary: !(p.talking && !p.locked && p.talk_sources.includes('rest')) }" @click="talk(p.id, 'on')">Talk</button>
        <button class="btn small" :class="{ secondary: !p.locked }" @click="talk(p.id, 'latch')">Latch</button>
        <button class="btn small secondary" @click="talk(p.id, 'off')">Off</button>
        <span class="muted small">OR-ed with TalkToMe's trigger ({{ p.trigger_mode }})</span>
      </div>
      <template v-if="p.kind === 'user'">
        <h3 class="sub">Hears</h3>
        <table v-if="p.consumers.length">
          <thead>
            <tr><th>Talker</th><th>Via</th><th class="num">Volume</th><th class="num">Buffer</th><th class="num">Lost</th><th class="num">Late</th><th class="num">Concealed</th></tr>
          </thead>
          <tbody>
            <tr v-for="c in p.consumers" :key="c.local_port" :class="{ dim: !c.active }">
              <td>{{ c.speaker || "user " + c.speaker_user_id }}<span v-if="c.own_port" class="muted small"> (this bridge)</span></td>
              <td>{{ c.via }}</td>
              <td class="num">{{ Math.round(c.gain * 100) }}%</td>
              <td class="num" :title="`target ${num(c.target_ms)} ms`">{{ c.active ? num(c.jitter_ms) + " ms" : "idle" }}</td>
              <td class="num">{{ num(c.lost) }}</td>
              <td class="num">{{ num(c.late) }}</td>
              <td class="num">{{ num(c.concealed) }}</td>
            </tr>
          </tbody>
        </table>
        <p v-else class="note">Nobody this port can hear is connected.</p>
      </template>
      <template v-else-if="p.video">
        <h3 class="sub">Feed video <Pill v-bind="VIDEO_STATE[p.video.state] || VIDEO_STATE.idle" :title="p.video.error" /></h3>
        <dl class="kv">
          <dt>Source</dt>
          <dd>channel {{ channelLabel(p.video.channel) }} · {{ p.video.source || "no input" }}</dd>
          <dt>Encoder</dt>
          <dd>{{ p.video.encoder || "–" }} · {{ num(p.video.fps, 1) }} fps · 1280×720</dd>
          <dt>Frames</dt>
          <dd>{{ num(p.video.frames) }} pictures · {{ num(p.video.slate_frames) }} slate · {{ num(p.video.keyframe_requests) }} keyframe requests</dd>
        </dl>
        <div v-if="p.video.error" class="msg err">{{ p.video.error }}</div>
      </template>
    </div>
  </div>
</template>

<style scoped>
.sub { margin-top: 14px; }
</style>
