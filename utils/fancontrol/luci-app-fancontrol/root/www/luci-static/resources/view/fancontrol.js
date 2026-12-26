'use strict';
/*
 * luci-app-fancontrol — LuCI view shell (hand-written, not part of the Vue build)
 *
 * Responsibilities:
 *   1. inject the Vite bundle (root/www/luci-static/resources/quartz-fancontrol/)
 *   2. expose the rpcd fancontrol object to Vue: status / save / poll / t / notify
 *   3. show a readable error instead of a blank page when the bundle is missing
 *
 * Bundle contract: window.QuartzFancontrol.mount(el, host). The bundle never
 * imports LuCI modules directly; all data goes through rpcd object "fancontrol".
 */

'require view';
'require ui';
'require rpc';

var BUNDLE = 'quartz-fancontrol/app.js';
var STYLES = 'quartz-fancontrol/app.css';
var BUILD = 'ed82ca46';

var callStatus = rpc.declare({
	object: 'fancontrol',
	method: 'status',
	expect: { '': {} }
});

var callSave = rpc.declare({
	object: 'fancontrol',
	method: 'save',
	params: [
		'enabled', 'start_temp', 'full_speed_temp', 'hysteresis',
		'start_speed', 'max_speed', 'kick_speed', 'kick_ms',
		'fail_safe_speed', 'exit_speed', 'interval', 'temp_div', 'debug',
		'thermal_file', 'thermal_zone', 'fan_file', 'fan_hwmon',
		'enable_file', 'cooling_device', 'temp_sources'
	],
	expect: { '': {} }
});

return view.extend({
	load() {
		return Promise.resolve();
	},

	render() {
		var self = this;
		var host = {
			version: BUILD,
			t: function (s) { return _(s); },
			status: function () { return callStatus(); },
			save: function (cfg) {
				return callSave(
					!!cfg.enabled, cfg.start_temp, cfg.full_speed_temp,
					cfg.hysteresis, cfg.start_speed, cfg.max_speed,
					cfg.kick_speed, cfg.kick_ms, cfg.fail_safe_speed,
					cfg.exit_speed, cfg.interval, cfg.temp_div, !!cfg.debug,
					cfg.thermal_file, cfg.thermal_zone, cfg.fan_file,
					cfg.fan_hwmon, cfg.enable_file, cfg.cooling_device,
					cfg.temp_sources
				);
			},
			notify: function (message, kind) {
				ui.addNotification(null, E('p', {}, String(message)), kind || 'info');
			}
		};

		var root = E('div', { 'id': 'qz-fancontrol' });
		var bust = '?v=' + encodeURIComponent(
			[ L.env.resource_version || '', BUILD ].filter(Boolean).join('-')
		);

		document.head.appendChild(E('link', {
			'rel': 'stylesheet',
			'href': L.resource(STYLES) + bust
		}));

		var script = E('script', { 'src': L.resource(BUNDLE) + bust, 'async': 'async' });
		script.onload = function () {
			if (!window.QuartzFancontrol || typeof window.QuartzFancontrol.mount !== 'function') {
				root.appendChild(self.errorBox(
					_('Fan control page failed to render'),
					_('Bundle entry point window.QuartzFancontrol.mount() is missing.')));
				return;
			}
			try {
				window.QuartzFancontrol.mount(root, host);
			} catch (e) {
				root.appendChild(self.errorBox(
					_('Fan control page failed to render'),
					String((e && e.message) || e)));
			}
		};
		script.onerror = function () {
			root.appendChild(self.errorBox(
				_('Fan control frontend bundle is missing'),
				_('Run dev/build.sh and commit the bundle under root/www/luci-static/resources/quartz-fancontrol/.')));
		};
		document.head.appendChild(script);
		return root;
	},

	errorBox(title, message) {
		return E('div', { 'class': 'alert-message error' }, [
			E('h4', {}, title),
			E('p', {}, message)
		]);
	},

	/* Custom save bar: suppress LuCI's default page footer. */
	handleSaveApply: null,
	handleSave: null,
	handleReset: null
});
