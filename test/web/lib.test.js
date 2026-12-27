'use strict';
const test = require('node:test');
const assert = require('node:assert');
const Lib = require('../../web/lib.js');

test('dates follow the box zone, also across a clock change', () => {
    assert.equal(Lib.clock(1798269833, 'Europe/Berlin'), '08:23');
    assert.equal(Lib.longDay(1798269833, 'Europe/Berlin'), '26 December 2026');
    for (const zone of ['Europe/Berlin', 'America/New_York', 'Pacific/Auckland']) {
        const t = Lib.dateFromInput('2026-07-01', zone);
        assert.equal(Lib.inputDate(t, zone), '2026-07-01');
        assert.equal(Lib.clock(t, zone), '12:00');
    }
    assert.equal(Lib.dateFromInput('nonsense', ''), 0);
    // Typed where there is no date picker: a day that does not exist is not the next month's.
    assert.equal(Lib.dateFromInput('2026-02-30', 'Europe/Berlin'), 0);
    assert.equal(Lib.dateFromInput('2026-13-01', 'Europe/Berlin'), 0);
    assert.doesNotThrow(() => Lib.clock(0, 'Not/AZone'));
    assert.equal(Lib.dateSpan(0, 0, ''), 'Dates unknown');
});

test('durations and settings', () => {
    assert.equal(Lib.duration(10), '10 sec');
    assert.equal(Lib.duration(180), '3 min');
    assert.equal(Lib.duration(5400), '1 h 30 min');
    assert.equal(Lib.hours(20400), '5 h 40');
    assert.equal(Lib.setting({ unit: 's' }, 60), '60 sec');
    assert.equal(Lib.setting({ unit: '%RH' }, 87.5), '87.5%');
    assert.equal(Lib.setting({ unit: '0/1' }, 0), 'Off');
});

test('typed text becomes one line, totals round over the hour', () => {
    assert.equal(Lib.oneLine(' a\nb\r\n\tc '), 'a b c');
    assert.equal(Lib.hours(7180), '2 h');
});

test('without a clock only the newest boot is placed', () => {
    const points = Lib.placePoints([point(0, 900), point(0, 960), point(0, 60), point(0, 120)], 60, false);
    assert.deepEqual(points.map(p => p.x), [60, 120]);
    assert.equal(points[0].gap, true);
});

test('steps stay within the limits and on the grid', () => {
    const pulse = { unit: 's', step: 1, min: 1, max: 120 };
    assert.equal(Lib.stepped(pulse, 20, 1), 25);
    assert.equal(Lib.stepped(pulse, 20, -1), 19);
    assert.equal(Lib.stepped(pulse, 1, -1), 1);
    assert.equal(Lib.stepped(pulse, 120, 1), 120);
    assert.equal(Lib.stepped({ unit: 's', step: 60, min: 300, max: 7200 }, 1800, 1), 2100);
    assert.equal(Lib.stepped({ unit: '%RH', step: 0.1, min: 50, max: 100 }, 90, -1), 89);
    assert.equal(Lib.stepped({ unit: '%RH', step: 0.1, min: 50, max: 100 }, 87.5, 1), 88);
});

test('events in words', () => {
    assert.equal(Lib.eventText({ kind: 'pulse', reason: 'pulse', seconds: 10 }), 'Mist pulse, 10 sec');
    assert.equal(Lib.eventText({ kind: 'fault-end', fault: 'tank', fake: true }), 'Water tank probably empty: cleared (test)');
    const defs = { target: { unit: '%RH', group: 'humidity', meaning: 'target' } };
    assert.equal(Lib.eventText({ kind: 'setting', name: 'target', before: 85, after: 90, by: 'telegram', who: 'A' }, defs),
        'Humidity, target: changed from 85% to 90% by A');
    assert.equal(Lib.eventText({ kind: 'outage', seconds: 0 }), 'Power was out, length unknown');
});

const point = (time, up, h = 900, flags = 0) => [time, up, 200, 200, 200, h, h, h, 0, 0, flags];

