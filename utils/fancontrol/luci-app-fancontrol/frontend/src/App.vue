<script setup>
/*
 * QuartzWrt fan control page — data comes exclusively from the rpcd object
 * "fancontrol" through the LuCI view shell. The shell owns rpc/poll/UI
 * notifications; this component only renders state and calls host.status()/
 * host.save().
 */
import { ref, reactive, computed, watch, onMounted, onBeforeUnmount, nextTick } from 'vue';

const props = defineProps({
  host: { type: Object, required: true }
});
const host = props.host;
const t = (s) => (host && host.t ? host.t(s) : s);
const tf = (s, vars) => {
  let out = t(s);
  Object.keys(vars || {}).forEach((key) => { out = out.split('{' + key + '}').join(String(vars[key])); });
  return out;
};

const NUMERIC_KEYS = [
  'start_temp', 'full_speed_temp', 'hysteresis', 'start_speed', 'max_speed',
  'kick_speed', 'kick_ms', 'fail_safe_speed', 'exit_speed', 'interval', 'temp_div'
];
const STRING_KEYS = [
  'thermal_file', 'thermal_zone', 'fan_file', 'fan_hwmon', 'enable_file', 'cooling_device'
];
const HARDWARE_ERROR_KEYS = STRING_KEYS.concat(['temp_div']);
const DEFAULT_CFG = {
  enabled: false,
  start_temp: 45, full_speed_temp: 85, hysteresis: 3,
  start_speed: 64, max_speed: 255, kick_speed: 255, kick_ms: 500,
  fail_safe_speed: 255, exit_speed: 255, interval: 5, temp_div: 1000,
  debug: false,
  thermal_file: 'auto', thermal_zone: 'auto', fan_file: 'auto', fan_hwmon: 'auto',
  enable_file: 'auto', cooling_device: 'auto',
  temp_sources: ['cpu']
};
const SOURCE_GROUPS = [
  {
    kind: 'cpu', icon: 'cpu', labelKey: 'CPU / SoC',
    emptyTitleKey: 'No CPU temperature sensor found',
    emptyTextKey: 'The daemon could not resolve a readable CPU/SoC thermal sensor.'
  },
  {
    kind: 'modem', icon: 'modem', labelKey: '5G modem',
    emptyTitleKey: 'No 5G modem temperature source found',
    emptyTextKey: 'qmodem is not installed, no modem is configured, or the modem does not report temperature.'
  },
  {
    kind: 'wifi', icon: 'wifi', labelKey: 'Wi-Fi module',
    emptyTitleKey: 'No Wi-Fi temperature sensor found',
    emptyTextKey: 'The current Wi-Fi driver does not expose a readable hwmon/thermal temperature interface.'
  }
];
const SOURCE_ERRORS = {
  'no readable thermal sensor was found': 'no readable thermal sensor was found',
  'temperature read failed': 'temperature read failed',
  'source not found': 'source not found',
  'modem temperature unavailable': 'modem temperature unavailable',
  'modem read failed; using cached reading': 'modem read failed; using cached reading'
};

const loading = ref(true);
const loadError = ref('');
const running = ref(false);
const runtime = ref(null);
const savedCfg = ref(null);
const savedJson = ref('');
const saving = ref(false);
const errors = ref({});
const history = ref([]);
const toast = ref(null);
const cfg = reactive(normalizeCfg(DEFAULT_CFG));
const pct = reactive({
  startPct: rawToPct(cfg.start_speed),
  maxPct: rawToPct(cfg.max_speed),
  kickPct: rawToPct(cfg.kick_speed),
  failPct: rawToPct(cfg.fail_safe_speed),
  exitPct: rawToPct(cfg.exit_speed)
});

let refreshTimer = null;
let toastTimer = null;
let disposed = false;

function clampNum(value, min, max) {
  return Math.min(max, Math.max(min, Number(value)));
}
function pctToRaw(value) {
  const n = Number(value);
  return Math.max(0, Math.min(255, Math.round((Number.isFinite(n) ? n : 0) * 2.55)));
}
function rawToPct(value) {
  const n = Number(value);
  return Math.round((Number.isFinite(n) ? n : 0) * 100 / 255);
}
function fmt1(value) {
  return value == null || !Number.isFinite(Number(value)) ? '—' : Number(value).toFixed(1);
}
function fmtDeg(value) {
  const n = Number(value);
  if (!Number.isFinite(n)) return '—';
  return Number.isInteger(n) ? String(n) : n.toFixed(1);
}
function fmtRpm(value) {
  return value == null || !Number.isFinite(Number(value)) ? '—' : Math.round(Number(value)).toLocaleString('en-US');
}
function isInteger(value) {
  return value !== '' && value !== null && Number.isInteger(Number(value));
}

function normalizeCfg(raw) {
  const source = raw || {};
  const out = {
    enabled: !!source.enabled,
    debug: !!source.debug,
    temp_sources: Array.isArray(source.temp_sources) && source.temp_sources.length
      ? source.temp_sources.map(String)
      : ['cpu']
  };
  NUMERIC_KEYS.forEach((key) => {
    const n = Number(source[key]);
    out[key] = Number.isFinite(n) ? n : DEFAULT_CFG[key];
  });
  STRING_KEYS.forEach((key) => {
    out[key] = typeof source[key] === 'string' && source[key] !== '' ? source[key] : DEFAULT_CFG[key];
  });
  return out;
}
function cfgSnapshot(obj) {
  const out = {
    enabled: !!obj.enabled,
    debug: !!obj.debug,
    temp_sources: Array.from(obj.temp_sources || []).sort()
  };
  NUMERIC_KEYS.forEach((key) => { out[key] = Number(obj[key]); });
  STRING_KEYS.forEach((key) => { out[key] = String(obj[key] || ''); });
  return JSON.stringify(out);
}
function applyConfig(raw) {
  const next = normalizeCfg(raw);
  cfg.enabled = next.enabled;
  cfg.debug = next.debug;
  cfg.temp_sources = next.temp_sources.slice();
  NUMERIC_KEYS.forEach((key) => { cfg[key] = next[key]; });
  STRING_KEYS.forEach((key) => { cfg[key] = next[key]; });
  pct.startPct = rawToPct(cfg.start_speed);
  pct.maxPct = rawToPct(cfg.max_speed);
  pct.kickPct = rawToPct(cfg.kick_speed);
  pct.failPct = rawToPct(cfg.fail_safe_speed);
  pct.exitPct = rawToPct(cfg.exit_speed);
}
function formPayload() {
  return {
    enabled: !!cfg.enabled,
    start_temp: cfg.start_temp,
    full_speed_temp: cfg.full_speed_temp,
    hysteresis: cfg.hysteresis,
    start_speed: cfg.start_speed,
    max_speed: cfg.max_speed,
    kick_speed: cfg.kick_speed,
    kick_ms: cfg.kick_ms,
    fail_safe_speed: cfg.fail_safe_speed,
    exit_speed: cfg.exit_speed,
    interval: cfg.interval,
    temp_div: cfg.temp_div,
    debug: !!cfg.debug,
    thermal_file: cfg.thermal_file,
    thermal_zone: cfg.thermal_zone,
    fan_file: cfg.fan_file,
    fan_hwmon: cfg.fan_hwmon,
    enable_file: cfg.enable_file,
    cooling_device: cfg.cooling_device,
    temp_sources: cfg.temp_sources.slice()
  };
}

const dirty = computed(() => {
  return !!savedCfg.value && cfgSnapshot(cfg) !== savedJson.value;
});

function syncPct(pctKey, rawKey) {
  const value = pct[pctKey];
  if (value === '' || value == null || !Number.isFinite(Number(value))) return;
  cfg[rawKey] = pctToRaw(clampNum(value, 0, 100));
}

