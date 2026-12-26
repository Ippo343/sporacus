'use strict';
// Charts, events and downloads.
(() => {
    const { h, s, fill, text } = UI;
    const app = App;
    let range = 1, filter = 0;

    function downloads() {
        const list = [['fine', 'Readings, last day (every 5 sec)'], ['medium', 'Readings, two weeks (every minute)'],
            ['coarse', 'Readings, about six months (every 10 min)'], ['events', 'Events']];
        UI.sheet('Download CSV', done => h('div', { class: 'stack' },
            list.map(([what, label]) => UI.link('/csv/' + what, [UI.icon('down'), label], { class: 'btn', download: '' })),
            app.state.net.ap ? UI.muted('If nothing downloads, open http://' + app.state.net.ip + ' in your browser.') : null,
            UI.button('Close', done)));
    }

    const FILTERS = ['all', 'faults', 'yours'];

    app.pages.history = () => {
        const buttons = ['Hour', 'Day', 'Week', 'Grow'].map((label, i) => UI.button(label, () => { range = i; load(); }, { class: 'tight' }));
        const when = h('div', { class: 'muted', 'aria-live': 'polite' }), humNow = h('strong'), tmpNow = h('strong');
        const chart = (label, height) => s('svg', { class: 'chart scrub', role: 'img', 'aria-label': label + ', use arrow keys to read values', tabindex: '0', viewBox: '0 0 326 ' + height });
        const humSvg = chart('Humidity chart', 124), tmpSvg = chart('Temperature chart', 92);
        const ranSvg = s('svg', { class: 'chart', role: 'img', 'aria-label': 'When the fans and mister ran', viewBox: '0 0 326 64' });
        const key = h('span'), note = h('div', { class: 'small' }, 'Slide a finger over the charts to read values.');
        const climate = UI.card(null, UI.heading('Climate', when),
            h('div', { class: 'key' }, h('span', { class: 'swatch blue' }), 'Humidity', humNow), humSvg,
            h('div', { class: 'key' }, h('span', { class: 'dash' }), key),
            h('div', { class: 'key' }, h('span', { class: 'swatch orange' }), 'Temperature', tmpNow), tmpSvg, ranSvg, note);

        let data = null, generation = 0, at = null, crosses = [], domain = null;
        const now = () => app.state.time || app.state.uptime_s;

        async function load() {
            const mine = ++generation;
            buttons.forEach((b, i) => { b.classList.toggle('blue', i === range); b.setAttribute('aria-pressed', String(i === range)); });
            const grow = app.state.grow;
            const fields = { points: 300 };
            if (range < 3) fields.span = [3600, 86400, 604800][range];
            else if (grow.on && grow.start && app.state.time) fields.from = grow.start;
            else fields.span = 0;
            note.textContent = 'Loading...';
            try {
                // The box sizes "everything" for all of time: find where the data begins.
                if (fields.span === 0) {
                    const probe = await app.send('history', { span: 0, points: 1 }, 15000);
                    const first = probe.points.find(p => p[0]);
                    if (mine !== generation) return;
                    // `to` is 0 while the box has no clock: then `from` means nothing to it.
                    if (probe.to && first) {
                        delete fields.span;
                        fields.from = first[0];
                    }
                }
                let reply = await app.send('history', fields, 15000);
                const all = reply.points.slice();
                for (let i = 0; reply.next && i < 30 && mine === generation; ++i) {
                    reply = await app.send('history', Object.assign({}, fields, { tier: reply.tier, from: reply.from, to: reply.to, next: reply.next }), 15000);
                    all.push(...reply.points);
                }
                if (mine !== generation) return;
                // The box's word, not the last state's: the clock may have been set in between.
                const clock = reply.to !== 0;
                const points = Lib.placePoints(all, reply.bucket, clock);
                const end = reply.to || now();
                let start = fields.from || (fields.span ? end - fields.span : points.length ? points[0].x : end - 3600);
                if (start >= end) start = end - 3600;
                data = { points, bucket: reply.bucket, start, end, clock, dated: range === 3 && clock };
                at = null;
                note.textContent = points.length ? 'Slide a finger over the charts to read values.' : 'No readings yet.';
                draw();
            } catch (e) {
                if (mine !== generation) return;
                data = null;
                for (const node of [when, humNow, tmpNow]) node.textContent = '';
                note.textContent = e.message + ' Tap the period to try again.';
                for (const node of [humSvg, tmpSvg, ranSvg]) node.textContent = '';
            }
        }

        function marks() {
            const d = app.diary;
            if (!d || !app.state.grow.on || !data.clock) return [];
            const first = {};
            for (const e of d.entries) if (e.type === 'picking' && e.date && (!first[e.flush] || e.date < first[e.flush])) first[e.flush] = e.date;
            const out = Object.entries(first).map(([n, x]) => ({ x, label: 'flush ' + n }));
            for (const e of d.entries) if (e.type === 'note' && e.date) out.push({ x: e.date, label: e.text.length > 12 ? e.text.slice(0, 11) + '…' : e.text });
            return out;
        }

        function draw() {
            if (!data) return;
            const { points, start, end } = data;
            const x = Lib.scale(start, end, 30, 322);
            domain = x;
            const state = app.state;
            const target = app.defs.target && app.defs.target.value;
            const hum = Lib.humidityAxis(points.map(p => p.h).filter(v => v !== null));
            const temp = Lib.temperatureAxis(points.map(p => p.t).filter(v => v !== null));
            const line = (field, y) => Lib.path(points.map(p => [x(p.x), p[field] === null ? null : y(p[field]), p.gap]));
            const unknown = Charts.unknown(points, x, data.bucket);
            const list = marks();
            fill(humSvg, unknown(104), Charts.frame({ axis: hum, ticks: [hum.low, 80, 90], height: 104, trusted: state.sensor, target }),
                Charts.marks(list, x, 112, 122),
                s('path', { class: 'line hum', d: line('h', Lib.scale(hum.low, hum.high, 112, 8)) }));
            const mid = (temp.low + temp.high) / 2;
            fill(tmpSvg, unknown(72), Charts.frame({ axis: temp, ticks: [temp.low, mid, temp.high], height: 72 }),
                s('path', { class: 'line tmp', d: line('t', Lib.scale(temp.low, temp.high, 80, 8)) }));
            const width = Math.max(1.5, Math.min(6, data.bucket / (end - start) * 292));
            const ran = (field, top, cls) => points.filter(p => p[field] > 0).map(p => s('path', {
                class: cls, 'stroke-width': width.toFixed(1), 'stroke-opacity': Math.min(1, 0.45 + p[field] / data.bucket).toFixed(2),
                d: 'M' + Math.max(30, x(p.x)).toFixed(1) + ' ' + top + 'v12'
            }));
            fill(ranSvg, s('text', { x: 24, y: 16, 'text-anchor': 'end' }, 'Fan'), s('text', { x: 24, y: 38, 'text-anchor': 'end' }, 'Mist'),
                ran('fans', 5, 'ranfan'), ran('mist', 27, 'ranmist'),
                fromText = s('text', { x: 30, y: 58 }), toText = s('text', { x: 322, y: 58, 'text-anchor': 'end' }));
            aged();
            text(key, target === undefined ? 'Your target' : 'Your target, ' + Lib.number(target) + '%');
            crosses = [[humSvg, 112], [tmpSvg, 80]].map(([svg, bottom]) => {
                const cross = s('path', { class: 'cross' });
                svg.append(cross);
                return [cross, bottom];
            });
            readout();
        }

        const ages = () => Lib.chartAges(data, now(), app.state.time !== 0, app.zone());
        let fromText = null, toText = null;
        function aged() {
            const say = ages();
            text(fromText, say.from);
            text(toText, say.to);
        }
        function readout() {
            const points = data.points;
            const i = at === null ? points.length - 1 : at;
            const p = points[i];
            if (!p) { text(when, ''); text(humNow, '–'); text(tmpNow, '–'); return; }
            const sensor = app.state.sensor;
            text(when, at === null || i === points.length - 1 ? ages().latest : ages().point(p));
            text(humNow, p.h === null ? 'no reading' : p.h > sensor.trusted_max ? 'over ' + sensor.trusted_max + '%'
                : p.h < sensor.trusted_min ? 'under ' + sensor.trusted_min + '%' : Math.round(p.h) + '%');
            text(tmpNow, p.t === null ? 'no reading' : Math.round(p.t) + ' °C');
            for (const [cross, bottom] of crosses) cross.setAttribute('d', at === null ? '' : 'M' + domain(p.x).toFixed(1) + ' 8V' + bottom);
        }
        for (const svg of [humSvg, tmpSvg]) {
            const scrub = e => {
                if (!data || !data.points.length) return;
                const box = svg.getBoundingClientRect();
                const px = (e.clientX - box.left) / box.width * 326;
                at = Lib.nearest(data.points, data.start + (px - 30) / 292 * (data.end - data.start));
                readout();
            };
            svg.addEventListener('pointerdown', scrub);
            svg.addEventListener('pointermove', scrub);
            svg.addEventListener('keydown', e => {
                const step = e.key === 'ArrowLeft' ? -1 : e.key === 'ArrowRight' ? 1 : 0;
                if (!step || !data || !data.points.length) return;
                e.preventDefault();
                at = Math.max(0, Math.min(data.points.length - 1, (at === null ? data.points.length - 1 : at) + step));
                readout();
            });
        }

        // Events
        const filterButtons = ['All', 'Faults', 'Yours'].map((label, i) => UI.button(label, () => { filter = i; loadEvents(); }, { class: 'tight' }));
        const rows = h('div', { class: 'rows' }), empty = h('div', { class: 'muted' });
        const older = UI.action('Show older events', () => loadEvents(true));
        let events = [], before = null, eventRun = 0, boot = 0;

        async function loadEvents(more) {
            const mine = ++eventRun;
            filterButtons.forEach((b, i) => { b.classList.toggle('blue', i === filter); b.setAttribute('aria-pressed', String(i === filter)); });
            if (!more) { events = []; before = null; rows.textContent = ''; empty.textContent = 'Loading...'; older.hidden = true; }
            try {
                // The newest event is from this boot: its number dates the undated ones.
                if (!boot) {
                    const newest = await app.send('events', {}, 15000);
                    boot = newest.events.length ? newest.events[0].boot : 0;
                    if (mine !== eventRun) return;
                }
                const want = events.length + 12;
                for (let i = 0; i < 8 && mine === eventRun; ++i) {
                    const reply = await app.send('events', Object.assign({ filter: FILTERS[filter] }, before ? { before } : {}), 15000);
                    if (mine !== eventRun) return;
                    events.push(...reply.events.filter(Lib.listed));
                    before = reply.before;
                    if (!before || events.length >= want) break;
                }
                drawEvents();
            } catch (e) {
                if (mine === eventRun) { empty.textContent = e.message; older.hidden = !before; }
            }
        }
        function time(e) {
            if (e.t) return Lib.when(e.t, app.state.time, app.zone());
            return e.boot === boot ? Lib.ago(Math.max(0, app.state.uptime_s - e.up)) : 'time unknown';
        }
        function drawEvents() {
            fill(rows, events.map((e, i) => {
                let extra = '';
                if (e.kind === 'fault-end') {
                    const start = events.slice(i + 1).find(o => o.kind === 'fault' && o.fault === e.fault && o.boot === e.boot);
                    if (start) extra = ' after ' + Lib.duration(e.up - start.up);
                }
                return h('div', { class: 'event' }, h('div', { class: 'muted' }, time(e)), h('div', null, Lib.eventText(e, app.defs) + extra));
            }));
            empty.textContent = events.length ? '' : before ? 'Nothing to list this far back.' : 'Nothing yet.';
            older.hidden = !before;
        }

        const page = {
            nav: 'history',
            el: [h('div', { class: 'grid4', role: 'group', 'aria-label': 'Period' }, buttons), climate,
                UI.card(null, UI.heading('Events'), h('div', { class: 'grid3', role: 'group', 'aria-label': 'Filter' }, filterButtons), rows, empty, older),
                UI.button([UI.icon('down'), 'Download CSV'], downloads)],
            title: () => 'History',
            sub: () => app.state.grow.on && app.state.grow.start
                ? app.state.grow.name + ', since ' + Lib.longDay(app.state.grow.start, app.zone(), false) : app.state.grow.on ? app.state.grow.name : 'No grow in progress',
            data(what) {
                if (what === 'diary' || what === 'settings') { draw(); if (what === 'settings' && events.length) drawEvents(); }
            },
            update(state) {
                text(buttons[3], state.grow.on ? 'Grow' : 'All');
                // Nothing is fetched again by itself (no polling): say how old the picture is.
                if (data) { aged(); readout(); }
            },
            leave() { ++generation; ++eventRun; },
            reload() { boot = 0; load(); loadEvents(); }
        };
        page.update(app.state);
        load();
        loadEvents();
        return page;
    };
})();

// Shades the stretches that have no date; gives the rects for a plot of the given height.
Charts.unknown = (points, x, bucket) => height => {
    const out = [];
    for (let i = 0, from = null; i <= points.length; ++i) {
        const undated = i < points.length && points[i].undated;
        if (undated && from === null) from = points[i].x;
        if (!undated && from !== null) {
            const left = Math.max(30, x(from)), right = Math.min(322, x(points[i - 1].x + bucket));
            if (right > left) out.push(UI.s('rect', { class: 'unknown', x: left, y: 8, width: right - left, height }),
                UI.s('text', { x: left + 2, y: 8 + height - 4 }, 'time unknown'));
            from = null;
        }
    }
    return out;
};
