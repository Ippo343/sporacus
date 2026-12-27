'use strict';
// The Hardware page against a box and a document that are both pretend.
const test = require('node:test');
const assert = require('node:assert');
const fs = require('node:fs');
const vm = require('node:vm');
const Lib = require('../../web/lib.js');

// As much of a DOM as web/ui.js asks for.
class Element {
    constructor(tag, words = '') {
        this.tag = tag;
        this.words = words;
        this.kids = [];
        this.attrs = {};
        this.listeners = {};
        const classes = new Set();
        this.classList = { toggle: (c, on) => on ? classes.add(c) : classes.delete(c), add: c => classes.add(c), remove: c => classes.delete(c) };
    }
    append(...nodes) { for (const n of nodes) { n.parent = this; this.kids.push(n); } }
    remove() { this.parent.kids.splice(this.parent.kids.indexOf(this), 1); }
    setAttribute(key, value) { this.attrs[key] = value; }
    addEventListener(type, run) { this.listeners[type] = run; }
    focus() {}
    querySelectorAll() { return []; }
    get textContent() { return this.words + this.kids.map(k => k.textContent).join(''); }
    set textContent(value) { this.words = String(value); this.kids = []; }
    all(tag) { return (this.tag === tag ? [this] : []).concat(...this.kids.map(k => k.all(tag))); }
}

const suggested = { sensor: 'dht11', sensor_pin: 4, fans_pin: 5, mister_pin: 6 };
const choices = { suggested, sensors: ['dht11'], allowed_pins: [4, 5, 6, 7, 8, 9] };
const unwired = Object.assign({ state: 'unset', sensor: null, sensor_pin: null, fans_pin: null, mister_pin: null, relay_on: null }, choices);
const wired = Object.assign({ state: 'set', sensor: 'dht11', sensor_pin: 7, fans_pin: 8, mister_pin: 9, relay_on: 'low' }, choices);
const idle = { wiring: 'unset', grow: { on: false, finishing: false } };

const settle = () => new Promise(setImmediate);

async function open(answer) {
    const ids = { sheet: new Element('div'), app: new Element('div'), nav: new Element('nav'), notice: new Element('div') };
    const box = { answer, sent: [] };
    const App = {
        pages: {}, connected: true, state: idle,
        send: async (cmd, fields) => {
            box.sent.push([cmd, fields]);
            return box.answer;
        }
    };
    const context = vm.createContext({
        App, Lib, setTimeout: () => 0, clearTimeout: () => {},
        document: {
            createElement: tag => new Element(tag), createElementNS: (ns, tag) => new Element(tag),
            createTextNode: words => new Element('#text', String(words)), getElementById: id => ids[id],
            body: new Element('body'), addEventListener: () => {}, removeEventListener: () => {}
        }
    });
    for (const name of ['ui.js', 'hardware.js']) vm.runInContext(fs.readFileSync(__dirname + '/../../web/' + name, 'utf8'), context);
    const page = App.pages.hardware();
    page.data('net');
    await settle();
    const body = page.el[1];
    const button = words => body.all('button').find(b => b.textContent === words);
    return {
        page, body, box, app: App, notice: ids.notice,
        sheet: ids.sheet,
        pins: () => body.all('select').slice(1).map(s => s.value),
        choose(index, pin) {
            const select = body.all('select')[index];
            select.value = String(pin);
            select.listeners.change({ target: select });
        },
        press: words => button(words).listeners.click(),
        async confirm() {
            await ids.sheet.all('form')[0].listeners.submit({ preventDefault: () => {} });
        },
        async reconnect(state, data) {
            App.state = state;
            box.answer = data;
            page.reload();
            page.update(state);
            await settle();
        }
    };
}

const sets = hardware => hardware.box.sent.filter(([cmd]) => cmd === 'wiring_set');

test('a confirmed wiring is sent', async () => {
    const hw = await open(unwired);
    hw.press('Low signal');
    hw.press('Save');
    await hw.confirm();
    assert.equal(sets(hw).length, 1);
});

// The sheet's read is answered only once Cancel has been pressed.
for (const [what, reply] of [['the same wiring', unwired], ['another wiring', wired]])
    test('Cancel while the box is being read cancels, answered with ' + what, async () => {
        const hw = await open(unwired);
        hw.press('Low signal');
        hw.press('Save');
        let release;
        hw.box.answer = new Promise(resolve => { release = resolve; });
        const confirmed = hw.confirm();
        hw.sheet.all('button').find(b => b.textContent === 'Cancel').listeners.click();
        const sent = hw.box.sent.length;
        release(reply);
        await confirmed;
        assert.equal(hw.box.sent.length, sent);  // neither saved nor read again
        assert.equal(hw.notice.textContent, '');
    });

test('nothing is sent if the box was wired while the sheet was open', async () => {
    const hw = await open(unwired);
    hw.press('Low signal');
    hw.press('Save');
    hw.box.answer = wired;
    await hw.confirm();
    assert.equal(sets(hw).length, 0);
    assert.equal(hw.sheet.textContent, '');
    assert.match(hw.notice.textContent, /Nothing was saved/);
});

test('nothing is sent if a grow locked the wiring while the sheet was open', async () => {
    const hw = await open(wired);
    hw.press('Save');
    hw.app.state = { wiring: 'set', grow: { on: true, finishing: false } };
    await hw.confirm();
    assert.equal(sets(hw).length, 0);
    assert.equal(hw.sheet.textContent, '');
    assert.match(hw.notice.textContent, /Nothing was saved/);
});

test('a box that became wired and locked while away is drawn', async () => {
    const hw = await open(unwired);
    await hw.reconnect({ wiring: 'set', grow: { on: true, finishing: false } }, wired);
    assert.match(hw.body.textContent, /A grow is on/);
    assert.match(hw.body.textContent, /GPIO 9/);
});

test('a reconnect keeps what was chosen and not saved', async () => {
    const hw = await open(unwired);
    hw.choose(1, 7);
    hw.press('Low signal');
    await hw.reconnect(idle, Object.assign({}, unwired));
    assert.deepEqual(hw.pins(), ['7', '5', '6']);
    assert.equal(hw.notice.textContent, '');
    hw.press('Save');
    await hw.confirm();
    assert.equal(sets(hw)[0][1].sensor_pin, 7);
    assert.equal(sets(hw)[0][1].relay_on, 'low');
});

test('a reconnect to a changed wiring shows that one and says so', async () => {
    const hw = await open(unwired);
    hw.choose(1, 4);
    await hw.reconnect(Object.assign({}, idle, { wiring: 'set' }), wired);
    assert.deepEqual(hw.pins(), ['7', '8', '9']);
    assert.match(hw.notice.textContent, /has changed/);
});