function setSourceChecked(id, checked) {
  const set = new Set(cfg.temp_sources);
  if (checked) set.add(id);
  else set.delete(id);
  cfg.temp_sources = Array.from(set);
}

function toggleSource(id, event) {
  if (!event.target.checked && cfg.temp_sources.length <= 1) {
    event.target.checked = true;
    showToast(t('Keep at least one temperature source selected.'), 'warn');
    return;
  }
  setSourceChecked(id, event.target.checked);
}

function validate() {
  const e = {};
  const finite = (v) => v !== '' && v != null && Number.isFinite(Number(v));
  if (!finite(cfg.start_temp) || cfg.start_temp < -100 || cfg.start_temp > 200)
    e.start = t('Enter a start temperature from -100 to 200 °C.');
  if (!finite(cfg.full_speed_temp) || cfg.full_speed_temp < -99 || cfg.full_speed_temp > 250)
    e.full = t('Enter a full-speed temperature from -99 to 250 °C.');
  else if (finite(cfg.start_temp) && cfg.full_speed_temp <= cfg.start_temp)
    e.full = t('Full-speed temperature must be higher than start temperature.');
  if (!finite(cfg.hysteresis) || !isInteger(cfg.hysteresis) || cfg.hysteresis < 0 || cfg.hysteresis > 50)
    e.hyst = t('Hysteresis must be a whole number from 0 to 50 °C.');
  if (!finite(pct.startPct) || !isInteger(pct.startPct) || pct.startPct < 1 || pct.startPct > 100)
    e.startPct = t('Minimum running speed must be a whole number from 1% to 100%.');
  else if (finite(pct.maxPct) && pct.startPct > pct.maxPct)
    e.startPct = t('Minimum running speed must not exceed maximum output.');
  if (!finite(pct.maxPct) || !isInteger(pct.maxPct) || pct.maxPct < 1 || pct.maxPct > 100)
    e.maxPct = t('Maximum output must be a whole number from 1% to 100%.');
  if (!finite(cfg.interval) || !isInteger(cfg.interval) || cfg.interval < 1 || cfg.interval > 300)
    e.interval = t('Polling interval must be a whole number from 1 to 300 seconds.');
  if (!finite(pct.kickPct) || !isInteger(pct.kickPct) || pct.kickPct < 0 || pct.kickPct > 100)
    e.kick = t('Kick PWM must be a whole number from 0% to 100%.');
  if (!finite(cfg.kick_ms) || !isInteger(cfg.kick_ms) || cfg.kick_ms < 0 || cfg.kick_ms > 10000)
    e.kickMs = t('Kick duration must be a whole number from 0 to 10000 ms.');
  if (finite(cfg.kick_ms) && cfg.kick_ms > 0 && finite(pct.kickPct) && pct.kickPct === 0)
    e.kick = t('Kick PWM must be non-zero when kick duration is enabled.');
  if (!finite(pct.failPct) || !isInteger(pct.failPct) || pct.failPct < 0 || pct.failPct > 100)
    e.fail = t('Fail-safe PWM must be a whole number from 0% to 100%.');
  if (!finite(pct.exitPct) || !isInteger(pct.exitPct) || pct.exitPct < 0 || pct.exitPct > 100)
    e.exit = t('Exit PWM must be a whole number from 0% to 100%.');
  if (!Array.isArray(cfg.temp_sources) || !cfg.temp_sources.length)
    e.sources = t('Select at least one temperature source.');
  if (!cfg.thermal_file) e.thermal_file = t('This field cannot be empty.');
  if (!cfg.thermal_zone) e.thermal_zone = t('This field cannot be empty.');
  if (!cfg.fan_file) e.fan_file = t('This field cannot be empty.');
  if (!cfg.fan_hwmon) e.fan_hwmon = t('This field cannot be empty.');
  if (!cfg.enable_file) e.enable_file = t('This field cannot be empty.');
  if (!cfg.cooling_device) e.cooling_device = t('This field cannot be empty.');
  if (!finite(cfg.temp_div) || !isInteger(cfg.temp_div) || cfg.temp_div < 1 || cfg.temp_div > 1000000)
    e.temp_div = t('Temperature divisor must be a whole number from 1 to 1000000.');
  return e;
}

const hardwareError = computed(() => {
  const keys = Object.keys(errors.value);
  for (const key of keys) {
    if (HARDWARE_ERROR_KEYS.includes(key)) return errors.value[key];
  }
  return '';
});

watch([cfg, pct], () => {
  if (Object.keys(errors.value).length) errors.value = {};
}, { deep: true });

function showToast(message, kind) {
  toast.value = { text: message, kind: kind || 'ok' };
  if (toastTimer) clearTimeout(toastTimer);
  toastTimer = setTimeout(() => { toast.value = null; }, 4200);
}

function localizeSourceError(error) {
  if (!error) return '';
  return t(SOURCE_ERRORS[error] || error);
}
function runtimeSources() {
  return runtime.value && Array.isArray(runtime.value.sources) ? runtime.value.sources : [];
}
function sourceById(id) {
  return runtimeSources().filter((s) => s.id === id)[0] || null;
}
function sourceName(id) {
  const source = sourceById(id);
  return source ? source.name : '';
}
function sourceDetail(source) {
  const base = source.detail || '';
  const error = !source.available ? localizeSourceError(source.error) : '';
  if (base && error) return base + ' · ' + error;
  return base || error;
}
function isDriving(source) {
  return running.value && savedCfg.value && savedCfg.value.enabled &&
    runtime.value && runtime.value.status === 'running' &&
    (runtime.value.driving_source || '') === source.id;
}
function formatSource(source) {
  const selected = cfg.temp_sources.includes(source.id);
  const driving = isDriving(source);
  let chipText = '';
  let chipClass = '';
  if (!source.available) {
    chipText = t('Unavailable');
    chipClass = 'warn';
  } else if (driving) {
    chipText = t('Current driver');
    chipClass = 'accent';
  } else if (source.error) {
    chipText = t('Cached');
    chipClass = 'warn';
  }
  return Object.assign({}, source, {
    selected,
    driving,
    reading: source.available ? fmt1(source.temp_c) : '—',
    detailText: sourceDetail(source),
    chipText,
    chipClass
  });
}

const sourceGroups = computed(() => SOURCE_GROUPS.map((group) => ({
  kind: group.kind,
  icon: group.icon,
  label: t(group.labelKey),
  emptyTitle: t(group.emptyTitleKey),
  emptyText: t(group.emptyTextKey),
  list: runtimeSources().filter((s) => s.kind === group.kind).map(formatSource)
})));
const selectedCount = computed(() => cfg.temp_sources.length);
const selectedAvailableCount = computed(() => {
  const sources = runtimeSources();
  return cfg.temp_sources.filter((id) => {
    const source = sources.filter((s) => s.id === id)[0];
    return !!(source && source.available);
  }).length;
});
const missingSelectedCount = computed(() => {
  if (!savedCfg.value || !savedCfg.value.enabled) return 0;
  const sources = runtimeSources();
  if (!sources.length) return 0;
  return savedCfg.value.temp_sources.filter((id) => {
    const source = sources.filter((s) => s.id === id)[0];
    return !source || !source.available;
  }).length;
});
const effectiveTemp = computed(() => {
  const rt = runtime.value;
  if (!savedCfg.value || !savedCfg.value.enabled || !running.value || !rt) return null;
  return typeof rt.temperature_c === 'number' ? rt.temperature_c : null;
});
const sourceSummaryText = computed(() => {
  let text = tf('{n} selected', { n: selectedCount.value });
  if (!savedCfg.value || !savedCfg.value.enabled) return text + ' · ' + t('service disabled');
  if (!running.value) return text + ' · ' + t('service not running');
  if (effectiveTemp.value != null) return text + ' · ' + tf('effective {temp} °C', { temp: fmt1(effectiveTemp.value) });
  if (selectedAvailableCount.value === 0) return text + ' · ' + t('no available source');
  return text;
});
const sourceHint = computed(() => {
  return savedCfg.value && savedCfg.value.enabled && running.value && missingSelectedCount.value > 0
    ? t('Unavailable sources can be unchecked')
    : t('Unchecking a source does not delete it');
});

