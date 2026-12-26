'use strict';
// Pure logic, no DOM: the browser gets it as Lib, the tests require() it.
const Lib = (() => {
    const MONTHS = ['January', 'February', 'March', 'April', 'May', 'June', 'July', 'August',
        'September', 'October', 'November', 'December'];
    const pad = n => String(n).padStart(2, '0');

    // Calendar fields of a unix time in the box's zone; the phone's own when none is set.
    function parts(t, zone) {
        const date = new Date(t * 1000);
        if (zone) {
            try {
                const out = {};
                for (const p of new Intl.DateTimeFormat('en-GB', {
                    timeZone: zone, hourCycle: 'h23', year: 'numeric', month: 'numeric',
                    day: 'numeric', hour: 'numeric', minute: 'numeric'
                }).formatToParts(date)) out[p.type] = +p.value;
                return { y: out.year, m: out.month, d: out.day, H: out.hour % 24, M: out.minute };
            } catch (e) { /* a zone this browser does not know */ }
        }
        return { y: date.getFullYear(), m: date.getMonth() + 1, d: date.getDate(), H: date.getHours(), M: date.getMinutes() };
    }
    const clock = (t, zone) => { const p = parts(t, zone); return pad(p.H) + ':' + pad(p.M); };
    const dateTime = (t, zone) => { const p = parts(t, zone); return p.d + ' ' + MONTHS[p.m - 1].slice(0, 3) + ' ' + p.y + ', ' + clock(t, zone); };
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
    const number = v => String(Math.round(v * 10) / 10);
    const capital = s => s.charAt(0).toUpperCase() + s.slice(1);
    const ORDINALS = ['first', 'second', 'third', 'fourth', 'fifth', 'sixth', 'seventh', 'eighth', 'ninth', 'tenth'];
    const flushName = n => ORDINALS[n - 1] ? ORDINALS[n - 1] + ' flush' : 'flush ' + n;
    const signal = rssi => rssi >= -60 ? 'Good' : rssi >= -75 ? 'Fair' : 'Weak';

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

    const FAULTS = {
        sensor: 'Sensor failed', tank: 'Water tank probably empty', cold: 'Too cold', hot: 'Too hot',
        dry: 'Too dry', crashes: 'Repeated crashes', storage: 'Saved data damaged'
    };
    // History points -> {x, gap, undated, t, h, fans, mist, flags}; x is unix time, or uptime
    // without a clock. An undated stretch is placed just after what came before it.
    function placePoints(points, bucket, clockKnown) {
        const out = [];
        let lastX = null, lastUp = 0;
        for (const p of points) {
            const [time, up, , t, , hmin, h, hmax, fans, mist, flags] = p;
            let x = clockKnown ? time : up;
            const undated = clockKnown && !time;
            if (undated) x = lastX === null ? null : lastX + Math.max(bucket, up - lastUp);
            // Without a clock only the newest boot can be placed.
            if (!clockKnown && lastX !== null && x < lastX) { out.length = 0; lastX = null; }
            if (x === null) continue;
            const gap = lastX === null || (flags & 9) !== 0 || x - lastX > bucket * 2.5;
            out.push({ x, gap, undated, t: t === null ? null : t / 10, h: h === null ? null : h / 10,
                hmin: hmin === null ? null : hmin / 10, hmax: hmax === null ? null : hmax / 10, fans, mist, flags });
            lastX = x;
            lastUp = up;
        }
        // Undated ones before the first dated one go right before it.
        const lead = points.findIndex(p => p[0]);
        if (clockKnown && lead > 0 && out.length) {
            let x = out[0].x;
            for (let i = lead - 1; i >= 0; --i) {
                x -= bucket;
                const [, , , t, , hmin, h, hmax, fans, mist, flags] = points[i];
                out.unshift({ x, gap: false, undated: true, t: t === null ? null : t / 10, h: h === null ? null : h / 10,
                    hmin: hmin === null ? null : hmin / 10, hmax: hmax === null ? null : hmax / 10, fans, mist, flags });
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
        MONTHS, parts, clock, dateTime, duration, ago, number, capital, flushName, signal, setting,
        stepped, FAULTS, placePoints, scale, path, humidityAxis, backoff, pages, Client
    };
})();
if (typeof module !== 'undefined') module.exports = Lib;
