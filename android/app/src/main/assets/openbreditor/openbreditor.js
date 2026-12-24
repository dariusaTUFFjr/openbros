// OpenBreditor, the page. What it shows comes from the running game (openbreditor.nut), so it needs no list of any
// mod's content. A part that a mod breaks shows a note, and the others go on working.
(function () {
    'use strict';
    if (window.OpenBreditor) window.OpenBreditor.close(true);

    var GFX = 'coui://gfx/', ITEMS = GFX + 'ui/items/', ICONS = GFX + 'ui/icons/';
    var screen = {
        mSQHandle: null,
        isConnected: function () { return this.mSQHandle !== null; },
        onConnection: function (handle) { this.mSQHandle = handle; },
        onDisconnection: function () { this.mSQHandle = null; }
    };

    var root = null, roster, page, S = null, sheets = [], saveName = '';
    var known = { items: null, skills: null, perks: null }; // the same for the whole session
    var TABS = [['gear', 'Gear'], ['stats', 'Attributes'], ['traits', 'Traits'], ['perks', 'Perks'], ['look', 'Looks'], ['more', 'More']];

    // ---- Asking the game ----

    var queue = Promise.resolve();
    function ask(op, args) {
        var request = Object.assign({ op: op }, args);
        var answer = queue.then(function () {
            return new Promise(function (done, fail) {
                if (!screen.isConnected()) { fail(new Error('OpenBreditor could not connect to the game. Another mod may be in the way.')); return; }
                var timer = setTimeout(function () { fail(new Error('The game did not answer.')); }, 15000);
                window.SQ.call(screen.mSQHandle, 'request', request, function (r) {
                    clearTimeout(timer);
                    if (r && r.ok) { done(r.data); return; }
                    var e = new Error(r && r.error || 'The game refused this.');
                    e.id = r && r.id;
                    fail(e);
                });
            });
        });
        queue = answer.catch(function () {});
        return answer;
    }

    // ---- Building blocks ----

    function el(name, props) {
        var parts = name.split('.'), e = document.createElement(parts[0] || 'div');
        e.className = parts.slice(1).join(' ');
        for (var k in props || {}) if (props[k] !== undefined) { if (k in e) e[k] = props[k]; else e.setAttribute(k, props[k]); }
        [].concat.apply([], [].slice.call(arguments, 2)).forEach(function (c) {
            if (c !== null && c !== undefined && c !== false) e.appendChild(typeof c === 'object' ? c : document.createTextNode(c));
        });
        return e;
    }
    function img(src, cls) { return el('img' + (cls ? '.' + cls : ''), { src: src, draggable: false, loading: 'lazy' }); }
    function button(text, click, cls) { return el('div.b' + (cls ? '.' + cls : ''), { onclick: click }, el('span', null, text)); }
    function fill(parent) {
        while (parent.firstChild) parent.removeChild(parent.firstChild);
        for (var i = 1; i < arguments.length; ++i) [].concat(arguments[i]).forEach(function (c) { if (c) parent.appendChild(c); });
        return parent;
    }
    // Texts of the game have marks for colours, links and pictures.
    function text(t) {
        var out = el('span'), color = null;
        String(t || '').split(/(\[img\][^\[]*\[\/img\]|\[[^\]]*\]|\n|<br\s*\/?>)/).forEach(function (p) {
            var m = /^\[color=([#\w]+)\]$/.exec(p);
            var picture = /^\[img\](?:coui:\/\/)?(?:gfx\/)?(.*)\[\/img\]$/.exec(p);
            if (picture) out.appendChild(img(GFX + picture[1], 'inline'));
            else if (m) color = m[1];
            else if (p === '[/color]') color = null;
            else if (p === '\n' || /^<br/.test(p)) out.appendChild(el('br'));
            else if (p && !/^\[\/?[^\]]*\]$/.test(p)) {
                var s = el('span', null, p.replace(/^\{|\}$/g, ''));
                if (color) s.style.color = /^#[0-9a-f]{6}$/i.test(color) ? lighter(color) : color;
                out.appendChild(s);
            }
        });
        return out;
    }
    function lighter(color) { // the game's colours are for its bright paper
        var n = parseInt(color.slice(1), 16);
        return 'rgb(' + [n >> 16, n >> 8 & 255, n & 255].map(function (c) { return Math.round(110 + c * 0.57); }).join(',') + ')';
    }
    function words(key) { return key.replace(/^Is(?=[A-Z])/, '').replace(/_/g, ' ').replace(/([a-z\d])([A-Z])/g, '$1 $2'); }
    function plain(t) { return String(t || '').replace(/\[[^\]]*\]/g, '').replace(/\s+/g, ' '); }

    // A number with - and +, which repeat while held, and to type into.
    function number(value, set, opt) {
        opt = opt || {};
        var min = opt.min === undefined ? -Infinity : opt.min, max = opt.max === undefined ? Infinity : opt.max, step = opt.step || 1;
        var sent = value, timer = null, hold = null;
        var show = function (v) { return opt.float ? String(Math.round(v * 1000) / 1000) : String(v); };
        var field = el('input', { type: 'text', inputMode: opt.float ? 'decimal' : 'numeric', value: show(value) });
        function commit(later) {
            clearTimeout(timer);
            timer = setTimeout(function () {
                if (value === sent) return;
                var v = sent = value;
                set(v);
            }, later ? 350 : 0);
        }
        function change(by) {
            value = Math.min(max, Math.max(min, Math.round((value + by) * 1000) / 1000));
            field.value = show(value);
            commit(true);
        }
        field.onchange = field.onblur = function () {
            var v = opt.float ? parseFloat(field.value) : parseInt(field.value, 10);
            if (!isNaN(v)) value = Math.min(max, Math.max(min, v));
            field.value = show(value);
            commit(false);
        };
        field.onkeydown = function (e) { if (e.key === 'Enter' || e.keyCode === 13) field.blur(); };
        function side(sign, by) {
            var b = button(sign, function () { if (!b.repeated) change(by); b.repeated = false; });
            var stop = function () { clearTimeout(hold); document.removeEventListener('mouseup', stop); };
            b.onmousedown = function () {
                b.repeated = false;
                stop();
                document.addEventListener('mouseup', stop);
                var n = 0;
                (function again(wait) {
                    hold = setTimeout(function () {
                        if (!b.isConnected) return;
                        b.repeated = true;
                        change(by * (++n > 40 ? 10 : n > 15 ? 5 : 1));
                        again(80);
                    }, wait);
                })(420);
            };
            b.onmouseleave = stop;
            return b;
        }
        return el('div.step', null, side('−', -step), field, side('+', step));
    }
    function toggle(value, set) {
        var s = el('div.switch' + (value ? '.on' : ''), { onclick: function () { value = !value; s.classList.toggle('on', value); set(value); } }, el('i'));
        return s;
    }
    function textField(value, set, area) {
        var f = el(area ? 'textarea' : 'input', { value: value, spellcheck: false });
        f.onchange = f.onblur = function () { if (f.value !== value) { value = f.value; set(value); } };
        if (!area) f.onkeydown = function (e) { if (e.keyCode === 13) f.blur(); };
        return f;
    }
    function searchField(hint, set) {
        var f = el('input', { placeholder: hint, spellcheck: false }), timer;
        f.oninput = function () { clearTimeout(timer); timer = setTimeout(function () { set(f.value.trim().toLowerCase()); }, 150); };
        f.onkeydown = function (e) { if (e.keyCode === 13) f.blur(); };
        return f;
    }
    // One small button that goes through the ways to sort. The choice stays for both pages.
    var SORTS = [['tier', 'Tier'], ['group', 'Group'], ['name', 'A-Z']], sorted = 'tier';
    function sortButton(show) {
        var b = button('', function () {
            sorted = SORTS[(SORTS.map(function (s) { return s[0]; }).indexOf(sorted) + 1) % SORTS.length][0];
            name(); show();
        }, 'chip');
        function name() { b.firstChild.textContent = 'By ' + SORTS.filter(function (s) { return s[0] === sorted; })[0][1]; }
        name();
        return b;
    }
    // The list in order, with a heading wherever another tier or group begins.
    function inSections(list, tierName) {
        function key(x) { return sorted === 'tier' ? [x.rank === undefined ? x.tier : x.rank, ''] : sorted === 'group' ? [x.group ? 0 : 1, x.group || ''] : [0, '']; }
        var order = list.slice().sort(function (a, b) {
            var p = key(a), q = key(b);
            return p[0] - q[0] || (p[1] < q[1] ? -1 : p[1] > q[1] ? 1 : 0) || (sorted === 'group' ? (a.rank || a.tier || 0) - (b.rank || b.tier || 0) || 0 : 0) || (a.name < b.name ? -1 : 1);
        });
        if (sorted === 'name') return order;
        var out = [], last = null;
        order.forEach(function (x) {
            var title = sorted === 'tier' ? tierName(x) : x.group || 'Other';
            if (title !== last) out.push({ heading: last = title });
            out.push(x);
        });
        return out;
    }

    // Long lists grow while they are scrolled.
    function lazyList(box, list, draw) {
        box.scrollTop = 0;
        fill(box);
        var at = 0;
        function more() {
            for (var end = Math.min(list.length, at + 70); at < end; ++at) box.appendChild(draw(list[at]));
        }
        more();
        box.onscroll = function () { if (at < list.length && box.scrollTop + box.clientHeight * 2 > box.scrollHeight) more(); };
    }

    var toastTimer;
    function toast(message, bad) {
        if (!root) return;
        [].forEach.call(root.querySelectorAll('.toast'), function (t) { t.remove(); });
        var t = el('div.toast' + (bad ? '.bad' : ''), null, el('div.t', null, message));
        root.appendChild(t);
        clearTimeout(toastTimer);
        toastTimer = setTimeout(function () { t.remove(); }, bad ? 6000 : 2200);
    }
    function sheet(title, icon, content, buttons) {
        var veil = el('div.veil', { onclick: function (e) { if (e.target === veil) closeSheet(); } },
            el('div.sheet', null,
                el('div.row', null, icon, el('h1', { style: 'padding:0;white-space:normal;flex:1' }, title), button('✕', closeSheet, 'sq')),
                el('div.scroll', null, content),
                buttons.length ? el('div.btns', null, buttons) : null));
        root.appendChild(veil);
        sheets.push(veil);
        return veil;
    }
    function closeSheet() { var s = sheets.pop(); if (s) s.remove(); return !!s; }
    function confirm(title, message, yes, action) {
        sheet(title, null, el('div.t', null, message), [button(yes, function () { closeSheet(); action(); }, 'main')]);
    }

    // ---- State ----

    function bro() { return S.bro; }
    function here() { return S && S.id; }
    function fail(e) {
        console.warn('OpenBreditor: ' + e.message);
        toast(e.message, true);
    }

    function loadState() {
        return ask('state').then(function (s) {
            S.bros = s.bros; S.company = s.company; S.undo = s.undo; S.slots = s.slots;
            if (!s.bros.some(function (b) { return b.id === S.id; })) S.id = s.bros[0].id;
            drawRoster();
            root.querySelector('.undo').classList.toggle('off', !S.undo);
        });
    }
    function loadBro() {
        return Promise.all([ask('bro', { id: S.id }), ask('stash')]).then(function (r) {
            S.bro = r[0]; S.stash = r[1];
            if (S.bro.problems.length) console.warn('OpenBreditor: ' + S.bro.problems.join('; '));
        });
    }
    // After every edit all is asked for again: one number can change others, in ways only the game and its mods know.
    function reload(keep) {
        return loadState().then(loadBro).then(function () { draw(keep); }).catch(fail);
    }
    function edit(op, args, message) {
        S.changed = true;
        return ask(op, Object.assign({ id: S.id }, args)).then(function (id) {
            if (typeof id === 'number') S.id = id;
            if (message) toast(message);
        }, function (e) {
            if (e.id) S.id = e.id;
            fail(e);
        }).then(function () { return S && reload(true); });
    }

    // All items or skills of the game and its mods, a part at a time.
    function catalog(what, progress) {
        if (known[what]) return Promise.resolve(known[what]);
        var all = [], bad = 0;
        function next(from) {
            return ask('find', { what: what, from: from }).then(function (r) {
                all = all.concat(r.found); bad += r.bad;
                if (progress) progress(Math.round(100 * (r.next === null ? 1 : r.next / r.count)));
                return r.next === null ? null : next(r.next);
            });
        }
        return next(0).then(function () {
            if (bad) console.warn('OpenBreditor: ' + bad + ' scripts of ' + what + ' could not be used');
            all.sort(function (a, b) { return !a.value - !b.value || (a.value || 0) - (b.value || 0) || (a.name < b.name ? -1 : 1); });
            tellApart(all);
            return known[what] = all;
        });
    }

    // Entries with the same name get the words of their script that differ: "Assassin (southern)".
    function tellApart(list) {
        var same = {};
        list.forEach(function (x) { var k = (x.kind || x.slot) + x.name; (same[k] = same[k] || []).push(x); });
        Object.keys(same).forEach(function (k) {
            var words = same[k].map(function (x) { return x.script.split('/').pop().split('_'); });
            if (words.length > 1) same[k].forEach(function (x, i) {
                var own = words[i].filter(function (w) { return !words.every(function (o) { return o.indexOf(w) >= 0; }); });
                if (own.length) x.name += ' (' + own.join(' ') + ')';
            });
        });
    }

    // ---- Large pictures of a brother ----

    // The game draws a brother about 100 pixels wide. This doubles a picture and keeps its edges smooth: each new
    // point is mixed from its neighbours along the direction in which the picture changes less.
    function doubled(src, w, h) {
        var W = 2 * w, H = 2 * h, out = new Float32Array(4 * W * H), light = new Float32Array(W * H);
        function clamp(v, max) { return v < 0 ? 0 : v > max ? max : v; }
        function bright(a, i) { return a[i] * .3 + a[i + 1] * .59 + a[i + 2] * .11 + a[i + 3] * .5; }
        var x, y, c, k, i;
        for (y = 0; y < h; ++y) for (x = 0; x < w; ++x) for (c = 0; c < 4; ++c) out[4 * (2 * y * W + 2 * x) + c] = src[4 * (y * w + x) + c];
        // Puts one point between the four on each of two lines, `one` and `two`: places in `out`.
        var one = [0, 0, 0, 0], two = [0, 0, 0, 0];
        function put(at, d1, d2) {
            var a = 1 / (1e-3 + d1 * d1 * d1), b = 1 / (1e-3 + d2 * d2 * d2), t = a / (a + b);
            for (var c = 0; c < 4; ++c) {
                var p = (9 * (out[one[1] + c] + out[one[2] + c]) - out[one[0] + c] - out[one[3] + c]) / 16;
                var q = (9 * (out[two[1] + c] + out[two[2] + c]) - out[two[0] + c] - out[two[3] + c]) / 16;
                out[at + c] = Math.min(1, Math.max(0, p * t + q * (1 - t)));
            }
        }
        // The sum over the 3x3 points around each.
        function around(a, w, h) {
            var r = new Float32Array(w * h);
            for (var y = 0; y < h; ++y) for (var x = 0; x < w; ++x) {
                var n = 0;
                for (var j = -1; j <= 1; ++j) { var row = clamp(y + j, h - 1) * w; n += a[row + clamp(x - 1, w - 1)] + a[row + x] + a[row + clamp(x + 1, w - 1)]; }
                r[y * w + x] = n;
            }
            return r;
        }
        var d1 = new Float32Array(w * h), d2 = new Float32Array(w * h), small = new Float32Array(w * h);
        for (i = 0; i < w * h; ++i) small[i] = bright(src, 4 * i);
        for (y = 0; y < h; ++y) for (x = 0; x < w; ++x) {
            var x1 = clamp(x + 1, w - 1), y1 = clamp(y + 1, h - 1);
            d1[y * w + x] = Math.abs(small[y * w + x] - small[y1 * w + x1]);
            d2[y * w + x] = Math.abs(small[y * w + x1] - small[y1 * w + x]);
        }
        d1 = around(d1, w, h); d2 = around(d2, w, h);
        function old(x, y) { return 4 * (2 * clamp(y, h - 1) * W + 2 * clamp(x, w - 1)); }
        for (y = 0; y < h; ++y) for (x = 0; x < w; ++x) {
            for (k = 0; k < 4; ++k) { one[k] = old(x + k - 1, y + k - 1); two[k] = old(x + 2 - k, y + k - 1); }
            put(4 * ((2 * y + 1) * W + 2 * x + 1), d1[y * w + x], d2[y * w + x]);
        }
        for (i = 0; i < W * H; ++i) light[i] = bright(out, 4 * i);
        d1 = new Float32Array(W * H); d2 = new Float32Array(W * H);
        for (y = 0; y < H; ++y) for (x = 1 - y % 2; x < W; x += 2) {
            d1[y * W + x] = Math.abs(light[y * W + clamp(x - 1, W - 1)] - light[y * W + clamp(x + 1, W - 1)]);
            d2[y * W + x] = Math.abs(light[clamp(y - 1, H - 1) * W + x] - light[clamp(y + 1, H - 1) * W + x]);
        }
        d1 = around(d1, W, H); d2 = around(d2, W, H);
        // Behind the border the nearest point that is known already, which are those with an even sum.
        function inside(v, max) { return v < 0 ? v & 1 : v > max ? max - (v - max & 1) : v; }
        for (y = 0; y < H; ++y) for (x = 1 - y % 2; x < W; x += 2) {
            for (k = 0; k < 4; ++k) { one[k] = 4 * (y * W + inside(x + 2 * k - 3, W - 1)); two[k] = 4 * (inside(y + 2 * k - 3, H - 1) * W + x); }
            put(4 * (y * W + x), d1[y * W + x], d2[y * W + x]);
        }
        return out;
    }

    function blurred(a, w, h) {
        var kernel = [.2042, .1802, .1238, .0663, .0276], b = new Float32Array(a.length), r = new Float32Array(a.length);
        function pass(from, to, step, along, n) {
            for (var i = 0; i < w * h; ++i) {
                var at = along(i);
                for (var c = 0; c < 4; ++c) {
                    var v = from[4 * i + c] * kernel[0];
                    for (var k = 1; k < 5; ++k) v += kernel[k] * (from[4 * (i - Math.min(k, at) * step) + c] + from[4 * (i + Math.min(k, n - 1 - at) * step) + c]);
                    to[4 * i + c] = v;
                }
            }
        }
        pass(a, b, 1, function (i) { return i % w; }, w);
        pass(b, r, w, function (i) { return Math.floor(i / w); }, h);
        return r;
    }

    // A canvas with the picture four times as large.
    function enlarged(picture) {
        var w = picture.naturalWidth, h = picture.naturalHeight, canvas = document.createElement('canvas');
        if (!w || !h || w * h > 65536) return null;
        canvas.width = w; canvas.height = h;
        var g = canvas.getContext('2d');
        g.drawImage(picture, 0, 0);
        var pixels = g.getImageData(0, 0, w, h).data, a = new Float32Array(pixels.length), i, c;
        for (i = 0; i < a.length; i += 4) {
            a[i + 3] = pixels[i + 3] / 255;
            for (c = 0; c < 3; ++c) a[i + c] = pixels[i + c] / 255 * a[i + 3];
        }
        a = doubled(doubled(a, w, h), 2 * w, 2 * h);
        w *= 4; h *= 4;
        var soft = blurred(a, w, h), data = new ImageData(w, h);
        for (i = 0; i < a.length; i += 4) {
            var alpha = Math.min(1, Math.max(0, a[i + 3] + .8 * (a[i + 3] - soft[i + 3])));
            data.data[i + 3] = 255 * alpha;
            if (alpha > 0) for (c = 0; c < 3; ++c) data.data[i + c] = 255 * Math.min(1, Math.max(0, a[i + c] + .8 * (a[i + c] - soft[i + c])) / alpha);
        }
        canvas.width = w; canvas.height = h;
        canvas.getContext('2d').putImageData(data, 0, 0);
        return canvas;
    }

    // ---- Frame ----

    function face(b) {
        return el('div.face', null, img((window.Path ? window.Path.PROCEDURAL : 'coui://procedural/') + b.image + '?' + S.shot));
    }
    // Large, on the page of one brother. Until the new picture is ready, the last one stays.
    var closeUp = null, closeUpOf = null;
    function largeFace(b) {
        var box = closeUp && closeUpOf === b.name ? el('div.face', null, closeUp) : face(b), picture = new Image();
        picture.onload = function () {
            var canvas = null;
            try { canvas = enlarged(picture); } catch (e) { console.warn('OpenBreditor, a large picture: ' + e); }
            if (!canvas) { if (box.firstChild === closeUp) fill(box, face(b).firstChild); return; }
            var large = new Image();
            large.onload = function () {
                closeUp = large; closeUpOf = b.name;
                if (box.parentNode) fill(box, large);
            };
            large.src = canvas.toDataURL();
        };
        // The address of the page itself: only its pictures can be read.
        picture.src = location.origin + '/procedural/' + b.image + '?' + S.shot;
        return box;
    }
    function drawRoster() {
        S.shot = (S.shot || 0) + 1; // else the page shows the picture it already has
        var top = roster.scrollTop;
        fill(roster, S.bros.map(function (b) {
            return el('div.man' + (b.id === S.id ? '.on' : ''), { onclick: function () {
                if (S.id === b.id) return;
                leaveLook().then(function () { S.id = b.id; S.slot = null; reload(true); });
            } }, face(b), el('div.n', null, b.name), el('div.l', null, String(b.level)));
        }));
        roster.scrollTop = top;
    }
    function drawTabs() {
        fill(root.querySelector('.tabs'), TABS.map(function (t) {
            return button(t[1], function () {
                if (S.tab === t[0]) return;
                leaveLook().then(function () { S.tab = t[0]; drawTabs(); draw(); });
            }, S.tab === t[0] ? 'on' : '');
        }));
    }
    function draw(keep) {
        if (!root || !S.bro) return;
        var tops = keep ? [].map.call(page.querySelectorAll('.scroll'), function (s) { return s.scrollTop; }) : [];
        var animation = page.style.animation;
        page.style.animation = keep ? 'none' : '';
        try { PAGES[S.tab](); }
        catch (e) {
            console.error('OpenBreditor, ' + S.tab + ': ' + (e.stack || e));
            fill(page, el('div.panel.grow', null, el('div.note.t', null, 'This page does not work with your mods: ' + e.message + ' The other pages still do.')));
        }
        [].forEach.call(page.querySelectorAll('.scroll'), function (s, i) { if (tops[i]) s.scrollTop = tops[i]; });
        if (!keep) { page.style.animation = 'none'; void page.offsetWidth; page.style.animation = animation === 'none' ? '' : animation; }
    }
    function loadingNote(what) { return el('div.note.t.dim', null, what); }

    // ---- Gear ----

    var SLOT_ART = { Mainhand: 'mainhand', Offhand: 'offhand', Body: 'body', Head: 'helmet', Accessory: 'accessory', Ammo: 'ammo', Bag: 'bag' };
    var SLOT_NAMES = { Mainhand: 'Main hand', Offhand: 'Off hand', Body: 'Body', Head: 'Head', Accessory: 'Neck', Ammo: 'Ammunition', Bag: 'Bags' };
    var PLACES = { Mainhand: '1/1/3/2', Accessory: '3/1/4/2', Head: '1/2/2/3', Body: '2/2/4/3', Offhand: '1/4/3/5', Ammo: '3/4/4/5' };

    function itemBox(item, click, cls, large) {
        var e = el('div.slot' + (cls ? '.' + cls : '') + (item && item.named ? '.named' : ''), { onclick: click });
        if (!item) return e;
        var picture = img(ITEMS + (large && item.large || item.icon));
        // Gear that only enemies wear has no picture in the game.
        picture.onerror = function () { picture.remove(); e.appendChild(el('div.name', null, item.name)); };
        e.appendChild(picture);
        item.over.forEach(function (o) { e.appendChild(img(ITEMS + o)); });
        if (item.amount) e.appendChild(el('div.q', null, item.amount));
        if (item.conditionMax > 1 && item.condition < item.conditionMax) {
            e.appendChild(el('div.bar', null, el('i', { style: 'width:' + 100 * item.condition / item.conditionMax + '%' })));
        }
        return e;
    }
    function slotName(n) { for (var k in S.slots) if (S.slots[k] === n && SLOT_NAMES[k]) return k; return null; }

    function gearPage() {
        var b = bro(), doll = el('div.doll');
        function choose(name) { S.slot = S.slot === name ? null : name; if (S.slot) S.shelf = 'all'; draw(true); }
        (b.slots || []).forEach(function (s) {
            var box = itemBox(s.item, function () { if (s.item) itemSheet(s.item, 'worn', s.name, choose); else choose(s.name); }, (S.slot === s.name ? 'on' : '') || (s.blocked ? 'no' : ''), s.name !== 'Head' && s.name !== 'Accessory' && s.name !== 'Ammo');
            if (!s.item) box.appendChild(img(ITEMS + 'slots/inventory_slot_' + SLOT_ART[s.name] + (s.blocked && s.name === 'Offhand' ? '_unavailable' : '') + '.png'));
            box.style.gridArea = PLACES[s.name];
            doll.appendChild(box);
        });
        doll.appendChild(el('div.me', null, largeFace(S.bros.filter(function (x) { return x.id === S.id; })[0] || b.brief)));

        var bags = el('div.row', { style: 'justify-content:center;margin-bottom:.4em' }, (b.bags || []).map(function (item) {
            var box = itemBox(item, function () { if (item) itemSheet(item, 'bag', 'Bag', choose); else choose('Bag'); }, S.slot === 'Bag' && !item ? 'on' : '');
            box.style.cssText = 'width:6em;height:6em';
            if (!item) box.appendChild(img(ITEMS + 'slots/inventory_slot_bag.png'));
            return box;
        }));

        var armor = b.armor || {};
        var stats = el('div.panel.sums', { onclick: function () { S.tab = 'stats'; drawTabs(); draw(); } },
            el('div.scroll', null, (b.stats || []).map(function (s) {
                return el('div.stat.row', null, img(ICONS + s.icon + '.png', 'ic'), el('span.s', null, s.name), el('span.t.v' + (s.now > s.own ? '.up' : s.now < s.own ? '.down' : ''), null, String(s.now)));
            }), [['armor_head', 'Head Armor', armor.head], ['armor_body', 'Body Armor', armor.body], ['action_points', 'Action Points', armor.points]].map(function (a) {
                return el('div.stat.row', null, img(ICONS + a[0] + '.png', 'ic'), el('span.s', null, a[1]), el('span.t.v', null, a[2] === undefined ? '-' : String(Math.round(a[2]))));
            })));

        var name = b.brief.name + (b.brief.title ? ' ' + b.brief.title : '');
        fill(page, stats,
            el('div.panel.outfit', null,
                el('h1', { style: 'text-align:center;overflow:hidden;text-overflow:ellipsis' }, name),
                el('div.s.dim', { style: 'text-align:center' }, 'Level ' + b.brief.level + (b.story ? ' • ' + b.story.background.replace(/^Background:\s*/, '') : '')),
                doll, bags,
                el('div.row', { style: 'justify-content:center' }, button('Heal and repair', function () { edit('heal', { label: 'healing' }, 'Healed and repaired.'); }))),
            finder());
    }

    function finder() {
        var box = el('div.grid.scroll'), head = el('div.rail'), all = S.shelf === 'all', query = '';
        var kinds = [['', 'All'], ['Mainhand', 'Weapons'], ['Offhand', 'Off hand'], ['Body', 'Body'], ['Head', 'Head'], ['Accessory', 'Neck'], ['Ammo', 'Ammo'], ['Bag', 'Bags'], ['Other', 'Other']];
        function fits(item) {
            if (query && plain(item.name).toLowerCase().indexOf(query) < 0 && (item.script || '').indexOf(query) < 0) return false;
            var want = S.slot;
            if (!want) return true;
            if (want === 'Other') return !slotName(item.slot);
            if (want === 'Bag') return item.slot === S.slots.Bag || item.bag;
            return item.slot === S.slots[want];
        }
        function show() {
            var list = all ? known.items : S.stash.items;
            if (!list) return;
            list = list.filter(fits);
            lazyList(box, list, function (item) {
                return itemBox(item, function () { itemSheet(item, all ? 'new' : 'stash'); });
            });
            if (!list.length) box.appendChild(el('div.note.t.dim', { style: 'grid-column:1/-1' }, all ? 'Nothing found.' : S.slot || query ? 'Nothing like that in the stash. Look in All Items.' : 'The stash is empty.'));
        }
        fill(head, kinds.map(function (k) {
            var art = SLOT_ART[k[0]], b = button(art ? '' : k[1], function () { S.slot = k[0] || null; draw(true); }, 'chip' + ((S.slot || '') === k[0] ? '.on' : ''));
            if (art) { b.className += ' pic'; b.title = k[1]; fill(b, img(ITEMS + 'slots/inventory_slot_' + art + '.png')); }
            return b;
        }));
        if (all && !known.items) {
            var note = loadingNote('Looking for the items of the game and your mods...');
            note.style.gridColumn = '1/-1';
            box.appendChild(note);
            catalog('items', function (p) { note.textContent = 'Looking for the items of the game and your mods... ' + p + '%'; }).then(show).catch(function (e) { note.textContent = e.message; });
        }
        var search = searchField('Search', function (q) { query = q; show(); });
        var panel = el('div.panel.grow', { style: 'flex-direction:row;gap:.6em' }, head, el('div.side', null,
            el('div.row', { style: 'margin-bottom:.5em' },
                button('Stash', function () { S.shelf = 'stash'; draw(true); }, 'grow' + (all ? '' : '.on')),
                button('All Items', function () { S.shelf = 'all'; draw(true); }, 'grow' + (all ? '.on' : ''))),
            el('div', { style: 'margin-bottom:.5em' }, search), box));
        show();
        return panel;
    }

    function itemSheet(item, from, slot, choose) {
        var body = el('div', null, loadingNote('...')), wearable = slotName(item.slot), buttons = [], fresh = from === 'new';
        var source = fresh ? { script: item.script } : { item: item.id };
        function act(name, op, args, message, cls) {
            buttons.push(button(name, function () { closeSheet(); edit(op, Object.assign({ label: item.name }, source, args), message); }, cls));
        }
        if (from === 'worn' || from === 'bag') {
            buttons.push(button('Change', function () { closeSheet(); S.slot = null; choose(slot); }, 'main'));
            act('To the stash', 'unequip', { keep: true });
            act('Remove', 'unequip', { keep: false });
        } else {
            if (wearable && wearable !== 'Bag') act('Put on', 'equip', { slot: item.slot }, null, 'main');
            if (item.bag || item.slot === S.slots.Bag || !fresh && wearable) act('Into a bag', 'equip', { slot: S.slots.Bag });
            if (fresh) act('Add to stash', 'addToStash', { count: 1 }, item.name + ' is in the stash.', wearable ? '' : 'main');
            else act('Remove', 'removeFromStash');
        }
        if (!fresh) buttons.push(button('Edit', function () { closeSheet(); valueSheet(item, from !== 'stash'); }));
        sheet(item.name, img(ITEMS + item.icon, 'ic'), body, buttons);
        ask('tooltip', Object.assign({ id: from === 'worn' || from === 'bag' ? S.id : null }, source)).then(function (lines) {
            fill(body, lines.filter(function (l) { return l.type !== 'title' && l.type !== 'image' && l.type !== 'hint'; }).map(function (l) {
                return el('div.row.t', { style: 'padding:.18em 0' }, l.icon ? img(GFX + l.icon, 'ic') : null, text(l.text));
            }));
        }).catch(function (e) { fill(body, loadingNote('No description: ' + e.message)); });
    }
    // Only what the save keeps: the rest of an item always comes from its script.
    function valueSheet(item, worn) {
        var body = el('div', null, loadingNote('...'));
        sheet(item.name, img(ITEMS + item.icon, 'ic'), body, []);
        ask('itemValues', { id: worn ? S.id : null, item: item.id }).then(function (values) {
            fill(body, el('div.s.dim', { style: 'margin-bottom:.4em' }, 'These are the values that the game saves for this item.' + (values.length < 4 ? ' Named items have more.' : '')),
                values.map(function (v) {
                    return valueRow(v, function (value) { edit('setItemValue', { id: worn ? S.id : null, item: item.id, key: v.key, value: value, label: item.name }); });
                }));
        }).catch(function (e) { fill(body, loadingNote(e.message)); });
    }
    function valueRow(v, set) {
        var field = v.kind === 'bool' ? toggle(v.value, set) : v.kind === 'string' ? textField(v.value, set)
            : number(v.value, set, { float: v.kind === 'float', step: v.kind === 'float' && Math.abs(v.value) < 5 ? 0.05 : 1 });
        if (v.kind === 'string') field = el('div', { style: 'width:50%' }, field);
        return el('div.card.between', { style: 'margin-bottom:.35em' }, el('span.t', null, words(v.key)), field);
    }

    // ---- Attributes ----

    function statsPage() {
        var b = bro(), p = b.progress;
        var cards = (b.stats || []).map(function (s) {
            var stars = el('div.stars', null, [1, 2, 3].map(function (n) {
                return el('div.star' + (n <= s.stars ? '.on' : ''), { onclick: function () {
                    edit('setTalent', { index: s.index, value: n === s.stars ? n - 1 : n, label: s.name + ' talent' });
                } }, '★');
            }));
            return el('div.card', null, img(ICONS + s.icon + '.png', 'ic'),
                el('div.x', null, el('div.t', null, s.name), el('div.s.dim', null, 'In total ' + s.now)),
                s.stars === null ? null : stars,
                number(s.own, function (v) { edit('setStat', { key: s.key, value: v, label: s.name }); }, { min: -99, max: 999 }));
        });
        function line(icon, name, control) { return el('div.card', { style: 'margin-bottom:.45em' }, icon, el('div.x', null, el('div.t', null, name)), control); }
        function set(key, label) { return function (v) { edit('setProgress', { key: key, value: v, label: label }); }; }
        var side = !p ? [loadingNote('The level cannot be read with your mods.')] : [
            line(img(ICONS + 'level.png', 'ic'), 'Level', number(p.level, set('level', 'level'), { min: 1, max: p.levels })),
            line(img(ICONS + 'leveled_up.png', 'ic'), 'Open level-ups', number(p.levelUps, set('levelUps', 'level-ups'), { min: 0, max: 99 })),
            line(img(ICONS + 'perks.png', 'ic'), 'Perk points', number(p.perkPoints, set('perkPoints', 'perk points'), { min: 0, max: 99 })),
            line(img(ICONS + 'xp_received.png', 'ic'), 'Experience', number(p.xp, set('xp', 'experience'), { min: 0, step: 50 })),
            line(img(GFX + p.moodIcon, 'ic'), 'Mood: ' + p.moodName, number(p.mood, set('mood', 'mood'), { min: 0, max: 6 })),
            line(img(ICONS + 'asset_daily_money.png', 'ic'), 'Daily wage (pays ' + p.cost + ')', number(p.wage, set('wage', 'wage'), { min: -999, max: 9999 }))
        ];
        function setText(key) { return function (v) { edit('setText', { key: key, value: v, label: key }); }; }
        fill(page,
            el('div.panel.grow', null, el('h2', null, 'Attributes and Talents'), el('div.scroll', null, el('div.cards', { style: 'grid-template-columns:repeat(auto-fill,minmax(28em,1fr))' }, cards),
                el('h2', null, 'Story'), textField(plain(b.story ? b.story.text.replace(/^\{|\}$/g, '') : ''), setText('story'), true))),
            el('div.panel', { style: 'width:37em;flex:none' }, el('div.scroll', null,
                el('div.row', { style: 'margin:.2em 0 .6em' }, el('div.grow', null, el('div.s.dim', null, 'Name'), textField(b.brief.name, setText('name'))),
                    el('div.grow', null, el('div.s.dim', null, 'Title'), textField(b.brief.title, setText('title')))), side)));
    }

    // ---- Traits, injuries and backgrounds ----

    var KINDS = [['background', 'Background'], ['trait', 'Traits'], ['permanent', 'Permanent Injuries'], ['injury', 'Injuries'], ['effect', 'Effects']];

    function skillCard(s, click, end) {
        return el('div.card.tap.rank' + (s.kind === 'background' ? 3 : s.rank), { onclick: click }, img(GFX + s.icon, 'ic'),
            el('div.x', null, el('div.t', null, s.name.replace(/^Background:\s*/, '')), el('div.s.dim', null, plain(s.text))), end);
    }
    function traitsPage() {
        var b = bro(), kind = S.kind || 'trait', box = el('div.scroll.cards'), query = '';
        var has = {};
        (b.skills || []).forEach(function (s) { has[s.id] = 1; });
        var own = [];
        KINDS.forEach(function (k) {
            var list = (b.skills || []).filter(function (s) { return s.kind === k[0]; }).sort(function (x, y) { return x.rank - y.rank || (x.name < y.name ? -1 : 1); });
            if (!list.length) return;
            own.push(el('h2', null, k[1]));
            list.forEach(function (s) {
                own.push(el('div', { style: 'margin-bottom:.4em' }, skillCard(s, function () {
                    sheet(s.name, img(GFX + s.icon, 'ic'), el('div.t', null, text(s.text)), k[0] === 'background'
                        ? [button('Change', function () { closeSheet(); S.kind = 'background'; draw(); }, 'main')]
                        : [button('Remove', function () { closeSheet(); edit('removeSkill', { skill: s.id, label: s.name }, s.name + ' removed.'); }, 'main')]);
                })));
            });
        });
        function show() {
            if (!known.skills) return;
            var list = known.skills.filter(function (s) {
                return s.kind === kind && !has[s.id] && (!query || (s.name + ' ' + plain(s.text) + ' ' + s.script).toLowerCase().indexOf(query) >= 0);
            });
            lazyList(box, inSections(list, function (s) { return s.tier; }), function (s) {
                if (s.heading) return el('h2.wide', null, s.heading);
                return skillCard(s, function () {
                    var change = kind === 'background';
                    sheet(s.name, img(GFX + s.icon, 'ic'), el('div', null, el('div.t', null, text(s.text)),
                        change ? el('div.s.dim', { style: 'margin-top:.6em' }, 'Attributes, level and perks stay as they are.') : null),
                        [button(change ? 'Take this one' : 'Add', function () { closeSheet(); edit('addSkill', { script: s.script, label: s.name }, s.name + (change ? '' : ' added.')); }, 'main')]);
                });
            });
            if (!list.length) box.appendChild(loadingNote('Nothing found.'));
        }
        if (!known.skills) {
            var note = loadingNote('Looking for the traits of the game and your mods...');
            box.appendChild(note);
            catalog('skills', function (p) { note.textContent = 'Looking for the traits of the game and your mods... ' + p + '%'; }).then(show).catch(function (e) { note.textContent = e.message; });
        }
        fill(page, el('div.panel', { style: 'width:33em;flex:none' }, el('div.scroll', null, own)),
            el('div.panel.grow', null,
                el('div.row.wrap', { style: 'margin-bottom:.5em' }, KINDS.map(function (k) {
                    return button(k[1], function () { S.kind = k[0]; draw(); }, 'chip' + (kind === k[0] ? '.on' : ''));
                }), el('div.grow.row', { style: 'min-width:20em' }, el('div.grow', null, searchField('Search', function (q) { query = q; show(); })), sortButton(show))), box));
        show();
    }

    // ---- Perks ----

    function perksPage() {
        var b = bro(), query = '', mine = {}, box = el('div.scroll'), rest = el('div.scroll');
        (b.skills || []).forEach(function (s) { if (s.kind === 'perk') mine[s.id] = 1; });
        function perk(p) {
            var on = !!mine[p.id];
            return el('div.perk' + (on ? '.on' : ''), { onclick: function () {
                sheet(p.name, img(GFX + p.icon, 'ic'), el('div.t', null, text(p.text)), [button(on ? 'Forget' : 'Learn', function () {
                    closeSheet();
                    edit('setPerk', { perk: p.id, on: !on, label: p.name });
                }, 'main')]);
            } }, img(GFX + p.icon));
        }
        function show() {
            var by = {}, inTree = {};
            known.perks.forEach(function (p) { by[p.id] = p; });
            function matches(p) { return !query || (p.name + ' ' + plain(p.text)).toLowerCase().indexOf(query) >= 0; }
            // Perks below each other in the order of the button, with headings.
            function sections(parent, list) {
                var line = null;
                fill(parent);
                inSections(list, function (p) { return p.tier === 99 ? 'Other' : 'Tier ' + p.tier; }).forEach(function (p) {
                    if (p.heading) { parent.appendChild(el('h2', null, p.heading)); line = null; return; }
                    if (!line) parent.appendChild(line = el('div.perks', null));
                    line.appendChild(perk(p));
                });
            }
            var tree = [], rows = (b.perkRows || []).map(function (row, i) {
                return el('div.perks', null, el('div.tier', null, ['I', 'II', 'III', 'IV', 'V', 'VI', 'VII', 'VIII', 'IX', 'X'][i] || String(i + 1)), row.map(function (id) {
                    inTree[id] = 1;
                    if (!by[id] || !matches(by[id])) return null;
                    tree.push(by[id]);
                    return perk(by[id]);
                }));
            });
            var others = known.perks.filter(function (p) { return !inTree[p.id] && matches(p); });
            if (sorted === 'tier') fill(box, rows); else sections(box, tree);
            sections(rest, others);
            if (!others.length) fill(rest, loadingNote('Nothing found.'));
        }
        var learned = Object.keys(mine).length;
        fill(page,
            el('div.panel.tree', null, el('div.row.between', null, el('h2', null, 'Perk Tree'), el('span.s.dim', null, learned + ' learned, ' + (b.progress ? b.progress.perkPoints : 0) + ' points open')), box),
            el('div.panel.grow', null, el('div.row', { style: 'margin-bottom:.5em' }, el('h2', { style: 'white-space:nowrap' }, 'Other Perks'),
                el('div.grow', null, searchField('Search all perks', function (q) { query = q; show(); })), sortButton(show)), rest));
        if (known.perks) { show(); return; }
        box.appendChild(loadingNote('...'));
        ask('perks').then(function (p) { known.perks = p; show(); }).catch(function (e) { fill(box, loadingNote(e.message)); });
    }

    // ---- Looks ----

    var DYES = ['#ffffff', '#c9a26a', '#8a4b2a', '#5a2f1d', '#b0482c', '#d8c48a', '#8d8d8d', '#4a4a55', '#3f6b8f', '#4b7a43', '#7b4a86', '#a33f3f'];

    function leaveLook() {
        if (!S.bareOn) return Promise.resolve();
        S.bareOn = false;
        return ask('bare', { id: S.id, on: false }).catch(function () {});
    }
    function lookPage() {
        var list = el('div.scroll'), helmet = S.helmet === true;
        var portrait = el('div', { style: 'position:relative;flex:1' });
        function show() {
            S.shot = (S.shot || 0) + 1;
            fill(portrait, largeFace(S.bros.filter(function (x) { return x.id === S.id; })[0] || bro().brief));
        }
        function change(look, style, color) { edit('setLook', { key: look.key, style: style, color: color === undefined ? look.color : color, bare: !helmet, label: look.name }); }
        fill(page, el('div.panel', { style: 'width:33em;flex:none' }, portrait,
            el('div.row', { style: 'justify-content:center' }, el('span.t', null, 'Show the helmet'), toggle(helmet, function (v) {
                S.helmet = v; S.bareOn = !v;
                ask('bare', { id: S.id, on: !v }).then(show).catch(fail);
            }))), el('div.panel.grow', null, list));
        S.bareOn = !helmet;
        ask('bare', { id: S.id, on: !helmet }).then(show).catch(fail);
        ask('looks', { id: S.id }).then(function (looks) {
            fill(list, looks.map(function (l) {
                var options = l.none ? [''].concat(l.options) : l.options, at = options.indexOf(l.style);
                function go(by) { change(l, options[((at < 0 ? 0 : at) + by + options.length) % options.length]); }
                var dye = l.key === 'hair' || l.key === 'beard';
                return el('div.card', { style: 'margin-bottom:.5em;flex-wrap:wrap;padding:.6em .7em' },
                    el('div.x', null, el('div.t', null, l.name), el('div.s.dim', null, l.style === '' ? 'None' : words(l.style.replace(/^bust_(naked_)?/, '')))),
                    button('❮', function () { go(-1); }, 'sq'), el('span.t', { style: 'width:5em;text-align:center' }, (at + 1) + ' / ' + options.length), button('❯', function () { go(1); }, 'sq'),
                    l.colors.length ? el('div.row.wrap', { style: 'width:100%' }, l.colors.map(function (c) {
                        return button(c, function () { change(l, l.style, c); }, 'chip' + (l.color === c ? '.on' : ''));
                    })) : null,
                    dye && l.style !== '' ? el('div.row.wrap.dyes', null, el('span.s.dim', null, 'Dye'), DYES.map(function (c) {
                        return el('div.sw', { style: 'background:' + c, onclick: function () { edit('setDye', { key: l.key, value: c, bare: !helmet, label: l.name + ' dye' }); } });
                    })) : null);
            }));
        }).catch(function (e) { fill(list, loadingNote(e.message)); });
    }

    // ---- More ----

    function shelfRead() { try { return JSON.parse(localStorage.getItem('openbreditor.bros') || '[]'); } catch (e) { return []; } }
    function shelfWrite(list) {
        try { localStorage.setItem('openbreditor.bros', JSON.stringify(list)); return true; }
        catch (e) { toast('There is no room to keep this one.', true); return false; }
    }
    function morePage() {
        var b = bro(), left = el('div.scroll'), right = el('div.scroll', null, loadingNote('Looking for the values that the save keeps...'));
        function full(x) { return x.name + (x.title ? ' ' + x.title : ''); }
        fill(page, el('div.panel', { style: 'width:39em;flex:none' }, left), el('div.panel.grow', null, right));
        fill(left, el('h2', null, full(b.brief)),
            el('div.row.wrap', null,
                button('Copy', function () { edit('copy', {}, 'Copied.'); }),
                button('Keep', function () {
                    ask('pack', { id: S.id }).then(function (p) {
                        p.brief.image = '';
                        if (shelfWrite(shelfRead().concat([{ kinds: p.kinds, list: p.list, looks: p.looks, name: full(p.brief), level: p.brief.level, icon: p.brief.icon, day: new Date().toLocaleDateString() }]))) { toast('Kept. Another company can take this one in.'); draw(true); }
                    }).catch(fail);
                }),
                button('Dismiss', function () {
                    confirm('Dismiss ' + full(b.brief) + '?', 'This one leaves the company for good. The gear goes to the stash. It cannot be undone here.', 'Dismiss', function () { edit('dismiss', {}, 'Dismissed.'); });
                })),
            el('h2', null, 'Kept Brothers'),
            shelfRead().map(function (k, i) {
                return el('div.card', { style: 'margin-bottom:.4em' }, img(GFX + k.icon, 'ic'), el('div.x', null, el('div.t', null, k.name), el('div.s.dim', null, 'Level ' + k.level + ' • ' + k.day)),
                    button('Add', function () {
                        ask('unpack', { kinds: k.kinds, list: k.list, looks: k.looks }).then(function (id) { S.id = id; toast(k.name + ' joined.'); return reload(); })
                            .catch(function (e) { fail(new Error('This one does not fit into the company: the mods must be the same as before. (' + e.message + ')')); });
                    }, 'chip'),
                    button('✕', function () { var l = shelfRead(); l.splice(i, 1); shelfWrite(l); draw(true); }, 'chip'));
            }).concat(shelfRead().length ? [] : [el('div.s.dim', null, 'Keep someone to use them in another company with the same mods.')]),
            el('h2', null, 'Company'), el('div', { className: 'company' }));
        ask('company').then(function (list) {
            fill(left.querySelector('.company'), list.map(function (c) {
                return el('div.card', { style: 'margin-bottom:.4em' }, img(ICONS + c.icon + '.png', 'ic'), el('div.x', null, el('div.t', null, c.name)), number(c.value, function (v) {
                    S.changed = true;
                    ask('setCompany', { key: c.key, value: v }).then(function (now) { if (now !== v) { toast('The company can have ' + now + ' at most.'); draw(true); } }).catch(fail);
                }, { min: 0, step: c.key === 'Money' ? 100 : 5 }));
            }));
        }).catch(fail);
        ask('more', { id: S.id }).then(function (r) {
            S.id = r.id;
            fill(right, el('div.s.dim', null, 'Everything else that the save keeps, by its name in the game. Names from mods appear here on their own.'), r.groups.map(function (g) {
                return el('div', null, el('h2', null, g.name), g.problem ? el('div.t.dim', null, g.problem) : g.values.map(function (v) {
                    return valueRow(v, function (value) { edit('setMore', { group: g.key, key: v.key, value: value, label: words(v.key) }); });
                }));
            }));
        }).catch(function (e) { fill(right, loadingNote(e.message)); });
    }

    var PAGES = { gear: gearPage, stats: statsPage, traits: traitsPage, perks: perksPage, look: lookPage, more: morePage };

    // ---- Open, save, close ----

    function save() {
        var field = el('input', { value: saveName || 'openbreditor', spellcheck: false });
        sheet('Save the Company', null, el('div', null, el('div.t', { style: 'margin-bottom:.5em' }, 'The save with this name is replaced. OpenBros keeps the last three versions of it under Saved Games.'), field), [button('Save', function () {
            var name = field.value.replace(/[\\/:*?"<>|]/g, '').trim();
            if (!name) { toast('The save needs a name.', true); return; }
            closeSheet();
            leaveLook().then(function () { return ask('save', { file: name }); }).then(function () {
                saveName = name;
                S.changed = false;
                toast('Saved as ' + name + '.');
                if (S.tab === 'look') draw(true);
            }).catch(function (e) { fail(new Error('Not saved: ' + e.message)); });
        }, 'main')]);
    }

    // In units of the text size: a 16:9 phone has room for 80, a long one for 100.
    function size() {
        root.style.setProperty('--obre-dp', window.__obsDp || 1);
        root.classList.toggle('narrow', root.clientWidth / parseFloat(getComputedStyle(root).fontSize) < 94);
    }
    function open() {
        if (root) return;
        S = { tab: 'gear', shelf: 'stash', shot: Date.now() % 100000 };
        roster = el('div.roster');
        page = el('div.page', null, el('div.panel.grow', null, loadingNote('Opening OpenBreditor...')));
        root = el('div', { id: 'openbreditor' },
            el('div.head', null, el('h1', null, 'OpenBreditor'), el('div.tabs'),
                button('Undo', function () {
                    ask('undo').then(function (id) { if (typeof id === 'number') S.id = id; toast('Undone: ' + S.undo); return reload(true); }).catch(fail);
                }, 'undo.off'),
                button('Save', save), button('✕', function () { back(); }, 'sq')),
            el('div.body', null, roster, page));
        document.body.appendChild(root);
        size();
        window.addEventListener('resize', size);
        if (window.OpenBrosNative && window.OpenBrosNative.editor) window.OpenBrosNative.editor(true);
        drawTabs();
        loadState().then(loadBro).then(function () { draw(); }).catch(function (e) {
            fill(page, el('div.panel.grow', null, el('div.note.t', null, 'OpenBreditor does not work here: ' + e.message), el('div.note.s.dim', null, 'Your save has not been changed.')));
        });
    }
    function close(now) {
        if (!root) return;
        if (!now && S.bareOn) leaveLook();
        if (!now) ask('close').catch(function () {});
        sheets = [];
        window.removeEventListener('resize', size);
        root.remove();
        root = null;
        if (window.OpenBrosNative && window.OpenBrosNative.editor) window.OpenBrosNative.editor(false);
    }
    // Android's back, Escape and a controller's B. Says whether there was something to close.
    function back() {
        if (!root) return false;
        if (closeSheet()) return true;
        if (!S.changed) { close(); return true; }
        sheet('Keep the Changes?', null, el('div.t', null, 'They are in your running campaign now. Save to keep them for good, or load your save again to lose them.'),
            [button('Save', function () { closeSheet(); save(); }, 'main'), button('Go on without', function () { close(); })]);
        return true;
    }

    // From the launcher: load this save as soon as the main menu is there, then open.
    function start(file) {
        var loading = false, tries = 0;
        var timer = setInterval(function () {
            if (++tries > 1200) { clearInterval(timer); return; }
            var menu = window.Screens && window.Screens.MainMenuScreen, world = document.querySelector('.world-screen');
            if (!loading) {
                var module = menu && menu.mLoadCampaignModule, shown = document.querySelector('.main-menu-screen.display-block');
                if (!shown || !module || module.mSQHandle === null || module.mSQHandle === undefined) return;
                loading = true;
                module.notifyBackendLoadButtonPressed(file);
            } else if (world && world.classList.contains('display-block') && !document.querySelector('.loading-screen.display-block')) {
                clearInterval(timer);
                saveName = file;
                setTimeout(open, 300);
            }
        }, 250);
    }

    document.addEventListener('DOMContentLoaded', function () {
        try {
            if (window.registerScreen) window.registerScreen('OpenBreditor', screen);
            var load = window.LoadCampaignMenuModule && window.LoadCampaignMenuModule.prototype, original = load && load.notifyBackendLoadButtonPressed;
            if (original) load.notifyBackendLoadButtonPressed = function (file) {
                saveName = String(file || '');
                return original.apply(this, arguments);
            };
        } catch (e) { console.warn('OpenBreditor: ' + e); }
    });

    window.OpenBreditor = { screen: screen, open: open, close: close, back: back, start: start };
})();
