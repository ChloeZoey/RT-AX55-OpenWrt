'use strict';
'require baseclass';
'require uci';
'require fs';

var ACTIONS = {
	wps: _('standard (WPS, not available)'),
	leds: _('front LEDs off / on'),
	wifi: _('Wi-Fi off / on'),
	none: _('nothing')
};

return baseclass.extend({
	title: _('RT-AX55'),

	load: function() {
		uci.unload('system');
		return Promise.all([
			L.resolveDefault(fs.read('/etc/rtax55-release'), ''),
			uci.load('system')
		]);
	},

	render: function(data) {
		var rel = {};
		(data[0] || '').split('\n').forEach(function(line) {
			var m = line.match(/^RTAX55_([A-Z_]+)="(.*)"$/);
			if (m) rel[m[1]] = m[2];
		});

		var off = uci.get('system', 'frontleds', 'off') == '1',
		    act = uci.get('system', 'wpsbutton', 'action') || 'wps',
		    rows = [
			[ _('RT-AX55 port version'), rel.VERSION
				? '%s (commit %s, built %s)'.format(rel.VERSION, rel.COMMIT || '?', rel.BUILD_DATE || '?')
				: _('unknown') ],
			[ _('Front LEDs'), off ? _('switched off') : _('on') ],
			[ _('WPS button'), ACTIONS[act] || act ]
		    ];

		var table = E('table', { 'class': 'table' }, rows.map(function(r) {
			return E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td left', 'width': '33%' }, [ r[0] ]),
				E('td', { 'class': 'td left' }, [ r[1] ])
			]);
		}));

		return table;
	}
});