test('chart ages all come from the box now', () => {
    const chart = { start: 1000, end: 4600, clock: true, dated: false };
    const say = Lib.chartAges(chart, 8200, true, '');
    assert.equal(say.from, '2 h ago');
    assert.equal(say.to, '1 h ago');
    assert.equal(say.latest, '1 h ago');
    assert.equal(say.point({ x: 1000 }), '2 h ago');
    assert.equal(say.point({ x: 1000, undated: true }), 'Time unknown');
    assert.equal(Lib.chartAges(chart, 200000, true, 'UTC').point({ x: 1000 }), '1 Jan, 00:16');
    const fresh = Lib.chartAges(chart, 4610, true, '');
    assert.deepEqual([fresh.from, fresh.to, fresh.latest], ['1 h ago', 'now', 'Latest']);
    assert.equal(Lib.chartAges(Object.assign({}, chart, { dated: true }), 8200, true, 'Europe/Berlin').from, '1 Jan');
});

test('a clock set since the chart loaded leaves no ages', () => {
    const say = Lib.chartAges({ start: 100, end: 3700, clock: false, dated: false }, 1798269833, true, '');
    assert.deepEqual([say.from, say.to, say.latest, say.point({ x: 200 })], ['', '', 'Latest', 'Time unknown']);
});

test('settings: a threshold stays with what it sets off', () => {
    const def = (name, group = 'humidity') => ({ name, group, meaning: name });
    const names = list => Lib.settingBlocks(list).map(b => [b.title, b.rows.map(r => r.def.name)]);
    assert.deepEqual(names(['target', 'dry_below', 'very_dry_below', 'topup_pulse', 'dry_pulse', 'emergency_pulse', 'settle'].map(n => def(n))), [
        ['Slightly dry', ['target', 'topup_pulse']], ['Dry', ['dry_below', 'dry_pulse']],
        ['Very dry', ['very_dry_below', 'emergency_pulse']], ['After each mist', ['settle']]]);
    assert.deepEqual(names(['cold_limit', 'dry_limit', 'dry_time'].map(n => def(n, 'alerts'))),
        [['Too dry', ['dry_limit', 'dry_time']], ['', ['cold_limit']]]);
    assert.equal(Lib.settingName(def('mist time', 'sensor')), 'Without a sensor, mist time');
    assert.equal(Lib.groupName('fresh-air'), 'Fresh air');
    assert.equal(Lib.groupName('light'), 'Status LED');
    assert.equal(Lib.stepped({ unit: '%', step: 10, min: 0, max: 100 }, 30, 1), 40);
});

test('reading outlines: red outside the alert limits, yellow near them', () => {
    const value = v => ({ value: v });
    const defs = { dry_limit: value(75), dry_below: value(85), cold_limit: value(25), hot_limit: value(30) };
    const at = (humidity, temperature_c, range = 'within') => ({ state: 'ok', humidity, temperature_c, range });
    assert.deepEqual([74.9, 75, 84.9, 85].map(h => Lib.humidityTone(at(h, 27), defs, true)), ['bad', 'warn', 'warn', 'ok']);
    assert.equal(Lib.humidityTone(at(90, 27, 'above'), defs, true), 'ok');
    assert.equal(Lib.humidityTone(at(19, 27, 'below'), defs, true), 'bad');
    assert.deepEqual([24.9, 25, 26, 26.1, 28.9, 29, 30, 30.1].map(t => Lib.temperatureTone(at(90, t), defs, true)),
        ['bad', 'warn', 'warn', 'ok', 'ok', 'warn', 'warn', 'bad']);
    assert.deepEqual([24, 25, 27, 30, 31].map(t => Lib.temperatureWords(at(90, t), defs, true)),
        ['Too cold', 'Nearly too cold', 'Normal', 'Nearly too hot', 'Too hot']);
    for (const tone of [Lib.humidityTone, Lib.temperatureTone]) {
        assert.equal(tone(at(50, 40), defs, false), '');
        assert.equal(tone({ state: 'failed' }, defs, true), '');
    }
});

test('events: faults and what a person did stand out, routine ones do not', () => {
    const tone = e => Lib.eventLook(e).tone;
    assert.deepEqual(['tank', 'sensor', 'crashes', 'storage', 'cold', 'hot', 'dry'].map(fault => tone({ kind: 'fault', fault })),
        ['bad', 'bad', 'bad', 'bad', 'warn', 'warn', 'warn']);
    assert.equal(tone({ kind: 'fault-end', fault: 'tank' }), 'ok');
    assert.equal(tone({ kind: 'outage' }), 'warn');
    for (const kind of ['override', 'override-end', 'setting', 'harvest', 'refilled', 'grow-start', 'grow-finish', 'note'])
        assert.equal(tone({ kind }), 'user', kind);
    assert.equal(tone({ kind: 'pulse', reason: 'console' }), 'user');
    for (const e of [{ kind: 'pulse', reason: 'pulse' }, { kind: 'fan-run', reason: 'fresh-air' }, { kind: 'boot' }, { kind: 'clock' }])
        assert.equal(tone(e), '', e.kind);
    assert.equal(Lib.eventLook({ kind: 'pulse' }).icon, 'mist');
});

