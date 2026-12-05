<script setup>
// A horizontal level bar (dBFS, −60 to 0) with the value.
import { computed } from "vue";
import { db } from "../api.js";

const props = defineProps({ value: { type: Number, default: -120 }, label: { type: String, default: "" } });
const pct = computed(() => Math.max(0, Math.min(100, ((props.value + 60) / 60) * 100)));
const kind = computed(() => (props.value >= -9 ? "hot" : props.value > -17.5 ? "warm" : ""));
</script>

<template>
  <span class="level" :title="`${label} ${db(value)}`">
    <span class="bar"><span class="fill" :class="kind" :style="{ width: pct + '%' }"></span></span>
    <span class="small muted num">{{ db(value) }}</span>
  </span>
</template>

<style scoped>
.level { display: inline-flex; align-items: center; gap: 6px; }
.bar { display: inline-block; width: 90px; height: 8px; border-radius: 4px; background: var(--line, #8883); overflow: hidden; }
.fill { display: block; height: 100%; background: #22a35a; }
.fill.warm { background: #d9a400; }
.fill.hot { background: #d0392b; }
</style>
