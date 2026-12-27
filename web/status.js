'use strict';
// The front page and "How Sporacus decides".
(() => {
    const { h, s, text, show, fill, icon } = UI;

    const dayName = grow => 'Day ' + grow.day + (grow.day_exact ? '' : ' or later');
    function growLine() {
        const grow = app.state.grow;
        if (grow.finishing) return 'Finishing the grow';
        if (!grow.on) return 'No grow in progress';
        const picked = app.diary && app.diary.flushes.some(f => f[0] === grow.flush);
        return dayName(grow) + (grow.grams === 0 ? ', waiting for the first flush'
            : app.diary ? ', ' + (picked ? '' : 'waiting for the ') + Lib.flushName(grow.flush) : '');
    }
    const app = App;
    app.dayName = dayName;

    const DURATIONS = {
        fans: { on: [60, 300, 900], off: [900, 3600, 14400] },
        mister: { on: [10, 20, 60], off: [900, 3600, 14400] }
    };
    function override(output) {
        let mode = 'on', seconds = 0;
        const fans = output === 'fans';
        UI.sheet(fans ? 'Override the fans' : 'Override the mister', done => {
            const body = h('div', { class: 'stack' });
            const error = UI.errorLine();
            const max = app.defs.override_max ? app.defs.override_max.value : 14400;
            const draw = () => {
                let list = DURATIONS[output][mode].filter(v => v <= max);
                if (!list.length) list = [max];
                if (!list.includes(seconds)) seconds = list[0];
                const pick = (label, on, tap) => UI.button(label, () => { tap(); draw(); body.querySelector('[aria-pressed="true"][data-k="' + label + '"]').focus(); },
                    { class: on ? 'blue' : '', 'aria-pressed': String(on), 'data-k': label });
                const run = app.defs.max_run;
                fill(body,
                    h('div', { class: 'grid2' }, ['on', 'off'].map(m => pick(Lib.capital(m), mode === m, () => { mode = m; seconds = 0; }))),
                    h('div', { class: 'grid3' }, list.map(v => pick(output === 'mister' && v < 120 ? v + ' sec' : Lib.duration(v), seconds === v, () => { seconds = v; }))),
                    UI.muted(mode === 'off' ? (fans ? 'No fresh air during this time.' : 'No misting during this time.')
                        : fans ? 'Humidity will drop while they run.' : 'Safety limit: ' + (run ? Lib.duration(run.value) : 'a short run') + ' at a time.'),
                    error,
                    h('div', { class: 'split' }, UI.button('Cancel', done), UI.action('Start', async () => {
                        try {
                            await app.send('override', { output, mode, seconds });
                            done();
                        } catch (e) { error.textContent = e.message; }
                    }, { class: 'green' })));
            };
            draw();
            return body;
        });
    }

    function reading(name, color) {
        const value = h('span'), unit = h('span', { class: 'unit' }), sub = h('div', { class: 'small' });
        const big = h('div', { class: 'big' }, value, unit);
        const el = UI.card({ class: 'reading' }, h('div', { class: 'label' }, h('span', { class: 'dot ' + color }), name), big, sub);
        return {
            el,
            set(v, u, note, tone) {
                text(value, v); text(unit, u); text(sub, note);
                big.classList.toggle('words', v.length > 3);
                for (const t of ['bad', 'warn', 'ok']) el.classList.toggle(t, t === tone);
            }
        };
    }
    function machine(output, iconName) {
        const name = output === 'fans' ? 'Fans' : 'Mister';
        const title = h('div', { class: 'strong' }), why = h('div', { class: 'small' });
        let overridden = false;
        const button = UI.action('Override', async () => {
            if (overridden) await app.cmd('override', { output, mode: 'auto' });
            else override(output);
        }, { class: 'tight' });
        const el = UI.card({ class: 'machine ' + output }, icon(iconName, 30), h('div', { class: 'grow1' }, title, why), button);
        return {
            el,
            set(state) {
                const o = state[output];
                el.classList.toggle('on', o.on);
                const paused = output === 'mister' && state.status.tank_empty && !o.on;
                overridden = !!o.override;
                text(title, name + ': ' + (paused ? 'paused' : o.on ? 'on' : 'off'));
                text(why, state.status[output]);
                button.disabled = state.wiring !== 'set';
                text(button, overridden ? 'Back to auto' : 'Override');
                button.setAttribute('aria-label', (overridden ? 'Back to automatic: ' : 'Override the ') + name.toLowerCase());
            }
        };
    }

    // Humidity (left axis) and temperature (right) of the last hour: what the box kept, then what it
    // says while we watch.
    function miniChart() {
        const svg = s('svg', { role: 'img', 'aria-label': 'Humidity and temperature over the last hour', viewBox: '0 0 326 124', class: 'chart dual' });
        const key = h('span');
        const el = UI.card(null, UI.heading('Last hour', UI.link('#history', 'History', { class: 'more' })),
            h('div', { class: 'key' }, h('span', { class: 'swatch blue' }), 'Humidity % (left)', h('span', { class: 'swatch orange' }), 'Temperature °C (right)'),
            svg, h('div', { class: 'key' }, h('span', { class: 'dash' }), key));
        let points = null, loading = false, last = 0, drawn = '';
        const known = () => app.state.time !== 0;
        const now = () => app.state.time || app.state.uptime_s;
        async function load() {
            if (loading) return;
            loading = true;
            try {
                const reply = await app.history({ span: 3600, points: 120 }, 4);
                const clock = known();
                points = Lib.placePoints(reply.points, reply.bucket, clock).map(p => ({ x: p.x, h: p.h, t: p.t, gap: p.gap, clock }));
                last = 0;
            } catch (e) { points = points || []; }
            loading = false;
            draw();
        }
        function draw() {
            const state = app.state;
            const target = app.defs.target && app.defs.target.value;
            const end = now(), start = end - 3600;
            const list = (points || []).filter(p => p.x >= start && p.clock === known());
            const axis = Lib.humidityAxis(list.map(p => p.h).filter(v => v !== null));
            const temp = Lib.temperatureAxis(list.map(p => p.t).filter(v => v !== null));
            const right = 300;
            UI.fill(svg, ...Charts.frame({ axis, ticks: [axis.low, 80, 90], height: 104, trusted: state.sensor, target, right }));
            const x = Lib.scale(start, end, 30, right);
            const line = (field, cls, a) => {
                const y = Lib.scale(a.low, a.high, 112, 8);
                return s('path', { class: 'line ' + cls, d: Lib.path(list.map(p => [x(p.x), p[field] === null ? null : y(p[field]), p.gap])) });
            };
            const tempY = Lib.scale(temp.low, temp.high, 112, 8);
            for (const v of [temp.low, (temp.low + temp.high) / 2, temp.high])
                svg.append(s('path', { class: 'tick', d: 'M' + right + ' ' + tempY(v) + 'h3' }),
                    s('text', { class: 'right', x: right + 6, y: tempY(v) + 4 }, String(v)));
            svg.append(line('t', 'tmp', temp), line('h', 'hum', axis));
            if (!list.length && points) svg.append(s('text', { x: 165, y: 76, 'text-anchor': 'middle' }, 'No readings yet'));
            text(key, target === undefined ? 'Your target' : 'Your target, ' + Lib.number(target) + '%');
        }
        return {
            el, load, draw,
            update(state) {
                if (points && now() - last >= 15) {
                    last = now();
                    const prev = points[points.length - 1];
                    points.push({ x: now(), h: state.sensor.humidity, t: state.sensor.temperature_c, gap: !prev || now() - prev.x > 90, clock: known() });
                    points = points.filter(p => p.x >= now() - 3600);
                    drawn = '';
                }
                // Not rebuilt every second: it moves a pixel in twelve.
                const next = [app.defs.target && app.defs.target.value, state.sensor.trusted_min, state.sensor.trusted_max, known()].join();
                if (next !== drawn) { drawn = next; draw(); }
            }
        };
    }

    app.pages.status = () => {
        const banners = h('div', { class: 'stack' });
        const hum = reading('Humidity', 'blue'), temp = reading('Temperature', 'orange');
        const startCard = UI.card(null, UI.heading('Start a grow'), UI.muted('Fans and mister stay off until you do.'),
            UI.link('#grow', 'Start a grow', { class: 'btn green' }));
        const wireTitle = h('h2'), wireWhy = UI.muted('');
        const wireCard = UI.card(null, wireTitle, wireWhy, UI.link('#hardware', 'Open Hardware', { class: 'btn green' }));
        const say = h('h2', { class: 'say' }), why = h('div', { class: 'why' }), next = h('div', { class: 'muted' });
        const explain = UI.card({ class: 'explain' }, h('div', null, say, why, next),
            UI.link('#rules', ['How Sporacus decides', icon('go', 18)], { class: 'rulelink' }));
        const mini = miniChart();
        const fans = machine('fans', 'fan'), mister = machine('mister', 'mist');
        let shown = '';

        function banner(b) {
            return h('section', { class: b.clearing ? 'alert clearing' : 'alert', role: b.clearing ? 'status' : 'alert' },
                h('div', { class: 'row-top' }, icon(b.clearing ? 'check' : 'warn', 26),
                    h('div', null, h('h2', null, b.title + (b.fake ? ' (test)' : '')), b.text ? h('div', null, b.text) : null)),
                b.fault === 'tank' && !b.fake ? UI.action('I refilled it', () => app.cmd('refilled'), { class: 'green' }) : null);
        }
        const page = {
            nav: 'status',
            el: [banners, wireCard, h('div', { class: 'grid2 gap12' }, hum.el, temp.el), startCard, explain, mini.el, fans.el, mister.el],
            title: () => app.state.grow.on && app.state.grow.name || 'Sporacus',
            sub: growLine,
            reload: () => mini.load(),
            data(what) { if (what === 'settings') page.update(app.state); },
            update(state) {
                const sensor = state.sensor, grow = state.grow;
                const wired = state.wiring === 'set';
                const signature = JSON.stringify(state.banners);
                if (signature !== shown) { shown = signature; fill(banners, state.banners.map(banner)); }
                const target = app.defs.target ? app.defs.target.value : null;
                if (sensor.state !== 'ok') {
                    const note = !wired ? 'Wiring not set' : sensor.state === 'failed' ? 'Sensor not answering' : 'Waiting for the sensor';
                    hum.set('–', '', note);
                    temp.set('–', '', note);
                } else {
                    // Against the limits themselves: the alert only comes after minutes.
                    const tone = Lib.humidityTone(sensor, app.defs, grow.on);
                    if (sensor.range === 'above') hum.set('Over ' + Lib.number(sensor.trusted_max), '%', 'Out of sensor range, which is fine', tone);
                    else if (sensor.range === 'below') hum.set('Under ' + Lib.number(sensor.trusted_min), '%', 'Out of sensor range: very dry', tone);
                    else {
                        const words = { fine: 'At or above your', 'top-up': 'Just under your', dry: 'Below your', emergency: 'Far below your' }[state.status.band];
                        const limit = app.defs.dry_limit && app.defs.dry_limit.value;
                        hum.set(String(Math.round(sensor.humidity)), '%', grow.on && sensor.humidity < limit ? 'Too dry: under ' + Lib.number(limit) + '%'
                            : words && target !== null ? words + ' ' + Lib.number(target) + '% target' : '', tone);
                    }
                    temp.set(String(Math.round(sensor.temperature_c)), ' °C', Lib.temperatureWords(sensor, app.defs, grow.on),
                        Lib.temperatureTone(sensor, app.defs, grow.on));
                }
                show(wireCard, !wired);
                text(wireTitle, state.wiring === 'damaged' ? 'Set the wiring again' : 'Set up the wiring');
                text(wireWhy, state.wiring === 'damaged' ? 'Choose the pins and the relay signal again on the Hardware page.'
                    : 'Tell Sporacus which pins the sensor, fans and mister use. Nothing is switched until you do.');
                show(startCard, wired && !grow.on);
                text(say, state.status.say);
                text(why, state.status.why);
                text(next, state.status.next);
                fans.set(state);
                mister.set(state);
                mini.update(state);
            }
        };
        mini.load();
        return page;
    };

    app.pages.rules = () => {
        const body = h('div', { class: 'stack' }, UI.muted('Loading...'));
        let key = '', loading = false;
        async function load() {
            if (loading) return;
            loading = true;
            try {
                const sections = [];
                let count = 1;
                for (let i = 0; i < count; ++i) {
                    const reply = await app.send('rules', { section: i });
                    count = reply.sections;
                    sections.push(reply);
                }
                fill(body, sections.map(section));
            } catch (e) {
                fill(body, UI.muted(e.message), UI.button('Try again', () => load()));
            }
            loading = false;
        }
        function section(reply) {
            const out = [];
            let group = null;
            for (const item of reply.items) {
                if (item.kind === 'text') { out.push(h('p', null, item.text)); group = null; continue; }
                if (!group || group.kind !== item.kind) {
                    group = { kind: item.kind, node: h(item.kind === 'bullet' ? 'ul' : 'div', { class: item.kind === 'bullet' ? 'bullets' : 'bands' }) };
                    out.push(group.node);
                }
                group.node.append(item.kind === 'bullet' ? h('li', null, item.text)
                    : h('div', { class: 'band' + (item.now ? ' now' : '') }, h('strong', null, item.text),
                        h('span', null, item.name + (item.now ? ', now' : '')), h('span', null, item.does)));
            }
            return UI.card(null, UI.heading(reply.title), out);
        }
        return {
            nav: 'status', back: 'status', el: [body],
            title: () => 'How Sporacus decides',
            sub: () => 'Uses your current settings',
            reload: load,
            update(state) {
                const now = [state.status.band, state.settings_rev].join();
                if (now !== key && !loading) { key = now; load(); }
            }
        };
    };
})();
