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

    // Changes that wait a moment for more taps. Whatever leaves the page sends them first.
    var waiting = [];
    function flush() {
        leaveField(root);
        waiting.splice(0).forEach(function (f) { f(); });
    }
    // A text counts when its field is left, and one that goes away with its page is not left by itself.
    function leaveField(within) {
        var field = document.activeElement;
        if (field && within && field !== within && within.contains(field)) field.blur();
    }

    // A number with - and +, which repeat while held, and to type into.
    function number(value, set, opt) {
        opt = opt || {};
        var min = opt.min === undefined ? -Infinity : opt.min, max = opt.max === undefined ? Infinity : opt.max, step = opt.step || 1;
        var sent = value, timer = null, hold = null;
        var show = function (v) { return opt.float ? String(Math.round(v * 1000) / 1000) : String(v); };
        var field = el('input', { type: 'text', inputMode: opt.float ? 'decimal' : 'numeric', value: show(value) });
        function commit(later) {
            clearTimeout(timer);
            if (waiting.indexOf(send) < 0) waiting.push(send);
            if (later) timer = setTimeout(send, 350); else send();
        }
        function send() {
            clearTimeout(timer);
            var i = waiting.indexOf(send);
            if (i >= 0) waiting.splice(i, 1);
            if (value === sent) return;
            sent = value;
            set(value);
        }
        function change(by) {
            value = Math.min(max, Math.max(min, Math.round((value + by) * 1000) / 1000));
            field.value = show(value);
            commit(true);
        }
        field.onchange = field.onblur = function () {
            if (field.value === show(value)) { if (waiting.indexOf(send) >= 0) send(); return; } // what is shown may be rounded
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
        value = f.value; // a field has its own line ends
        f.onchange = f.onblur = function () { if (f.value !== value) { value = f.value; set(value); } };
        if (!area) f.onkeydown = function (e) { if (e.keyCode === 13) f.blur(); };
        return f;
    }
    // What is searched for stays while the page is drawn again after an edit.
    function searchText(of) { return (S.searches[of] || '').trim().toLowerCase(); }
    function searchField(hint, of, set) {
        var f = el('input', { placeholder: hint, spellcheck: false, value: S.searches[of] || '' }), timer;
        f.oninput = function () {
            S.searches[of] = f.value;
            clearTimeout(timer);
            timer = setTimeout(function () { set(f.value.trim().toLowerCase()); }, 150);
        };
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
        function level(x) { return sorted !== 'group' ? 0 : x.rank === undefined ? x.tier : x.rank; }
        function key(x) { return sorted === 'tier' ? [x.rank === undefined ? x.tier : x.rank, tierName(x)] : sorted === 'group' ? [x.group ? 0 : 1, x.group || ''] : [0, '']; }
        var order = list.slice().sort(function (a, b) {
            var p = key(a), q = key(b);
            return p[0] - q[0] || (p[1] < q[1] ? -1 : p[1] > q[1] ? 1 : 0) || level(a) - level(b) || (a.name < b.name ? -1 : a.name > b.name ? 1 : 0);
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
            var part = document.createDocumentFragment();
            for (var end = Math.min(list.length, at + 60); at < end; ++at) part.appendChild(draw(list[at]));
            box.appendChild(part);
        }
        more();
        box.grow = function (height) { while (at < list.length && box.scrollHeight < height) more(); };
        box.onscroll = function () { if (at < list.length && box.scrollTop + box.clientHeight * 2 > box.scrollHeight) more(); };
    }

    // The page puts its own layout in order, whatever the screen, the font or the names of a mod do to it: what
    // sticks out of its place gets smaller, what still does not fit can be scrolled, things in one row or column
    // get one height, and a list ends as far from the right edge of its panel as it begins from the left one.
    // All sizes are in units of the text, so a part with smaller letters is smaller as a whole.
    var fitWaits = 0, fitAll = true, fitted = [], fitSeen = new WeakSet();
    function fitSoon(all) {
        if (all === true) fitAll = true;
        if (!fitWaits) fitWaits = requestAnimationFrame(fitPage);
    }
    // More of a long list only adds to what was measured. Anything else can move the rest.
    function fitChanged(changes) {
        fitSoon(changes.some(function (c) { return c.removedNodes.length || !c.target.closest || !c.target.closest('.scroll'); }));
    }
    function px(n, name) { return parseFloat(getComputedStyle(n)[name]) || 0; }
    function fix(n, name, value) {
        fitted.push([n, name, n.style[name]]);
        n.style[name] = value;
    }
    function each(selector, f) { return [].map.call(root.querySelectorAll(selector), f); }
    // How far the parts of `block` stick out of what they lie in: [sideways, downwards].
    function sticksOut(block) {
        var out = [0, 0], slack = .15 * px(block, 'fontSize');
        (function look(n, box) {
            for (var c = n.firstElementChild; c; c = c.nextElementSibling) {
                if (c.tagName === 'IMG' || c.tagName === 'CANVAS') continue;
                var s = getComputedStyle(c);
                if (s.position === 'absolute' || s.display === 'inline' || s.display === 'none') continue;
                var r = c.getBoundingClientRect();
                if (!r.width || !r.height) continue;
                // What was moved out on purpose, such as a scroll bar, does not count.
                var x = Math.max(0, r.right + Math.min(0, parseFloat(s.marginRight)) - box.right) + Math.max(0, box.left - r.left + Math.min(0, parseFloat(s.marginLeft))), y = Math.max(0, r.bottom - box.bottom) + Math.max(0, box.top - r.top);
                if (x > slack) out[0] = Math.max(out[0], x);
                if (y > slack) out[1] = Math.max(out[1], y);
                if (!c.matches('.scroll,.rail,.slot,.x')) look(c, r);
            }
        })(block, block.getBoundingClientRect());
        return out;
    }
    function shrink(blocks, least, last) {
        var parts = blocks.map(function (n) {
            var out = sticksOut(n);
            if (!out[0] && !out[1]) return null;
            return [n, Math.min(n.clientWidth / (n.clientWidth + out[0]), n.clientHeight / (n.clientHeight + out[1])), px(n, 'fontSize'), n.getBoundingClientRect().width];
        });
        parts.forEach(function (p) {
            if (!p) return;
            var n = p[0], whole = n.fitFrom && n.fitFrom.of === fitted ? n.fitFrom.px : p[2], to = Math.max(least * whole, p[2] * p[1] * .995);
            n.fitFrom = { of: fitted, px: whole };
            if (to < p[2] - .05) {
                if (n.classList.contains('panel') && !n.classList.contains('grow')) fix(n, 'width', p[3] + 'px');
                fix(n, 'fontSize', to + 'px');
            } else if (last) fix(n, 'overflow', 'auto');
        });
        return parts.some(Boolean);
    }
    function fitBlocks() {
        var blocks = each('.head,.page>.panel,.sheet', function (n) { return n; });
        if (sticksOut(page)[0]) shrink([page], .7);
        for (var i = 0; i < 4 && shrink(blocks, .7, i === 3); ++i);
        // One height for all of a kind that lie side by side or below each other.
        var kinds = new Map();
        each('.tabs>*,.rail>*,.btns>*,.perks>.perk,.sums .stat,.row>.b,.row>.sw', function (n) {
            if (!kinds.has(n.parentNode)) kinds.set(n.parentNode, []);
            kinds.get(n.parentNode).push([n, n.getBoundingClientRect().height]);
        });
        kinds.forEach(function (list) {
            var high = Math.max.apply(null, list.map(function (k) { return k[1]; }));
            list.forEach(function (k) { if (k[1] && high - k[1] > 1 && !k[0].classList.contains('sq')) { fix(k[0], 'maxHeight', 'none'); fix(k[0], 'minHeight', high + 'px'); } });
        });
        each('.page>.panel .scroll', function (n) {
            var panel = n.closest('.panel'), p = panel.getBoundingClientRect(), r = n.getBoundingClientRect();
            var inset = px(panel, 'borderLeftWidth') + px(panel, 'paddingLeft'), end = r.left + n.clientLeft + n.clientWidth - px(n, 'paddingRight');
            return [n, p.right - inset - end, px(n, 'marginRight'), p.right - r.right, px(n, 'fontSize')];
        }).forEach(function (m) {
            if (m[3] > 1.6 * m[4] || Math.abs(m[1]) < 1.5 || Math.abs(m[1]) > 1.5 * m[4]) return;
            fix(m[0], 'marginRight', m[2] - Math.min(m[1], Math.max(0, m[3])) + 'px');
        });
    }
    // A line that is too long for its place gets smaller letters, down to three quarters; then it is shortened.
    function fitLines() {
        var fresh = each('.card,.t,.n,.b>span,.kind span,h1,h2', function (n) { return n; }).filter(function (n) { return !fitSeen.has(n) && n.offsetWidth; });
        fresh.forEach(function (n) { fitSeen.add(n); });
        shrink(fresh.filter(function (n) { return n.classList.contains('card'); }), .8);
        fresh.map(function (n) {
            if (n.classList.contains('card') || n.firstElementChild || getComputedStyle(n).whiteSpace !== 'nowrap') return null;
            var place = n.tagName === 'SPAN' ? n.parentNode : n, room = place.clientWidth, need = n === place ? n.scrollWidth : n.offsetWidth;
            return room > 0 && need > room + 1 ? [n, Math.max(n.className === 'n' ? .85 : .75, room / need) * px(n, 'fontSize')] : null;
        }).forEach(function (m) { if (m) fix(m[0], 'fontSize', m[1] + 'px'); });
    }
    function fitPage() {
        fitWaits = 0;
        if (!root) return;
        // It only makes things nicer: the page works without it.
        try {
            if (fitAll) {
                fitAll = false;
                fitted.reverse().forEach(function (f) { f[0].style[f[1]] = f[2]; });
                fitted = [];
                fitSeen = new WeakSet();
                fitBlocks();
            }
            fitLines();
        } catch (e) { console.warn('OpenBreditor: ' + e.message); }
        markEnds();
    }
    // Marks the lists that go on above or below.
    function markEnds() { [].forEach.call(root.querySelectorAll('.scroll,.roster'), markEnd); }
    function markEnd(box) {
        box.classList.toggle('more', box.scrollHeight - box.scrollTop - box.clientHeight > 6);
        box.classList.toggle('less', box.scrollTop > 6);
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
    function closeSheet() { var s = sheets.pop(); if (s) { leaveField(s); s.remove(); } return !!s; }
    function confirm(title, message, yes, action) {
        sheet(title, null, el('div.t', null, message), [button(yes, function () { closeSheet(); action(); }, 'main')]);
    }

    // ---- State ----

    function bro() { return S.bro; }
    function fail(e) {
        console.warn('OpenBreditor: ' + e.message);
        toast(e.message, true);
    }

    // After every edit all is asked for again: one number can change others, in ways only the game and its mods know.
    function reload(keep) {
        return ask('all', { id: S.id }).then(function (r) {
            if (!S) return;
            S.bros = r.state.bros; S.company = r.state.company; S.undo = r.state.undo; S.slots = r.state.slots;
            if (r.bro.brief.id !== S.id && S.bros.some(function (b) { return b.id === S.id; })) return reload(keep); // changed meanwhile
            S.bro = r.bro; S.stash = r.stash; S.id = r.bro.brief.id;
            if (S.bro.problems.length) console.warn('OpenBreditor: ' + S.bro.problems.join('; '));
            drawRoster();
            root.querySelector('.undo').classList.toggle('off', !S.undo);
            draw(keep);
        });
    }
    // Always about the brother that the page shows, even if another one was tapped meanwhile. Says whether it worked.
    var running = 0;
    function edit(op, args, message) {
        var id = S.bro.brief.id, at = S;
        args = Object.assign({ id: id }, args);
        S.changed = true;
        ++running;
        function now(other) {
            if (typeof other !== 'number' || at !== S) return;
            if (S.id === id) S.id = other;
            pictureOf[other] = ++pictures;
        }
        pictureOf[id] = ++pictures;
        return ask(op, args).then(function (other) {
            now(other);
            if (message) toast(message);
            return true;
        }, function (e) {
            now(e.id);
            fail(e);
            return false;
        }).then(function (good) {
            --running;
            // Several edits in a row are shown once.
            if (at !== S || !S || running) return good;
            return reload(true).catch(fail).then(function () { return good; });
        });
    }

    // All items or skills of the game and its mods, a part at a time.
    var searches = {};
    function catalog(what, progress) {
        if (known[what]) return Promise.resolve(known[what]);
        var search = searches[what];
        if (search) { search.progress = progress; return search.promise; }
        search = searches[what] = { progress: progress };
        var all = [], bad = 0;
        function next(from) {
            return ask('find', { what: what, from: from }).then(function (r) {
                all = all.concat(r.found); bad += r.bad;
                if (search.progress) search.progress(Math.round(100 * (r.next === null ? 1 : r.next / r.count)));
                return r.next === null ? null : next(r.next);
            });
        }
        return search.promise = next(0).then(function () {
            if (bad) console.warn('OpenBreditor: ' + bad + ' scripts of ' + what + ' could not be used');
            all.sort(function (a, b) { return !a.value - !b.value || (a.value || 0) - (b.value || 0) || (a.name < b.name ? -1 : 1); });
            tellApart(all);
            return known[what] = all;
        }).catch(function (e) { delete searches[what]; throw e; });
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

    // The colours of a picture that is four times as large.
    function enlarged(pixels, w, h) {
        var a = new Float32Array(pixels.length), i, c;
        for (i = 0; i < a.length; i += 4) {
            a[i + 3] = pixels[i + 3] / 255;
            for (c = 0; c < 3; ++c) a[i + c] = pixels[i + c] / 255 * a[i + 3];
        }
        a = doubled(doubled(a, w, h), 2 * w, 2 * h);
        w *= 4; h *= 4;
        var soft = blurred(a, w, h), out = new Uint8ClampedArray(a.length);
        for (i = 0; i < a.length; i += 4) {
            var alpha = Math.min(1, Math.max(0, a[i + 3] + .8 * (a[i + 3] - soft[i + 3])));
            out[i + 3] = 255 * alpha;
            if (alpha > 0) for (c = 0; c < 3; ++c) out[i + c] = 255 * Math.min(1, Math.max(0, a[i + c] + .8 * (a[i + c] - soft[i + c])) / alpha);
        }
        return out;
    }
    // That takes a moment, so it runs beside the page, which goes on answering the finger.
    var worker = null, jobs = {}, jobNumber = 0;
    function enlarge(pixels, w, h) {
        return new Promise(function (done, failed) {
            if (worker === null) {
                try {
                    worker = new Worker(URL.createObjectURL(new Blob([doubled + blurred + enlarged +
                        ';onmessage=function(e){var d=e.data,r=enlarged(d.pixels,d.w,d.h);postMessage({n:d.n,pixels:r},[r.buffer])}'], { type: 'text/javascript' })));
                    worker.onmessage = function (e) { var job = jobs[e.data.n]; delete jobs[e.data.n]; if (job) job(e.data.pixels); };
                    worker.onerror = function () { worker = false; for (var n in jobs) { jobs[n](null); delete jobs[n]; } };
                } catch (e) { worker = false; }
            }
            if (!worker) { failed(new Error('no worker')); return; }
            jobs[++jobNumber] = function (r) { if (r) done(r); else failed(new Error('the worker failed')); };
            worker.postMessage({ n: jobNumber, pixels: pixels, w: w, h: h });
        });
    }

    // ---- Frame ----

    // The game draws a brother anew for each new address, so that changes only when he does.
    var pictureOf = {}, pictures = Date.now() % 1e6, allPictures = pictures;
    function shot(b) { return b.image + '?' + (pictureOf[b.id] || allPictures); }
    function face(b) { return el('div.face', null, img((window.Path ? window.Path.PROCEDURAL : 'coui://procedural/') + shot(b))); }
    // Large, on the page of one brother. Until it is ready, his last one or the small one is there.
    var closeUp = { image: null, id: null, shot: '' };
    function largeFace(b) {
        var wanted = shot(b), mine = closeUp.id === b.id && closeUp.image, box = mine ? el('div.face', null, mine) : face(b);
        if (mine && closeUp.shot === wanted) return box;
        var picture = new Image();
        picture.onload = function () {
            var w = picture.naturalWidth, h = picture.naturalHeight, canvas = document.createElement('canvas');
            if (!box.isConnected) return;
            if (!w || !h || w * h > 65536) { fill(box, face(b).firstChild); return; }
            canvas.width = w; canvas.height = h;
            var g = canvas.getContext('2d');
            g.drawImage(picture, 0, 0);
            enlarge(g.getImageData(0, 0, w, h).data, w, h).then(function (pixels) {
                canvas.className = 'large';
                canvas.width = 4 * w; canvas.height = 4 * h;
                canvas.getContext('2d').putImageData(new ImageData(pixels, 4 * w, 4 * h), 0, 0);
                if (!S || shot(b) !== wanted) return;
                closeUp = { image: canvas, id: b.id, shot: wanted };
                if (box.isConnected) fill(box, canvas);
            }).catch(function (e) {
                console.warn('OpenBreditor, a large picture: ' + e);
                if (box.isConnected) fill(box, face(b).firstChild);
            });
        };
        picture.onerror = function () { if (box.isConnected) fill(box, face(b).firstChild); };
        // The address of the page itself: only its pictures can be read.
        picture.src = location.origin + '/procedural/' + wanted;
        return box;
    }
    // What one sees of a picture, in its own pixels. The feet end where the body does: a weapon may hang lower.
    function seen(picture) {
        var w = picture.naturalWidth, h = picture.naturalHeight, c = document.createElement('canvas');
        if (!w || !h || w * h > 262144) return null;
        c.width = w; c.height = h;
        var g = c.getContext('2d', { willReadFrequently: true });
        g.drawImage(picture, 0, 0);
        var d = g.getImageData(0, 0, w, h).data, rows = [], most = 0, left = w, right = 0, top = -1, end = h;
        for (var y = 0; y < h; ++y) {
            var n = 0;
            for (var x = 0; x < w; ++x) if (d[4 * (y * w + x) + 3] > 100) { ++n; if (x < left) left = x; if (x >= right) right = x + 1; }
            rows.push(n);
            most = Math.max(most, n);
            if (top < 0 && n > 2) top = y;
        }
        while (end > 0 && rows[end - 1] < Math.max(3, 0.3 * most)) --end;
        return end > top && top >= 0 ? { left: left, right: right, top: top, end: end } : null;
    }
    // Every man in the list has the same scale and stands on the same line. The game's pictures have margins of many
    // sizes, so that a man with a wide helmet was smaller than the others.
    var sizing = 0;
    function sizeMen() {
        sizing = 0;
        var list = Object.keys(men).map(function (id) { return men[id]; }).filter(function (m) { return m.seen; });
        var box = list.length && list[0].box.querySelector('.face'), W = box && box.clientWidth, H = box && box.clientHeight;
        if (!W || !H) { list.forEach(showNew); return; }
        function fits(m) { return Math.min(W / (m.seen.right - m.seen.left), H / (m.seen.end - m.seen.top)); }
        var all = list.map(fits).sort(function (a, b) { return a - b; });
        // The largest man decides, unless he is a giant: that one alone is drawn smaller.
        var scale = Math.max(all[0], 0.8 * all[all.length >> 1]);
        list.forEach(function (m) {
            var k = Math.min(scale, fits(m)), s = m.picture.style;
            s.width = m.picture.naturalWidth * k + 'px'; s.height = m.picture.naturalHeight * k + 'px';
            s.left = (W - (m.seen.left + m.seen.right) * k) / 2 + 'px'; s.top = H - m.seen.end * k + 'px';
            showNew(m);
        });
    }
    function showNew(man) {
        man.picture.style.opacity = '';
        if (man.last) man.last.remove();
        man.last = null;
    }
    function sizeSoon() { if (!sizing) sizing = setTimeout(sizeMen, 30); }
    // His last picture stays until the new one is ready.
    function measured(man, b, last) {
        var picture = man.picture = img(undefined);
        picture.style.opacity = 0; // until its size is known
        picture.onload = function () {
            try { man.seen = seen(picture); } catch (e) { man.seen = null; }
            if (!man.seen) showNew(man);
            sizeSoon();
        };
        picture.onerror = function () { if (man.last) picture.remove(); else picture.style.opacity = ''; };
        man.last = last && (last.last || last.picture);
        // The address of the page itself: only its pictures can be read.
        picture.src = location.origin + '/procedural/' + shot(b);
        return el('div.face', null, man.last || null, picture);
    }
    // Only what is different is drawn again: a large company has many pictures.
    var men = {};
    function drawRoster() {
        var old = men, top = roster.scrollTop;
        men = {};
        var list = S.bros.map(function (b) {
            var key = [b.name, b.level, shot(b)].join('|'), man = old[b.id];
            if (!man || man.key !== key) {
                man = { key: key, box: el('div.man', { onclick: function () {
                    if (S.id === b.id) return;
                    flush();
                    leaveLook();
                    S.id = b.id; S.slot = null;
                    drawRoster();
                    reload(true).catch(fail);
                } }, el('div.n', null, b.name), el('div.l', null, String(b.level))) };
                man.box.insertBefore(measured(man, b, old[b.id]), man.box.firstChild);
            }
            man.box.classList.toggle('on', b.id === S.id);
            men[b.id] = man;
            return man.box;
        });
        if (list.length !== roster.children.length || list.some(function (e, i) { return roster.children[i] !== e; })) { fill(roster, list); roster.scrollTop = top; }
        sizeSoon();
        // Someone new is at the end of the list.
        var now = men[S.id] && men[S.id].box;
        if (now && (now.offsetTop < roster.scrollTop || now.offsetTop + now.offsetHeight > roster.scrollTop + roster.clientHeight + 2)) roster.scrollTop = now.offsetTop;
    }
    function drawTabs() {
        fill(root.querySelector('.tabs'), TABS.map(function (t) {
            return button(t[1], function () {
                if (S.tab === t[0]) return;
                flush();
                leaveLook();
                S.tab = t[0]; drawTabs(); draw();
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
        [].forEach.call(page.querySelectorAll('.scroll'), function (s, i) { stay(s, s.wanted = tops[i]); });
        if (!keep) { page.style.animation = 'none'; void page.offsetWidth; page.style.animation = animation === 'none' ? '' : animation; }
    }
    // Back to the place in a list. One that is filled later asks for it then.
    function stay(box, top) {
        if (!top) return;
        if (box.grow) box.grow(top + box.clientHeight);
        box.scrollTop = top;
    }
    function loadingNote(what) { return el('div.note.t.dim', null, what); }

    // ---- Gear ----

    var SLOT_ART = { Mainhand: 'mainhand', Offhand: 'offhand', Body: 'body', Head: 'helmet', Accessory: 'accessory', Ammo: 'ammo', Bag: 'bag' };
    // A picture for each kind of item: all of them are the plain game's, and whole ones (its small ones often are not).
    var KIND_ART = { Mainhand: 'items/weapons/melee/sword_02_70x70', Offhand: 'items/shields/inventory_faction_shield_heater_01_02', Body: 'items/armor/inventory_body_armor_33', Head: 'items/helmets/inventory_helmet_158', Accessory: 'items/accessory/orc_trophy', Ammo: 'items/ammo/quiver_01', Bag: 'icons/bag', Other: 'icons/asset_supplies' };
    var SLOT_NAMES = { Mainhand: 'Main hand', Offhand: 'Off hand', Body: 'Body', Head: 'Head', Accessory: 'Neck', Ammo: 'Ammunition', Bag: 'Bags' };
    var PLACES = { Mainhand: '1/1/3/2', Accessory: '3/1/4/2', Head: '1/2/2/3', Body: '2/2/4/3', Offhand: '1/4/3/5', Ammo: '3/4/4/5' };

    function itemBox(item, click, cls, large) {
        var e = el('div.slot' + (cls ? '.' + cls : '') + (item && item.named ? '.named' : ''), { onclick: click });
        if (!item) return e;
        // The small pictures of armor and shields end below as if cut off: they get the large ones everywhere.
        var tall = !large && item.large && /^(Body|Offhand)$/.test(slotName(item.slot));
        var picture = img(ITEMS + ((large || tall) && item.large || item.icon), tall ? 'tall' : '');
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

        doll.appendChild(el('div.bags', null, (b.bags || []).map(function (item) {
            var box = itemBox(item, function () { if (item) itemSheet(item, 'bag', 'Bag', choose); else choose('Bag'); }, S.slot === 'Bag' && !item ? 'on' : '');
            if (!item) box.appendChild(img(ITEMS + 'slots/inventory_slot_bag.png'));
            return box;
        })));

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
                doll,
                el('div.row', { style: 'justify-content:center' }, button('Heal and repair', function () { edit('heal', { label: 'healing' }, 'Healed and repaired.'); }))),
            finder());
    }

    function finder() {
        var box = el('div.grid.scroll'), head = el('div.rail'), all = S.shelf === 'all', query = searchText('items');
        var kinds = [['', 'All'], ['Mainhand', 'Weapons'], ['Offhand', 'Shields'], ['Body', 'Armor'], ['Head', 'Helmets'], ['Accessory', 'Neck'], ['Ammo', 'Ammo'], ['Bag', 'For bags'], ['Other', 'Other']];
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
            var art = KIND_ART[k[0]];
            return el('div.kind' + ((S.slot || '') === k[0] ? '.on' : ''), { title: k[1], onclick: function () { S.slot = k[0] || null; draw(true); } },
                art ? img(GFX + 'ui/' + art + '.png', k[0] === 'Offhand' || k[0] === 'Body' ? 'tall' : '') : null, el('span', null, k[1]));
        }));
        if (all && !known.items) {
            var note = loadingNote('Looking for the items of the game and your mods...');
            note.style.gridColumn = '1/-1';
            box.appendChild(note);
            catalog('items', function (p) { note.textContent = 'Looking for the items of the game and your mods... ' + p + '%'; }).then(function () { if (box.isConnected) show(); }).catch(function (e) { note.textContent = e.message; });
        }
        var search = searchField('Search', 'items', function (q) { query = q; show(); });
        var panel = el('div.panel.grow', { style: 'flex-direction:row;gap:.6em' }, head, el('div.side', null,
            el('div.row.shelves', null,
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
        ask('tooltip', Object.assign({ id: from === 'worn' || from === 'bag' ? S.bro.brief.id : null }, source)).then(function (lines) {
            fill(body, lines.filter(function (l) { return l.type !== 'title' && l.type !== 'image' && l.type !== 'hint'; }).map(function (l) {
                return el('div.row.t', { style: 'padding:.18em 0' }, l.icon ? img(GFX + l.icon, 'ic') : null, text(l.text));
            }));
        }).catch(function (e) { fill(body, loadingNote('No description: ' + e.message)); });
    }
    // Only what the save keeps: the rest of an item always comes from its script.
    function valueSheet(item, worn) {
        var body = el('div', null, loadingNote('...'));
        sheet(item.name, img(ITEMS + item.icon, 'ic'), body, []);
        function values() { return ask('itemValues', { id: worn ? S.bro.brief.id : null, item: item.id }); }
        function show(values) {
            fill(body, el('div.s.dim', { style: 'margin-bottom:.4em' }, 'These are the values that the game saves for this item.' + (values.length < 4 ? ' Named items have more.' : '')),
                values.map(function (v) {
                    return valueRow(v, function (value) { edit('setItemValue', { id: worn ? S.bro.brief.id : null, item: item.id, key: v.key, value: value, label: item.name }).then(function (good) {
                        // The item is another one after an edit that was taken back.
                        if (!good) { while (closeSheet()); return; }
                        // One value can change another, such as the condition and its highest.
                        v.value = value;
                        return ask_again(values);
                    }).catch(fail); });
                }));
        }
        function ask_again(old) {
            return values().then(function (now) {
                var same = now.length === old.length && now.every(function (n, i) { return n.key === old[i].key && (n.value === old[i].value || Math.abs(n.value - old[i].value) < 1e-3); });
                if (!same && body.isConnected) show(now);
            });
        }
        values().then(show).catch(function (e) { fill(body, loadingNote(e.message)); });
    }
    function valueRow(v, set) {
        var field = v.kind === 'bool' ? toggle(v.value, set) : v.kind === 'string' ? textField(v.value, set)
            : number(v.value, set, { min: -2147483647, max: 2147483647, float: v.kind === 'float', step: v.kind === 'float' && Math.abs(v.value) < 5 ? 0.05 : 1 });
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
            el('div.panel.grow', null, el('h2', null, 'Attributes and Talents'), el('div.scroll', null, el('div.cards.talents', null, cards),
                el('h2', null, 'Story'), textField(b.story ? b.story.text.replace(/^\{([^{}|]*)\}$/, '$1') : '', setText('story'), true))),
            el('div.panel.side2', null, el('div.scroll', null,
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
        var b = bro(), kind = S.kind || 'trait', box = el('div.scroll.cards'), query = searchText('traits');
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
            catalog('skills', function (p) { note.textContent = 'Looking for the traits of the game and your mods... ' + p + '%'; }).then(function () { if (box.isConnected) show(); }).catch(function (e) { note.textContent = e.message; });
        }
        fill(page, el('div.panel', { style: 'width:33em;flex:none' }, el('div.scroll', null, own)),
            el('div.panel.grow', null,
                el('div.row.wrap', { style: 'margin-bottom:.5em' }, KINDS.map(function (k) {
                    return button(k[1], function () { S.kind = k[0]; draw(); }, 'chip' + (kind === k[0] ? '.on' : ''));
                }), el('div.grow.row', { style: 'min-width:20em' }, el('div.grow', null, searchField('Search', 'traits', function (q) { query = q; show(); })), sortButton(show))), box));
        show();
    }

    // ---- Perks ----

    // Most perks have a round picture with a ring, some a square one. A square one has something near its corner.
    var shapes = {}, corner = null;
    function isSquare(picture) {
        if (shapes[picture.src] !== undefined) return shapes[picture.src];
        var square = false;
        try {
            if (!corner) { corner = document.createElement('canvas'); corner.width = corner.height = 1; corner = corner.getContext('2d', { willReadFrequently: true }); }
            corner.clearRect(0, 0, 1, 1);
            corner.drawImage(picture, picture.naturalWidth * .1, picture.naturalHeight * .1, 1, 1, 0, 0, 1, 1);
            square = corner.getImageData(0, 0, 1, 1).data[3] > 100;
        } catch (e) { corner = null; }
        return shapes[picture.src] = square;
    }

    function perksPage() {
        var b = bro(), query = searchText('perks'), mine = {}, box = el('div.scroll'), rest = el('div.scroll');
        (b.skills || []).forEach(function (s) { if (s.kind === 'perk') mine[s.id] = 1; });
        function perk(p) {
            var on = !!mine[p.id];
            return el('div.perk' + (on ? '.on' : ''), { onclick: function () {
                sheet(p.name, img(GFX + p.icon, 'ic'), el('div.t', null, text(p.text)), [button(on ? 'Forget' : 'Learn', function () {
                    closeSheet();
                    edit('setPerk', { perk: p.id, on: !on, label: p.name });
                }, 'main')]);
            } }, perkPicture(p, on));
        }
        // The game has a grey picture of most perks.
        function perkPicture(p, on) {
            var own = location.origin + '/gfx/'; // only then its shape can be seen
            var grey = !on && p.grey && p.grey !== p.icon, picture = img(own + (grey ? p.grey : p.icon), on || grey ? '' : 'grey');
            if (grey) picture.onerror = function () { picture.onerror = null; picture.className = 'grey'; picture.src = own + p.icon; };
            picture.onload = function () { picture.classList.toggle('square', isSquare(picture)); };
            return el('div.round', null, picture);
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
                if (!row.length) return null;
                return el('div.perks.tiered', null, el('div.tier', null, ['I', 'II', 'III', 'IV', 'V', 'VI', 'VII', 'VIII', 'IX', 'X'][i] || String(i + 1)), el('div.perks', null, row.map(function (id) {
                    inTree[id] = 1;
                    if (!by[id] || !matches(by[id])) return null;
                    tree.push(by[id]);
                    return perk(by[id]);
                })));
            });
            var others = known.perks.filter(function (p) { return !inTree[p.id] && matches(p); });
            if (sorted === 'tier') fill(box, rows.filter(Boolean)); else sections(box, tree);
            sections(rest, others);
            if (!others.length) fill(rest, loadingNote(query ? 'Nothing found.' : 'Every perk is in the tree.'));
        }
        var learned = Object.keys(mine).length;
        fill(page,
            el('div.panel.tree', null, el('div.row.between', null, el('h2', null, 'Perk Tree'), el('span.s.dim', null, learned + ' learned, ' + (b.progress ? b.progress.perkPoints : 0) + ' points open')), box),
            el('div.panel.grow', null, el('div.row', { style: 'margin-bottom:.5em' }, el('h2', { style: 'white-space:nowrap' }, 'Other Perks'),
                el('div.grow', null, searchField('Search', 'perks', function (q) { query = q; show(); })), sortButton(show)), rest));
        if (known.perks) { show(); return; }
        box.appendChild(loadingNote('...'));
        ask('perks').then(function (p) { known.perks = p; show(); }).catch(function (e) { fill(box, loadingNote(e.message)); });
    }

    // ---- Looks ----

    var DYES = ['#ffffff', '#c9a26a', '#8a4b2a', '#5a2f1d', '#b0482c', '#d8c48a', '#8d8d8d', '#4a4a55', '#3f6b8f', '#4b7a43', '#7b4a86', '#a33f3f'];

    function leaveLook() {
        if (!S.bareOn) return Promise.resolve();
        S.bareOn = false;
        var id = S.bro.brief.id;
        pictureOf[id] = ++pictures;
        return ask('bare', { id: id, on: false }).catch(function () {});
    }
    function lookPage() {
        var list = el('div.scroll'), helmet = S.helmet === true;
        var portrait = el('div', { style: 'position:relative;flex:1' });
        var id = bro().brief.id;
        function show(fresh) {
            if (S.tab !== 'look' || bro().brief.id !== id) return;
            if (fresh) pictureOf[id] = ++pictures;
            fill(portrait, largeFace(S.bros.filter(function (x) { return x.id === id; })[0] || bro().brief));
        }
        function bare(on) { S.bareOn = on; ask('bare', { id: id, on: on }).then(function () { show(true); }).catch(fail); }
        function change(look, style, color) { edit('setLook', { key: look.key, style: style, color: color === undefined ? look.color : color, bare: !helmet, label: look.name }); }
        fill(page, el('div.panel', { style: 'width:33em;flex:none' }, portrait,
            el('div.row', { style: 'justify-content:center' }, el('span.t', null, 'Show the helmet'), toggle(helmet, function (v) {
                S.helmet = helmet = v;
                bare(!v);
            }))), el('div.panel.grow', null, list));
        if (!helmet && !S.bareOn) bare(true); else show(false); // an edit keeps him without it
        ask('looks', { id: id }).then(function (looks) {
            if (!list.isConnected) return;
            fill(list, looks.map(function (l) {
                var options = l.none ? [''].concat(l.options) : l.options, at = options.indexOf(l.style);
                var place = el('span.t', { style: 'width:5em;text-align:center' }, (at + 1) + ' / ' + options.length);
                function go(by) {
                    at = ((at < 0 ? 0 : at) + by + options.length) % options.length;
                    place.textContent = (at + 1) + ' / ' + options.length;
                    change(l, options[at]);
                }
                var dye = l.key === 'hair' || l.key === 'beard';
                return el('div.card', { style: 'margin-bottom:.5em;flex-wrap:wrap;padding:.6em .7em' },
                    el('div.x', null, el('div.t', null, l.name), el('div.s.dim', null, l.style === '' ? 'None' : words(l.style.replace(/^bust_(naked_)?/, '')))),
                    button('❮', function () { go(-1); }, 'sq'), place, button('❯', function () { go(1); }, 'sq'),
                    l.colors.length ? el('div.row.wrap', { style: 'width:100%' }, l.colors.map(function (c) {
                        return button(c, function () { change(l, l.style, c); }, 'chip' + (l.color === c ? '.on' : ''));
                    })) : null,
                    dye && l.style !== '' ? el('div.row.wrap.dyes', null, el('span.s.dim', null, 'Dye'), DYES.map(function (c) {
                        return el('div.sw', { style: 'background:' + c, onclick: function () { edit('setDye', { key: l.key, value: c, bare: !helmet, label: l.name + ' dye' }); } });
                    })) : null);
            }));
            stay(list, list.wanted);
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
                    ask('pack', { id: S.bro.brief.id }).then(function (p) {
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
                        ask('unpack', { kinds: k.kinds, list: k.list, looks: k.looks }).then(function (id) { S.changed = true; S.id = id; toast(k.name + ' joined.'); return reload(); })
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
                }, { min: 0, max: 2000000000, step: c.key === 'Money' ? 100 : 5 }));
            }));
        }).catch(fail);
        var id = b.brief.id;
        ask('more', { id: id }).then(function (r) {
            if (S && S.id === id && r.id !== id) { // he was put back, as another one
                S.bros.forEach(function (x) { if (x.id === id) x.id = r.id; });
                S.id = b.brief.id = r.id;
                pictureOf[r.id] = ++pictures;
                drawRoster();
            }
            if (!right.isConnected) return;
            fill(right, el('div.s.dim', null, 'Everything else that the save keeps, by its name in the game. Names from mods appear here on their own.'), r.groups.map(function (g) {
                return el('div', null, el('h2', null, g.name), g.problem ? el('div.t.dim', null, g.problem) : g.values.map(function (v) {
                    return valueRow(v, function (value) { edit('setMore', { group: g.key, key: v.key, value: value, label: words(v.key) }); });
                }));
            }));
            stay(right, right.wanted);
        }).catch(function (e) { fill(right, loadingNote(e.message)); });
    }

    var PAGES = { gear: gearPage, stats: statsPage, traits: traitsPage, perks: perksPage, look: lookPage, more: morePage };

    // ---- Open, save, close ----

    // `saves` is null when the game does not tell.
    function save() {
        flush();
        ask('saves').catch(function () { return null; }).then(function (saves) {
            function find(name) { return (saves || []).filter(function (s) { return s.file.toLowerCase() === name.toLowerCase(); })[0]; }
            function own(s) { return s && s.company && s.company === S.company; }
            // The save that was loaded, if it is of this company: a new campaign may have begun since.
            var name = saveName && (!saves || own(find(saveName))) ? saveName : clean(S.company) || 'openbreditor';
            var field = el('input', { value: name, spellcheck: false, onkeydown: function (e) { if (e.key === 'Enter' && !e.isComposing) { e.preventDefault(); done(); } } });
            function done() {
                var name = clean(field.value), there = find(name);
                if (!name) { toast('The save needs a name.', true); return; }
                field.blur(); // the phone's keyboard goes
                closeSheet();
                // Only the save that was loaded is replaced without asking.
                if (there && !(own(there) && saveName && name.toLowerCase() === saveName.toLowerCase())) confirm('Replace ' + there.file + '?', own(there) ? 'There is a save of ' + S.company + ' with this name already.' : 'That save is of ' + (there.company || 'another company') + ', not of ' + S.company + '.', 'Replace', function () { write(name); });
                else write(name);
            }
            sheet('Save the Company', null, el('div', null, el('div.t', { style: 'margin-bottom:.5em' }, 'A save with this name is replaced. If save backups are on in the options of OpenBros, its last three versions stay under Saved Games.'), field), [button('Save', done, 'main')]);
        });
    }
    function clean(name) { return String(name || '').replace(/[\\/:*?"<>|]/g, '').replace(/^[. ]+|[. ]+$/g, ''); }
    function write(name) {
        leaveLook();
        S.changed = false; // an edit that comes while it is written counts again
        ask('save', { file: name }).then(function () {
            saveName = name;
            toast('Saved as ' + name + '.');
            if (S && S.tab === 'look') draw(true);
        }).catch(function (e) { if (S) S.changed = true; fail(new Error('Not saved: ' + e.message)); });
    }

    // In units of the text size: a 16:9 phone has room for 80, a long one for 100.
    function size() {
        root.style.setProperty('--obre-dp', window.__obsDp || 1);
        root.classList.toggle('narrow', root.clientWidth / parseFloat(getComputedStyle(root).fontSize) < 94);
        // As many whole brothers as there is room for.
        var em = parseFloat(getComputedStyle(root).fontSize), room = roster.clientHeight, count = Math.max(1, Math.floor((room + .6 * em) / (8.6 * em)));
        roster.style.setProperty('--man', (room - (count - 1) * .6 * em) / count + 'px');
        sizeSoon();
        fitSoon(true);
    }
    function open() {
        if (root) return;
        S = { tab: 'gear', shelf: 'stash', searches: {} };
        allPictures = ++pictures; pictureOf = {}; men = {};
        roster = el('div.roster');
        page = el('div.page', null, el('div.panel.grow', null, loadingNote('Opening OpenBreditor...')));
        root = el('div', { id: 'openbreditor' },
            el('div.head', null, el('h1', null, 'OpenBreditor'), el('div.tabs'),
                button('Undo', function () {
                    flush();
                    if (!S.undo && !S.changed) return;
                    S.changed = true;
                    var what = '';
                    // An edit that was just made is in the answer, not yet on the page.
                    ask('state').then(function (s) { what = s.undo; return ask('undo'); }).then(function (id) {
                        allPictures = ++pictures; pictureOf = {};
                        if (typeof id === 'number') S.id = id;
                        toast('Undone: ' + what);
                        return reload(true);
                    }).catch(fail);
                }, 'undo.off'),
                button('Save', save), button('✕', function () { back(); }, 'sq')),
            el('div.body', null, roster, page));
        document.body.appendChild(root);
        size();
        window.addEventListener('resize', size);
        root.addEventListener('scroll', function (e) { if (e.target.classList && (e.target === roster || e.target.classList.contains('scroll'))) markEnd(e.target); }, true);
        new MutationObserver(fitChanged).observe(root, { childList: true, subtree: true });
        if (window.OpenBrosNative && window.OpenBrosNative.editor) window.OpenBrosNative.editor(true);
        drawTabs();
        ask('open').then(function () { return reload(); }).catch(function (e) {
            fill(page, el('div.panel.grow', null, el('div.note.t', null, 'OpenBreditor does not work here: ' + e.message), el('div.note.s.dim', null, 'Your save has not been changed.')));
        });
    }
    function close(now) {
        if (!root) return;
        clearTimeout(sizing);
        sizing = 0;
        if (!now) { flush(); if (S.bareOn) leaveLook(); ask('close').catch(function () {}); }
        waiting = [];
        sheets = [];
        men = {}; closeUp = { image: null, id: null, shot: '' };
        if (worker) worker.terminate();
        worker = null; jobs = {};
        window.removeEventListener('resize', size);
        root.remove();
        root = null;
        if (window.OpenBrosNative && window.OpenBrosNative.editor) window.OpenBrosNative.editor(false);
    }
    // Android's back, Escape and a controller's B. Says whether there was something to close.
    function back() {
        if (!root) return false;
        if (closeSheet()) return true;
        flush();
        if (!S.changed) { close(); return true; }
        sheet('Keep the Changes?', null, el('div.t', null, 'They are in your running campaign now. Save to keep them for good, or load your save again to lose them.'),
            [button('Save', function () { closeSheet(); save(); }, 'main'), button('Go on without', function () { close(); })]);
        return true;
    }

    // From the launcher: load this save as soon as the main menu is there, then open. It gives up when the save could
    // not be loaded or the player takes another one, so that it never opens over something else.
    function start(file) {
        var loading = 0, tries = 0;
        function shows(name) { return !!document.querySelector('.' + name + '.display-block'); }
        var timer = setInterval(function () {
            if (++tries > 1200) { clearInterval(timer); return; }
            var menu = window.Screens && window.Screens.MainMenuScreen, module = menu && menu.mLoadCampaignModule;
            if (!loading) {
                if (!shows('main-menu-screen') || !module || module.mSQHandle === null || module.mSQHandle === undefined) return;
                loading = tries;
                module.notifyBackendLoadButtonPressed(file);
            } else if (saveName !== file || tries > loading + 40 && shows('main-menu-screen') && !shows('loading-screen')) {
                clearInterval(timer);
            } else if (shows('world-screen') && !shows('loading-screen')) {
                clearInterval(timer);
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
