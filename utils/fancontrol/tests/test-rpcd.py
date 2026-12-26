#!/usr/bin/env python3
"""Host-side tests for the luci-app-fancontrol rpcd shell API.

Requires the host libubox jshn helper:
    JSHN_SH=/path/to/jshn.sh JSHN_LIB=/path/to/host/lib \
    JSHN_BIN=/path/to/host/bin python3 tests/test-rpcd.py
If JSHN_SH is not set the test exits 0 with a skip message (device-side
verification is covered by the firmware test plan).
"""
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = pathlib.Path(__file__).resolve().parents[1]
JSHN_SH = os.environ.get('JSHN_SH', '')
if not JSHN_SH or not pathlib.Path(JSHN_SH).exists():
    print('SKIP: set JSHN_SH (and JSHN_BIN/JSHN_LIB) to run rpcd host tests')
    sys.exit(0)

T = pathlib.Path(tempfile.mkdtemp(prefix='fancontrol-rpcd-test-'))
status_json = T / 'status.json'
status_legacy = T / 'status'
config = T / 'fancontrol.config'
probe_file = T / 'probe.json'
status_fixture = T / 'status-fixture.json'
state_dir = T / 'uci-state'
bin_dir = T / 'bin'
init_script = T / 'init-fancontrol'
fancontrol_bin = T / 'fancontrol-bin'
bin_dir.mkdir()

(T / 'functions.sh').write_text(r'''
config_load() {
	local line kind key val n i
	for key in enabled start_temp full_speed_temp hysteresis start_speed max_speed kick_speed kick_ms fail_safe_speed exit_speed interval temp_div debug thermal_file thermal_zone fan_file fan_hwmon enable_file cooling_device; do
		unset "settings_$key"
	done
	unset settings_temp_sources_LEN
	i=1
	while [ $i -le 20 ]; do
		unset "settings_temp_sources_ITEM$i"
		i=$((i + 1))
	done
	while IFS= read -r line; do
		set -- $line
		[ "$1" = option ] && kind=option
		[ "$1" = list ] && kind=list
		[ "$1" = option ] || [ "$1" = list ] || continue
		key=$2
		shift 2
		val="$*"
		val=${val#\'}
		val=${val%\'}
		if [ "$kind" = option ]; then
			export "settings_$key=$val"
		else
			eval "n=\${settings_${key}_LEN:-0}"
			n=$((n + 1))
			export "settings_${key}_LEN=$n"
			export "settings_${key}_ITEM$n=$val"
		fi
	done < "$FANCONTROL_CONFIG"
}
config_get() {
	local __v
	eval "__v=\${settings_$3:-}"
	[ -n "$__v" ] || __v="$4"
	eval "$1=\$__v"
}
config_get_bool() {
	local __v
	eval "__v=\${settings_$3:-}"
	case "$__v" in
		1|true|yes|on) __v=1 ;;
		0|false|no|off) __v=0 ;;
		*) __v="$4" ;;
	esac
	eval "$1=\$__v"
}
config_list_foreach() {
	local section="$1" option="$2" fn="$3" n i v
	eval "n=\${settings_${option}_LEN:-0}"
	i=1
	while [ "$i" -le "$n" ]; do
		eval "v=\${settings_${option}_ITEM$i}"
		"$fn" "$v"
		i=$((i + 1))
	done
}
''')

(bin_dir / 'uci').write_text(r'''#!/bin/sh
while [ "$1" = "-q" ]; do shift; done
cmd="$1"; shift
base="$TEST_UCI_STATE"
case "$cmd" in
	set)
		spec="$1"; key="${spec%%=*}"; val="${spec#*=}"; key="${key#fancontrol.settings.}"
		mkdir -p "$base/scalar"
		printf '%s\n' "$val" > "$base/scalar/$key"
		;;
	delete)
		key="${1#fancontrol.settings.}"
		rm -f "$base/scalar/$key" "$base/list/$key"
		;;
	add_list)
		spec="$1"; key="${spec%%=*}"; val="${spec#*=}"; key="${key#fancontrol.settings.}"
		mkdir -p "$base/list"
		printf '%s\n' "$val" >> "$base/list/$key"
		;;
	commit)
		{
			printf "config fancontrol 'settings'\n"
			for f in "$base"/scalar/*; do
				[ -e "$f" ] || continue
				printf "\toption %s '%s'\n" "$(basename "$f")" "$(cat "$f")"
			done
			for f in "$base"/list/*; do
				[ -e "$f" ] || continue
				while IFS= read -r v; do
					printf "\tlist %s '%s'\n" "$(basename "$f")" "$v"
				done < "$f"
			done
		} > "$FANCONTROL_CONFIG"
		;;
	*) exit 1 ;;
esac
exit 0
''')
(bin_dir / 'uci').chmod(0o755)

