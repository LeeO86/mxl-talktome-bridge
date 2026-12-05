<script setup>
import { computed, onMounted, onUnmounted, ref } from "vue";
import Pill from "./components/Pill.vue";
import PortsTab from "./components/PortsTab.vue";
import ChannelsTab from "./components/ChannelsTab.vue";
import TallyTab from "./components/TallyTab.vue";
import NmosTab from "./components/NmosTab.vue";
import StatusTab from "./components/StatusTab.vue";
import SettingsTab from "./components/SettingsTab.vue";
import { live, startLive, stopLive } from "./store.js";

const tabs = [
  { id: "ports", label: "Ports", component: PortsTab },
  { id: "channels", label: "Channels", component: ChannelsTab },
  { id: "tally", label: "Tally", component: TallyTab },
  { id: "nmos", label: "NMOS", component: NmosTab },
  { id: "status", label: "Status", component: StatusTab },
  { id: "settings", label: "Settings", component: SettingsTab },
];

const current = ref("ports");
const tab = computed(() => tabs.find((t) => t.id === current.value));
function onHash() {
  const id = location.hash.slice(1);
  if (tabs.some((t) => t.id === id)) current.value = id;
}
function go(id) {
  current.value = id;
  location.hash = id;
}

const s = computed(() => live.status);
const ports = computed(() => s.value?.ports || []);
const ready = computed(() => ports.value.filter((p) => p.state === "ready").length);
const talking = computed(() => ports.value.filter((p) => p.kind === "user" && p.talking).length);
const registration = computed(() => {
  const n = live.nmos;
  if (!n) return null;
  if (!n.registry) return { text: "no registry", kind: "neutral" };
  return live.ready?.body?.nmos_registered ? { text: "registered", kind: "ok" } : { text: "not registered", kind: "warn" };
});

onMounted(() => {
  onHash();
  window.addEventListener("hashchange", onHash);
  startLive();
});
onUnmounted(() => {
  window.removeEventListener("hashchange", onHash);
  stopLive();
});
</script>

<template>
  <header>
    <h1>mxl-talktome-bridge</h1>
    <span v-if="live.info" class="node">
      {{ live.info.label }} · {{ live.info.channels }} channel{{ live.info.channels === 1 ? "" : "s" }} · {{ s?.talktome_url || "no TalkToMe URL" }}
    </span>
    <span class="spacer"></span>
    <Pill v-if="s" :text="s.announced ? 'announced' : 'not announced'" :kind="s.announced ? 'ok' : 'bad'" :title="s.error || 'TalkToMe Bridge API'" />
    <Pill v-if="s?.talktome_version" :text="`TalkToMe ${s.talktome_version}`" :kind="s.talktome_untested ? 'warn' : 'neutral'" :title="s.talktome_untested ? `newer than tested (${s.tested_against})` : `tested ${s.tested_against}`" />
    <Pill v-if="ports.length" :text="`${ready} of ${ports.length} ports ready`" :kind="ready === ports.length ? 'ok' : 'warn'" title="ports with a TalkToMe session" />
    <Pill v-if="talking" :text="`${talking} talking`" kind="ok" />
    <Pill v-if="s" :text="`events: ${s.events_mode}`" :kind="s.events_mode_reason ? 'warn' : 'neutral'" :title="s.events_mode_reason ? `fell back to polling: ${s.events_mode_reason}` : 'TALKTOME_EVENTS'" />
    <Pill v-if="registration" :text="registration.text" :kind="registration.kind" title="NMOS registration" />
    <Pill :text="live.connected ? 'live' : 'offline'" :kind="live.connected ? 'ok' : 'bad'" title="/api/v1/events" />
    <span v-if="live.info" class="muted small">v{{ live.info.version }} · MXL {{ live.info.mxl }}</span>
  </header>
  <div v-if="live.error" class="banner bad">{{ live.error }}</div>
  <div v-else-if="live.everConnected && !live.connected" class="banner warn">Live updates lost. Reconnecting; values refresh every 2 s meanwhile.</div>
  <div v-if="s && s.error" class="banner bad">{{ s.error }}</div>
  <div v-if="live.actionError" class="banner bad">
    {{ live.actionError }}
    <span class="spacer"></span>
    <button class="btn small secondary" @click="live.actionError = ''">Dismiss</button>
  </div>
  <div v-if="live.notice" class="banner info">
    {{ live.notice }}
    <span class="spacer"></span>
    <button class="btn small secondary" @click="live.notice = ''">Dismiss</button>
  </div>
  <nav>
    <button v-for="t in tabs" :key="t.id" :class="{ active: current === t.id }" :aria-current="current === t.id ? 'page' : undefined" @click="go(t.id)">
      {{ t.label }}
    </button>
  </nav>
  <main>
    <component :is="tab.component" />
  </main>
</template>
