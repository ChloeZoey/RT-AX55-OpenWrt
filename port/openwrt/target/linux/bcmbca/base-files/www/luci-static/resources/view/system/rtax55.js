'use strict';
'require view';
'require form';
'require fs';
'require uci';
'require ui';

var SECTIONS = [ 'frontleds', 'wpsbutton', 'wanled', 'lanled', 'updatecheck' ];

function slotText(res) {
	if (res && res.code === 0 && res.stdout)
		return res.stdout.trim();
	return _('The firmware slots could not be read.');
}

function bootSwitch(toStock) {
	return fs.exec('/usr/sbin/rtax55-boot-stock', toStock ? [] : [ '--openwrt' ]).then(function(res) {
		var text = ((res.stdout || '') + (res.stderr || '')).trim();
		ui.showModal(toStock ? _('Stock firmware') : _('OpenWrt'), [
			E('pre', {}, [ text || _('No output.') ]),
			E('div', { 'class': 'right' }, [
				E('button', { 'class': 'btn', 'click': function() { location.reload(); } }, [ _('Close') ])
			])
		]);
	}).catch(function(e) { ui.addNotification(null, E('p', {}, [ e.message ])); });
}

function checkNow() {
	return fs.exec('/usr/sbin/rtax55-update-check', []).then(function(res) {
		ui.showModal(_('Update check'), [
			E('pre', { 'style': 'white-space: pre-wrap' }, [ ((res.stdout || '') + (res.stderr || '')).trim() || _('No output.') ]),
			E('div', { 'class': 'right' }, [
				E('button', { 'class': 'btn', 'click': function() { location.reload(); } }, [ _('Close') ])
			])
		]);
	}).catch(function(e) { ui.addNotification(null, E('p', {}, [ e.message ])); });
}

function confirmStock() {
	ui.showModal(_('Start the stock firmware next?'), [
		E('p', {}, [ _('After the next restart the router runs the ASUS firmware again. The ASUS firmware erases OpenWrt\'s settings when it starts. Getting back to OpenWrt afterwards means installing it again.') ]),
		E('p', {}, [ _('Nothing restarts by itself. Until you restart, "Start OpenWrt next" undoes this.') ]),
		E('div', { 'class': 'right' }, [
			E('button', { 'class': 'btn', 'click': ui.hideModal }, [ _('Cancel') ]), ' ',
			E('button', { 'class': 'btn cbi-button-negative', 'click': function() { ui.hideModal(); return bootSwitch(true); } }, [ _('Start stock firmware next') ])
		])
	]);
}

