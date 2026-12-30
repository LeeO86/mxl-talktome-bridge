<script setup>
// The NMOS node: registration, ids, and per channel the talk audio receiver, the feed video
// receiver and the return sender with their IS-05 state.
import { computed } from "vue";
import Pill from "./Pill.vue";
import IdCode from "./IdCode.vue";
import { envValue, live } from "../store.js";

const n = computed(() => live.nmos);
const base = computed(() => `${location.protocol}//${location.hostname}:${n.value?.port || envValue("NMOS_PORT")}`);
const registered = computed(() => {
  if (!n.value?.registry) return { text: "no registry", kind: "neutral" };
  return live.ready?.body?.nmos_registered ? { text: "registered", kind: "ok" } : { text: "not registered", kind: "warn" };
});
const rows = computed(() => {
  const st = live.status?.channels || [];
  return (n.value?.resources || [])
    .filter((r) => r.kind !== "flow")
    .map((r) => {
      const c = st.find((x) => x.number === r.channel) || {};
      const flow = r.what === "talk audio" ? c.audio_flow_id : r.what === "feed video" ? c.video_flow_id : r.what === "feed video return" ? c.video_return?.flow_id : c.return_flow_id;
      return { ...r, flow, label: c.label };
    });
});
</script>

<template>
  <div v-if="!n" class="panel empty">The NMOS node does not answer yet.</div>
  <template v-else>
    <div class="grid two">
      <div class="panel">
        <h3>Node <span class="spacer"></span><Pill v-bind="registered" /></h3>
        <dl class="kv">
          <dt>Label</dt>
          <dd>{{ live.info?.label || "–" }}</dd>
          <dt>Node id</dt>
          <dd><code>{{ n.node_id }}</code></dd>
          <dt>Device id</dt>
          <dd><code>{{ n.device_id }}</code></dd>
          <dt>Output domain</dt>
          <dd><code>{{ n.domain_id }}</code></dd>
          <dt>Address</dt>
          <dd>{{ n.host_address }}:{{ n.port }} (node and connection API; WebSocket {{ n.port + 1 }})</dd>
          <dt>Registry</dt>
          <dd>
            {{ n.registry ? `${n.registry}:${n.registry_port}` : "none: not registered" }}
            <span v-if="n.registry" class="muted">(query {{ envValue("NMOS_QUERY_ADDRESS") }}:{{ envValue("NMOS_QUERY_PORT") }})</span>
          </dd>
          <dt>DNS-SD</dt>
          <dd>{{ envValue("NMOS_DNS_SD") === "true" ? "on" : "off" }}</dd>
          <dt>Seed</dt>
          <dd><code>{{ envValue("NMOS_SEED") || "–" }}</code></dd>
        </dl>
        <div v-if="n.error" class="msg err">{{ n.error }}</div>
        <div class="note">
          Raw resources: <a :href="`${base}/x-nmos/node/v1.3/self`" target="_blank" rel="noopener">self</a> ·
          <a :href="`${base}/x-nmos/node/v1.3/devices`" target="_blank" rel="noopener">devices</a> ·
          <a :href="`${base}/x-nmos/node/v1.3/receivers`" target="_blank" rel="noopener">receivers</a> ·
          <a :href="`${base}/x-nmos/node/v1.3/senders`" target="_blank" rel="noopener">senders</a> ·
          <a :href="`${base}/x-nmos/connection/v1.2/single/receivers`" target="_blank" rel="noopener">connection</a>
        </div>
      </div>
      <div class="panel">
        <h3>How routing works</h3>
        <p class="note" style="margin-top: 0">
          Each channel has a talk audio receiver (MXL into TalkToMe), a feed video receiver (MXL video for a TalkToMe feed) and a return audio
          sender (what the port hears), and the channels of <code>VIDEO_RETURN_CHANNELS</code> a feed video return sender, all BCP-007-03 with transport <code>urn:x-nmos:transport:mxl</code>. The node serves IS-04 v1.3 and IS-05
          v1.2 only (the MXL transport needs v1.2). A controller activates a sender's <code>mxl_domain_id</code> and <code>mxl_flow_id</code> on a
          receiver; the routes are kept across a restart. The ids come from <code>NMOS_SEED</code> and do not change. This page has no source
          picker.
        </p>
      </div>
    </div>
    <div class="panel">
      <h3>Senders and receivers</h3>
      <table>
        <thead>
          <tr><th>Channel</th><th>Kind</th><th>What</th><th>Id</th><th>Flow</th><th></th></tr>
        </thead>
        <tbody>
          <tr v-for="r in rows" :key="r.id" :class="{ dim: r.kind === 'receiver' && !r.flow }">
            <td>{{ r.channel }} <span class="muted small">{{ r.label }}</span></td>
            <td>{{ r.kind }}</td>
            <td>{{ r.what }}</td>
            <td><IdCode :id="r.id" /></td>
            <td class="nowrap">
              <IdCode :id="r.flow || null" />
              <Pill v-if="r.enabled === false" text="off by NMOS" kind="warn" />
            </td>
            <td class="small">
              <a v-if="r.kind === 'receiver'" :href="`${base}/x-nmos/connection/v1.2/single/receivers/${r.id}/active`" target="_blank" rel="noopener">active</a>
              <a v-else :href="`${base}/x-nmos/connection/v1.2/single/senders/${r.id}/active`" target="_blank" rel="noopener">active</a>
            </td>
          </tr>
        </tbody>
      </table>
      <p class="note">Hover an id for all of it. A receiver without a flow is not connected. A sender that is "off by NMOS" (IS-05
        <code>master_enable</code> false) writes no flow until a controller switches it on.</p>
    </div>
  </template>
</template>