const notice = computed(() => {
  const sc = savedCfg.value;
  if (!sc) return null;
  if (!sc.enabled) {
    return {
      kind: '', icon: 'info',
      title: t('Automatic fan control is disabled.'),
      body: t('The fan currently follows the kernel thermal policy or the default PWM state; selected sources are not used until control is enabled.')
    };
  }
  if (!running.value) {
    return {
      kind: 'warn', icon: 'warn',
      title: t('Fan control service is not running.'),
      body: t('The readings below are sensor probes only; the fan is not being controlled by this configuration.')
    };
  }
  if (runtime.value && runtime.value.status === 'failsafe') {
    return {
      kind: 'err', icon: 'warn',
      title: t('All selected temperature sources are unavailable.'),
      body: t('The controller is using the fail-safe PWM value to keep the fan running. Check the sensor connections or select another available source.')
    };
  }
  if (missingSelectedCount.value > 0) {
    return {
      kind: 'warn', icon: 'warn',
      title: tf('{n} selected temperature source(s) are unavailable.', { n: missingSelectedCount.value }),
      body: t('They are excluded from control; the fan still follows the highest reading among the remaining valid sources.')
    };
  }
  return null;
});

const hero = computed(() => {
  const base = {
    kind: 'loading', dot: '', state: '', stateSub: '',
    temp: '—', unit: '', driverPrefix: '', driverName: '', driverClass: '',
    pwm: '—', pwmUnit: '', pwmBar: '0%', pwmRaw: '', rpm: '—', rpmUnit: '', rpmRaw: '',
    metricZero: false, failSafe: false
  };
  const sc = savedCfg.value;
  if (!sc) return base;
  if (!sc.enabled) {
    return Object.assign({}, base, {
      kind: 'disabled',
      state: t('Disabled'), stateSub: t('Automatic control is off'),
      driverPrefix: t('Enable automatic control to use the selected sources'),
      pwmRaw: t('Service is disabled'), rpmRaw: t('No speed data')
    });
  }
  if (!running.value || !runtime.value) {
    return Object.assign({}, base, {
      kind: 'notrunning', dot: 'warn',
      state: t('Not running'), stateSub: t('Service is not running'),
      driverPrefix: t('No active controller'), driverClass: 'is-err',
      pwmRaw: t('Service is not running'), rpmRaw: t('No speed data')
    });
  }
  const rt = runtime.value;
  if (rt.status === 'failsafe') {
    const pctValue = rt.pwm_pct != null ? Number(rt.pwm_pct) : 100;
    return Object.assign({}, base, {
      kind: 'failsafe', dot: 'warn',
      state: t('Protecting'), stateSub: t('Fail-safe PWM'),
      driverPrefix: t('No available selected temperature source'), driverClass: 'is-err',
      pwm: String(Math.round(pctValue)), pwmUnit: '%', pwmBar: clampNum(pctValue, 0, 100) + '%',
      pwmRaw: rt.pwm != null ? tf('Fail-safe PWM {pwm} / 255', { pwm: rt.pwm }) : t('Fail-safe PWM'),
      rpm: fmtRpm(rt.rpm), rpmUnit: 'RPM', rpmRaw: rt.rpm == null ? t('No tachometer reading') : t('RPM feedback'),
      failSafe: true
    });
  }
  const temp = typeof rt.temperature_c === 'number' ? rt.temperature_c : null;
  const pctValue = rt.pwm_pct != null ? Number(rt.pwm_pct)
    : (rt.pwm != null ? Number(rt.pwm) * 100 / 255 : null);
  const driver = sourceName(rt.driving_source);
  const standby = rt.status === 'standby';
  return Object.assign({}, base, {
    kind: standby ? 'standby' : 'running',
    dot: standby ? '' : 'ok',
    state: standby ? t('Standby') : t('Running'),
    stateSub: standby ? t('Below start temperature') : t('Highest selected source'),
    temp: temp != null ? fmt1(temp) : '—',
    unit: temp != null ? '°C' : '',
    driverPrefix: standby ? t('Highest source') : t('Currently driven by'),
    driverName: driver || '—',
    pwm: pctValue != null ? String(Math.round(pctValue)) : '—',
    pwmUnit: pctValue != null ? '%' : '',
    pwmBar: pctValue != null ? clampNum(pctValue, 0, 100) + '%' : '0%',
    pwmRaw: rt.pwm != null ? 'PWM ' + rt.pwm + ' / 255' : '',
    rpm: fmtRpm(rt.rpm),
    rpmUnit: rt.rpm != null ? 'RPM' : '',
    rpmRaw: rt.rpm == null ? t('No tachometer reading') : t('RPM feedback'),
    metricZero: pctValue === 0
  });
});

function formCurve() {
  let start = Number(cfg.start_temp);
  let full = Number(cfg.full_speed_temp);
  if (!Number.isFinite(start)) start = 45;
  if (!Number.isFinite(full) || full <= start) full = start + 1;
  const startPct = Number.isFinite(Number(pct.startPct)) ? clampNum(pct.startPct, 0, 100) : 25;
  const maxPct = Number.isFinite(Number(pct.maxPct)) ? clampNum(pct.maxPct, 0, 100) : 100;
  return { start, full, startPct, maxPct };
}
function savedCurve() {
  const sc = savedCfg.value || normalizeCfg(DEFAULT_CFG);
  let start = Number(sc.start_temp);
  let full = Number(sc.full_speed_temp);
  if (!Number.isFinite(start)) start = 45;
  if (!Number.isFinite(full) || full <= start) full = start + 1;
  return {
    start,
    full,
    startPct: clampNum(rawToPct(sc.start_speed), 0, 100),
    maxPct: clampNum(rawToPct(sc.max_speed), 0, 100)
  };
}
function curvesMatch(a, b) {
  return Number(a.start) === Number(b.start) && Number(a.full) === Number(b.full) &&
    Math.abs(a.startPct - b.startPct) < 0.05 && Math.abs(a.maxPct - b.maxPct) < 0.05;
}
/* The curve card previews unsaved edits; the runtime marker belongs to the
 * applied config, so hide it while the two curves differ instead of plotting
 * an off-curve operating point (hero keeps showing the applied state). */
const curveDirty = computed(() => !!savedCfg.value && !curvesMatch(formCurve(), savedCurve()));
function tempDomain(curve) {
  return {
    min: Math.min(20, Math.floor(curve.start / 10) * 10 - 10),
    max: Math.max(90, Math.ceil(curve.full / 10) * 10 + 10)
  };
}
const runtimeMarker = computed(() => {
  const rt = runtime.value;
  if (!savedCfg.value || !savedCfg.value.enabled || !running.value || !rt) return null;
  if (typeof rt.temperature_c !== 'number') return null;
  return { temp: rt.temperature_c, pwmPct: rt.pwm_pct != null ? Number(rt.pwm_pct) : null };
});

