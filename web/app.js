'use strict';
// Connection, shared data and the router. A page is {title(), sub(), back?, nav, el, update?, data?, reload?}.
const App = (() => {
    const app = { state: null, stateAt: 0, connected: false, settings: null, defs: {}, diary: null, reports: null, pages: {} };
    let page = null, offlineTimer, staleTimer, fresh = false;
    const seen = {};

    const socketUrl = () => 'ws://' + location.host + '/ws';
    const client = new Lib.Client({ makeSocket: () => new WebSocket(socketUrl()), onOpen: opened, onState: received, onClose: offline });
    app.send = (cmd, fields, timeout) => client.send(cmd, fields, timeout);
    // A command whose failure only needs saying.
    app.cmd = async (cmd, fields, done) => {
        try {
            await app.send(cmd, fields);
            UI.notice(done || '');
            return true;
        } catch (e) {
            UI.notice(e.message, true);
            return false;
        }
    };
    app.zone = () => app.state ? app.state.net.zone : '';
    // A history request with up to `more` further pages of the same range.
    app.history = async (fields, more, wanted = () => true) => {
        let reply = await app.send('history', fields, 15000);
        const points = reply.points.slice();
        for (let i = 0; reply.next && i < more && wanted(); ++i) {
            reply = await app.send('history', Object.assign({}, fields, { tier: reply.tier, from: reply.from, to: reply.to, next: reply.next }), 15000);
            points.push(...reply.points);
        }
        return Object.assign({}, reply, { points });
    };
    app.downloadHint = () => app.state.net.ap ? UI.muted('If nothing downloads, open http://' + app.state.net.ip + ' in your browser.') : null;

    // Shared reads: one under way at a time, asked again if it changed meanwhile.
    function shared(name, read) {
        let running = null, again = false;
        const load = () => {
            if (running) { again = true; return running; }
            running = read().then(value => {
                app[name] = value;
                if (name === 'settings') app.defs = Object.fromEntries(value.map(d => [d.name, d]));
                emit(name);
            }).catch(e => emit(name, e)).finally(() => {
                running = null;
                if (again && client.open) { again = false; load(); }
            });
            return running;
        };
        return load;
    }
    app.loadSettings = shared('settings', async () => (await Lib.pages(app.send, 'settings', {}, 'settings', 'from')).settings);
    app.loadDiary = shared('diary', () => Lib.pages(app.send, 'diary', {}, 'entries', 'after'));
    app.loadReports = shared('reports', () => app.send('reports'));
    const emit = (what, error) => { if (page && page.data) page.data(what, error); header(); };

    function changed(key, value) {
        const same = seen[key] === value;
        seen[key] = value;
        return !same;
    }

    function opened() {
        fresh = true;
        for (const key of Object.keys(seen)) delete seen[key];
        app.send('time', { unix: Math.floor(Date.now() / 1000) }).catch(() => {});
    }

    function received(state) {
        const first = fresh;
        fresh = false;
        app.state = state;
        app.stateAt = Date.now();
        app.connected = true;
        online();
        clearTimeout(staleTimer);
        staleTimer = setTimeout(offline, 5000);
        // Only when the box has none: a passing phone must not move a box set up elsewhere.
        if (first && !state.net.zone) app.useZone().catch(() => {});
        const grow = state.grow;
        if (changed('rev', state.settings_rev)) app.loadSettings();
        // Finishing too: replacing the oldest of a full set leaves the count as it was.
        if (changed('reports', [state.reports, grow.finishing].join())) app.loadReports();
        if (changed('grow', [grow.on, grow.start, grow.grams, grow.flush, grow.finishing].join())) app.loadDiary();
        if (changed('net', [state.net.state, state.net.saved, state.net.ap, state.net.network].join())) emit('net');
        if (first && page && page.reload) page.reload();
        if (!page) route();
        if (page.update) page.update(state);
        header();
    }
    app.useZone = () => app.send('timezone', { zone: Intl.DateTimeFormat().resolvedOptions().timeZone || '' });

    function offline() {
        app.connected = false;
        document.body.classList.add('stale');
        // Nothing is operated on the strength of old values.
        document.getElementById('main').inert = true;
        const node = document.getElementById('offline');
        node.hidden = false;
        const say = () => {
            UI.text(node, 'No answer from the box. Trying again.' + (app.state ? ' What you see is from ' + Lib.ago((Date.now() - app.stateAt) / 1000) + '.' : ''));
        };
        say();
        clearInterval(offlineTimer);
        offlineTimer = setInterval(say, 10000);
    }
    function online() {
        document.body.classList.remove('stale');
        document.getElementById('main').inert = false;
        document.getElementById('offline').hidden = true;
        clearInterval(offlineTimer);
    }

    const NAV = [['Status', 'status'], ['History', 'history'], ['Grow', 'grow'], ['Settings', 'settings']];
    function header() {
        if (!page) return;
        UI.text(document.getElementById('title'), page.title());
        UI.text(document.getElementById('subtitle'), page.sub ? page.sub() : '');
    }
    function route() {
        if (!app.state) return;
        let [name, arg] = location.hash.slice(1).split('/');
        const net = app.state.net;
        // The captive portal of a box nobody has set up yet.
        if (!name && net.ap && !net.saved) name = 'connection';
        const make = Object.prototype.hasOwnProperty.call(app.pages, name) ? app.pages[name] : app.pages.status;
        UI.close();
        if (page && page.leave) page.leave();
        page = make(arg);
        const lead = document.getElementById('lead');
        UI.fill(lead, page.back
            ? UI.link('#' + page.back, UI.icon('back'), { class: 'btn square', 'aria-label': 'Back' })
            : UI.logo());
        const nav = document.getElementById('nav');
        nav.hidden = false;
        UI.fill(nav, NAV.map(([label, id]) => UI.link('#' + id,
            [UI.icon(id), label], { 'aria-current': id === page.nav ? 'page' : null })));
        UI.fill(document.getElementById('main'), page.el);
        if (page.data) for (const what of ['settings', 'diary', 'reports', 'net']) if (what === 'net' || app[what]) page.data(what);
        if (page.update) page.update(app.state);
        header();
        window.scrollTo(0, 0);
    }

    app.start = () => {
        window.addEventListener('hashchange', () => { route(); document.getElementById('main').focus({ preventScroll: true }); });
        document.addEventListener('visibilitychange', () => {
            if (document.visibilityState !== 'visible') return;
            // A phone that slept: do not sit out the backoff, nor trust an old socket.
            if (!client.open || Date.now() - app.stateAt > 5000) { client.attempt = 0; client.connect(); }
        });
        client.connect();
    };
    return app;
})();
