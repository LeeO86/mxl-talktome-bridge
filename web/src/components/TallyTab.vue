<script setup>
// TSL 5.0 tally → TalkToMe's programme (PGM) and preview (PRV) user (F12): the mappings in priority
// order, the production, what TalkToMe shows, refused calls.
import { computed, reactive, ref, watch } from "vue";
import Pill from "./Pill.vue";
import { api, clone, num } from "../api.js";
import { act, envValue, live, loadSettings } from "../store.js";

const t = computed(() => live.status?.tally || null);
const base = () => ({ production_id: live.settings?.tally?.production_id || 0, mappings: clone(live.settings?.tally?.mappings || []) });
// Starts from the loaded settings (the tab may open after they arrived).
const draft = reactive(base());
const dirty = computed(() => JSON.stringify(draft) !== JSON.stringify(base()));
// The draft follows the loaded settings until it is edited (then it keeps the edit).
let loaded = JSON.stringify(base());
watch(
  () => live.settings,
  () => {
    if (JSON.stringify(draft) === loaded || !live.settings) Object.assign(draft, base());
    loaded = JSON.stringify(base());
  },
  { immediate: true },
);
const add = () => draft.mappings.push({ index: draft.mappings.length, user: "" });
const remove = (i) => draft.mappings.splice(i, 1);
const move = (i, d) => {
  const j = i + d;
  if (j < 0 || j >= draft.mappings.length) return;
  [draft.mappings[i], draft.mappings[j]] = [draft.mappings[j], draft.mappings[i]];
};
async function apply() {
  const tally = { production_id: Number(draft.production_id) || 0, mappings: draft.mappings.map((m) => ({ index: Number(m.index), user: m.user.trim() })) };
  if (await act(() => api.put("/api/v1/settings", { tally }), "Tally mappings saved.")) await loadSettings();
}

// TalkToMe's productions and the users of the chosen production, for the pickers. Without the
// companion API key (or when TalkToMe does not answer) the fields stay free text.
const dir = ref(null);
async function loadDir() {
  try {
    dir.value = await api.get(`/api/v1/talktome/directory?production_id=${Number(draft.production_id) || 0}`);
  } catch (e) {
    dir.value = { available: false, error: e.message };
  }
}
watch(() => Number(draft.production_id) || 0, loadDir, { immediate: true });
const lists = computed(() => (dir.value?.available ? dir.value : null));
const knownProduction = computed(() => !lists.value || Number(draft.production_id) === 0 || lists.value.productions.some((p) => p.id === Number(draft.production_id)));
const knownUser = (name) => !lists.value || !name || lists.value.users.some((u) => u.name === name);
const onAir = (m) => t.value?.mappings?.find((x) => x.index === Number(m.index) && x.user === m.user) || {};
</script>

<template>
  <div class="grid two">
    <div class="panel">
      <h3>TalkToMe now</h3>
      <dl class="kv">
        <dt>TSL receiver</dt>
        <dd>
          <Pill :text="envValue('TSL_ENABLE') === 'true' ? 'on' : 'off'" :kind="envValue('TSL_ENABLE') === 'true' ? 'ok' : 'neutral'" />
          <span class="muted"> UDP {{ envValue("TSL_UDP_PORT") }} · TCP {{ envValue("TSL_TCP_PORT") }} · {{ num(t?.messages) }} messages</span>
        </dd>
        <dt>Programme (PGM)</dt>
        <dd><strong>{{ t?.pgm_user || "–" }}</strong> <span v-if="t && t.pgm_user !== t.pgm_confirmed" class="muted small">(TalkToMe confirmed: {{ t.pgm_confirmed || "–" }})</span></dd>
        <dt>Preview (PRV)</dt>
        <dd><strong>{{ t?.prv_user || "–" }}</strong> <span v-if="t && t.prv_user !== t.prv_confirmed" class="muted small">(TalkToMe confirmed: {{ t.prv_confirmed || "–" }})</span></dd>
        <dt>Refused calls</dt>
        <dd>
          <span v-if="!t || !Object.keys(t.refused).length" class="muted">none</span>
          <Pill v-for="(n, reason) in t?.refused || {}" :key="reason" :text="`${reason.replaceAll('_', ' ')}: ${n}`" kind="warn" />
        </dd>
      </dl>
      <p class="note">
        PGM is the first mapping on programme (red or amber), PRV the first on preview (green or amber) that is not the PGM user. The bridge must be
        the only tally source of its TalkToMe production. Without mappings it leaves TalkToMe's tally alone.
      </p>
    </div>
    <div class="panel">
      <h3>
        Mappings <span class="spacer"></span>
        <button class="btn small secondary" title="Read the productions and users from TalkToMe again" @click="loadDir">Refresh lists</button>
        <button class="btn small secondary" @click="add">Add</button>
        <button class="btn small secondary" :disabled="!dirty" @click="Object.assign(draft, base())">Discard</button>
        <button class="btn small" :disabled="!dirty" @click="apply">Apply</button>
      </h3>
      <div class="row">
        <label v-if="lists && lists.productions.length"
          >TalkToMe production
          <select v-model.number="draft.production_id" style="width: auto">
            <option :value="0">Primary production (0)</option>
            <option v-for="p in lists.productions" :key="p.id" :value="p.id">{{ p.name }} ({{ p.id }})</option>
            <option v-if="!knownProduction" :value="Number(draft.production_id)">{{ draft.production_id }} (not in TalkToMe)</option>
          </select>
        </label>
        <label v-else
          >TalkToMe production id <input v-model="draft.production_id" type="number" min="0" style="width: 80px" />
          <span class="muted small">{{ lists ? "TalkToMe runs a single production: keep 0" : "0 = the primary production" }}</span></label
        >
      </div>
      <p v-if="dir && !dir.available" class="note">No lists from TalkToMe ({{ dir.error }}): type the login names.</p>
      <table>
        <thead>
          <tr><th>Priority</th><th>TSL index (0-based)</th><th>TalkToMe user (login name)</th><th>On air</th><th></th></tr>
        </thead>
        <tbody>
          <tr v-for="(m, i) in draft.mappings" :key="i">
            <td>{{ i + 1 }}</td>
            <td><input v-model="m.index" type="number" min="0" style="width: 80px" /></td>
            <td>
              <select v-if="lists" v-model="m.user">
                <option value="">– pick a user –</option>
                <option v-for="u in lists.users" :key="u.id" :value="u.name">{{ u.name }}</option>
                <option v-if="!knownUser(m.user)" :value="m.user">{{ m.user }} (not in this production)</option>
              </select>
              <input v-else v-model="m.user" placeholder="cam1" />
            </td>
            <td>
              <Pill v-if="onAir(m).pgm" text="PGM" kind="bad" />
              <Pill v-if="onAir(m).prv" text="PRV" kind="ok" />
            </td>
            <td class="nowrap">
              <button class="btn small secondary" title="up" @click="move(i, -1)">↑</button>
              <button class="btn small secondary" title="down" @click="move(i, 1)">↓</button>
              <button class="btn small secondary" @click="remove(i)">Remove</button>
            </td>
          </tr>
        </tbody>
      </table>
    </div>
  </div>
</template>