function rangeSvg(opts) {
  const curve = opts.curve || formCurve();
  const dom = tempDomain(curve);
  const w = opts.w || 360, h = opts.h || 52;
  const compact = !!opts.compact;
  const padL = compact ? 2 : 3, padR = compact ? 2 : 3, padT = compact ? 3 : 5, padB = compact ? 3 : 4;
  const plotW = w - padL - padR, plotH = h - padT - padB;
  const baseline = padT + plotH;
  const x = (temp) => padL + clampNum((temp - dom.min) / (dom.max - dom.min), 0, 1) * plotW;
  const y = (value) => baseline - clampNum(value, 0, 100) / 100 * plotH;
  const xStart = x(curve.start), xFull = x(curve.full);
  const ys = y(curve.startPct), ym = y(curve.maxPct);
  const parts = [];
  parts.push('<line class="rz-grid" x1="' + padL + '" y1="' + baseline + '" x2="' + (w - padR) + '" y2="' + baseline + '"/>');
  if (!compact) {
    [curve.start, curve.full].forEach((temp) => {
      parts.push('<line class="rz-grid" x1="' + x(temp).toFixed(1) + '" y1="' + padT + '" x2="' + x(temp).toFixed(1) + '" y2="' + baseline + '"/>');
    });
  }
  parts.push('<path class="rz-line-muted" d="M' + padL + ',' + baseline + 'H' + xStart.toFixed(1) + '"/>');
  parts.push('<path class="rz-line" d="M' + xStart.toFixed(1) + ',' + baseline + 'V' + ys.toFixed(1) + 'L' + xFull.toFixed(1) + ',' + ym.toFixed(1) + 'H' + (w - padR) + '"/>');
  const marker = opts.marker;
  if (marker) {
    const mx = clampNum(x(marker.temp), padL + 4, w - padR - 4);
    const my = clampNum(y(marker.pwmPct == null ? 0 : marker.pwmPct), padT, baseline);
    parts.push('<circle class="rz-marker" cx="' + mx.toFixed(1) + '" cy="' + my.toFixed(1) + '" r="' + (compact ? 3 : 4.5) + '"/>');
  }
  return '<svg viewBox="0 0 ' + w + ' ' + h + '" preserveAspectRatio="xMidYMid meet" aria-hidden="true">' + parts.join('') + '</svg>';
}

function curveSvg() {
  const curve = formCurve();
  const dom = tempDomain(curve);
  const w = 600, h = 128, padL = 8, padR = 8, padT = 8, padB = 8;
  const plotW = w - padL - padR, plotH = h - padT - padB;
  const baseline = padT + plotH;
  const x = (temp) => padL + clampNum((temp - dom.min) / (dom.max - dom.min), 0, 1) * plotW;
  const y = (value) => baseline - clampNum(value, 0, 100) / 100 * plotH;
  const parts = [];
  [0, 25, 50, 75, 100].forEach((value) => {
    const yy = y(value).toFixed(1);
    parts.push('<line class="rz-grid" x1="' + padL + '" y1="' + yy + '" x2="' + (w - padR) + '" y2="' + yy + '"/>');
  });
  [curve.start, curve.full].forEach((temp) => {
    const xx = x(temp).toFixed(1);
    parts.push('<line class="rz-grid" x1="' + xx + '" y1="' + padT + '" x2="' + xx + '" y2="' + baseline + '"/>');
  });
  const xStart = x(curve.start), xFull = x(curve.full);
  const ys = y(curve.startPct), ym = y(curve.maxPct);
  parts.push('<line class="rz-grid" x1="' + padL + '" y1="' + baseline + '" x2="' + (w - padR) + '" y2="' + baseline + '"/>');
  parts.push('<path class="rz-line-muted" d="M' + padL + ',' + baseline + 'H' + xStart.toFixed(1) + '"/>');
  parts.push('<path class="rz-line" d="M' + xStart.toFixed(1) + ',' + baseline + 'V' + ys.toFixed(1) + 'L' + xFull.toFixed(1) + ',' + ym.toFixed(1) + 'H' + (w - padR) + '"/>');
  const marker = curveDirty.value ? null : runtimeMarker.value;
  if (marker) {
    const mx = clampNum(x(marker.temp), padL + 8, w - padR - 8);
    const my = clampNum(y(marker.pwmPct == null ? 0 : marker.pwmPct), padT, baseline);
    parts.push('<circle class="rz-marker" cx="' + mx.toFixed(1) + '" cy="' + my.toFixed(1) + '" r="4.5"/>');
  }
  return '<svg viewBox="0 0 ' + w + ' ' + h + '" preserveAspectRatio="xMidYMid meet" role="img" aria-label="' +
    tf('Control curve: starts at {start} °C and {startPct}%, reaches {maxPct}% at {full} °C.',
      { start: fmtDeg(curve.start), startPct: Math.round(curve.startPct), maxPct: Math.round(curve.maxPct), full: fmtDeg(curve.full) }) +
    '">' + parts.join('') + '</svg>';
}

const heroCurve = computed(() => savedCurve());
const heroRangeSvg = computed(() => rangeSvg({ w: 360, h: 54, marker: runtimeMarker.value, curve: heroCurve.value }));
const curveSvgHtml = computed(() => curveSvg());
const heroRangeAria = computed(() => {
  const curve = heroCurve.value;
  const marker = runtimeMarker.value;
  return marker
    ? tf('Temperature range {start} to {full} °C, current {temp} °C', { start: fmtDeg(curve.start), full: fmtDeg(curve.full), temp: fmt1(marker.temp) })
    : tf('Temperature range {start} to {full} °C', { start: fmtDeg(curve.start), full: fmtDeg(curve.full) });
});

function appendHistoryPoint(response) {
  if (!response || !response.running || !response.config || !response.config.enabled || !response.runtime) return;
  const rt = response.runtime;
  if (!rt.status || rt.status === 'probe') return;
  const temp = typeof rt.temperature_c === 'number' ? rt.temperature_c : null;
  const pwmPct = rt.pwm_pct != null ? Number(rt.pwm_pct) : (rt.pwm != null ? Number(rt.pwm) * 100 / 255 : null);
  if (temp == null && pwmPct == null) return;
  const now = Date.now();
  history.value = history.value.concat([{ time: now, temp, pwmPct }]).filter((p) => now - p.time <= 120000);
}

function trendSvg() {
  const points = history.value;
  const now = Date.now(), windowMs = 120000;
  const w = 540, h = 170, padL = 2, padR = 2, padT = 8, padB = 8;
  const plotW = w - padL - padR, plotH = h - padT - padB;
  const x = (time) => padL + clampNum((time - (now - windowMs)) / windowMs, 0, 1) * plotW;
  const y = (value) => padT + (100 - clampNum(value, 0, 100)) / 100 * plotH;
  const parts = [];
  [0, 25, 50, 75, 100].forEach((value) => {
    const yy = y(value).toFixed(1);
    parts.push('<line class="chart-grid" x1="' + padL + '" y1="' + yy + '" x2="' + (w - padR) + '" y2="' + yy + '"/>');
  });
  [0, 0.5, 1].forEach((ratio) => {
    const xx = (padL + ratio * plotW).toFixed(1);
    parts.push('<line class="chart-grid" x1="' + xx + '" y1="' + padT + '" x2="' + xx + '" y2="' + (padT + plotH) + '"/>');
  });
  function pathFor(key) {
    let d = '', drawing = false;
    points.forEach((p) => {
      const value = p[key];
      if (value == null || !Number.isFinite(Number(value))) { drawing = false; return; }
      d += (drawing ? 'L' : 'M') + x(p.time).toFixed(1) + ',' + y(value).toFixed(1);
      drawing = true;
    });
    return d;
  }
  const pwmPath = pathFor('pwmPct');
  const tempPath = pathFor('temp');
  if (pwmPath) parts.push('<path class="chart-path-pwm" d="' + pwmPath + '"/>');
  if (tempPath) parts.push('<path class="chart-path-temp" d="' + tempPath + '"/>');
  const last = points[points.length - 1];
  if (last) {
    if (last.pwmPct != null) parts.push('<circle class="chart-dot-pwm" cx="' + x(last.time).toFixed(1) + '" cy="' + y(last.pwmPct).toFixed(1) + '" r="2.8"/>');
    if (last.temp != null) parts.push('<circle class="chart-dot-temp" cx="' + x(last.time).toFixed(1) + '" cy="' + y(last.temp).toFixed(1) + '" r="3.2"/>');
  }
  return '<svg viewBox="0 0 ' + w + ' ' + h + '" preserveAspectRatio="xMidYMid meet" role="img" aria-label="' +
    t('Measured temperature and PWM samples collected while this page is open.') + '">' + parts.join('') + '</svg>';
}
const chartReady = computed(() => history.value.length >= 2 && savedCfg.value && savedCfg.value.enabled && running.value);
const trendSvgHtml = computed(() => chartReady.value ? trendSvg() : '');
const trendEmptyText = computed(() => {
  if (!savedCfg.value || !savedCfg.value.enabled) return t('Automatic fan control is disabled. Enable it to collect a curve.');
  if (!running.value) return t('Fan control service is not running.');
  return t('Collecting temperature and PWM samples…');
});