test('the fan burst after mist is not listed', () => {
    assert.equal(Lib.listed({ kind: 'fan-run', reason: 'spread' }), false);
    assert.equal(Lib.listed({ kind: 'fan-run', reason: 'fresh-air' }), true);
    assert.equal(Lib.listed({ kind: 'pulse', reason: 'pulse' }), true);
});

test('chart points: gaps, undated stretches, no clock', () => {
    const dated = Lib.placePoints([point(1000, 10), point(1060, 70), point(1500, 510), point(1560, 570, null, 1)], 60, true);
    assert.deepEqual(dated.map(p => p.gap), [true, false, true, true]);
    assert.equal(dated[3].h, null);
    const mixed = Lib.placePoints([point(0, 5), point(1000, 100), point(0, 5), point(2000, 60)], 60, true);
    assert.deepEqual(mixed.map(p => p.x), [940, 1000, 1060, 2000]);
    assert.deepEqual(mixed.map(p => p.undated), [true, false, true, false]);
    assert.deepEqual(Lib.placePoints([point(0, 10), point(0, 70)], 60, false).map(p => p.x), [10, 70]);
    assert.deepEqual(Lib.placePoints([], 60, true), []);
});

test('paths break at missing values', () => {
    assert.equal(Lib.path([[0, 1], [1, 2], [2, null], [3, 4]]), 'M0.0 1.0h0.01L1.0 2.0M3.0 4.0h0.01');
    assert.equal(Lib.path([]), '');
    assert.deepEqual(Lib.humidityAxis([]), { low: 60, high: 100 });
    assert.deepEqual(Lib.humidityAxis([43]), { low: 40, high: 100 });
    const t = Lib.temperatureAxis([21, 23]);
    assert.ok(t.low <= 19 && t.high >= 25 && (t.high - t.low) % 4 === 0);
    assert.equal(Lib.nearest([{ x: 1 }, { x: 5 }, { x: 9 }], 6), 1);
});

test('pages follow next', async () => {
    const asked = [];
    const all = await Lib.pages(async (cmd, fields) => {
        asked.push(fields);
        return fields.from ? { items: [3], next: null } : { items: [1, 2], next: 2 };
    }, 'report', { n: 1 }, 'items', 'from');
    assert.deepEqual(all.items, [1, 2, 3]);
    assert.deepEqual(asked, [{ n: 1 }, { n: 1, from: 2 }]);
});

function rig() {
    const sockets = [], timers = new Map(), states = [];
    let id = 0;
    const client = new Lib.Client({
        makeSocket: () => {
            const s = { sent: [], send(t) { this.sent.push(JSON.parse(t)); }, close() { this.closed = true; } };
            sockets.push(s);
            return s;
        },
        setTimer: (f, ms) => { timers.set(++id, { f, ms }); return id; },
        clearTimer: t => timers.delete(t),
        onState: m => states.push(m)
    });
    const fire = ms => { for (const [key, t] of timers) if (t.ms === ms) { timers.delete(key); t.f(); return true; } return false; };
    const say = (s, m) => s.onmessage({ data: JSON.stringify(m) });
    return { client, sockets, timers, states, fire, say };
}

test('one request at a time, each with a timeout', async () => {
    const { client, sockets, states, say } = rig();
    client.connect();
    const s = sockets[0];
    s.onopen();
    const first = client.send('a', {}), second = client.send('b', {});
    assert.equal(s.sent.length, 1);
    say(s, { type: 'state' });
    say(s, { type: 'reply', id: 999, ok: true });
    assert.equal(s.sent.length, 1);
    say(s, { type: 'reply', id: s.sent[0].id, ok: false, error: 'why' });
    await assert.rejects(first, /why/);
    assert.equal(s.sent.length, 2);
    assert.equal(states.length, 1);
    second.catch(() => {});
});

