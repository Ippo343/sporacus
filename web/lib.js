'use strict';
// Pure logic, no DOM: the browser gets it as Lib, the tests require() it.
const Lib = (() => {
    const MONTHS = ['January', 'February', 'March', 'April', 'May', 'June', 'July', 'August',
        'September', 'October', 'November', 'December'];
    const pad = n => String(n).padStart(2, '0');

    // Building one is costly, and a list of events asks for hundreds.
    const formats = {};
    const format = zone => formats[zone] || (formats[zone] = new Intl.DateTimeFormat('en-GB', {
        timeZone: zone, hourCycle: 'h23', year: 'numeric', month: 'numeric',
        day: 'numeric', hour: 'numeric', minute: 'numeric'
    }));

    // Calendar fields of a unix time in the box's zone; the phone's own when none is set.
    function parts(t, zone) {
        const date = new Date(t * 1000);
        if (zone) {
            try {
                const out = {};
                for (const p of format(zone).formatToParts(date)) out[p.type] = +p.value;
                return { y: out.year, m: out.month, d: out.day, H: out.hour % 24, M: out.minute };
            } catch (e) { /* a zone this browser does not know */ }
        }
        return { y: date.getFullYear(), m: date.getMonth() + 1, d: date.getDate(), H: date.getHours(), M: date.getMinutes() };
    }
    const clock = (t, zone) => { const p = parts(t, zone); return pad(p.H) + ':' + pad(p.M); };
    const day = (t, zone) => { const p = parts(t, zone); return p.d + ' ' + MONTHS[p.m - 1].slice(0, 3); };
    const longDay = (t, zone, year = true) => {
        const p = parts(t, zone);
        return p.d + ' ' + MONTHS[p.m - 1] + (year ? ' ' + p.y : '');
    };
    const dateTime = (t, zone) => { const p = parts(t, zone); return p.d + ' ' + MONTHS[p.m - 1].slice(0, 3) + ' ' + p.y + ', ' + clock(t, zone); };
    function dateSpan(start, end, zone) {
        if (!start && !end) return 'Dates unknown';
        if (!start) return 'Ended ' + longDay(end, zone);
        if (!end) return 'Started ' + longDay(start, zone);
        const sameYear = parts(start, zone).y === parts(end, zone).y;
        return longDay(start, zone, !sameYear) + ' to ' + longDay(end, zone);
    }
    // For a list: the time if today, else the day.
    function when(t, now, zone) {
        const a = parts(t, zone), b = parts(now || t, zone);
        return a.y === b.y && a.m === b.m && a.d === b.d ? clock(t, zone) : day(t, zone);
    }
    // yyyy-mm-dd of a time, and back again as noon of that day (no zone can shift it to another).
    const inputDate = (t, zone) => { const p = parts(t, zone); return p.y + '-' + pad(p.m) + '-' + pad(p.d); };
    function dateFromInput(text, zone) {
        const m = /^(\d{4})-(\d\d)-(\d\d)$/.exec(text);
        if (!m) return 0;
        const noon = Date.UTC(+m[1], +m[2] - 1, +m[3], 12) / 1000;
        if (new Date(noon * 1000).toISOString().slice(0, 10) !== text) return 0;  // 30 February
        const p = parts(noon, zone);
        // Less the zone's offset then.
        return 2 * noon - Date.UTC(p.y, p.m - 1, p.d, p.H, p.M) / 1000;
    }

    function duration(s) {
        s = Math.round(s);
        if (s < 120 && s % 60 !== 0) return s + ' sec';
        if (s >= 172800) return Math.floor(s / 86400) + ' days';
        const h = Math.floor(s / 3600), m = Math.floor(s % 3600 / 60), r = s % 60;
        const out = [];
        if (h) out.push(h + ' h');
        if (m) out.push(m + ' min');
        if (r && !h) out.push(r + ' sec');
        return out.join(' ') || '0 sec';
    }
    const ago = s => s < 60 ? 'just now' : duration(s - s % 60) + ' ago';
    // "5 h 40" of a total.
    function hours(s) {
        if (s < 3600) return Math.round(s / 60) + ' min';
        const min = Math.round(s / 60), h = Math.floor(min / 60), m = min % 60;
        return h >= 24 || !m ? Math.round(s / 3600) + ' h' : h + ' h ' + pad(m);
    }
    const grams = g => g.toLocaleString('en-GB') + ' g';
    const number = v => String(Math.round(v * 10) / 10);
    const capital = s => s.charAt(0).toUpperCase() + s.slice(1);
    const ORDINALS = ['first', 'second', 'third', 'fourth', 'fifth', 'sixth', 'seventh', 'eighth', 'ninth', 'tenth'];
    const flushName = n => ORDINALS[n - 1] ? ORDINALS[n - 1] + ' flush' : 'flush ' + n;
    const signal = rssi => rssi >= -60 ? 'Good' : rssi >= -75 ? 'Fair' : 'Weak';
    const bytes = s => new TextEncoder().encode(s).length;
    // The box refuses control characters, line breaks included.
    const oneLine = s => s.replace(/[\x00-\x1f\x7f]+/g, ' ').trim();

    // A setting's value as shown.
    function setting(def, value) {
        switch (def.unit) {
            case '%RH': return number(value) + '%';
            case 'C': return number(value) + ' °C';
            case 's': return value < 120 ? value + ' sec' : duration(value);
            case '%': return value + '%';
            case '0/1': return value ? 'On' : 'Off';
            default: return String(value);
        }
    }
    // The next value up or down: coarser steps for longer times, always within the box's limits.
    function stepped(def, value, dir) {
        let by = def.step;
        const v = dir < 0 ? value - def.step / 2 : value;
        if (def.unit === 's') by = v < 20 ? 1 : v < 120 ? 5 : v < 600 ? 60 : v < 7200 ? 300 : 3600;
        else if (def.unit === '%RH' || def.unit === 'C') by = 1;
        by = Math.max(by, def.step);
        const next = (dir > 0 ? Math.floor(value / by + 1e-6) + 1 : Math.ceil(value / by - 1e-6) - 1) * by;
        return Math.round(Math.min(def.max, Math.max(def.min, next)) * 10) / 10;
    }

    const GROUPS = { tank: 'Water tank', sensor: 'Without a sensor', alerts: 'Alert when', light: 'Status LED' };
    const groupName = g => GROUPS[g] || capital(g.replace(/-/g, ' '));
    // A setting's name where its heading is missing: the event log and the reports.
    const settingName = def => def.group ? groupName(def.group) + ', ' + def.meaning : capital(def.meaning);

    // A threshold and what it sets off stay together, under labels that read as one.
    const PAIRS = [
        ['Slightly dry', 'target', 'Below target', 'topup_pulse', 'mist for'],
        ['Dry', 'dry_below', 'Below', 'dry_pulse', 'mist for'],
        ['Very dry', 'very_dry_below', 'Below', 'emergency_pulse', 'mist for'],
        ['Too dry', 'dry_limit', 'Drier than', 'dry_time', 'for at least']
    ];
    // One heading's settings as blocks of {title, boxed, rows: [{def, label}]}.
    function settingBlocks(defs) {
        const left = new Map(defs.map(d => [d.name, d]));
        const out = [];
        for (const [title, a, aLabel, b, bLabel] of PAIRS) {
            if (!left.has(a) || !left.has(b)) continue;
            out.push({ title, boxed: true, rows: [{ def: left.get(a), label: aLabel }, { def: left.get(b), label: bLabel }] });
            left.delete(a);
            left.delete(b);
        }
        if (left.size) out.push({
            title: out.length && defs[0].group === 'humidity' ? 'After each mist' : '', boxed: false,
            rows: [...left.values()].map(def => ({ def, label: capital(def.meaning) }))
        });
        return out;
    }

    // A reading card's outline: 'bad' outside the alert limits, 'warn' near them, '' says nothing.
    function humidityTone(sensor, defs, grow) {
        if (!grow || sensor.state !== 'ok' || !defs.dry_limit || !defs.dry_below) return '';
        if (sensor.range === 'above') return 'ok';
        const h = sensor.humidity;
        return sensor.range === 'below' || h < defs.dry_limit.value ? 'bad' : h < defs.dry_below.value ? 'warn' : 'ok';
    }
    function temperatureTone(sensor, defs, grow) {
        if (!grow || sensor.state !== 'ok' || !defs.cold_limit || !defs.hot_limit) return '';
        const t = sensor.temperature_c, cold = defs.cold_limit.value, hot = defs.hot_limit.value;
        return t < cold || t > hot ? 'bad' : t <= cold + 1 || t >= hot - 1 ? 'warn' : 'ok';
    }
    // The same in words: colour is never the only sign. The limits themselves are fine.
    function temperatureWords(sensor, defs, grow) {
        const t = sensor.temperature_c;
        const cold = defs.cold_limit && defs.cold_limit.value, hot = defs.hot_limit && defs.hot_limit.value;
        if (t > hot) return 'Too hot';
        if (t < cold) return 'Too cold';
        if (temperatureTone(sensor, defs, grow) === 'warn') return hot - t <= t - cold ? 'Nearly too hot' : 'Nearly too cold';
        return grow ? 'Normal' : '';
    }

    const FAULTS = {
        sensor: 'Sensor failed', tank: 'Water tank probably empty', cold: 'Too cold', hot: 'Too hot',
        dry: 'Too dry', crashes: 'Repeated crashes', storage: 'Saved data damaged'
    };
    const faultName = f => FAULTS[f] || f;

    // The wiring form (PLAN.md "Wiring"). What it starts from: the saved one, or for a new box the
    // suggested pins. Damaged wiring is never replaced by the suggestions.
    function wiringForm(data) {
        const from = data.state === 'set' ? data : data.state === 'unset' ? data.suggested : {};
        const pin = name => from[name] === undefined ? '' : from[name];
        return {
            sensor: from.sensor || data.suggested.sensor, sensor_pin: pin('sensor_pin'), fans_pin: pin('fans_pin'),
            mister_pin: pin('mister_pin'), relay_on: from.relay_on || ''
        };
    }
    const PIN_USES = [['sensor_pin', 'the sensor'], ['fans_pin', 'the fans'], ['mister_pin', 'the mister']];
    // What to say beside each field. What is merely not chosen yet counts only once saving was tried.
    function wiringProblems(form, tried) {
        const out = {};
        for (const [name] of PIN_USES) {
            const other = PIN_USES.find(([n]) => n !== name && form[name] !== '' && form[n] === form[name]);
            if (other) out[name] = 'Also chosen for ' + other[1] + '. Each pin can be used only once.';
            else if (tried && form[name] === '') out[name] = 'Choose a pin.';
        }
        if (tried && !form.relay_on) out.relay_on = 'Choose high or low.';
        return out;
    }
    const wiringChanged = (data, form) => data.state !== 'set' || Object.keys(form).some(k => form[k] !== data[k]);
    // Whether two answers of the box tell of different wirings.
    const wiringMoved = (a, b) => ['state', 'sensor', 'sensor_pin', 'fans_pin', 'mister_pin', 'relay_on'].some(k => a[k] !== b[k]);
    // The box refuses a change while a grow is on, unless there is no wiring to run it by.
    const wiringLocked = state => state.wiring === 'set' && !!(state.grow.on || state.grow.finishing);
    const sensorName = sensor => sensor.toUpperCase();

    // Everything a chart says about time. `chart` is {start, end, clock, dated} as loaded; `now` and
    // `clockSet` are the box's now: unix time, or uptime without a clock. A clock set since loading
    // leaves the two incomparable, and then no age is given.
    function chartAges(chart, now, clockSet, zone) {
        const known = clockSet === chart.clock;
        const since = t => known && now - t >= 60 ? ago(now - t) : '';
        return {
            from: chart.dated ? day(chart.start, zone) : since(chart.start),
            to: known ? since(chart.end) || 'now' : '',
            latest: since(chart.end) || 'Latest',
            // From a day back an age is too coarse to place a dip.
            point: p => !known || p.undated ? 'Time unknown'
                : clockSet && now - p.x >= 86400 ? day(p.x, zone) + ', ' + clock(p.x, zone) : ago(Math.max(0, now - p.x))
        };
    }

    // The fan burst follows every mist and would drown the list; the CSV has it.
    const listed = e => !(e.kind === 'fan-run' && e.reason === 'spread');

    // How an event is marked: its icon (ui.js) and a tone, '' for routine ones.
    const MILD = ['cold', 'hot', 'dry'];
    const ICON_OF = {
        pulse: 'mist', 'fan-run': 'fan', override: 'hand', 'override-end': 'hand', fault: 'warn', 'fault-end': 'check',
        setting: 'settings', harvest: 'grow', outage: 'bolt', boot: 'power', clock: 'clock', refilled: 'status',
        'grow-start': 'grow', 'grow-finish': 'grow', note: 'note'
    };
    const BY_PERSON = ['override', 'override-end', 'setting', 'harvest', 'refilled', 'grow-start', 'grow-finish', 'note'];
    function eventLook(e) {
        const tone = e.kind === 'fault' ? (MILD.includes(e.fault) ? 'warn' : 'bad')
            : e.kind === 'outage' ? 'warn' : e.kind === 'fault-end' ? 'ok'
                : BY_PERSON.includes(e.kind) || e.reason === 'console' ? 'user' : '';
        return { icon: ICON_OF[e.kind] || 'status', tone };
    }

    // `defs`: the settings table by name, once it is there.
    function eventText(e, defs = {}) {
        const out = e.output === 'mister' ? 'Mister' : 'Fans';
        const settingText = (name, v) => defs[name] ? setting(defs[name], v) : String(v);
        const byHand = e.reason === 'console' ? ', by hand over USB' : '';
        let text;
        switch (e.kind) {
            case 'pulse':
                text = (e.reason === 'test-pulse' ? 'Test mist, ' : e.reason === 'fallback-pulse' ? 'Mist without a sensor, ' : 'Mist pulse, ') + duration(e.seconds) + byHand;
                break;
            case 'fan-run':
                text = (e.reason === 'cooling' ? 'Cooling, ' : e.reason === 'fresh-air' ? 'Fresh air, ' : 'Fans, ') + duration(e.seconds) + byHand;
                break;
            case 'override': text = out + ' switched ' + (e.on ? 'on' : 'off') + ' for ' + duration(e.seconds); break;
            case 'override-end': text = out + ' back to automatic'; break;
            case 'fault': text = faultName(e.fault); break;
            case 'fault-end': text = faultName(e.fault) + ': cleared'; break;
            case 'setting':
                text = (defs[e.name] ? settingName(defs[e.name]) : capital(e.name.replace(/_/g, ' '))) + ': changed from ' +
                    settingText(e.name, e.before) + ' to ' + settingText(e.name, e.after) +
                    (e.by === 'telegram' ? ' by ' + (e.who || 'Telegram') : e.by === 'console' ? ' over USB' : '');
                break;
            case 'harvest': text = 'Harvest: ' + flushName(e.flush) + ', ' + grams(e.grams); break;
            case 'outage': text = e.seconds ? 'Power was out for ' + duration(e.seconds) : 'Power was out, length unknown'; break;
            case 'boot': text = 'Sporacus started'; break;
            case 'clock': text = 'Clock set'; break;
            case 'refilled': text = 'Tank refilled'; break;
            case 'grow-start': text = 'Grow started'; break;
            case 'grow-finish': text = 'Grow finished'; break;
            case 'note': text = 'Note added'; break;
            default: text = e.kind;
        }
        return text + (e.fake ? ' (test)' : '');
    }

    // History points -> {x, gap, undated, t, h, fans, mist, flags}; x is unix time, or uptime
    // without a clock. An undated stretch is placed just after what came before it.
    function placePoints(points, bucket, clockKnown) {
        const out = [];
        const place = (p, x, gap, undated) => {
            const [, , , t, , hmin, h, hmax, fans, mist, flags] = p;
            return { x, gap, undated, t: t === null ? null : t / 10, h: h === null ? null : h / 10,
                hmin: hmin === null ? null : hmin / 10, hmax: hmax === null ? null : hmax / 10, fans, mist, flags };
        };
        let lastX = null, lastUp = 0;
        for (const p of points) {
            const [time, up] = p, flags = p[10];
            let x = clockKnown ? time : up;
            const undated = clockKnown && !time;
            if (undated) x = lastX === null ? null : lastX + Math.max(bucket, up - lastUp);
            // Without a clock only the newest boot can be placed.
            if (!clockKnown && lastX !== null && x < lastX) { out.length = 0; lastX = null; }
            if (x === null) continue;
            const gap = lastX === null || (flags & 9) !== 0 || x - lastX > bucket * 2.5;
            out.push(place(p, x, gap, undated));
            lastX = x;
            lastUp = up;
        }
        // Undated ones before the first dated one go right before it.
        const lead = points.findIndex(p => p[0]);
        if (clockKnown && lead > 0 && out.length) {
            let x = out[0].x;
            for (let i = lead - 1; i >= 0; --i) {
                x -= bucket;
                out.unshift(place(points[i], x, false, true));
            }
            out[0].gap = true;
        }
        return out;
    }

    const scale = (from, to, low, high) => v => low + (high - low) * (to === from ? 0.5 : (v - from) / (to - from));
    // An SVG path through [x, y] pairs; a null y or a `gap` starts a new piece.
    function path(list) {
        let d = '', pen = false;
        for (const [x, y, gap] of list) {
            if (y === null) { pen = false; continue; }
            const move = !pen || gap;
            d += (move ? 'M' : 'L') + x.toFixed(1) + ' ' + y.toFixed(1);
            if (move) d += 'h0.01';  // so that a lone point shows
            pen = true;
        }
        return d;
    }
    function humidityAxis(values) {
        const low = Math.min(60, ...values);
        return { low: Math.max(0, Math.floor(low / 10) * 10), high: 100 };
    }
    function temperatureAxis(values) {
        if (!values.length) return { low: 14, high: 26 };
        let low = Math.floor(Math.min(...values) / 2) * 2 - 2, high = Math.ceil(Math.max(...values) / 2) * 2 + 2;
        while (high - low < 12) { high += 2; if (high - low < 12) low -= 2; }
        if ((high - low) % 4) high += 2;
        return { low, high };
    }
    function nearest(sorted, x) {
        let lo = 0, hi = sorted.length - 1;
        while (lo < hi) {
            const mid = (lo + hi) >> 1;
            if (sorted[mid].x < x) lo = mid + 1; else hi = mid;
        }
        return lo > 0 && x - sorted[lo - 1].x < sorted[lo].x - x ? lo - 1 : lo;
    }

    const backoff = attempt => Math.min(15000, 1000 * 2 ** attempt);

    // Follows `next` until the list is whole.
    async function pages(send, cmd, fields, key, cursor) {
        let reply = await send(cmd, fields);
        const all = Object.assign({}, reply, { [key]: reply[key].slice() });
        for (let i = 0; reply.next !== null && reply.next !== undefined && i < 100; ++i) {
            reply = await send(cmd, Object.assign({}, fields, { [cursor]: reply.next }));
            all[key].push(...reply[key]);
        }
        return all;
    }

    // The socket to the box: one request at a time, each with a timeout; reconnects with backoff.
    // Nothing is kept while offline, so nothing old is ever carried out later.
    class Client {
        constructor(options) {
            Object.assign(this, {
                timeout: 10000, silence: 10000, setTimer: (f, ms) => setTimeout(f, ms),
                clearTimer: t => clearTimeout(t), onState() {}, onOpen() {}, onClose() {}
            }, options);
            this.queue = [];
            this.current = null;
            this.id = 0;
            this.attempt = 0;
            this.open = false;
            this.socket = null;
        }
        connect() {
            this.clearTimer(this.retry);
            this.drop();
            const socket = this.socket = this.makeSocket();
            this.watch();
            socket.onopen = () => {
                if (socket !== this.socket) return;
                this.open = true;
                this.watch();
                this.onOpen();
                this.pump();
            };
            socket.onmessage = event => {
                if (socket !== this.socket) return;
                let message;
                try { message = JSON.parse(event.data); } catch (e) { return; }
                this.watch();
                if (message.type === 'state') {
                    this.attempt = 0;
                    this.onState(message);
                } else if (message.type === 'reply') this.answer(message);
            };
            socket.onclose = () => { if (socket === this.socket) this.lost(); };
        }
        // A socket that has said nothing for too long is taken as dead: phones keep half-open ones.
        watch() {
            this.clearTimer(this.watchdog);
            this.watchdog = this.setTimer(() => this.lost(), this.silence);
        }
        drop() {
            const socket = this.socket;
            this.socket = null;
            this.open = false;
            this.clearTimer(this.watchdog);
            if (socket) try { socket.close(); } catch (e) { /* already gone */ }
            const waiting = this.queue.splice(0);
            if (this.current) {
                this.clearTimer(this.current.timer);
                waiting.unshift(this.current);
                this.current = null;
            }
            for (const request of waiting) request.reject(new Error('Lost the box. Check whether it was done.'));
        }
        lost() {
            this.drop();
            this.onClose();
            this.retry = this.setTimer(() => this.connect(), backoff(this.attempt++));
        }
        send(cmd, fields, timeout) {
            return new Promise((resolve, reject) => {
                if (!this.open) return reject(new Error('No connection to the box.'));
                this.queue.push({ cmd, fields, timeout: timeout || this.timeout, resolve, reject });
                this.pump();
            });
        }
        pump() {
            if (this.current || !this.open || !this.queue.length) return;
            const request = this.current = this.queue.shift();
            request.id = ++this.id;
            request.timer = this.setTimer(() => {
                this.current = null;
                request.reject(new Error('The box did not answer in time.'));
                this.pump();
            }, request.timeout);
            this.socket.send(JSON.stringify(Object.assign({ id: request.id, cmd: request.cmd }, request.fields)));
            request.fields = null;  // may hold a password
        }
        answer(reply) {
            const request = this.current;
            if (!request || (reply.id !== undefined && reply.id !== request.id)) return;
            this.clearTimer(request.timer);
            this.current = null;
            if (reply.ok) request.resolve(reply); else request.reject(new Error(reply.error));
            this.pump();
        }
    }

    return {
        MONTHS, parts, clock, day, longDay, dateTime, dateSpan, when, inputDate, dateFromInput,
        duration, ago, hours, grams, number, capital, flushName, signal, bytes, oneLine, setting, stepped,
        faultName, FAULTS, groupName, settingName, settingBlocks,
        humidityTone, temperatureTone, temperatureWords, chartAges, listed, eventLook, eventText, placePoints, scale, path, humidityAxis, temperatureAxis,
        nearest, backoff, pages, Client,
        wiringForm, wiringProblems, wiringChanged, wiringMoved, wiringLocked, sensorName
    };
})();
if (typeof module !== 'undefined') module.exports = Lib;
