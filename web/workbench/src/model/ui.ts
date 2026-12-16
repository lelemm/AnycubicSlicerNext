// Which dialog is open. One at a time (plus confirmations, which components own themselves).
import { shallowRef } from 'vue';
export type DialogName =
  | 'control' | 'stop' | 'slot' | 'drying' | 'ai' | 'calibration' | 'assist' | 'add' | 'info'
  | 'firmware' | 'details' | 'queue' | 'axis' | 'skip' | 'lights';
export const dialog = shallowRef<{ name: DialogName; props?: Record<string, unknown> } | null>(null);
export function openDialog(name: DialogName, props?: Record<string, unknown>) { dialog.value = { name, props }; }
export function closeDialog() { dialog.value = null; }