test('a lost socket fails what waits, backs off, and keeps nothing for later', async () => {
    const { client, sockets, timers, fire } = rig();
    client.timeout = 5000;
    client.connect();
    sockets[0].onopen();
    const sent = client.send('grow_abandon', { confirm: true }), queued = client.send('b', {});
    sockets[0].onclose();
    await assert.rejects(sent, /Lost/);
    await assert.rejects(queued, /Lost/);
    await assert.rejects(client.send('restart', {}), /No connection/);
    assert.ok(fire(1000));
    sockets[1].onclose();
    assert.ok([...timers.values()].some(t => t.ms === 2000));
    fire(2000);
    sockets[2].onopen();
    assert.equal(sockets[2].sent.length, 0);
    assert.equal(Lib.backoff(20), 15000);
});

test('a silent socket is dropped, a late reply is ignored', async () => {
    const { client, sockets, fire, say } = rig();
    client.timeout = 5000;
    client.connect();
    sockets[0].onopen();
    const slow = client.send('a', {});
    assert.ok(fire(5000));
    await assert.rejects(slow, /in time/);
    const next = client.send('b', {});
    say(sockets[0], { type: 'reply', id: sockets[0].sent[0].id, ok: true });
    say(sockets[0], { type: 'reply', id: sockets[0].sent[1].id, ok: true, n: 1 });
    assert.equal((await next).n, 1);
    assert.ok(fire(10000));
    assert.ok(sockets[0].closed);
    assert.equal(client.open, false);
});

const suggested = { sensor: 'dht11', sensor_pin: 4, fans_pin: 5, mister_pin: 6 };
const unwired = { state: 'unset', sensor: null, sensor_pin: null, fans_pin: null, mister_pin: null, relay_on: null, suggested };
const wired = { state: 'set', sensor: 'dht11', sensor_pin: 7, fans_pin: 8, mister_pin: 9, relay_on: 'low', suggested };

test('the wiring form starts from the saved wiring, or a new box from the suggestions', () => {
    assert.deepEqual(Lib.wiringForm(unwired), Object.assign({ relay_on: '' }, suggested));
    assert.deepEqual(Lib.wiringForm(wired), { sensor: 'dht11', sensor_pin: 7, fans_pin: 8, mister_pin: 9, relay_on: 'low' });
    // Damaged: nothing is filled in but the only sensor there is.
    assert.deepEqual(Lib.wiringForm(Object.assign({}, unwired, { state: 'damaged' })),
        { sensor: 'dht11', sensor_pin: '', fans_pin: '', mister_pin: '', relay_on: '' });
});

test('a pin chosen twice is flagged at once, what is missing when saving', () => {
    const form = Lib.wiringForm(unwired);
    assert.deepEqual(Lib.wiringProblems(form, false), {});
    assert.deepEqual(Lib.wiringProblems(form, true), { relay_on: 'Choose high or low.' });
    form.fans_pin = 4;
    const twice = Lib.wiringProblems(form, false);
    assert.deepEqual(Object.keys(twice), ['sensor_pin', 'fans_pin']);
    assert.match(twice.sensor_pin, /the fans/);
    assert.match(twice.fans_pin, /the sensor/);
    const blank = Lib.wiringForm(Object.assign({}, unwired, { state: 'damaged' }));
    assert.deepEqual(Lib.wiringProblems(blank, false), {});
    assert.equal(Lib.wiringProblems(blank, true).mister_pin, 'Choose a pin.');
});

test('new or changed wiring is told apart from the same again', () => {
    assert.equal(Lib.wiringChanged(unwired, Lib.wiringForm(unwired)), true);
    assert.equal(Lib.wiringChanged(wired, Lib.wiringForm(wired)), false);
    assert.equal(Lib.wiringChanged(wired, Object.assign(Lib.wiringForm(wired), { relay_on: 'high' })), true);
});

test('two answers of the box are compared by their wiring', () => {
    assert.equal(Lib.wiringMoved(wired, Object.assign({}, wired)), false);
    assert.equal(Lib.wiringMoved(wired, Object.assign({}, wired, { fans_pin: 10 })), true);
    assert.equal(Lib.wiringMoved(unwired, wired), true);
});

test('wiring is locked while a grow is on and there is wiring', () => {
    const state = (wiring, on, finishing) => ({ wiring, grow: { on, finishing } });
    assert.equal(Lib.wiringLocked(state('set', true, false)), true);
    assert.equal(Lib.wiringLocked(state('set', false, true)), true);
    assert.equal(Lib.wiringLocked(state('set', false, false)), false);
    assert.equal(Lib.wiringLocked(state('unset', true, false)), false);
    assert.equal(Lib.wiringLocked(state('damaged', true, false)), false);
});
