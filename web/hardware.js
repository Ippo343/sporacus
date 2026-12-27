'use strict';
// The wiring: sensor, pins and relay signal.
(() => {
    const { h, fill, text, icon } = UI;
    const app = App;

    const RELAY_HINT = 'Most cheap relay boards use a low signal. To check, keep the fans and mister unplugged: if the relays click on when they should be off, choose the other one.';

    app.pages.hardware = () => {
        const notice = h('div'), body = h('div', { class: 'stack' }, UI.muted('Loading...'));
        // `chosen` outlives a reconnect: a phone is locked while its owner looks at the board.
        let data = null, mode = '', loading = false, chosen = null;

        async function load() {
            if (loading) return;
            loading = true;
            try {
                const next = await app.send('wiring');
                if (chosen && Lib.wiringMoved(data, next)) {
                    if (Lib.wiringChanged(next, chosen)) UI.notice('The wiring of the box has changed. Check your choice again.', true);
                    chosen = null;
                }
                data = next;
                mode = '';
                draw();
            } catch (e) {
                fill(body, UI.muted(e.message), UI.button('Try again', load));
            }
            loading = false;
        }

        // Rebuilt only when it has to be, so that what was chosen stays put.
        function draw() {
            if (!data) return;
            const state = app.state;
            // Data from before a reconnect may have no wiring to show yet.
            const next = data.state === 'set' && Lib.wiringLocked(state) ? 'locked' : 'open';
            if (next === mode) return;
            mode = next;
            fill(notice, data.state === 'damaged' ? h('div', { class: 'alert', role: 'alert' }, h('div', { class: 'row-top' }, icon('warn', 26),
                h('div', null, h('h2', null, 'The saved wiring could not be read'), h('div', null, 'Choose it again below. Nothing is switched until you do.'))))
                : data.state === 'unset' ? UI.card(null, UI.heading('Set up the wiring'),
                    UI.muted('Choose what you connected and where. Nothing is switched until you save.')) : null);
            fill(body, mode === 'locked' ? shown() : form());
        }

        function shown() {
            const kv = (key, value) => h('div', { class: 'kv' }, h('div', { class: 'muted' }, key), h('div', { class: 'strong end' }, value));
            return [UI.card(null, UI.heading('Wiring'), UI.muted('A grow is on, so this cannot change. Finish or abandon the grow first.'),
                h('div', null, kv('Sensor type', Lib.sensorName(data.sensor)), kv('Sensor pin', 'GPIO ' + data.sensor_pin),
                    kv('Fans pin', 'GPIO ' + data.fans_pin), kv('Mister pin', 'GPIO ' + data.mister_pin),
                    kv('Relays switch on with', Lib.capital(data.relay_on) + ' signal')))];
        }

        function form() {
            chosen = chosen || Lib.wiringForm(data);
            let tried = false;
            const errors = {};
            const error = UI.errorLine();
            const flag = () => {
                const problems = Lib.wiringProblems(chosen, tried);
                for (const [name, line] of Object.entries(errors)) text(line, problems[name] || '');
                return problems;
            };
            function select(label, name, options) {
                const field = UI.field(label, {
                    onchange: e => { chosen[name] = name === 'sensor' || !e.target.value ? e.target.value : Number(e.target.value); flag(); }
                }, 'select');
                fill(field.input, options.map(([value, words]) => h('option', { value }, words)));
                field.input.value = String(chosen[name]);
                errors[name] = UI.errorLine();
                field.node.append(errors[name]);
                return field.node;
            }
            const pin = (label, name) => select(label, name,
                (chosen[name] === '' ? [['', 'Choose a pin']] : []).concat(data.allowed_pins.map(p => [p, 'GPIO ' + p])));

            const signal = h('div', { class: 'grid2', role: 'group', 'aria-labelledby': 'signal-label' });
            const signals = ['high', 'low'].map(level => UI.button(Lib.capital(level) + ' signal', () => { chosen.relay_on = level; press(); flag(); }));
            const press = () => signals.forEach((b, i) => {
                const on = chosen.relay_on === ['high', 'low'][i];
                b.classList.toggle('blue', on);
                b.setAttribute('aria-pressed', String(on));
            });
            press();
            fill(signal, signals);
            errors.relay_on = UI.errorLine();

            function save() {
                tried = true;
                if (Object.keys(flag()).length) { error.textContent = 'Check what is marked above.'; return; }
                error.textContent = '';
                const fields = Object.assign({ confirm: true }, chosen), seen = data;
                UI.confirm('Save and restart?', Lib.wiringChanged(data, chosen)
                    ? 'Unplug the fans and the mister first. Sporacus then restarts with this wiring. Plug them in again once both relays stay off.'
                    : 'Sporacus restarts. The wiring stays the same.', 'Save and restart', async () => {
                    // Another phone may have been at work while this sheet was open.
                    const open = UI.hold(), now = await app.send('wiring');
                    if (!open()) return;  // cancelled, or the page left, while reading
                    if (Lib.wiringMoved(seen, now) || Lib.wiringLocked(app.state)) {
                        await load();
                        if (open()) UI.notice('The wiring or the grow has changed meanwhile. Nothing was saved.', true);
                        return;
                    }
                    await app.send('wiring_set', fields);
                    UI.notice('Saved. Restarting; the app reconnects by itself.');
                });
            }

            const out = [
                UI.card(null, UI.heading('Sensor'), select('Sensor type', 'sensor', data.sensors.map(s => [s, Lib.sensorName(s)])),
                    pin('Sensor pin', 'sensor_pin')),
                UI.card(null, UI.heading('Relays'), pin('Fans pin', 'fans_pin'), pin('Mister pin', 'mister_pin'),
                    h('div', { class: 'field' }, h('div', { class: 'muted', id: 'signal-label' }, 'Relays switch on with'), signal, errors.relay_on),
                    UI.muted(RELAY_HINT)),
                error, UI.button('Save', save, { class: 'green' })
            ];
            flag();
            return out;
        }

        return {
            nav: 'settings', back: 'settings',
            el: [notice, body],
            title: () => 'Hardware',
            sub: () => 'What is connected to which pin',
            update() { draw(); },
            reload: load,
            data(what) { if (what === 'net' && !data && app.connected) load(); }
        };
    };
})();
