import { createApp } from 'vue';
import App from './App.vue';

/**
 * LuCI shell entry point. The shell injects the bundle and calls this with the
 * LuCI content element plus a host adapter (status/save/t).
 * The bundle never imports LuCI modules directly.
 */
export function mount(el, host) {
  return createApp(App, { host }).mount(el);
}