return view.extend({
	load: function() {
		return Promise.all([
			L.resolveDefault(fs.exec('/usr/sbin/rtax55-boot-stock', [ '--show' ]), null),
			uci.load('system'),
			L.resolveDefault(fs.read('/etc/rtax55-release'), ''),
			L.resolveDefault(fs.read('/tmp/rtax55-update'), '')
		]);
	},

	render: function(data) {
		var m, s, o;

		SECTIONS.forEach(function(name) {
			if (!uci.get('system', name))
				uci.add('system', name, name);
		});

		var rel = {};
		(data[2] || '').split('\n').forEach(function(line) {
			var mm = line.match(/^RTAX55_([A-Z_]+)="(.*)"$/);
			if (mm) rel[mm[1]] = mm[2];
		});
		var upd = {};
		(data[3] || '').split('\n').forEach(function(line) {
			var mm = line.match(/^UPDATE_([A-Z_]+)="(.*)"$/);
			if (mm) upd[mm[1]] = mm[2];
		});

		var updateText;
		if (upd.STATE == 'newer')
			updateText = E('strong', {}, [ _('version %s is available').format(upd.LATEST) ]);
		else if (uci.get('system', 'updatecheck', 'enabled') != '1')
			updateText = _('reminder switched off (see "Update reminder" below)');
		else if (upd.STATE == 'current')
			updateText = _('up to date (checked %s)').format(upd.CHECKED);
		else if (upd.STATE == 'nourl')
			updateText = _('no address to check (see "Update reminder" below)');
		else if (upd.STATE == 'failed')
			updateText = _('last check failed (%s)').format(upd.CHECKED);
		else
			updateText = _('not checked yet');

		var row = function(label, value) {
			return E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td left', 'width': '33%' }, [ label ]),
				E('td', { 'class': 'td left' }, [ value ])
			]);
		};

		var versionBox = E('div', { 'class': 'cbi-section' }, [
			E('h3', {}, [ _('Version') ]),
			E('p', { 'style': 'font-size: 1.6em; margin: .3em 0 .6em 0' }, [
				_('RT-AX55 port'), ' ', E('strong', {}, [ rel.VERSION || _('unknown') ])
			]),
			E('table', { 'class': 'table' }, [
				row(_('Built from commit'), E('code', {}, [ rel.COMMIT || '?' ])),
				row(_('Built on'), rel.BUILD_DATE || '?'),
				row(_('Update'), updateText)
			])
		]);

		var updateNotice = (upd.STATE == 'newer') ? E('div', { 'class': 'alert-message warning' }, [
			E('h4', {}, [ _('Update available: version %s').format(upd.LATEST) ]),
			E('p', {}, [
				_('This router runs version %s of the RT-AX55 port.').format(rel.VERSION || '?'), ' ',
				_('To update, run "git pull" and "./build.sh" in the project folder on your PC, then upgrade as described under "Upgrading later" in INSTALL.md.'), ' ',
				rel.REPO ? E('a', { 'href': rel.REPO + '/blob/HEAD/INSTALL.md#upgrading-later', 'target': '_blank', 'rel': 'noreferrer' }, [ _('Open the instructions') ]) : ''
			])
		]) : null;

		m = new form.Map('system', _('RT-AX55'),
			_('Settings that exist only on this router: the front LEDs, the WPS button and the two firmware slots.'));

		s = m.section(form.NamedSection, 'frontleds', 'frontleds', _('Front LEDs'));
		o = s.option(form.Flag, 'off', _('Switch all front LEDs off'),
			_('Power, WAN, LAN and both Wi-Fi LEDs stay dark, also after a restart. Command: <code>rtax55-leds off</code> / <code>on</code> / <code>toggle</code> / <code>status</code>'));
		o.rmempty = false;

		s = m.section(form.NamedSection, 'wpsbutton', 'wpsbutton', _('WPS button'));
		o = s.option(form.ListValue, 'action', _('A press of the WPS button'),
			_('This image has no WPS, so the standard choice does nothing. Command: <code>uci set system.wpsbutton.action=leds; uci commit system</code>'));
		o.value('wps', _('standard (WPS, not available in this image)'));
		o.value('leds', _('switches the front LEDs off / on'));
		o.value('wifi', _('switches both Wi-Fi radios off / on'));
		o.value('none', _('does nothing'));
		o.default = 'wps';

		s = m.section(form.NamedSection, 'wanled', 'wanled', _('WAN LED'),
			_('Blue while the internet is reachable, red when there is no cable or no answer from any of the test addresses.'));
		o = s.option(form.Value, 'hosts', _('Test addresses'), _('IP addresses to ping, separated by spaces.'));
		o.placeholder = '1.1.1.1 8.8.8.8 9.9.9.9';
		o.rmempty = true;
		o = s.option(form.Value, 'interval', _('Seconds between tests'));
		o.datatype = 'range(2,3600)';
		o.placeholder = '10';
		o.rmempty = true;

		s = m.section(form.NamedSection, 'lanled', 'lanled', _('LAN LED'),
			_('Lit while one of these ports has a cable link.'));
		o = s.option(form.Value, 'ports', _('Ports'), _('Port names, separated by spaces.'));
		o.placeholder = 'lan1 lan2 lan3 lan4';
		o.rmempty = true;

		s = m.section(form.NamedSection, 'updatecheck', 'updatecheck', _('Update reminder'),
			_('The router can ask the project\'s repository once a day whether a newer version of this port exists, and say so on the Overview page. It only reads one small file; nothing is downloaded or installed. Updating stays a manual step: build the new version on your PC, then upgrade. Switched off, the router contacts nobody for this.'));
		o = s.option(form.Flag, 'enabled', _('Check once a day'),
			_('Command: <code>uci set system.updatecheck.enabled=1; uci commit system; reload_config</code>'));
		o.rmempty = false;
		o = s.option(form.Value, 'url', _('Address of the VERSION file'),
			_('Leave empty to use the repository this image was built from. For a copy elsewhere, give the full address of its VERSION file.'));
		o.placeholder = rel.REPO
			? rel.REPO.replace('https://github.com/', 'https://raw.githubusercontent.com/') + '/HEAD/VERSION'
			: _('none: this image was not built from a GitHub copy');
		o.rmempty = true;
		o = s.option(form.Button, '_check', _('Check now'),
			_('Asks once, right away, whether or not the daily check is on. Command: <code>rtax55-update-check</code>'));
		o.inputtitle = _('Check now');
		o.onclick = checkNow;

		return m.render().then(function(node) {
			var first = node.querySelector('.cbi-section');
			if (first) {
				first.parentNode.insertBefore(versionBox, first);
				if (updateNotice)
					versionBox.parentNode.insertBefore(updateNotice, versionBox);
			}
			node.appendChild(E('div', { 'class': 'cbi-section' }, [
				E('h3', {}, [ _('Firmware slots') ]),
				E('div', { 'class': 'cbi-section-descr' }, [
					_('The router holds the ASUS firmware in one slot and OpenWrt in the other, and starts the slot with the higher number. These buttons change only the number of OpenWrt\'s slot.'),
					' ', _('Command:'), ' ',
					E('code', {}, [ 'rtax55-boot-stock' ]), ' / ',
					E('code', {}, [ 'rtax55-boot-stock --openwrt' ]), ' / ',
					E('code', {}, [ 'rtax55-boot-stock --show' ])
				]),
				E('p', {}, [ E('strong', {}, [ slotText(data[0]) ]) ]),
				E('div', {}, [
					E('button', { 'class': 'btn cbi-button-negative', 'click': confirmStock }, [ _('Start stock firmware next') ]), ' ',
					E('button', { 'class': 'btn', 'click': function() { return bootSwitch(false); } }, [ _('Start OpenWrt next') ])
				])
			]));
			return node;
		});
	}
});
