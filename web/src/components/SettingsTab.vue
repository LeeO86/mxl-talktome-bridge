<script setup>
// Every setting with its origin (environment or default, read-only: they need a restart), the
// mix-minus option, the write-only TalkToMe API key, and export and import of bridge.json.
import { ref } from "vue";
import OriginBadge from "./OriginBadge.vue";
import { api, download } from "../api.js";
import { act, live, loadSettings } from "../store.js";

const apiKey = ref("");
const importText = ref("");

async function setExclude(value) {
  if (await act(() => api.put("/api/v1/settings", { exclude_own_ports: value }), value ? "This bridge's other ports are left out of each return." : "Each return includes this bridge's other ports.")) {
    await loadSettings();
  }
}
async function saveKey() {
  const key = apiKey.value;
  apiKey.value = "";
  await act(() => api.put("/api/v1/talktome/api-key", { api_key: key }), key ? "API key set. The bridge announces again." : "API key removed.");
}
async function exportConfig() {
  const doc = await act(() => api.get("/api/v1/config/export"));
  if (doc) download("mxl-talktome-bridge.json", JSON.stringify(doc, null, 2));
}
async function importConfig() {
  let doc;
  try {
    doc = JSON.parse(importText.value);
  } catch (e) {
    live.actionError = `Not JSON: ${e.message}`;
    return;
  }
  if (await act(() => api.post("/api/v1/config/import", doc), "Configuration imported.")) {
    importText.value = "";
    await loadSettings();
  }
}
async function readFile(e) {
  const file = e.target.files?.[0];
  if (file) importText.value = await file.text();
}
</script>

<template>
  <div class="grid two">
    <div class="panel">
      <h3>Mix-minus</h3>
      <label class="check">
        <input type="checkbox" :checked="live.settings?.exclude_own_ports" @change="setExclude($event.target.checked)" />
        Leave this bridge's other ports out of each port's return
      </label>
      <p class="note">TalkToMe never sends a port its own talk. With this option a port also does not hear the other ports of this bridge.</p>
    </div>
    <div class="panel">
      <h3>TalkToMe API key</h3>
      <template v-if="live.info?.api_key_from_env">
        <p class="note" style="margin-top: 0">The key comes from <code>TALKTOME_API_KEY</code> or <code>TALKTOME_API_KEY_FILE</code> and cannot be changed here.</p>
      </template>
      <template v-else>
        <div class="row">
          <input v-model="apiKey" type="password" autocomplete="off" placeholder="companion API key" style="width: 280px" />
          <button class="btn small" @click="saveKey">{{ apiKey ? "Set" : "Remove" }}</button>
        </div>
        <p class="note">Write-only: it is kept in <code>CONFIG_DIR</code> (mode 0600) and never shown or exported. Only needed for the first announce.</p>
      </template>
    </div>
    <div class="panel">
      <h3>Export and import</h3>
      <div class="actions">
        <button class="btn small" @click="exportConfig">Export</button>
        <input type="file" accept="application/json" @change="readFile" />
      </div>
      <textarea v-model="importText" rows="6" placeholder="paste an export here"></textarea>
      <div class="actions">
        <button class="btn small" :disabled="!importText" @click="importConfig">Import</button>
        <span class="muted small">Labels, input channels, no-input mode, mix-minus option and tally. Secrets and IS-05 routes are not part of it.</span>
      </div>
    </div>
  </div>
  <div class="panel">
    <h3>Environment</h3>
    <table>
      <thead>
        <tr><th>Setting</th><th>Value</th><th>Origin</th></tr>
      </thead>
      <tbody>
        <tr v-for="e in live.environment" :key="e.name">
          <td><code>{{ e.name }}</code></td>
          <td class="mono">{{ e.value === "" ? "–" : e.value }}</td>
          <td><OriginBadge :origin="e.origin" all /></td>
        </tr>
      </tbody>
    </table>
    <p class="note">These come from the environment and apply at start: change them in the deployment and restart. The README has the meaning of each.</p>
  </div>
</template>
