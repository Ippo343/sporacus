'use strict';
// What the charts share.
const Charts = {
    // Grid, tick labels, the sensor's untrusted zones and the target, behind a chart of viewBox
    // width 326 whose plot spans x 30..right and y 8..8+height.
    frame({ axis, ticks, height, trusted, target, right = 322 }) {
        const { s } = UI;
        const y = Lib.scale(axis.low, axis.high, 8 + height, 8);
        const out = [];
        const zone = (from, to, label, labelY) => {
            out.push(s('rect', { class: 'zone', x: 30, y: y(to), width: right - 30, height: y(from) - y(to) }),
                s('text', { x: right - 4, y: labelY, 'text-anchor': 'end' }, label));
        };
        if (trusted && trusted.trusted_max < axis.high) zone(trusted.trusted_max, axis.high, 'above sensor range', 20);
        if (trusted && trusted.trusted_min > axis.low) zone(axis.low, trusted.trusted_min, 'below sensor range', y(axis.low) - 4);
        for (const v of [...new Set([axis.low, ...ticks])]) {
            out.push(s('path', { class: 'grid', d: 'M30 ' + y(v) + 'H' + right }),
                s('text', { class: 'ytick', x: 24, y: y(v) + 4, 'text-anchor': 'end' }, String(v)));
        }
        if (target !== undefined && target !== null) out.push(s('path', { class: 'target', d: 'M30 ' + y(target) + 'H' + right }));
        return out;
    },
    // Dashed verticals with a label each; a label too near an earlier one is left out.
    marks(list, x, bottom, labelY) {
        const { s } = UI;
        const taken = [], out = [];
        for (const m of list) {
            const at = x(m.x);
            if (at < 30 || at > 322) continue;
            out.push(s('path', { class: 'mark', d: 'M' + at.toFixed(1) + ' 8V' + bottom }));
            const mid = Math.min(294, Math.max(58, at));
            if (m.label && taken.every(t => Math.abs(t - mid) > 62)) {
                taken.push(mid);
                out.push(s('text', { class: 'marktext', x: mid, y: labelY, 'text-anchor': 'middle' }, m.label));
            }
        }
        return out;
    }
};
