'use strict';
// Settings (with Telegram) and "WiFi and device".
(() => {
    const { h, fill, text, icon } = UI;
    const app = App;
    const RESET_TEXT = 'Factory reset puts the settings back to their defaults. Your grow, diary, past reports, WiFi networks and Telegram stay.';
    const kv = (key, value) => h('div', { class: 'kv' }, h('div', { class: 'muted' }, key), h('div', { class: 'strong end' }, value));
    const nav = (href, name, iconName) => UI.link(href, [icon(iconName), h('span', { class: 'grow1' }, name), icon('go', 18)], { class: 'btn navrow' });

    const TELEGRAM = {
        'token-rejected': 'Telegram rejected this token.', 'waiting-wifi': 'Waiting for WiFi.', 'waiting-clock': 'Waiting for the clock to be set.',
        'certificate-date': 'Cannot check Telegram’s certificate. Is the clock right?', 'rate-limited': 'Telegram asks to wait a moment.',
        unreachable: 'Telegram cannot be reached right now.', 'chat-refused': 'The bot was removed from the chat, or may not write there.',
        'no-chat': 'No chat is connected yet.', connected: 'Connected to your chat'
    };

    function telegramCard() {
        const el = UI.card(null);
        let key = '', codeText = null;
        const send = (cmd, fields, done) => app.cmd(cmd, fields, done);
        return {
            el,
            update(tg) {
                el.hidden = !tg;
                if (!tg) return;
                const next = [tg.token, tg.chat, !!tg.code, tg.code, tg.commands, tg.bot, tg.state].join();
                if (tg.code && codeText) text(codeText, 'Waiting, ' + Lib.duration(tg.code_s) + ' left.');
                if (next === key) return;
                key = next;
                const out = [UI.heading('Telegram alerts')];
                if (tg.token && TELEGRAM[tg.state]) out.push(UI.muted(TELEGRAM[tg.state] + (tg.bot ? ' Bot: @' + tg.bot : '')));
                if (!tg.token) out.push(UI.muted('Get alerts in a chat. Create a bot with @BotFather and paste its token here. It is never shown again.'));
                if (!tg.token || tg.state === 'token-rejected') {
                    const token = UI.field('Bot token', { type: 'password', spellcheck: 'false', autocapitalize: 'off', maxlength: 100 });
                    out.push(h('form', {
                        class: 'stack', onsubmit: async e => {
                            e.preventDefault();
                            const value = token.input.value.trim();
                            token.input.value = '';
                            if (value) await send('telegram_token', { token: value }, 'Token saved.');
                        }
                    }, token.node, h('button', { type: 'submit', class: 'btn green' }, 'Save token')));
                } else if (!tg.chat) {
                    if (tg.code) {
                        codeText = UI.muted('');
                        out.push(UI.muted('Add the bot to your chat, then send this message there:'), h('div', { class: 'code' }, '/connect ' + tg.code), codeText);
                        text(codeText, 'Waiting, ' + Lib.duration(tg.code_s) + ' left.');
                    }
                    out.push(UI.action(tg.code ? 'New code' : 'Get a code', () => send('telegram_code'), { class: tg.code ? '' : 'green' }));
                } else {
                    out.push(h('div', { class: 'row last' }, h('div', { class: 'grow1' }, h('div', null, 'Commands from the chat'), h('div', { class: 'small' }, '/status, /settings, /set and /live. Off also ends a live status.')),
                        UI.toggle('Commands from the chat', tg.commands, on => send('telegram_commands', { on }))),
                    UI.action('Send a test message', () => send('telegram_test', {}, 'Test message on its way.')));
                }
                if (tg.token) out.push(UI.button('Turn Telegram off', () => UI.confirm('Turn Telegram off?', 'The bot token and chat are forgotten. No more messages are sent.', 'Turn off',
                    () => app.send('telegram_off', { confirm: true })), { class: 'quiet' }));
                fill(el, out);
            }
        };
    }

    function testAlert() {
        const select = UI.field('Fault', {}, 'select');
        fill(select.input, Object.entries(Lib.FAULTS).map(([value, label]) => h('option', { value }, label)));
        UI.sheet('Test an alert', done => {
            const error = UI.errorLine();
            const run = (fields, close) => async () => {
                error.textContent = '';
                try { await app.send('alert_test', fields()); if (close) done(); } catch (e) { error.textContent = e.message; }
            };
            return h('div', { class: 'stack' }, UI.muted('Raises a pretend fault for 1 minute: banner, status LED and Telegram.'), select.node, error,
                UI.action('Start the test', run(() => ({ fault: select.input.value, seconds: 60 }), true), { class: 'green' }),
                UI.action('Stop a running test', run(() => ({ off: true }), true)), UI.button('Close', done));
        });
    }

    // One row of the settings table.
    function settingRow(def, shown) {
        // Spoken and in the dialog, where nothing around says which it is.
        const label = Lib.settingName(def);
        const sub = h('div', { class: 'small' }), error = UI.errorLine();
        let current = def, pending = null, timer;
        const value = () => pending === null ? current.value : pending;
        let control, valueButton, sw;
        const draw = () => {
            const v = value();
            text(sub, v === current.default ? '' : 'Default ' + Lib.setting(current, current.default));
            if (sw) sw.setAttribute('aria-checked', String(!!v));
            else text(valueButton, Lib.setting(current, v));
        };
        async function save() {
            clearTimeout(timer);
            const sending = pending;
            if (sending === null) return;
            try {
                await app.send('set', { name: current.name, value: sending });
                current = Object.assign({}, current, { value: sending });
                error.textContent = '';
            } catch (e) { error.textContent = e.message; }
            if (pending === sending) pending = null;
            draw();
        }
        const change = (v, now) => {
            pending = v;
            error.textContent = '';
            draw();
            clearTimeout(timer);
            if (now) save(); else timer = setTimeout(save, 500);
        };
        const step = (dir, symbol, word) => h('button', { type: 'button', class: 'btn square', 'aria-label': word + ': ' + label, onclick: () => change(Lib.stepped(current, value(), dir)) }, symbol);
        function exact() {
            const field = UI.field(label + (current.unit === 's' ? ' (seconds)' : current.unit === '%RH' || current.unit === '%' ? ' (%)' : current.unit === 'C' ? ' (°C)' : ''),
                { type: 'number', inputmode: 'decimal', step: current.step, min: current.min, max: current.max, value: value() });
            const info = UI.muted('From ' + Lib.setting(current, current.min) + ' to ' + Lib.setting(current, current.max) + '. Default ' + Lib.setting(current, current.default) + '.');
            UI.form('Change value', [field.node, info], 'Save', async () => {
                const v = Number(field.input.value);
                if (field.input.value === '' || !Number.isFinite(v)) throw new Error('Enter a number.');
                clearTimeout(timer);
                pending = null;
                await app.send('set', { name: current.name, value: v });
                current = Object.assign({}, current, { value: v });
                draw();
            });
        }
        if (def.unit === '0/1') control = sw = UI.toggle(label, def.value, on => change(on ? 1 : 0, true));
        else {
            valueButton = h('button', { type: 'button', class: 'value', title: 'Type a value', onclick: exact });
            control = h('div', { class: 'stepper' }, step(-1, '−', 'Decrease'), valueButton, step(1, '+', 'Increase'));
        }
        draw();
        return {
            name: def.name,
            el: h('div', { class: 'row setting' }, h('div', { class: 'grow1' }, h('div', null, shown), sub, error), control),
            set(next) { current = next; if (pending === null) draw(); }
        };
    }

    app.pages.settings = () => {
        const box = h('div', { class: 'stack' }, UI.muted('Loading...'));
        const telegram = telegramCard();
        let rows = [], signature = '';
        function build() {
            const list = app.settings;
            if (!list) return;
            const next = list.map(d => d.name).join();
            if (next === signature) { list.forEach((d, i) => rows[i].set(d)); return; }
            signature = next;
            const byName = {};
            const groups = [...new Set(list.map(d => d.group))];
            fill(box, groups.map((group, i) => {
                const inside = h('div', { class: 'stack' }, Lib.settingBlocks(list.filter(d => d.group === group)).map(block =>
                    h('div', { class: block.boxed ? 'pair' : null }, block.title ? h('h3', null, block.title) : null,
                        block.rows.map(r => (byName[r.def.name] = settingRow(r.def, r.label)).el))));
                const name = Lib.groupName(group);
                // The first three are the everyday ones; the rest start folded.
                return i < 3 ? UI.card(null, UI.heading(name), inside)
                    : h('details', { class: 'card' }, h('summary', null, name), inside);
            }));
            rows = list.map(d => byName[d.name]);
        }
        if (app.connected) app.loadSettings();
        return {
            nav: 'settings',
            el: [box, telegram.el, UI.button('Test an alert', testAlert),
                nav('#connection', 'WiFi and device', 'wifi'), nav('#hardware', 'Hardware', 'chip'), nav('#rules', 'How Sporacus decides', 'mist')],
            title: () => 'Settings',
            sub: () => 'Changes are saved right away',
            data(what, error) {
                if (what !== 'settings') return;
                if (error) { signature = ''; fill(box, UI.muted(error.message), UI.button('Try again', () => app.loadSettings())); }
                else build();
            },
            update(state) { telegram.update(state.telegram); },
            reload() { app.loadSettings(); }
        };
    };

    app.pages.connection = () => {
        let wifi = null, joining = false, drawn = '', scans = 0, timer;
        const address = h('div', { class: 'success', role: 'status' }), network = h('div'), saved = h('div');
        const join = h('div', { class: 'stack' }), found = h('div', { class: 'stack' });
        const ssid = UI.field('Network name', { maxlength: 32, spellcheck: 'false', autocapitalize: 'off' });
        const password = UI.field('Password', { type: 'password', maxlength: 63, spellcheck: 'false', autocapitalize: 'off' });
        const joinError = UI.errorLine();
        ssid.input.addEventListener('input', () => { password.node.hidden = false; });
        const open = UI.button('Join another network', () => { joining = !joining; draw(); if (joining) scan(); });
        fill(join, found, h('form', {
            class: 'stack', onsubmit: async e => {
                e.preventDefault();
                const name = ssid.input.value;
                if (!name) { joinError.textContent = 'Which network?'; return; }
                // Saving a protected network without its password would save it as open.
                // What the scan saw now counts before what was saved.
                const known = wifi && (wifi.found || []).concat(wifi.saved).find(n => n.ssid === name);
                if (known && !known.open && !password.input.value) { joinError.textContent = 'Enter the password.'; return; }
                joinError.textContent = '';
                const fields = { ssid: name };
                if (password.input.value) fields.password = password.input.value;
                password.input.value = '';
                try {
                    await app.send('wifi_add', fields);
                    delete fields.password;
                    UI.notice('Saved. Trying to join ' + name + '...');
                    joining = false;
                    load();
                } catch (failure) { joinError.textContent = failure.message; }
            }
        }, ssid.node, password.node, joinError, h('button', { type: 'submit', class: 'btn green' }, 'Save and connect')));

        async function load() {
            try { wifi = await app.send('wifi'); } catch (e) { UI.notice(e.message, true); return; }
            draw();
            clearTimeout(timer);
            // Only while a scan we asked for is running.
            if (scans > 0 && (wifi.scanning || wifi.found === null)) { --scans; timer = setTimeout(load, 2000); }
        }
        async function scan() {
            fill(found, UI.muted('Looking for networks...'));
            if (await app.cmd('wifi_scan')) { scans = 12; timer = setTimeout(load, 2000); }
        }
        function draw() {
            const net = app.state.net;
            // Rebuilt only when something changed, so that focus stays put.
            const next = JSON.stringify([net.state, net.network, net.rssi && Lib.signal(net.rssi), net.ip, net.ap, net.host, wifi, joining]);
            if (next === drawn) return;
            drawn = next;
            const connected = net.state === 'connected';
            fill(network, kv(net.state === 'connecting' ? 'Connecting to' : 'Connected to', net.state === 'offline' ? 'Nothing' : net.network),
                connected ? kv('Signal', Lib.signal(net.rssi)) : null,
                connected ? kv('Address', h('span', { class: 'wrap' }, net.ip)) : null,
                net.ap ? kv('Own access point', 'On') : null);
            address.hidden = !(connected && net.ap);
            fill(address, h('strong', null, 'Joined ' + net.network + '.'),
                h('div', null, 'Now connect your phone to that network and open:'),
                h('div', { class: 'code' }, 'http://' + net.host), h('div', { class: 'code' }, 'http://' + net.ip));
            const list = wifi ? wifi.saved : [];
            fill(saved, h('h3', null, 'Saved networks' + (wifi ? ' (' + list.length + ')' : '')), list.map(n => h('div', { class: 'row' },
                h('div', { class: 'grow1' }, h('div', { class: 'wrap' }, n.ssid), h('div', { class: 'small' }, n.failed ? 'Failed: ' + n.failed.replace('-', ' ') : n.open ? 'Open network' : '')),
                UI.button('Remove', () => UI.confirm('Remove this network?', 'Sporacus forgets “' + n.ssid + '”. If it is the one in use, it stays connected until that connection drops.', 'Remove', async () => {
                    await app.send('wifi_remove', { ssid: n.ssid, confirm: true });
                    load();
                }), { class: 'tight', 'aria-label': 'Remove ' + n.ssid }))), wifi && !list.length ? UI.muted('None yet.') : null);
            join.hidden = !joining;
            text(open, joining ? 'Close' : 'Join another network');
            open.setAttribute('aria-expanded', String(joining));
            if (joining && wifi && wifi.found) {
                fill(found, wifi.found.length ? wifi.found.slice().sort((a, b) => b.rssi - a.rssi).map(n => UI.button([
                    h('span', { class: 'grow1 wrap' }, n.ssid), h('span', { class: 'small' }, (n.open ? 'open, ' : '') + Lib.signal(n.rssi).toLowerCase())
                ], () => {
                    ssid.input.value = n.ssid;
                    password.node.hidden = n.open;
                    password.input.value = '';
                    (n.open ? ssid : password).input.focus();
                }, { class: 'navrow' })) : UI.muted('No networks found.'), UI.button('Scan again', scan, { class: 'quiet' }));
            }
        }

        const device = h('div');
        let deviceKey = '';
        function drawDevice(state) {
            const net = state.net;
            const phone = Intl.DateTimeFormat().resolvedOptions().timeZone || '';
            const key = [net.name, net.zone, net.host, state.sensor.trusted_min, state.version, Math.floor(state.time / 60), Math.floor(state.uptime_s / 60)].join();
            if (key === deviceKey) return;
            deviceKey = key;
            const change = UI.button('Change', () => {
                const field = UI.field('Device name', { maxlength: 32, value: app.state.net.name });
                UI.form('Change name', [field.node, UI.muted('It also sets the address, like sporacus.local. If you opened the app by that address, open the new one afterwards.')], 'Save', () => app.send('name', { name: field.input.value }));
            }, { class: 'tight', 'aria-label': 'Change the name' });
            fill(device,
                h('div', { class: 'kv' }, h('div', { class: 'muted' }, 'Name'), h('div', { class: 'strong end wrap' }, net.name), change),
                kv('Address', h('span', { class: 'wrap' }, net.host)),
                kv('Clock', state.time ? Lib.dateTime(state.time, net.zone) : 'Not set'),
                kv('Time zone', net.zone || 'Not set'),
                phone && phone !== net.zone ? UI.action('Use this phone’s time zone (' + phone + ')', () => app.cmd('timezone', { zone: phone }, 'Time zone saved.'), { class: 'wrap' }) : null,
                kv('Sensor range', state.sensor.trusted_min + ' to ' + state.sensor.trusted_max + '%'),
                kv('Running for', Lib.duration(state.uptime_s - state.uptime_s % 60)),
                kv('Firmware', state.version));
        }

        const page = {
            nav: 'settings', back: 'settings',
            el: [address, UI.card(null, UI.heading('WiFi'), network, saved, open, join),
                UI.card(null, UI.heading('Device'), device),
                h('div', { class: 'grid2' },
                    UI.button('Restart', () => UI.confirm('Restart Sporacus?', 'Fans and mister stop for a moment. The grow carries on.', 'Restart', async () => {
                        await app.send('restart', { confirm: true });
                        UI.notice('Restarting. The app reconnects by itself.');
                    })),
                    UI.button('Factory reset', () => UI.confirm('Factory reset?', RESET_TEXT, 'Reset the settings', async () => {
                        await app.send('factory_reset', { confirm: 'RESET' });
                        UI.notice('Settings are back to their defaults.');
                    }, { word: 'RESET' }), { class: 'red' })),
                UI.muted(RESET_TEXT)],
            title: () => 'WiFi and device',
            sub: () => app.state.net.host,
            data(what) { if (what === 'net') load(); },
            update(state) { draw(); drawDevice(state); },
            leave() { clearTimeout(timer); },
            reload() { load(); }
        };
        // Nothing saved yet: straight to joining.
        if (!app.state.net.saved) { joining = true; scan(); }
        return page;
    };
})();
