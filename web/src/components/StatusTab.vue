<script setup>
// Health probes, versions, TalkToMe connection, and the counters of /metrics per port.
import { computed } from "vue";
import Pill from "./Pill.vue";
import { num } from "../api.js";
import { live } from "../store.js";

const s = computed(() => live.status || {});
const r = computed(() => live.ready?.body || {});
const yes = (v) => ({ text: v ? "yes" : "no", kind: v ? "ok" : "warn" });
</script>

<template>
  <div class="grid two">
    <div class="panel">
      <h3>
        Health <span class="spacer"></span>
        <Pill :text="live.ready?.status === 200 ? 'ready' : 'not ready'" :kind="live.ready?.status === 200 ? 'ok' : 'warn'" title="/readyz" />
      </h3>
      <dl class="kv">
        <dt v-if="r.reason">Not ready</dt>
        <dd v-if="r.reason">{{ r.reason }}</dd>
        <dt>Announced to TalkToMe</dt>
        <dd><Pill v-bind="yes(r.announced)" /></dd>
        <dt>TalkToMe answers</dt>
        <dd><Pill v-bind="yes(r.talktome_reachable)" /></dd>
        <dt>Every port has a session</dt>
        <dd><Pill v-bind="yes(r.ports_ready)" /></dd>
        <dt>NMOS registered</dt>
        <dd><Pill v-bind="yes(r.nmos_registered)" /></dd>
        <dt>MXL return flows</dt>
        <dd><Pill v-bind="yes(r.mxl)" /></dd>
        <dt>Host's TAI offset is right</dt>
        <dd><Pill v-bind="yes(r.timing_trusted)" /></dd>
        <dt>Live updates</dt>
        <dd><Pill :text="live.connected ? 'connected' : 'reconnecting'" :kind="live.connected ? 'ok' : 'warn'" /></dd>
        <dt>Media ticks late</dt>
        <dd>{{ num(s.media_ticks_late) }} <span class="muted small">(the 10 ms tick fell more than 40 ms behind)</span></dd>
      </dl>
    </div>
    <div class="panel">
      <h3>TalkToMe</h3>
      <dl class="kv">
        <dt>URL</dt>
        <dd><code>{{ s.talktome_url || "–" }}</code></dd>
        <dt>Version</dt>
        <dd>
          {{ s.talktome_version || "–" }} <span class="muted">(tested {{ s.tested_against }})</span>
          <Pill v-if="s.talktome_untested" text="newer than tested" kind="warn" />
        </dd>
        <dt>Bridge id</dt>
        <dd><code>{{ s.bridge_id }}</code></dd>
        <dt>Name</dt>
        <dd>{{ s.bridge_name }}</dd>
        <dt>Credentials</dt>
        <dd>{{ s.api_key_set ? "API key set" : "no API key" }} · {{ s.token_set ? "bridge token held" : "no token" }}</dd>
        <dt>Event mode</dt>
        <dd>
          {{ s.events_mode }} <span class="muted">(setting {{ s.events_mode_setting }})</span>
          <span v-if="s.events_mode_reason" class="warn"> · fell back to polling: {{ s.events_mode_reason }}</span>
        </dd>
        <dt>RTP receive ports</dt>
        <dd>{{ s.rtp_ports_in_use }} of {{ s.rtp_ports_pool }} in use</dd>
        <dt>Config revision</dt>
        <dd><code>{{ s.config_revision || "–" }}</code></dd>
      </dl>
    </div>
    <div class="panel">
      <h3>Versions</h3>
      <dl class="kv">
        <dt>Bridge</dt>
        <dd>{{ live.info?.version || "–" }}</dd>
        <dt>MXL</dt>
        <dd><code>{{ live.info?.mxl || "–" }}</code></dd>
        <dt>nmos-cpp</dt>
        <dd><code>{{ live.info?.nmos_cpp || "–" }}</code></dd>
        <dt>Tested TalkToMe</dt>
        <dd>{{ live.info?.tested_talktome || "–" }}</dd>
      </dl>
    </div>
  </div>
  <div class="panel">
    <h3>Ports</h3>
    <table>
      <thead>
        <tr>
          <th>Port</th><th>State</th><th class="num">Talkers</th><th class="num">RTP sent</th><th class="num">RTP received</th>
          <th class="num">Lost</th><th class="num">Late</th><th class="num">Concealed</th><th class="num">Encoder errors</th><th class="num">Sessions</th>
        </tr>
      </thead>
      <tbody>
        <tr v-for="p in s.ports || []" :key="p.id">
          <td><strong>{{ p.label }}</strong> <span class="muted small">{{ p.id }}</span></td>
          <td>{{ p.state }}</td>
          <td class="num">{{ p.consumers.length }}</td>
          <td class="num">{{ num(p.rtp_sent) }}</td>
          <td class="num">{{ num(p.rtp_received) }}</td>
          <td class="num">{{ num(p.consumers.reduce((a, c) => a + c.lost, 0)) }}</td>
          <td class="num">{{ num(p.consumers.reduce((a, c) => a + c.late, 0)) }}</td>
          <td class="num">{{ num(p.consumers.reduce((a, c) => a + c.concealed, 0)) }}</td>
          <td class="num">{{ num(p.encoder_errors) }}</td>
          <td class="num">{{ num(p.sessions_created) }}</td>
        </tr>
      </tbody>
    </table>
    <p class="note">All counters, with the process and tally metrics: <a href="/metrics" target="_blank">/metrics</a> (Prometheus).</p>
  </div>
</template>