init_script.write_text(r'''#!/bin/sh
case "$1" in
	stop)
		rm -f "$FANCONTROL_STATUS_JSON" "$FANCONTROL_STATUS_FILE"
		;;
	start)
		[ -z "${TEST_INIT_FAIL_START:-}" ] || exit 1
		cp "$TEST_STATUS_FIXTURE" "$FANCONTROL_STATUS_JSON"
		;;
esac
exit 0
''')
init_script.chmod(0o755)

fancontrol_bin.write_text(r'''#!/bin/sh
cat "$TEST_PROBE_FILE"
''')
fancontrol_bin.chmod(0o755)

# Build a temp copy of the rpcd script with test-absolute library paths.
src = (ROOT / 'luci-app-fancontrol/root/usr/libexec/rpcd/fancontrol').read_text()
src = src.replace('. /usr/share/libubox/jshn.sh', f'. "{JSHN_SH}"')
src = src.replace('. /lib/functions.sh', f'. "{T / "functions.sh"}"')
rpcd = T / 'fancontrol-rpcd'
rpcd.write_text(src)
rpcd.chmod(0o755)

base_scalar = {
    'enabled': '1', 'start_temp': '40', 'full_speed_temp': '75', 'hysteresis': '3',
    'start_speed': '64', 'max_speed': '255', 'kick_speed': '255', 'kick_ms': '500',
    'fail_safe_speed': '255', 'exit_speed': '255', 'interval': '5', 'temp_div': '1000',
    'debug': '0', 'thermal_file': 'auto', 'thermal_zone': 'auto', 'fan_file': 'auto',
    'fan_hwmon': 'auto', 'enable_file': 'auto', 'cooling_device': 'auto',
}


def write_config(scalars, temp_sources):
    lines = ["config fancontrol 'settings'"]
    for k, v in scalars.items():
        lines.append(f"\toption {k} '{v}'")
    for src in temp_sources:
        lines.append(f"\tlist temp_sources '{src}'")
    config.write_text('\n'.join(lines) + '\n')


def reset_state(scalars, temp_sources):
    if state_dir.exists():
        shutil.rmtree(state_dir)
    (state_dir / 'scalar').mkdir(parents=True)
    (state_dir / 'list').mkdir(parents=True)
    for k, v in scalars.items():
        (state_dir / 'scalar' / k).write_text(f'{v}\n')
    (state_dir / 'list' / 'temp_sources').write_text(''.join(s + '\n' for s in temp_sources))
    write_config(scalars, temp_sources)
    for p in (status_json, status_legacy):
        if p.exists():
            p.unlink()


def runtime_fixture():
    return {
        'v': 1, 'ts': int(time.time()), 'running': True, 'status': 'running',
        'fan_active': True, 'temperature_c': 54.2, 'temperature_mc': 54200,
        'driving_source': 'cpu', 'pwm': 140, 'pwm_max': 255, 'pwm_pct': 54.9,
        'rpm': 1808, 'error': '', 'fault': '',
        'sources': [
            {'id': 'cpu', 'kind': 'cpu', 'name': 'CPU / SoC', 'selected': True,
             'available': True, 'temp_c': 54.2, 'driving': True},
        ],
    }


def probe_fixture():
    return {
        'v': 0, 'ts': int(time.time()), 'running': False, 'status': 'probe',
        'sources': [
            {'id': 'cpu', 'kind': 'cpu', 'name': 'CPU / SoC', 'selected': True,
             'available': True, 'temp_c': 54.2, 'driving': False},
            {'id': 'wifi:none', 'kind': 'wifi', 'name': 'none', 'selected': True,
             'available': False, 'temp_c': None, 'driving': False},
        ],
    }


status_fixture.write_text(json.dumps(runtime_fixture()))
probe_file.write_text(json.dumps(probe_fixture()))

env = os.environ.copy()
env.update({
    'PATH': f"{bin_dir}:{os.environ.get('JSHN_BIN', '')}:{env.get('PATH', '')}",
    'LD_LIBRARY_PATH': os.environ.get('JSHN_LIB', env.get('LD_LIBRARY_PATH', '')),
    'FANCONTROL_CONFIG': str(config),
    'FANCONTROL_STATUS_JSON': str(status_json),
    'FANCONTROL_STATUS_FILE': str(status_legacy),
    'FANCONTROL_BIN': str(fancontrol_bin),
    'FANCONTROL_INIT': str(init_script),
    'TEST_UCI_STATE': str(state_dir),
    'TEST_STATUS_FIXTURE': str(status_fixture),
    'TEST_PROBE_FILE': str(probe_file),
})


