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
			uci.load('system'),
			L.resolveDefault(fs.read('/tmp/rtax55-update'), '')
		]);
	},

	render: function(data) {
		var rel = {};
		(data[0] || '').split('\n').forEach(function(line) {
			var m = line.match(/^RTAX55_([A-Z_]+)="(.*)"$/);
			if (m) rel[m[1]] = m[2];
		});

		var upd = {};
		(data[2] || '').split('\n').forEach(function(line) {
			var m = line.match(/^UPDATE_([A-Z_]+)="(.*)"$/);
			if (m) upd[m[1]] = m[2];
		});

		var update, notice = null;
		if (upd.STATE == 'newer') {
			update = E('strong', {}, [ _('version %s is available').format(upd.LATEST) ]);
			notice = E('div', { 'class': 'alert-message warning' }, [
				E('h4', {}, [ _('Update available: version %s').format(upd.LATEST) ]),
				E('p', {}, [
					_('This router runs version %s of the RT-AX55 port.').format(rel.VERSION || '?'), ' ',
					_('To update, run "git pull" and "./build.sh" in the project folder on your PC, then upgrade as described under "Upgrading later" in INSTALL.md.'), ' ',
					rel.REPO ? E('a', { 'href': rel.REPO + '/blob/HEAD/INSTALL.md#upgrading-later', 'target': '_blank', 'rel': 'noreferrer' }, [ _('Open the instructions') ]) : ''
				])
			]);
		}
		else if (uci.get('system', 'updatecheck', 'enabled') != '1')
			update = _('reminder switched off');
		else if (upd.STATE == 'current')
			update = _('up to date (checked %s)').format(upd.CHECKED);
		else if (upd.STATE == 'nourl')
			update = _('no address to check; set one on System → RT-AX55');
		else if (upd.STATE == 'failed')
			update = _('last check failed (%s)').format(upd.CHECKED);
		else
			update = _('not checked yet');

		var off = uci.get('system', 'frontleds', 'off') == '1',
		    act = uci.get('system', 'wpsbutton', 'action') || 'wps',
		    rows = [
			[ _('RT-AX55 port version'), rel.VERSION
				? '%s (commit %s, built %s)'.format(rel.VERSION, rel.COMMIT || '?', rel.BUILD_DATE || '?')
				: _('unknown') ],
			[ _('Update'), update ],
			[ _('Front LEDs'), off ? _('switched off') : _('on') ],
			[ _('WPS button'), ACTIONS[act] || act ]
		    ];

		var table = E('table', { 'class': 'table' }, rows.map(function(r) {
			return E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td left', 'width': '33%' }, [ r[0] ]),
				E('td', { 'class': 'td left' }, [ r[1] ])
			]);
		}));

		return notice ? E('div', {}, [ notice, table ]) : table;
	}
});