const curveLegend = computed(() => {
  const curve = formCurve();
  return {
    start: tf('{start} °C starts · {pct}%', { start: fmtDeg(curve.start), pct: Math.round(curve.startPct) }),
    full: tf('{full} °C full speed · {pct}%', { full: fmtDeg(curve.full), pct: Math.round(curve.maxPct) }),
    current: !curveDirty.value && runtimeMarker.value
      ? tf('Current {temp} °C · {pct}%', { temp: fmt1(runtimeMarker.value.temp), pct: Math.round(runtimeMarker.value.pwmPct || 0) })
      : '',
    preview: curveDirty.value ? t('Curve preview (unsaved)') : '',
    domain: tf('Range {min}–{max} °C', { min: fmtDeg(tempDomain(curve).min), max: fmtDeg(tempDomain(curve).max) })
  };
});

const hardwareInfo = computed(() => {
  const cpu = sourceById('cpu');
  const cf = savedCfg.value || normalizeCfg(DEFAULT_CFG);
  return {
    pwm: runtime.value && runtime.value.fan_file ? runtime.value.fan_file : t('Auto-detect'),
    cooling: cf.cooling_device || 'auto',
    cpuInput: cpu && cpu.detail ? cpu.detail : (cf.thermal_file || 'auto'),
    summary: runtime.value && runtime.value.fan_file
      ? tf('Detected PWM output {path}; kernel fan trip points are coordinated by the service.', { path: runtime.value.fan_file })
      : t('Automatic detection is used unless explicit hardware paths are selected.')
  };
});

function scheduleRefresh(delay) {
  if (refreshTimer) {
    clearTimeout(refreshTimer);
    refreshTimer = null;
  }
  if (disposed || document.hidden) return;
  const wait = delay != null ? delay : (running.value ? 2000 : 10000);
  refreshTimer = setTimeout(() => { refresh(false); }, wait);
}

function applyResponse(response, forceConfig) {
  if (!response || response.ok === false) {
    throw new Error(response && response.error ? response.error : t('The fan control service did not return valid data.'));
  }
  running.value = !!response.running;
  runtime.value = response.runtime || null;
  if (response.config || forceConfig) {
    if (forceConfig || !dirty.value || !savedCfg.value) {
      const incomingJson = cfgSnapshot(response.config || DEFAULT_CFG);
      if (forceConfig || !savedCfg.value || incomingJson !== savedJson.value) {
        const normalized = normalizeCfg(response.config || DEFAULT_CFG);
        applyConfig(normalized);
        savedCfg.value = normalized;
        savedJson.value = incomingJson;
        errors.value = {};
      }
    }
  }
  if (!running.value || !response.config || !response.config.enabled) {
    history.value = [];
  } else {
    appendHistoryPoint(response);
  }
}

async function refresh(initial) {
  if (saving.value) return;
  try {
    const response = await host.status();
    applyResponse(response, !!initial);
    loadError.value = '';
  } catch (error) {
    if (initial || !loadError.value) {
      loadError.value = (error && error.message) ? error.message : t('Unable to read fan control status.');
    }
  } finally {
    if (initial) loading.value = false;
    scheduleRefresh(initial && loadError.value ? 5000 : undefined);
  }
}

function retryLoad() {
  loading.value = true;
  loadError.value = '';
  refresh(true);
}

function syncAllPctRaw() {
  syncPct('startPct', 'start_speed');
  syncPct('maxPct', 'max_speed');
  syncPct('kickPct', 'kick_speed');
  syncPct('failPct', 'fail_safe_speed');
  syncPct('exitPct', 'exit_speed');
}

async function doSave() {
  if (saving.value) return;
  const found = validate();
  errors.value = found;
  if (Object.keys(found).length) {
    showToast(t('Fix the highlighted fields before saving.'), 'warn');
    await nextTick();
    const first = document.querySelector('.qzf-root .is-invalid input, .qzf-root [aria-invalid="true"]');
    if (first && first.focus) first.focus();
    return;
  }
  saving.value = true;
  try {
    const response = await host.save(formPayload());
    if (!response || response.ok === false) {
      showToast((response && response.error) || t('Save failed.'), 'warn');
      return;
    }
    applyResponse(response, true);
    showToast(t('Saved and applied.'));
  } catch (error) {
    showToast((error && error.message) || t('Save failed.'), 'warn');
  } finally {
    saving.value = false;
    scheduleRefresh(undefined);
  }
}

function discardChanges() {
  if (!savedCfg.value) return;
  applyConfig(savedCfg.value);
  errors.value = {};
  showToast(t('Unsaved changes discarded.'));
}

async function onVisibilityChange() {
  if (document.hidden) {
    if (refreshTimer) {
      clearTimeout(refreshTimer);
      refreshTimer = null;
    }
  } else {
    await refresh(false);
  }
}

onMounted(() => {
  document.addEventListener('visibilitychange', onVisibilityChange);
  refresh(true);
});
onBeforeUnmount(() => {
  disposed = true;
  if (refreshTimer) clearTimeout(refreshTimer);
  if (toastTimer) clearTimeout(toastTimer);
  document.removeEventListener('visibilitychange', onVisibilityChange);
});
</script>

