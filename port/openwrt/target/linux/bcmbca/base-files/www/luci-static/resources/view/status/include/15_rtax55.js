'use strict';
'require baseclass';
'require uci';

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
		return uci.load('system');
	},

	render: function() {
		var off = uci.get('system', 'frontleds', 'off') == '1',
		    act = uci.get('system', 'wpsbutton', 'action') || 'wps',
		    rows = [
			[ _('Front LEDs'), off ? _('switched off') : _('on') ],
			[ _('WPS button'), ACTIONS[act] || act ]
		    ];

		var table = E('table', { 'class': 'table' }, rows.map(function(r) {
			return E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td left', 'width': '33%' }, [ r[0] ]),
				E('td', { 'class': 'td left' }, [ r[1] ])
			]);
		}));

		return E('div', {}, [
			table,
			E('div', { 'class': 'right' }, [
				E('a', { 'class': 'btn', 'href': L.url('admin/system/rtax55') }, [ _('Change') ])
			])
		]);
	}
});
