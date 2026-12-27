'use strict';
// The current grow and the reports of finished ones.
(() => {
    const { h, s, fill, text, icon } = UI;
    const app = App;
    const zone = () => app.zone();
    const dated = t => t ? Lib.day(t, zone()) : 'no date';
    const row = (date, words) => [h('div', { class: 'muted' }, date), h('div', null, words)];
    const stat = (value, label) => h('div', null, h('div', { class: 'stat' }, value), h('div', { class: 'small' }, label));
    const bar = (name, detail, value, max) => h('div', { class: 'bar' },
        h('div', null, name, h('div', { class: 'small' }, detail)),
        h('div', { class: 'track' }, s('svg', { width: '100%', height: '14', 'aria-hidden': 'true' }, s('rect', { width: Math.round(value / max * 100) + '%', height: '14', rx: '4' }))),
        h('strong', null, Lib.grams(value)));
    const tooLong = (value, max) => Lib.bytes(value) > max ? 'Too long: ' + max + ' characters at most, fewer with accents or emoji.' : '';
    const fail = message => Promise.reject(new Error(message));
    // What a confirmation or an edit was about may be gone by now: look again before acting on it.
    const changedSince = () => new Error('This has changed since. Nothing was done.');
    // A read before the command: Cancel meanwhile still cancels.
    async function read(promise) {
        const open = UI.hold();
        const value = await promise;
        if (!open()) throw new Error('Cancelled.');
        return value;
    }
    const growId = () => [app.state.grow.on, app.state.grow.name, app.state.grow.start].join();
    async function unchanged(entry) {
        const data = await read(Lib.pages(app.send, 'diary', {}, 'entries', 'after'));
        if (!data.entries.some(e => JSON.stringify(e) === JSON.stringify(entry))) { app.loadDiary(); throw changedSince(); }
    }

    // The diary and reports are written a moment after the box says ok.
    const later = () => { for (const ms of [700, 3000]) setTimeout(() => { if (app.connected) app.loadDiary(); }, ms); };

    function pickingFields(entry) {
        const grams = UI.field('Weight in grams', { type: 'number', inputmode: 'numeric', min: 1, max: 60000, placeholder: 'For example 320', value: entry ? entry.grams : null });
        const flush = UI.field('Flush', { type: 'number', inputmode: 'numeric', min: 1, max: 99, value: entry ? entry.flush : app.diary ? app.diary.suggested_flush : 1 });
        const note = UI.field('Note (optional, not kept in the report)', { maxlength: 240, value: entry ? entry.text : null });
        const read = () => {
            const out = { grams: Number(grams.input.value), flush: Number(flush.input.value), text: Lib.oneLine(note.input.value) };
            if (entry && entry.text && !out.text) return 'The box cannot empty a note. Write something in its place.';
            if (!Number.isInteger(out.grams) || out.grams < 1 || out.grams > 60000) return 'Enter the weight in whole grams, 1 to 60000.';
            if (!Number.isInteger(out.flush) || out.flush < 1 || out.flush > 99) return 'Flush must be 1 to 99.';
            return tooLong(out.text, 240) || out;
        };
        return { nodes: [grams.node, flush.node, note.node], flush: flush.input, read };
    }
    function noteFields(entry) {
        const note = UI.field('What happened?', { maxlength: 240, placeholder: 'For example: caps opening', rows: 3 }, 'textarea');
        note.input.value = entry ? entry.text : '';
        const read = () => {
            const words = Lib.oneLine(note.input.value);
            return !words ? 'Write something first.' : tooLong(words, 240) || { text: words };
        };
        return { nodes: [note.node], read };
    }
    async function save(cmd, fields) {
        await app.send(cmd, fields);
        later();
    }
    function add(kind) {
        const picking = kind === 'picking';
        const fields = picking ? pickingFields() : noteFields();
        UI.form(picking ? 'Add harvest' : 'Add note', [fields.nodes, picking ? UI.muted('Saved with today’s date. You can edit or delete it later.') : null],
            picking ? 'Save harvest' : 'Save note', () => {
                const value = fields.read();
                return typeof value === 'string' ? fail(value) : save(kind + '_add', value);
            });
        // The diary shown may be behind: ask for the flush again, and keep what was typed.
        if (picking) app.send('diary').then(data => {
            if (fields.flush.value === fields.flush.defaultValue) fields.flush.value = data.suggested_flush;
        }).catch(() => {});
    }
    function edit(entry) {
        const picking = entry.type === 'picking';
        const fields = picking ? pickingFields(entry) : noteFields(entry);
        const date = UI.field('Date', { type: 'date', value: entry.date ? Lib.inputDate(entry.date, zone()) : null });
        const shown = date.input.value;
        const remove = UI.button('Delete entry', () => UI.confirm('Delete this entry?', 'It will be removed from the diary. This cannot be undone.', 'Delete entry',
            async () => { await unchanged(entry); await save('diary_delete', { entry: entry.entry, confirm: true }); }), { class: 'red' });
        UI.form(picking ? 'Edit harvest' : 'Edit note', [date.node, fields.nodes, remove], 'Save', () => {
            const value = fields.read();
            if (typeof value === 'string') return fail(value);
            value.entry = entry.entry;
            if (date.input.validity.badInput) return fail('That date is incomplete.');
            if (date.input.value !== shown && date.input.value) {
                value.date = Lib.dateFromInput(date.input.value, zone());
                // Browsers without a date picker take any text.
                if (!value.date) return fail('Enter the date as year-month-day, like 2026-03-31.');
            }
            return unchanged(entry).then(() => save(picking ? 'picking_set' : 'note_set', value));
        });
    }

    function finish() {
        const note = UI.field('Final note (optional)', { maxlength: 240, rows: 3 }, 'textarea');
        const id = growId();
        const send = async replace => {
            if (growId() !== id) throw changedSince();
            await app.send('grow_finish', { confirm: true, note: Lib.oneLine(note.input.value), replace });
        };
        const askReplace = async () => {
            const data = await read(app.send('reports'));
            const oldest = data.reports[0];
            UI.confirm('Replace the oldest report?', data.max + ' reports are kept. Finishing now deletes the oldest, “' + oldest.name + '”, for good. Download it first if you want to keep it.',
                'Delete it and finish', async () => {
                    const now = (await read(app.send('reports'))).reports[0];
                    if (JSON.stringify(now) !== JSON.stringify(oldest)) throw changedSince();
                    await send(true);
                }, { extra: UI.link('/csv/report?n=' + oldest.n, [icon('down'), 'Download the oldest report (CSV)'], { class: 'btn', download: '' }) });
        };
        UI.sheet('Finish this grow?', done => {
            const error = UI.errorLine();
            return h('div', { class: 'stack' },
                UI.muted('A detailed report is saved first. Then the charts, events and diary are cleared for the next grow. Your settings and WiFi stay.'),
                UI.link('/csv/coarse', [icon('down'), 'Download all readings (CSV)'], { class: 'btn', download: '' }),
                UI.link('/csv/events', [icon('down'), 'Download events (CSV)'], { class: 'btn', download: '' }),
                app.downloadHint(),
                note.node, error,
                UI.action('Save report and clear data', async () => {
                    const long = tooLong(Lib.oneLine(note.input.value), 240);
                    if (long) { error.textContent = long; return; }
                    try {
                        const data = await read(app.send('reports'));
                        if (data.reports.length >= data.max) return await askReplace();
                        await send(false);
                        done();
                    } catch (e) { error.textContent = e.message; }
                }, { class: 'danger' }),
                UI.button('Keep growing', done));
        });
    }

    function pastGrows() {
        const count = h('div', { class: 'small' }), list = h('div');
        const el = UI.card(null, UI.heading('Past grows', count), list);
        return {
            el,
            draw(error) {
                const data = app.reports;
                if (error) { fill(list, UI.muted(error.message), UI.button('Try again', () => app.loadReports())); return; }
                if (!data) { fill(list, UI.muted('Loading...')); return; }
                text(count, data.reports.length + ' of ' + data.max + ' saved');
                fill(list, data.reports.length ? data.reports.slice().reverse().map(r => UI.link('#report/' + r.n,
                    [h('div', { class: 'grow1' }, h('div', null, r.name), h('div', { class: 'small' }, Lib.dateSpan(r.start, r.end, zone()) + ', ' + r.flushes + (r.flushes === 1 ? ' flush' : ' flushes'))),
                        h('strong', null, Lib.grams(r.grams)), icon('go', 18)], { class: 'past' })) : UI.muted('Finished grows will appear here.'));
            }
        };
    }

    app.pages.grow = () => {
        const problem = h('div', { class: 'alert', role: 'alert' });
        // Start
        const name = UI.field('Name of the grow', { maxlength: 32, placeholder: 'For example: Autumn block' });
        const startError = UI.errorLine();
        const startButton = h('button', { type: 'submit', class: 'btn green' }, 'Start grow');
        const startCard = h('form', {
            class: 'card', onsubmit: async e => {
                e.preventDefault();
                const value = name.input.value.trim();
                startError.textContent = !value ? 'Give it a name first.' : tooLong(value, 32);
                if (startError.textContent) return;
                startButton.disabled = true;
                try { await app.send('grow_start', { name: value }); name.input.value = ''; } catch (failure) { startError.textContent = failure.message; }
                startButton.disabled = false;
            }
        }, UI.heading('Start a grow'), UI.muted('It starts now. Fans and mister begin to work.'), name.node, startError,
            startButton);
        const unwiredCard = UI.card(null, UI.heading('Start a grow'), UI.muted('Set up the wiring first. Until then fans and mister stay off.'),
            UI.link('#hardware', 'Open Hardware', { class: 'btn green' }));
        // Finishing
        const stepText = h('div'), progress = h('progress', { max: 3, 'aria-label': 'Finishing' });
        const finishing = UI.card(null, UI.heading('Finishing the grow'), stepText, progress, UI.muted('The report is saved first, then the data is cleared. You can leave this page.'));
        // Current
        const day = h('div', { class: 'stat' }), total = h('div', { class: 'stat' });
        const flushes = h('div', { class: 'stack' }), flushNote = h('div', { class: 'muted' }), diary = h('div', { class: 'rows' });
        const current = [
            UI.card(null, h('div', { class: 'grid2' }, h('div', null, day, h('div', { class: 'small' }, 'of this grow')), h('div', null, total, h('div', { class: 'small' }, 'harvested'))),
                h('div', { class: 'grid2' }, UI.button('Add harvest', () => add('picking'), { class: 'green' }), UI.button('Add note', () => add('note')))),
            UI.card(null, UI.heading('Harvest'), flushes, flushNote),
            UI.card(null, UI.heading('Diary', UI.muted('Tap to edit')), diary),
            UI.button('Finish this grow', finish),
            UI.button('Abandon without a report', () => {
                const id = growId();
                UI.confirm('Abandon this grow?', 'No report is saved. The diary and harvests are thrown away. This cannot be undone.', 'Abandon grow',
                    () => growId() === id ? app.send('grow_abandon', { confirm: true }) : Promise.reject(changedSince()));
            }, { class: 'quiet' })
        ];
        const currentBox = h('div', { class: 'stack' }, current);
        const past = pastGrows();

        function drawDiary() {
            const data = app.diary, grow = app.state.grow;
            if (!data) { fill(diary, UI.muted('Loading...')); return; }
            total.textContent = Lib.grams(data.total_g);
            const max = Math.max(1, ...data.flushes.map(f => f[1]));
            fill(flushes, data.flushes.map(f => bar('Flush ' + f[0], f[2] === null ? '' : f === data.flushes[0] ? 'day ' + (f[2] + 1) : f[2] + ' days later', f[1], max)));
            text(flushNote, data.flushes.length ? 'The next picking counts as the ' + Lib.flushName(data.suggested_flush) + '.' : 'Nothing picked yet.');
            const entries = data.entries.slice().sort((a, b) => (b.date || Infinity) - (a.date || Infinity) || b.entry - a.entry);
            fill(diary, entries.map(e => h('button', { type: 'button', class: 'event entry', onclick: () => edit(e) },
                row(dated(e.date), e.type === 'picking' ? 'Harvest: ' + Lib.flushName(e.flush) + ', ' + Lib.grams(e.grams) + (e.text ? '. ' + e.text : '')
                    : (e.type === 'final' ? 'Final note: ' : '') + e.text))),
                grow.start ? h('div', { class: 'event' }, row(dated(grow.start), 'Grow started')) : null);
        }

        const page = {
            nav: 'grow',
            el: [problem, startCard, unwiredCard, finishing, currentBox, past.el],
            title: () => app.state.grow.on && app.state.grow.name || 'Grow',
            sub: () => {
                const grow = app.state.grow;
                return !grow.on ? 'No grow in progress' : grow.start ? 'Started ' + Lib.longDay(grow.start, zone()) : 'Start date unknown';
            },
            data(what, error) {
                if (what === 'diary') error ? fill(diary, UI.muted(error.message)) : drawDiary();
                if (what === 'reports') past.draw(error);
            },
            update(state) {
                const grow = state.grow;
                problem.hidden = !grow.error || !grow.on;
                text(problem, grow.error ? 'Finishing failed: ' + grow.error : '');
                const idle = !grow.on && !grow.finishing;
                startCard.hidden = !idle || state.wiring !== 'set';
                unwiredCard.hidden = !idle || state.wiring === 'set';
                finishing.hidden = !grow.finishing;
                currentBox.hidden = !grow.on || grow.finishing;
                if (grow.finishing) {
                    stepText.textContent = 'Now: ' + grow.step;
                    progress.value = grow.stage + 1;
                }
                if (grow.on) text(day, app.dayName(grow));
            },
            reload() { app.loadDiary(); app.loadReports(); }
        };
        drawDiary();
        past.draw();
        // Another phone may have written meanwhile, or an earlier read failed.
        if (app.connected) page.reload();
        return page;
    };

    // Daily lowest, average and highest, as a band and a line.
    function dailyChart(items, per, field, axis, ticks, height, frame, marks, label) {
        const colour = field === 4 ? 'hum' : 'tmp';
        const svg = s('svg', { class: 'chart', role: 'img', 'aria-label': label, viewBox: '0 0 326 ' + (height + 24) });
        const last = items[items.length - 1][0] + per - 1;
        const x = Lib.scale(1, Math.max(2, last), 30, 322);
        const y = Lib.scale(axis.low, axis.high, 8 + height, 8);
        const value = (item, i) => item[field + i] === null ? null : y(item[field + i] / 10);
        // The band in pieces: days without readings leave a gap.
        let run = [];
        const bands = [];
        const missed = i => i > 0 && items[i][0] - items[i - 1][0] > per;
        for (const [i, item] of items.concat([null]).entries()) {
            const whole = item && item[field] !== null;
            if (whole && !(run.length && missed(i))) { run.push(item); continue; }
            if (run.length) {
                const lo = run.map(d => x(d[0]).toFixed(1) + ' ' + value(d, 0).toFixed(1));
                const hi = run.map(d => x(d[0]).toFixed(1) + ' ' + value(d, 2).toFixed(1)).reverse();
                bands.push('M' + lo.concat(hi).join('L') + 'Z');
            }
            run = whole ? [item] : [];
        }
        fill(svg, frame(axis, ticks, height), s('path', { class: 'band ' + colour, d: bands.join('') }),
            s('path', { class: 'line ' + colour, d: Lib.path(items.map((d, i) => [x(d[0]), value(d, 1), missed(i)])) }),
            marks(x));
        return { svg, last };
    }

    app.pages.report = arg => {
        const n = Number(arg);
        let summary = null, loading = false;
        const body = h('div', { class: 'stack' }, UI.muted('Loading...'));
        async function load() {
            if (loading) return;
            loading = true;
            try {
                const head = await app.send('report', { n });
                const parts = {};
                for (const part of ['flushes', 'pickings', 'notes', 'days', 'settings', 'changes', 'faults'])
                    parts[part] = await Lib.pages(app.send, 'report', { n, part }, 'items', 'from');
                summary = head;
                draw(head, parts);
                UI.text(document.getElementById('title'), page.title());
                UI.text(document.getElementById('subtitle'), page.sub());
            } catch (e) {
                fill(body, UI.muted(e.message), UI.button('Try again', () => load()));
            }
            loading = false;
        }

        function draw(head, parts) {
            const total = head.total;
            const [mist, fans, pct] = [total[6], total[7], total[8]];
            const stats = UI.card(null, h('div', { class: 'grid3 stats' },
                stat(Lib.grams(head.grams), 'harvested'),
                stat(head.days ? head.days + (head.days === 1 ? ' day' : ' days') : 'Unknown', head.flushes + (head.flushes === 1 ? ' flush' : ' flushes')),
                stat(pct === null ? '–' : pct + '%', 'of time humid enough'),
                stat(Lib.hours(mist), 'of misting'), stat(Lib.hours(fans), 'of fans'),
                stat(parts.faults.items.length, parts.faults.items.length === 1 ? 'fault' : 'faults')),
                head.undated[9] ? UI.muted(head.undated[9] + ' h could not be dated; they count in these totals.') : null);

            const firstPicking = flush => parts.pickings.items.filter(p => p[2] === flush && p[0]).map(p => p[0]).sort((a, b) => a - b)[0];
            const max = Math.max(1, ...parts.flushes.items.map(f => f[1]));
            const harvests = UI.card(null, UI.heading('Harvests'), parts.flushes.items.length ? parts.flushes.items.map((f, i) => {
                const first = firstPicking(f[0]);
                const detail = [first ? Lib.day(first, zone()) : null,
                    i === 0 ? (first && head.start ? 'day ' + (Math.floor((first - head.start) / 86400) + 1) : null) : f[2] === null ? null : f[2] + ' days later'];
                return bar('Flush ' + f[0], detail.filter(Boolean).join(', '), f[1], max);
            }) : UI.muted('Nothing was picked.'));

            const final = head.final_note ? UI.card(null, UI.heading('Final note'), h('div', { class: 'pre' }, head.final_note)) : null;

            const days = parts.days.items, per = parts.days.days_per_item || 1;
            let charts = UI.card(null, UI.heading('Climate by day'), UI.muted('No readings were kept.'));
            if (days.length) {
                const values = (a, b) => days.flatMap(d => [d[a], d[b]]).filter(v => v !== null).map(v => v / 10);
                const hum = Lib.humidityAxis(values(4, 6)), temp = Lib.temperatureAxis(values(1, 3));
                const flushMarks = x => Charts.marks(parts.flushes.items.map(f => {
                    const first = firstPicking(f[0]);
                    return { x: first && head.start ? Math.floor((first - head.start) / 86400) + 1 : -1e9, label: 'flush ' + f[0] };
                }), x, 112, 123);
                const trusted = app.state.sensor;
                const humChart = dailyChart(days, per, 4, hum, [hum.low, 80, 90], 104,
                    (axis, ticks, height) => Charts.frame({ axis, ticks, height, trusted }), flushMarks, 'Daily humidity, lowest, average and highest');
                const tempChart = dailyChart(days, per, 1, temp, [temp.low, (temp.low + temp.high) / 2, temp.high], 72,
                    (axis, ticks, height) => Charts.frame({ axis, ticks, height }), () => [], 'Daily temperature, lowest, average and highest');
                fill(tempChart.svg, [...tempChart.svg.childNodes], s('text', { x: 30, y: 94 }, 'day 1'), s('text', { x: 322, y: 94, 'text-anchor': 'end' }, 'day ' + tempChart.last));
                const average = total[4] === null ? '' : 'Average ' + Math.round(total[4] / 10) + '%. ';
                charts = UI.card(null, UI.heading('Humidity by day'),
                    UI.muted(average + 'The band shows ' + (per > 1 ? 'the lowest and highest of every ' + per + ' days.' : 'each day’s lowest and highest.')), humChart.svg,
                    UI.heading('Temperature by day'),
                    total[1] === null ? null : UI.muted('Average ' + Math.round(total[1] / 10) + ' °C, lowest ' + Math.round(total[0] / 10) + ' °C, highest ' + Math.round(total[2] / 10) + ' °C.'),
                    tempChart.svg);
            }

            const happened = [
                ...parts.notes.items.map(([date, words]) => [date, 'Note: ' + words]),
                ...parts.pickings.items.map(([date, g, flush]) => [date, 'Harvest: ' + Lib.flushName(flush) + ', ' + Lib.grams(g)]),
                ...parts.faults.items.map(([date, fault, seconds, ongoing]) => [date, Lib.faultName(fault) + (seconds === null ? '' : ' for ' + Lib.duration(seconds)) + (ongoing ? ', still on at the end' : '')]),
                ...parts.changes.items.map(([date, name, before, after, by]) => [date, Lib.eventText({ kind: 'setting', name, before, after, by }, app.defs)])
            ].sort((a, b) => (a[0] || Infinity) - (b[0] || Infinity));

            const used = h('details', { class: 'card' }, h('summary', null, 'Settings used'),
                parts.settings.items.map(([name, value]) => {
                    const def = app.defs[name];
                    return h('div', { class: 'kv' }, h('div', { class: 'muted' }, def ? Lib.settingName(def) : name), h('strong', null, def ? Lib.setting(def, value) : String(value)));
                }));

            fill(body, stats, harvests, final, charts,
                UI.card(null, UI.heading('What happened'), happened.length ? h('div', { class: 'rows' }, happened.map(([date, words]) => h('div', { class: 'event' }, row(dated(date), words)))) : UI.muted('Nothing noted.')),
                used,
                h('div', { class: 'grid2' }, UI.link('/csv/report?n=' + n, [icon('down'), 'Download CSV'], { class: 'btn', download: '' }),
                    UI.button('Delete report', () => UI.confirm('Delete this report?', 'The report of “' + head.name + '” is deleted for good.', 'Delete report', async () => {
                        // The box may have been wiped since: numbers then start again.
                        const now = await read(app.send('report', { n }));
                        if (now.name !== head.name || now.start !== head.start || now.end !== head.end) throw changedSince();
                        await app.send('report_delete', { n, confirm: true });
                        // Written a moment later.
                        setTimeout(() => { if (location.hash === '#report/' + n) location.hash = '#grow'; }, 500);
                    }), { class: 'red' })));
        }

        const page = {
            nav: 'grow', back: 'grow', el: [body],
            title: () => summary ? summary.name : 'Harvest report',
            sub: () => summary ? (summary.start_approx ? 'About ' : '') + Lib.dateSpan(summary.start, summary.end, zone()) : '',
            reload: load
        };
        load();
        return page;
    };
})();