<template>
  <div class="qzf-root">
    <svg width="0" height="0" aria-hidden="true" style="position:absolute">
      <defs>
        <symbol id="qzf-i-check" viewBox="0 0 24 24"><path d="M5 12.5l4.2 4.2L19 7"/></symbol>
        <symbol id="qzf-i-cpu" viewBox="0 0 24 24"><rect x="6" y="6" width="12" height="12" rx="2"/><rect x="9.5" y="9.5" width="5" height="5" rx=".7"/><path d="M9 3v3M15 3v3M9 18v3M15 18v3M3 9h3M3 15h3M18 9h3M18 15h3"/></symbol>
        <symbol id="qzf-i-modem" viewBox="0 0 24 24"><rect x="7" y="11" width="10" height="8" rx="2"/><path d="M12 11V8M8.5 8a5 5 0 017 0M6 5.5a8 8 0 0112 0M9 21h6"/><circle cx="12" cy="15" r="1"/></symbol>
        <symbol id="qzf-i-wifi" viewBox="0 0 24 24"><path d="M4.5 9.5a11 11 0 0115 0M7.7 13a6.5 6.5 0 018.6 0M10.6 16.3a2.3 2.3 0 012.8 0"/><circle cx="12" cy="19" r="1"/></symbol>
        <symbol id="qzf-i-fan" viewBox="0 0 24 24"><circle cx="12" cy="12" r="2.2"/><path d="M12 9.8c0-3.6 1.2-6.3 3.2-6.3 1.7 0 2.7 1.5 2.7 2.8 0 2.2-2.5 3.5-5.9 3.5ZM14.2 12c3.6 0 6.3 1.2 6.3 3.2 0 1.7-1.5 2.7-2.8 2.7-2.2 0-3.5-2.5-3.5-5.9ZM12 14.2c0 3.6-1.2 6.3-3.2 6.3-1.7 0-2.7-1.5-2.7-2.8 0-2.2 2.5-3.5 5.9-3.5ZM9.8 12c-3.6 0-6.3-1.2-6.3-3.2 0-1.7 1.5-2.7 2.8-2.7 2.2 0 3.5 2.5 3.5 5.9Z"/></symbol>
        <symbol id="qzf-i-warn" viewBox="0 0 24 24"><path d="M12 4.5l8.2 14.2H3.8L12 4.5Z"/><path d="M12 9.5v4.2M12 16.5v.2"/></symbol>
        <symbol id="qzf-i-info" viewBox="0 0 24 24"><circle cx="12" cy="12" r="8.5"/><path d="M12 11v5M12 7.8v.2"/></symbol>
        <symbol id="qzf-i-chevron" viewBox="0 0 24 24"><path d="M6 9l6 6 6-6"/></symbol>
        <symbol id="qzf-i-chip" viewBox="0 0 24 24"><rect x="5" y="5" width="14" height="14" rx="3"/><path d="M9 1.8v3.2M15 1.8v3.2M9 19v3.2M15 19v3.2M1.8 9H5M1.8 15H5M19 9h3.2M19 15h3.2"/></symbol>
        <symbol id="qzf-i-save" viewBox="0 0 24 24"><path d="M5 4h11l3 3v13H5V4Z"/><path d="M8 4v5h7V4M8 20v-6h8v6"/></symbol>
      </defs>
    </svg>

    <div class="toolbar">
      <p class="intro">{{ t('Automatically adjust the fan using the highest temperature among the selected sources. If a source fails, the remaining valid sources stay in control; if none remain, the fail-safe PWM is used.') }}</p>
      <label class="switch">
        <input type="checkbox" v-model="cfg.enabled" :disabled="loading || !!loadError || saving">
        <span class="track"><span class="thumb"></span></span>
        <span class="switch-label">{{ cfg.enabled ? t('Automatic fan control is on') : t('Automatic fan control is off') }}</span>
      </label>
    </div>

    <div v-if="loading" class="card empty-card">
      <svg class="i i-lg" aria-hidden="true"><use href="#qzf-i-fan"/></svg>
      <div>
        <div class="empty-title">{{ t('Reading fan status…') }}</div>
        <p>{{ t('Collecting the saved configuration and current temperature sources.') }}</p>
      </div>
    </div>
    <div v-else-if="loadError" class="card empty-card" role="alert">
      <svg class="i i-lg" aria-hidden="true"><use href="#qzf-i-warn"/></svg>
      <div>
        <div class="empty-title">{{ t('Unable to read fan control status.') }}</div>
        <p>{{ loadError }}</p>
        <button type="button" class="btn btn-sm" @click="retryLoad">{{ t('Retry') }}</button>
      </div>
    </div>

    <template v-else>
      <div v-if="notice" class="notice" :class="notice.kind" role="status">
        <svg class="i" aria-hidden="true"><use :href="'#qzf-i-' + notice.icon"/></svg>
        <div><strong>{{ notice.title }}</strong> {{ notice.body }}</div>
      </div>

      <section class="card hero" aria-labelledby="qzfHeroTitle">
        <h2 class="sr-only" id="qzfHeroTitle">{{ t('Current control state') }}</h2>
        <div class="hero-grid">
          <div class="hero-cell">
            <div class="hero-status-line">
              <span class="dot" :class="hero.dot"></span>
              <strong>{{ hero.state }}</strong>
              <span class="sep">·</span>
              <span>{{ hero.stateSub }}</span>
            </div>
            <div class="hero-temp-line">
              <span class="hero-temp">{{ hero.temp }}</span>
              <span class="hero-unit">{{ hero.unit }}</span>
            </div>
            <div class="hero-driver" :class="hero.driverClass">
              {{ hero.driverPrefix }} <b v-if="hero.driverName">{{ hero.driverName }}</b>
            </div>
          </div>

          <div class="hero-cell">
            <div class="hero-block-head">
              <span>{{ t('Control range') }}</span>
              <span class="v">{{ fmtDeg(heroCurve.start) }}–{{ fmtDeg(heroCurve.full) }} °C</span>
            </div>
            <div class="range-visual" role="img" :aria-label="heroRangeAria" v-html="heroRangeSvg"></div>
            <div class="range-legend">
              <span class="k"><i class="tick"></i>{{ tf('{temp} °C starts', { temp: fmtDeg(heroCurve.start) }) }}</span>
              <span class="k"><i class="tick muted"></i>{{ tf('{temp} °C full speed', { temp: fmtDeg(heroCurve.full) }) }}</span>
            </div>
          </div>

          <div class="hero-cell">
            <div class="hero-stats">
              <div class="metric" :class="{ 'is-zero': hero.metricZero, 'is-failsafe': hero.failSafe }">
                <div class="metric-k">{{ t('PWM output') }}</div>
                <div class="metric-v"><span class="num">{{ hero.pwm }}</span><span class="unit">{{ hero.pwmUnit }}</span></div>
                <div class="mini-track"><i :style="{ width: hero.pwmBar }"></i></div>
                <div class="metric-sub">{{ hero.pwmRaw }}</div>
              </div>
              <div class="metric">
                <div class="metric-k">{{ t('Fan speed') }}</div>
                <div class="metric-v"><span class="num">{{ hero.rpm }}</span><span class="unit">{{ hero.rpmUnit }}</span></div>
                <div class="metric-sub">{{ hero.rpmRaw }}</div>
              </div>
            </div>
          </div>
        </div>
      </section>

      <div class="cols">
        <section class="card span-7" aria-labelledby="qzfSourcesTitle">
          <div class="card-head">
            <div class="card-head-main">
              <h2 class="card-title" id="qzfSourcesTitle">{{ t('Temperature sources') }}</h2>
              <p class="card-sub">{{ t('Select the sensors that participate in control; the highest reading wins.') }}</p>
            </div>
            <div class="card-head-aside"><span class="chip accent">{{ t('Highest wins') }}</span></div>
          </div>
          <div class="card-body">
            <div class="source-groups">
              <div v-for="group in sourceGroups" :key="group.kind" class="sensor-group">
                <div class="source-group-head">
                  <svg class="i i-sm" aria-hidden="true"><use :href="'#qzf-i-' + group.icon"/></svg>
                  <span>{{ group.label }}</span>
                  <span class="count">{{ group.list.length ? tf('{n} source(s)', { n: group.list.length }) : t('Not found') }}</span>
                </div>
                <div v-if="group.list.length" class="sensor-list">
                  <label v-for="source in group.list" :key="source.id"
                    class="sensor-row" :class="{ 'is-selected': source.selected, 'is-driving': source.driving, 'is-unavailable': !source.available }">
                    <input type="checkbox" :checked="source.selected" :disabled="saving" @change="toggleSource(source.id, $event)">
                    <span class="checkbox" aria-hidden="true"><svg class="i"><use href="#qzf-i-check"/></svg></span>
                    <span class="sensor-icon" aria-hidden="true"><svg class="i i-sm"><use :href="'#qzf-i-' + group.icon"/></svg></span>
                    <span class="sensor-main">
                      <span class="sensor-name">{{ source.name }}</span>
                      <span class="sensor-detail">{{ source.detailText }}</span>
                    </span>
                    <span class="sensor-reading" :class="{ 'is-missing': !source.available }">
                      <b>{{ source.reading }}</b><small v-if="source.available">°C</small>
                    </span>
                    <span class="sensor-flag">
                      <span v-if="source.chipText" class="chip" :class="source.chipClass">{{ source.chipText }}</span>
                    </span>
                  </label>
                </div>
                <div v-else class="sensor-empty">
                  <svg class="i i-sm" aria-hidden="true"><use href="#qzf-i-info"/></svg>
                  <div><b>{{ group.emptyTitle }}</b>{{ group.emptyText }}</div>
                </div>
              </div>
            </div>
          </div>
          <div class="card-foot">
            <span class="source-summary">{{ sourceSummaryText }}</span>
            <span class="right">{{ sourceHint }}</span>
          </div>
        </section>

        <section class="card span-5" aria-labelledby="qzfTrendTitle">
          <div class="card-head">
            <div class="card-head-main">
              <h2 class="card-title" id="qzfTrendTitle">{{ t('Recent samples') }}</h2>
            </div>
            <div class="chart-legend" aria-hidden="true">
              <span class="chart-key"><i class="line"></i>{{ t('Temperature') }}</span>
              <span class="chart-key"><i class="line pwm"></i>PWM</span>
            </div>
          </div>
          <div class="card-body">
            <div class="chart-wrap">
              <div v-if="!chartReady" class="chart-empty">{{ trendEmptyText }}</div>
              <div v-else class="trend-layout">
                <div class="trend-y" aria-hidden="true"><span>100</span><span>75</span><span>50</span><span>25</span><span>0</span></div>
                <div class="trend-svg" v-html="trendSvgHtml"></div>
              </div>
            </div>
            <div v-if="chartReady" class="chart-x" aria-hidden="true"><span>-2 min</span><span>-1 min</span><span>{{ t('Now') }}</span></div>
          </div>
          <div class="card-foot">
            <span>{{ t('Updated every 2 seconds') }}</span><span class="sep">·</span>
            <span class="right">{{ t('Temperature and PWM share the 0–100 scale') }}</span>
          </div>
        </section>
      </div>

      <div class="cols">
        <section class="card span-7" aria-labelledby="qzfCurveTitle">
          <div class="card-head">
            <div class="card-head-main">
              <h2 class="card-title" id="qzfCurveTitle">{{ t('Fan curve') }}</h2>
              <p class="card-sub">{{ t('PWM rises linearly between the start and full-speed temperatures; hysteresis prevents rapid on/off cycling.') }}</p>
            </div>
          </div>
          <div class="card-body">
            <div class="curve-visual">
              <div v-html="curveSvgHtml"></div>
              <div class="curve-legend">
                <span class="key"><i></i>{{ curveLegend.start }}</span>
                <span class="key">{{ curveLegend.full }}</span>
                <span v-if="curveLegend.current" class="key"><i></i>{{ curveLegend.current }}</span>
                <span v-else-if="curveLegend.preview" class="key preview">{{ curveLegend.preview }}</span>
                <span class="right">{{ curveLegend.domain }}</span>
              </div>
            </div>
            <div class="field-grid">
              <div class="field">
                <label for="qzfStart">{{ t('Start temperature') }}</label>
                <div class="input-affix" :class="{ 'is-invalid': errors.start }">
                  <input id="qzfStart" v-model.number="cfg.start_temp" type="number" inputmode="decimal" step="1" :aria-invalid="errors.start ? 'true' : null">
                  <span class="affix">°C</span>
                </div>
                <span v-if="errors.start" class="err">{{ errors.start }}</span>
                <span class="help">{{ t('The fan stays off below this temperature when it is not already running.') }}</span>
              </div>
              <div class="field">
                <label for="qzfFull">{{ t('Full-speed temperature') }}</label>
                <div class="input-affix" :class="{ 'is-invalid': errors.full }">
                  <input id="qzfFull" v-model.number="cfg.full_speed_temp" type="number" inputmode="decimal" step="1" :aria-invalid="errors.full ? 'true' : null">
                  <span class="affix">°C</span>
                </div>
                <span v-if="errors.full" class="err">{{ errors.full }}</span>
                <span class="help">{{ t('The curve reaches maximum output at this temperature.') }}</span>
              </div>
              <div class="field">
                <label for="qzfHyst">{{ t('Stop hysteresis') }}</label>
                <div class="input-affix" :class="{ 'is-invalid': errors.hyst }">
                  <input id="qzfHyst" v-model.number="cfg.hysteresis" type="number" inputmode="decimal" step="1" :aria-invalid="errors.hyst ? 'true' : null">
                  <span class="affix">°C</span>
                </div>
                <span v-if="errors.hyst" class="err">{{ errors.hyst }}</span>
                <span class="help">{{ t('The fan stops only after dropping this far below the start temperature.') }}</span>
              </div>
              <div class="field">
                <label for="qzfStartPct">{{ t('Minimum running speed') }}</label>
                <div class="input-affix" :class="{ 'is-invalid': errors.startPct }">
                  <input id="qzfStartPct" v-model.number="pct.startPct" @input="syncPct('startPct', 'start_speed')" type="number" inputmode="numeric" step="1" :aria-invalid="errors.startPct ? 'true' : null">
                  <span class="affix">%</span>
                </div>
                <span v-if="errors.startPct" class="err">{{ errors.startPct }}</span>
                <span class="help">{{ tf('PWM {raw} / 255', { raw: pctToRaw(pct.startPct) }) }}</span>
              </div>
              <div class="field">
                <label for="qzfMaxPct">{{ t('Maximum output') }}</label>
                <div class="input-affix" :class="{ 'is-invalid': errors.maxPct }">
                  <input id="qzfMaxPct" v-model.number="pct.maxPct" @input="syncPct('maxPct', 'max_speed')" type="number" inputmode="numeric" step="1" :aria-invalid="errors.maxPct ? 'true' : null">
                  <span class="affix">%</span>
                </div>
                <span v-if="errors.maxPct" class="err">{{ errors.maxPct }}</span>
                <span class="help">{{ tf('PWM {raw} / 255', { raw: pctToRaw(pct.maxPct) }) }}</span>
              </div>
              <div class="field">
                <label for="qzfInterval">{{ t('Polling interval') }}</label>
                <div class="input-affix" :class="{ 'is-invalid': errors.interval }">
                  <input id="qzfInterval" v-model.number="cfg.interval" type="number" inputmode="numeric" step="1" :aria-invalid="errors.interval ? 'true' : null">
                  <span class="affix">{{ t('seconds') }}</span>
                </div>
                <span v-if="errors.interval" class="err">{{ errors.interval }}</span>
                <span class="help">{{ t('How often temperature is read and PWM is updated.') }}</span>
              </div>
            </div>
          </div>
        </section>

        <section class="card span-5" aria-labelledby="qzfSafetyTitle">
          <div class="card-head">
            <div class="card-head-main">
              <h2 class="card-title" id="qzfSafetyTitle">{{ t('Startup and protection') }}</h2>
              <p class="card-sub">{{ t('Full-speed protection values affect thermal safety; confirm the fan and airflow before lowering them.') }}</p>
            </div>
          </div>
          <div class="card-body">
            <div class="field-grid two">
              <div class="field">
                <label for="qzfKick">{{ t('Start kick PWM') }}</label>
                <div class="input-affix" :class="{ 'is-invalid': errors.kick }">
                  <input id="qzfKick" v-model.number="pct.kickPct" @input="syncPct('kickPct', 'kick_speed')" type="number" inputmode="numeric" step="1" :aria-invalid="errors.kick ? 'true' : null">
                  <span class="affix">%</span>
                </div>
                <span v-if="errors.kick" class="err">{{ errors.kick }}</span>
                <span class="help">{{ t('Briefly applied when a stopped fan starts, to overcome static friction.') }}</span>
              </div>
              <div class="field">
                <label for="qzfKickMs">{{ t('Kick duration') }}</label>
                <div class="input-affix" :class="{ 'is-invalid': errors.kickMs }">
                  <input id="qzfKickMs" v-model.number="cfg.kick_ms" type="number" inputmode="numeric" step="50" :aria-invalid="errors.kickMs ? 'true' : null">
                  <span class="affix">ms</span>
                </div>
                <span v-if="errors.kickMs" class="err">{{ errors.kickMs }}</span>
                <span class="help">{{ t('Set PWM to 0% or duration to 0 ms to disable the kick.') }}</span>
              </div>
              <div class="field">
                <label for="qzfFail">{{ t('Sensor failure PWM') }}</label>
                <div class="input-affix" :class="{ 'is-invalid': errors.fail }">
                  <input id="qzfFail" v-model.number="pct.failPct" @input="syncPct('failPct', 'fail_safe_speed')" type="number" inputmode="numeric" step="1" :aria-invalid="errors.fail ? 'true' : null">
                  <span class="affix">%</span>
                </div>
                <span v-if="errors.fail" class="err">{{ errors.fail }}</span>
                <span class="help">{{ t('Used when all selected sources are unavailable. Keeping 100% is the safest choice.') }}</span>
              </div>
              <div class="field">
                <label for="qzfExit">{{ t('Service exit PWM') }}</label>
                <div class="input-affix" :class="{ 'is-invalid': errors.exit }">
                  <input id="qzfExit" v-model.number="pct.exitPct" @input="syncPct('exitPct', 'exit_speed')" type="number" inputmode="numeric" step="1" :aria-invalid="errors.exit ? 'true' : null">
                  <span class="affix">%</span>
                </div>
                <span v-if="errors.exit" class="err">{{ errors.exit }}</span>
                <span class="help">{{ t('Written when the service stops or restarts, so a sensor failure cannot stop the fan.') }}</span>
              </div>
            </div>
            <div class="section-sep"></div>
            <div class="notice inline-notice">
              <svg class="i" aria-hidden="true"><use href="#qzf-i-warn"/></svg>
              <div><strong>{{ t('Current protection values:') }}</strong> {{ tf('fail-safe {fail}% when all sources fail; {exit}% on service exit.', { fail: pctToRaw(pct.failPct) ? Math.round(pct.failPct) : 0, exit: pctToRaw(pct.exitPct) ? Math.round(pct.exitPct) : 0 }) }}</div>
            </div>
          </div>
        </section>
      </div>

      <details class="card hardware-card">
        <summary>
          <span class="hw-icon"><svg class="i" aria-hidden="true"><use href="#qzf-i-chip"/></svg></span>
          <span class="hw-main">
            <span class="hw-title">{{ t('Hardware and kernel coordination') }}</span>
            <span class="hw-sub">{{ hardwareInfo.summary }}</span>
          </span>
          <svg class="i hw-chev" aria-hidden="true"><use href="#qzf-i-chevron"/></svg>
        </summary>
        <div class="hw-body">
          <div class="hw-detected">
            <div>
              <div class="k">{{ t('PWM output') }}</div>
              <div class="v">{{ hardwareInfo.pwm }}</div>
            </div>
            <div>
              <div class="k">{{ t('Kernel cooling device') }}</div>
              <div class="v">{{ hardwareInfo.cooling }}</div>
            </div>
            <div>
              <div class="k">{{ t('CPU / SoC temperature input') }}</div>
              <div class="v">{{ hardwareInfo.cpuInput }}</div>
            </div>
          </div>
          <div class="field-grid two">
            <div class="field">
              <label for="qzfThermalFile">{{ t('CPU / SoC temperature input') }}</label>
              <input id="qzfThermalFile" v-model.trim="cfg.thermal_file" class="input-plain mono" :aria-invalid="errors.thermal_file ? 'true' : null">
              <span class="help">{{ t('Use auto or an absolute thermal zone / hwmon tempN_input path.') }}</span>
            </div>
            <div class="field">
              <label for="qzfThermalZone">{{ t('Preferred thermal zone type') }}</label>
              <input id="qzfThermalZone" v-model.trim="cfg.thermal_zone" class="input-plain mono" :aria-invalid="errors.thermal_zone ? 'true' : null">
              <span class="help">{{ t('Preferred type when CPU temperature is auto-detected, for example cpu-thermal.') }}</span>
            </div>
            <div class="field">
              <label for="qzfFanFile">{{ t('PWM output') }}</label>
              <input id="qzfFanFile" v-model.trim="cfg.fan_file" class="input-plain mono" :aria-invalid="errors.fan_file ? 'true' : null">
              <span class="help">{{ t('Use auto or an absolute hwmon pwmN path. cooling_device cur_state is not a PWM output.') }}</span>
            </div>
            <div class="field">
              <label for="qzfFanHwmon">{{ t('Hwmon device name') }}</label>
              <input id="qzfFanHwmon" v-model.trim="cfg.fan_hwmon" class="input-plain mono" :aria-invalid="errors.fan_hwmon ? 'true' : null">
              <span class="help">{{ t('Preferred hwmon name when PWM output is automatic; pwmfan is preferred by default.') }}</span>
            </div>
            <div class="field">
              <label for="qzfEnableFile">{{ t('PWM mode control') }}</label>
              <input id="qzfEnableFile" v-model.trim="cfg.enable_file" class="input-plain mono" :aria-invalid="errors.enable_file ? 'true' : null">
              <span class="help">{{ t('Optional pwmN_enable path used to select manual PWM mode; normally auto.') }}</span>
            </div>
            <div class="field">
              <label for="qzfCooling">{{ t('Kernel cooling device') }}</label>
              <input id="qzfCooling" v-model.trim="cfg.cooling_device" class="input-plain mono" :aria-invalid="errors.cooling_device ? 'true' : null">
              <span class="help">{{ t('auto for a single pwm-fan device, an explicit cooling_device path for multiple fans, or none when handled elsewhere.') }}</span>
            </div>
            <div class="field">
              <label for="qzfDiv">{{ t('Temperature divisor') }}</label>
              <div class="input-affix" :class="{ 'is-invalid': errors.temp_div }">
                <input id="qzfDiv" v-model.number="cfg.temp_div" type="number" inputmode="numeric" step="1" :aria-invalid="errors.temp_div ? 'true' : null">
              </div>
              <span class="help">{{ t('Divides the raw CPU sensor value; standard Linux thermal inputs use 1000.') }}</span>
            </div>
            <div class="field">
              <label class="switch hw-debug">
                <input type="checkbox" v-model="cfg.debug">
                <span class="track"><span class="thumb"></span></span>
                <span class="switch-label">{{ t('Debug logging') }}</span>
              </label>
              <span class="help">{{ t('Write temperature, source and PWM values to the system log at every poll.') }}</span>
            </div>
          </div>
          <p v-if="hardwareError" class="err hw-error">{{ hardwareError }}</p>
        </div>
      </details>

      <div class="savebar" role="region" :aria-label="t('Save settings')">
        <div class="save-state" :class="{ dirty: dirty }">
          <span class="dot" :class="dirty ? 'accent' : 'ok'"></span>
          <span>{{ dirty ? t('Unsaved changes') : t('All changes saved') }}</span>
        </div>
        <span class="save-hint">{{ t('Saving restarts the fan control service immediately') }}</span>
        <div class="save-actions">
          <button type="button" class="btn btn-ghost" :disabled="!dirty || saving" @click="discardChanges">{{ t('Discard') }}</button>
          <button type="button" class="btn btn-primary" :disabled="saving" @click="doSave">
            <svg class="i i-sm" aria-hidden="true"><use href="#qzf-i-save"/></svg>
            <span>{{ saving ? t('Saving…') : t('Save & apply') }}</span>
          </button>
        </div>
      </div>
    </template>

    <div class="toast" :class="{ show: !!toast, warn: toast && toast.kind === 'warn' }" role="status" aria-live="polite">
      <svg class="i i-sm" aria-hidden="true"><use :href="toast && toast.kind === 'warn' ? '#qzf-i-warn' : '#qzf-i-check'"/></svg>
      <span>{{ toast ? toast.text : '' }}</span>
    </div>
  </div>
</template>

<style scoped src="./styles/app.css"></style>
