'use strict';
// DOM helpers. Text from the box only ever becomes text nodes.
const UI = (() => {
    function add(node, children) {
        for (const c of children.flat(Infinity)) {
            if (c === null || c === undefined || c === false) continue;
            node.append(typeof c === 'object' ? c : document.createTextNode(c));
        }
        return node;
    }
    function set(node, props) {
        for (const [key, value] of Object.entries(props || {})) {
            if (value === undefined || value === null || value === false) continue;
            if (key.startsWith('on')) node.addEventListener(key.slice(2), value);
            else node.setAttribute(key, value === true ? '' : value);
        }
        return node;
    }
    const h = (tag, props, ...children) => add(set(document.createElement(tag), props), children);
    const s = (tag, props, ...children) => add(set(document.createElementNS('http://www.w3.org/2000/svg', tag), props), children);
    const fill = (node, ...children) => { node.textContent = ''; return add(node, children); };
    // Only when changed, so that nothing is re-announced or loses its selection.
    const text = (node, value) => { if (node.textContent !== String(value)) node.textContent = value; };
    const show = (node, yes) => { node.hidden = !yes; };

    const ICONS = {
        status: ['M12 3c3.5 4.2 6 7.3 6 10.5a6 6 0 0 1-12 0C6 10.3 8.5 7.2 12 3z'],
        history: ['M3 17l5-6 4 3 4-7 5 5', 'M3 21h18'],
        grow: ['M4 11c0-4.5 3.6-7 8-7s8 2.5 8 7z', 'M10 11v7a2 2 0 0 0 4 0v-7'],
        settings: ['M4 7h10M18 7h2M4 17h2M10 17h10', [16, 7, 2], [8, 17, 2]],
        fan: [[12, 12, 2], 'M12 10c-3-7 5-8 4-3-.5 2-2 3-4 3zM14 12c7-3 8 5 3 4-2-.5-3-2-3-4zM12 14c3 7-5 8-4 3 .5-2 2-3 4-3zM10 12c-7 3-8-5-3-4 2 .5 3 2 3 4z'],
        mist: ['M4 8c2-2 4-2 6 0s4 2 6 0 3-1.5 4-1M4 13c2-2 4-2 6 0s4 2 6 0 3-1.5 4-1M4 18c2-2 4-2 6 0s4 2 6 0 3-1.5 4-1'],
        warn: ['M12 4l9 16H3z', 'M12 10v5M12 17.5v.5'],
        back: ['M15 5l-7 7 7 7'], go: ['M9 5l7 7-7 7'],
        wifi: ['M3 9c5-5 13-5 18 0M6 13c3.5-3.3 8.5-3.3 12 0M9.5 16.5c1.5-1.3 3.5-1.3 5 0'],
        down: ['M12 4v11M7 11l5 5 5-5M4 20h16'],
        hand: ['M8 13V6a1.5 1.5 0 0 1 3 0v5-6a1.5 1.5 0 0 1 3 0v6-4a1.5 1.5 0 0 1 3 0v8c0 3.5-2 6-5.5 6S7 19 5 14c-.5-1.500 1.5-2 3 1'],
        check: ['M4 13l5 5L20 7'], bolt: ['M13 3L5 14h6l-1 7 8-11h-6z'],
        power: ['M12 3v8M7 6.500a8 8 0 1 0 10 0'], clock: [[12, 12, 9], 'M12 7v5l3 2'],
        chip: ['M7 7h10v10H7z', 'M10 3v4M14 3v4M10 17v4M14 17v4M3 10h4M3 14h4M17 10h4M17 14h4'],
        note: ['M6 3h9l4 4v14H6zM9 11h6M9 15h6']
    };
    function icon(name, size = 22, color = 'currentColor') {
        return s('svg', { 'aria-hidden': 'true', width: size, height: size, viewBox: '0 0 24 24', fill: 'none', stroke: color, 'stroke-width': 1.8, 'stroke-linecap': 'round', 'stroke-linejoin': 'round', class: 'icon' },
            ICONS[name].map(p => typeof p === 'string' ? s('path', { d: p }) : s('circle', { cx: p[0], cy: p[1], r: p[2] })));
    }
    // The S of the mockups' display face, drawn here: the box's page loads nothing from outside.
    const logo = () => s('svg', { 'aria-hidden': 'true', class: 'logo', width: 34, height: 46, viewBox: '0 0 34 46' },
        s('path', { fill: 'currentColor', d: 'M27 5l1 11h-1.4C24.8 9.700 21.3 6.200 16.8 6.200c-3.8 0-6.3 2.200-6.3 5.2 0 3.3 2.6 4.9 8.3 7.500C26 22.200 29 25.700 29 31c0 6.900-5.600 11-13 11-3.6 0-6-1-7.800-1-1 0-1.800.4-2.400 1.300H4.6L4.400 30h1.400c2 6.800 6 10.300 11.200 10.300 4.3 0 7-2.700 7-6.3 0-3.7-2.7-5.8-9-8.600C8.400 22.400 5.4 18.800 5.4 13.700 5.4 7.6 10.3 3.800 16.8 3.800c3.6 0 6 1.200 7.6 1.200.9 0 1.500-.3 1.9-1z' }),
        s('path', { fill: 'none', stroke: 'currentColor', 'stroke-width': 1.4, 'stroke-linecap': 'round', d: 'M5.200 41.5C3 44.500 1.2 44 1 42.200M27 4.500c1.800-2.6 4.400-3 5.6-1.400' }));

    const card = (props, ...children) => h('section', Object.assign({}, props, { class: 'card ' + ((props && props.class) || '') }), children);
    const heading = (title, right) => h('div', { class: 'h2row' }, h('h2', null, title), right);
    const muted = (...children) => h('div', { class: 'muted' }, children);
    const button = (label, onclick, props) => h('button', Object.assign({ type: 'button' }, props, { class: 'btn ' + ((props && props.class) || ''), onclick }), label);
    // A button that cannot be pressed again while what it started is under way.
    function action(label, run, props) {
        const node = button(label, async () => {
            // Run first: what opens a sheet must still find the focus here.
            const running = run();
            node.disabled = true;
            try { await running; } finally { node.disabled = false; }
        }, props);
        return node;
    }
    const link = (href, label, props) => h('a', Object.assign({ href }, props), label);
    let ids = 0;
    function field(label, props, tag = 'input') {
        const id = 'f' + ++ids;
        const input = h(tag, Object.assign({ id, autocomplete: 'off' }, props));
        return { input, node: h('div', { class: 'field' }, h('label', { for: id }, label), input) };
    }
    const toggle = (name, on, onchange) => h('button', { type: 'button', role: 'switch', class: 'switch', 'aria-label': name, 'aria-checked': String(!!on), onclick: e => onchange(e.currentTarget.getAttribute('aria-checked') !== 'true') }, h('span', null, h('span')));

    const holder = () => document.getElementById('sheet');
    let closeSheet = null;
    // A panel from the bottom; `build(close)` gives its content.
    function sheet(title, build) {
        close();
        const before = document.activeElement;
        const panel = h('div', { class: 'panel', role: 'dialog', 'aria-modal': 'true', 'aria-label': title, tabindex: '-1' }, h('h2', null, title));
        const back = h('div', { class: 'backdrop', onclick: e => { if (e.target === back) close(); } }, panel);
        const keys = e => {
            if (e.key === 'Escape') close();
            if (e.key !== 'Tab') return;
            const all = [...panel.querySelectorAll('a[href],button:not([disabled]),input,textarea,select')];
            const first = all[0], last = all[all.length - 1];
            if (e.shiftKey && (document.activeElement === first || document.activeElement === panel)) { e.preventDefault(); last.focus(); }
            else if (!e.shiftKey && document.activeElement === last) { e.preventDefault(); first.focus(); }
        };
        closeSheet = () => {
            document.removeEventListener('keydown', keys);
            back.remove();
            document.body.classList.remove('locked');
            for (const id of ['app', 'nav']) document.getElementById(id).inert = false;
            if (before && before.isConnected) before.focus();
        };
        // For what finishes late: never closes a sheet opened since.
        const own = closeSheet;
        add(panel, [build(() => { if (closeSheet === own) close(); })]);
        holder().append(back);
        document.body.classList.add('locked');
        for (const id of ['app', 'nav']) document.getElementById(id).inert = true;
        document.addEventListener('keydown', keys);
        panel.focus();
    }
    function close() {
        const run = closeSheet;
        closeSheet = null;
        if (run) run();
    }
    // Tells whether the sheet open now still is: what was cancelled must not go ahead.
    const hold = () => { const mine = closeSheet; return () => closeSheet === mine; };
    const errorLine = () => h('div', { class: 'error', role: 'alert' });
    // A sheet with an action: stays open and says why when it fails.
    function form(title, content, label, run, props) {
        sheet(title, done => {
            const error = errorLine();
            const go = h('button', Object.assign({ type: 'submit' }, props, { class: 'btn ' + ((props && props.class) || 'green') }), label);
            return h('form', {
                class: 'stack', novalidate: true, onsubmit: async e => {
                    e.preventDefault();
                    go.disabled = true;
                    error.textContent = '';
                    try { await run(); done(); } catch (failure) { error.textContent = failure.message; go.disabled = false; }
                }
            }, content, error, h('div', { class: 'split' }, button('Cancel', done), go));
        });
    }
    // Confirmation in the page; `word` has to be typed first.
    function confirm(title, message, label, run, options = {}) {
        let gate = null;
        const content = [h('p', null, message), options.extra];
        if (options.word) {
            gate = field('Type ' + options.word + ' to confirm', { autocapitalize: 'characters', spellcheck: 'false' });
            content.push(gate.node);
        }
        form(title, content, label, () => {
            if (gate && gate.input.value.trim() !== options.word) return Promise.reject(new Error('Type ' + options.word + ' first.'));
            return run();
        }, { class: 'danger' });
    }

    let noticeTimer;
    function notice(message, bad) {
        const node = document.getElementById('notice');
        node.textContent = message;
        node.className = bad ? 'bad' : '';
        node.hidden = !message;
        clearTimeout(noticeTimer);
        if (message) noticeTimer = setTimeout(() => { node.hidden = true; }, bad ? 8000 : 4000);
    }

    return { h, s, fill, text, show, icon, logo, card, heading, muted, button, action, link, field, toggle, sheet, form, confirm, close, hold, errorLine, notice };
})();