def call(method, payload=None):
    # rpcd may omit a trailing newline; `read` still receives the JSON but returns non-zero.
    data = json.dumps(payload) if payload is not None else ''
    # jshn.sh uses `export --`/`export -n` (busybox ash / bash); run with bash on hosts
    # whose /bin/sh is dash.
    p = subprocess.run(['bash', str(rpcd), 'call', method], input=data, text=True,
                       capture_output=True, env=env, timeout=15)
    try:
        return json.loads(p.stdout)
    except Exception:
        raise AssertionError(f'{method} returned non-JSON rc={p.returncode}\nstdout={p.stdout!r}\nstderr={p.stderr!r}')


failures = []


def check(name, cond, detail=''):
    if cond:
        print(f'ok - {name}')
    else:
        failures.append(name)
        print(f'FAIL - {name}: {detail}')


# 1) status with daemon not running -> probe fallback.
reset_state(base_scalar, ['cpu', 'wifi:none'])
r = call('status')
check('status not running uses probe', r.get('ok') is True and r.get('running') is False
      and r['runtime'].get('status') == 'probe'
      and r['config']['temp_sources'] == ['cpu', 'wifi:none'], r)

# 2) save success: writes UCI scalar/list, starts service, returns fresh status.
payload = dict(base_scalar)
payload.update({'enabled': True, 'start_temp': 42, 'full_speed_temp': 78,
                'start_speed': 64, 'max_speed': 255, 'temp_sources': ['cpu', 'wifi:none', 'modem:modem1']})
# convert numeric strings/bool to JSON types as the browser does
for k in ('start_temp', 'full_speed_temp', 'hysteresis', 'start_speed', 'max_speed',
          'kick_speed', 'kick_ms', 'fail_safe_speed', 'exit_speed', 'interval', 'temp_div'):
    payload[k] = int(payload[k])
payload['enabled'] = True
payload['debug'] = False
r = call('save', payload)
check('save success response', r.get('ok') is True and r.get('running') is True
      and r['config']['start_temp'] == 42 and r['config']['full_speed_temp'] == 78
      and r['config']['temp_sources'] == ['cpu', 'wifi:none', 'modem:modem1'], r)
cfg_text = config.read_text()
check('save persisted UCI list', cfg_text.count('list temp_sources') == 3
      and "list temp_sources 'modem:modem1'" in cfg_text and "option start_temp '42'" in cfg_text, cfg_text)

# 3) validation failure leaves config untouched.
before = config.read_text()
bad = dict(payload, start_temp=50, full_speed_temp=45)
r = call('save', bad)
check('validation rejects full<=start', r.get('ok') is False and '全速温度' in r.get('error', ''), r)
check('validation failure did not touch config', config.read_text() == before)

# 4) invalid source id and empty source list are rejected before uci.
for bad_sources, token in ((['cpu', 'bad'], '无效'), (['cpu', 'cpu'], '重复')):
    r = call('save', dict(payload, temp_sources=bad_sources))
    check(f'validation rejects {bad_sources}', r.get('ok') is False and token in r.get('error', ''), r)

# 5) disabled save stops the service and returns probe-backed status.
r = call('save', dict(payload, enabled=False))
check('disabled save succeeds', r.get('ok') is True and r.get('running') is False
      and r['config']['enabled'] is False and r['runtime'].get('status') == 'probe', r)
check('disabled save removed runtime file', not status_json.exists())

# 6) service start failure rolls back the config and reports an error.
write_config({**base_scalar, 'start_temp': '40'}, ['cpu'])
reset_state({**base_scalar, 'start_temp': '40'}, ['cpu'])
env['TEST_INIT_FAIL_START'] = '1'
r = call('save', dict(payload, start_temp=41))
check('restart failure is reported', r.get('ok') is False and '启动失败' in r.get('error', ''), r)
check('restart failure rolled back config', "option start_temp '40'" in config.read_text()
      and config.read_text().count('list temp_sources') == 1, config.read_text())
env.pop('TEST_INIT_FAIL_START', None)

print(f'\n{"PASS" if not failures else "FAIL"}: {len(failures)} failing')
shutil.rmtree(T, ignore_errors=True)
sys.exit(1 if failures else 0)
