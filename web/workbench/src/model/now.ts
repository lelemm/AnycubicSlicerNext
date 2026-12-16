import { ref } from 'vue';
/** A clock ticking every 30 s, for "ends at" and remaining-time display. */
export const now = ref(Date.now());
setInterval(() => { now.value = Date.now(); }, 30000);
