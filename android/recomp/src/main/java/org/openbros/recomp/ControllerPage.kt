package org.openbros.recomp

/** The controller in the game's pages. Runs after the bridge, whose pointer it uses. */
internal object ControllerPage {
    const val CSS = """
.obs-pad{position:fixed;pointer-events:none;z-index:2147483000}
.obs-pad-ring{left:0;top:0;display:none;box-sizing:border-box;border:2px solid #f0b94e;border-radius:4px;box-shadow:0 0 0 1px #14110e,0 0 12px 2px rgba(240,185,78,.75),inset 0 0 10px rgba(240,185,78,.35);transition:transform .08s ease-out,width .08s ease-out,height .08s ease-out}
.obs-pad-ring.carries{border-style:dashed}
.obs-pad-ring.hit{animation:obs-pad-hit .18s ease-out}
@keyframes obs-pad-hit{from{box-shadow:0 0 0 1px #14110e,0 0 26px 8px rgba(255,220,140,1)}}
.obs-pad-help{left:1.2rem;bottom:1.2rem;font:1.5rem/2.5rem sans-serif;color:#ece4d8;text-shadow:0 1px 2px #000,0 0 4px #000;background:rgba(20,17,14,.6);border-radius:6px;padding:.6rem 1.1rem .6rem .7rem}
.obs-pad-help div{white-space:nowrap;position:relative}
.obs-pad-help i{display:inline-block;box-sizing:border-box;min-width:2.1rem;height:2.1rem;line-height:1.9rem;margin-right:.4rem;padding:0 .4rem;border:1px solid #a69b8d;border-radius:1.05rem;background:#28221d;text-align:center;font-style:normal;font-weight:bold;font-size:1.25rem;vertical-align:middle;text-shadow:none}
.obs-pad-help .g-A{color:#8fd16a}.obs-pad-help .g-B{color:#ee7a66}.obs-pad-help .g-X{color:#76b4f0}.obs-pad-help .g-Y{color:#f3cf58}
.obs-pad-help b{position:absolute;left:0;bottom:0;height:2px;width:0;background:#f0b94e}
.obs-pad-help .held b{width:100%;transition:width .45s linear}
"""

    const val JS = """
(function () {
    // The controller in the game's pages: a frame that jumps from button to button, and what each button of
    // the controller does here. It knows the page only by what can be clicked, so the windows of mods work too.
    var GRAB = '.ui-control.item, .paperdoll-item, .is-brother-slot, [draggable]';
    var on = false, style = 'xbox', mode = '', sent = '', bar = false;
    var focus = null, last = null, carried = null, carriedItem = null, ring = null, help = null, shown = '', timer = 0;

    function box(e) { return e.getBoundingClientRect(); }
    function middle(b) { return { x: (b.left + b.right) / 2, y: (b.top + b.bottom) / 2 }; }
    function seen(e) {
        for (var p = e; p && p !== document.body; p = p.parentElement) {
            var s = getComputedStyle(p);
            if (s.display === 'none' || s.visibility === 'hidden' || +s.opacity < 0.2) return false;
        }
        return !!e.offsetWidth;
    }
    function shows(selector) { return [].some.call(document.querySelectorAll(selector), seen); }
    function pointer(type, p, value) { window.__obsPointer(type, p.x / innerWidth, p.y / innerHeight, value || 0); }

    // A menu covers the middle of the screen. Otherwise the game's map is there, with its buttons at the sides.
    function findMode() {
        var points = [[50, 45], [42, 45], [58, 45], [50, 60], [42, 60], [58, 60], [36, 52], [64, 52], [50, 36]];
        var covered = points.filter(function (p) {
            return window.__obsIsUi(p[0] / 100 * innerWidth, p[1] / 100 * innerHeight, '.tooltip-screen');
        }).length;
        if (covered >= 5) return 'menu';
        if (shows('.tactical-screen')) return 'battle';
        return shows('.world-screen') ? 'world' : 'menu';
    }

    // Also what an element around it handles the clicks of.
    function addDelegated(root, able) {
        var events = window.jQuery && window.jQuery._data(root, 'events');
        if (events) ['click', 'mousedown'].forEach(function (type) {
            var list = events[type];
            if (list) list.slice(0, list.delegateCount).forEach(function (h) {
                try { window.jQuery(root).find(h.selector).each(function () { able.set(this, null); }); } catch (e) { } // a mod's selector
            });
        });
    }
    // What could take the frame, with its box. One look serves everything that is asked until something may
    // have changed. Whether it can be seen is found out only for those that matter: that takes much longer.
    var looked = null;
    function choices() {
        if (looked) return looked;
        var able = new Map(), all = document.body.getElementsByTagName('*');
        addDelegated(document, able);
        addDelegated(document.body, able);
        for (var i = 0; i < all.length; i++) {
            var e = all[i];
            addDelegated(e, able);
            if (window.__obsClickable(e) || carried && e.matches(GRAB)) able.set(e, null);
        }
        looked = [];
        looked.list = focus && (focus.closest('.aciSb_cnt') || window.__obsScroller(focus));
        looked.able = able;
        able.forEach(function (_, e) {
            var b = box(e);
            if (b.width >= 6 && b.height >= 6 && b.width * b.height <= innerWidth * innerHeight / 5) looked.push({ e: e, b: b });
        });
        return looked;
    }
    // 1: can be seen and clicked. 2: further on in the list that has the frame. 0: neither.
    function state(c) {
        if (c.state === undefined) c.state = findState(c.e, middle(c.b));
        return c.state;
    }
    function findState(e, m) {
        if (e.getAttribute('disabled') === 'disabled' || e.closest('.aciSb_bar_v,.aciSb_bar_h,.obs-pad')) return 0;
        if (m.x >= 0 && m.y >= 0 && m.x < innerWidth && m.y < innerHeight) {
            var top = document.elementFromPoint(m.x, m.y);
            if (top && (e.contains(top) || top.contains(e) && top.matches('.icheckbox, .iradio, label'))) {
                // Of two that lie on each other, such as a row and the button in it, the inner one.
                for (var p = top; p && p !== e && e.contains(p); p = p.parentElement) if (looked.able.has(p)) return 0;
                return seen(e) ? 1 : 0;
            }
        }
        if (!looked.list || !looked.list.contains(e)) return 0;
        var l = box(looked.list);
        return (m.y <= l.top || m.y >= l.bottom) && seen(e) ? 2 : 0;
    }
    // The one with the least `distance`; without one if that is Infinity.
    function nearest(distance, inList) {
        return choices().map(function (c) { return [distance(c), c]; }).filter(function (p) { return p[0] < Infinity; })
            .sort(function (p, q) { return p[0] - q[0]; })
            .map(function (p) { return p[1]; }).find(function (c) { var s = state(c); return s === 1 || inList && s === 2; });
    }

    function put(e) {
        focus = e;
        looked = null;
        if (!e) return;
        var list = listOf(e), content = contentOf(list);
        if (content && content.contains(e)) {
            var l = box(content), b = box(e), over = b.top < l.top ? b.top - l.top - 6 : b.bottom > l.bottom ? b.bottom - l.bottom + 6 : 0;
            if (over) scroll(list, over);
        }
        last = middle(box(e));
        pointer('move', last);
        window.OpenBrosNative.padFocus(last.x / innerWidth, last.y / innerHeight);
        draw(true);
    }
    // A list of the game, or one that the browser itself scrolls.
    function listOf(e) { return e.closest('.aciScrollBar') || window.__obsScroller(e); }
    function contentOf(list) { return list && (list.classList.contains('aciScrollBar') ? list.querySelector('.aciSb_cnt') : list); }
    function scroll(list, by) {
        var content = contentOf(list);
        if (!content || !window.jQuery) return;
        // At the page's scale: the content may be drawn larger than it is laid out.
        var scale = box(content).height / content.offsetHeight || 1;
        if (content === list) list.scrollTop += by / scale;
        else window.jQuery(list).trigger('scroll', { top: Math.max(0, content.scrollTop + by / scale) });
    }
    function usable(e) {
        if (!e || !e.isConnected || !seen(e)) return false;
        var m = middle(box(e)), top = document.elementFromPoint(m.x, m.y);
        return !!top && (e.contains(top) || top.contains(e));
    }

    // The screen of the game that lies in the middle, on top of the others.
    function screenInMiddle() {
        var e = document.elementFromPoint(innerWidth / 2, innerHeight * 0.45);
        while (e && e.parentElement && e.parentElement !== document.body && !e.parentElement.classList.contains('root-screen')) e = e.parentElement;
        return e && e !== document.body && e !== document.documentElement ? e : null;
    }

    // Where a player looks first: the upper left, but not the cross in a corner.
    function first(near) {
        var shownScreen = mode === 'menu' ? screenInMiddle() : null;
        var best = nearest(function (c) {
            var m = middle(c.b);
            if (near) return Math.hypot(m.x - near.x, m.y - near.y) + aside(c.e);
            if (mode !== 'menu') return m.y < innerHeight / 2 ? m.x : m.x + 1e4; // the bar at the top, from the left
            var cross = /close/i.test(c.e.className) || c.e.closest('.l-close-button');
            return m.y + 0.35 * m.x + (cross ? 1e5 : 0) + aside(c.e);
        });
        // The map's buttons can be seen beside a window.
        function aside(e) { return shownScreen && !shownScreen.contains(e) ? 1e6 : 0; }
        return best ? best.e : null;
    }

    function go(dx, dy) {
        if (!usable(focus)) { put(first(last)); return; }
        if (dx && focus.tagName === 'INPUT' && focus.type === 'range') { slide(dx); return; }
        var f = box(focus), m = middle(f), best = nearest(function (c) {
            if (c.e === focus || c.e.contains(focus) || focus.contains(c.e)) return Infinity;
            var b = c.b, n = middle(b), ahead, beside, off;
            if (dx) {
                ahead = dx * (n.x - m.x);
                beside = Math.max(0, b.top - f.bottom, f.top - b.bottom);
                off = Math.abs(n.y - m.y);
            } else {
                ahead = dy * (n.y - m.y);
                beside = Math.max(0, b.left - f.right, f.left - b.right);
                off = Math.abs(n.x - m.x);
            }
            if (ahead < 3 || beside > 0 && beside > 2.2 * ahead) return Infinity;
            var gap = Math.max(0, dx ? (dx > 0 ? b.left - f.right : f.left - b.right) : (dy > 0 ? b.top - f.bottom : f.top - b.bottom));
            return gap + 0.2 * ahead + 2.5 * beside + 0.25 * off;
        }, true);
        if (best) { put(best.e); window.OpenBrosNative.padTick(1); return; }
        var list = listOf(focus);
        if (list && dy) scroll(list, dy * box(list).height * 0.5);
    }
    function slide(dir) {
        var low = +focus.min || 0, high = focus.max === '' ? 100 : +focus.max, step = +focus.step || 1;
        step = Math.max(step, Math.round((high - low) / 20 / step) * step);
        var value = Math.min(high, Math.max(low, +focus.value + dir * step));
        if (value === +focus.value) return;
        focus.value = value;
        window.jQuery(focus).trigger('input').trigger('change');
    }

    function press(e, button) {
        if (!usable(e)) return;
        var p = middle(box(e));
        pointer('move', p);
        pointer('down', p, button);
        pointer('up', p, button);
        window.OpenBrosNative.padTick(2);
        if (ring) { ring.classList.remove('hit'); void ring.offsetWidth; ring.classList.add('hit'); }
        setTimeout(tick, 60);
    }
    // Picks an item or a man up and puts him down. In between the frame carries him.
    function carry() {
        if (carried) {
            var to = usable(focus) ? middle(box(focus)) : last || carried;
            carried = null;
            pointer('move', to);
            setTimeout(function () { pointer('up', to); window.OpenBrosNative.padTick(2); tick(); }, 70); // the page looks for places every 20 ms
            return;
        }
        var e = focus && focus.closest(GRAB);
        if (!usable(e)) return;
        var p = middle(box(e));
        carried = p;
        carriedItem = e;
        pointer('move', p);
        pointer('down', p);
        pointer('move', { x: p.x + 9, y: p.y + 9 });
        window.OpenBrosNative.padTick(2);
        draw();
    }
    function drop() {
        var home = carried;
        carried = null;
        pointer('move', home);
        setTimeout(function () { pointer('up', home); if (on) put(first(home)); }, 70);
    }

    function words(e) { return e ? e.textContent.replace(/\s+/g, ' ').trim() : ''; }
    function tabs() {
        return choices().filter(function (c) { return c.e.closest('.l-tab-container, .tab-container, .l-tab-button-bar, #openbreditor .tabs') && words(c.e) && state(c) === 1; })
            .sort(function (a, b) { return a.b.left - b.b.left; }).map(function (c) { return c.e; });
    }
    function tab(dir) {
        var t = tabs(), now = -1;
        if (t.length < 2) return;
        t.forEach(function (e, i) { if (e !== focus && /is-active|is-selected|\bon\b/.test(e.className)) now = i; });
        if (now < 0) now = t.indexOf(focus);
        if (now < 0) now = tab.now || 0;
        tab.now = (now + dir + t.length) % t.length;
        press(t[tab.now], 0);
        setTimeout(function () { if (on) put(first(null)); }, 120);
    }
    // The button that ends a window, such as "Next" or "Leave": the last one below its content.
    function mainButton() {
        var best = nearest(function (c) { return c.e.closest('.footer') && words(c.e) ? -c.b.left : Infinity; });
        return best && best.e;
    }

    function back() {
        var typing = document.activeElement;
        if (typing && /^(INPUT|TEXTAREA)$/.test(typing.tagName) && !/^(range|checkbox|radio)$/.test(typing.type)) { typing.blur(); return; }
        // The window's own way out. Not after a battle: "Leave" would leave the loot there.
        var out = shows('.combat-result-screen, .tactical-combat-result-screen') ? [] : choices().filter(function (c) {
            return /^(cancel|leave|back|close|no)$/i.test(words(c.e)) && state(c) === 1;
        });
        if (out.length === 1) press(out[0].e, 0); else window.OpenBrosNative.padBack();
    }

    function skill(dir) {
        var all = [].filter.call(document.querySelectorAll('.skills-container .skill'), function (e) {
            var no = e.querySelector('.overlay-layer img');
            return seen(e) && !(no && +getComputedStyle(no).opacity > 0.1);
        });
        if (!all.length) return;
        var now = -1;
        all.forEach(function (e, i) {
            var data = window.jQuery(e).data('skill');
            if (data && data['selected-by-backend']) now = i;
        });
        press(all[now < 0 ? (dir > 0 ? 0 : all.length - 1) : (now + dir + all.length) % all.length], 0);
        pointer('move', { x: innerWidth / 2, y: innerHeight * 0.45 }); // or its tooltip stays open
    }
    function speed(dir) {
        var all = ['pause', 'normal-time', 'fast-time', 'very-fast-time', 'super-fast-time'].map(function (n) {
            return [].filter.call(document.querySelectorAll('.l-' + n + '-button .ui-control'), seen)[0];
        }).filter(Boolean), now = 0;
        all.forEach(function (e, i) {
            var img = e.querySelector('img');
            if (img && !/disabled/.test(img.getAttribute('src') || '')) now = i;
        });
        var to = Math.min(all.length - 1, Math.max(0, now + dir));
        if (to !== now) press(all[to], 0);
        pointer('move', { x: innerWidth / 2, y: innerHeight * 0.45 });
    }

    // What the buttons do here, at the lower left.
    var GLYPH = {
        xbox: { A: 'A', B: 'B', X: 'X', Y: 'Y', LB: 'LB', RB: 'RB', LT: 'LT', RT: 'RT', VIEW: '⧉', MENU: '☰', PAD: '✥', RS: 'RS', L3: 'L3', R3: 'R3' },
        ps: { A: '✕', B: '○', X: '□', Y: '△', LB: 'L1', RB: 'R1', LT: 'L2', RT: 'R2', VIEW: 'Create', MENU: 'Options', PAD: '✥', RS: 'R', L3: 'L3', R3: 'R3' }
    };
    function hints() {
        if (mode === 'world') return [['A', 'Travel'], ['X', 'Pause'], ['Y', 'Company'], ['LB RB', 'Speed'], ['LT RT', 'Zoom'], ['PAD', 'Buttons'], ['L3', 'Follow'], ['MENU', 'Menu']];
        if (mode === 'battle') return [['A', 'Act'], ['B', 'Cancel'], ['X', 'Wait'], ['Y', 'Hold: end turn'], ['LB RB', 'Skills'], ['LT RT', 'Zoom'], ['PAD', 'Move by tile'], ['L3', 'Whose turn'], ['R3', 'Inventory'], ['VIEW', 'Buttons']];
        if (carried) return [['A', 'Put down'], ['B', 'Put back']];
        var out = [['A', 'Select'], ['B', bar ? 'Back to the map' : 'Back']], grab = focus && focus.closest(GRAB);
        if (grab) out.push(['X', 'Use'], ['Y', 'Pick up']);
        if (tabs().length > 1) out.push(['LB RB', 'Tabs']);
        if (mode === 'menu' && shows('.character-screen')) out.push(['LT RT', 'Next man']);
        var end = mode === 'menu' && mainButton();
        if (end && words(end).length < 20) out.push(['MENU', words(end)]);
        return out;
    }
    function draw(ringOnly) {
        if (!on || !document.body) return;
        if (!ring) {
            ring = document.createElement('div');
            ring.className = 'obs-pad obs-pad-ring';
            help = document.createElement('div');
            help.className = 'obs-pad obs-pad-help';
            document.body.appendChild(help);
            document.body.appendChild(ring);
        }
        var inMenu = (mode === 'menu' || bar) && usable(focus);
        ring.style.display = inMenu ? 'block' : 'none';
        if (inMenu) {
            var b = box(focus);
            ring.style.transform = 'translate(' + (b.left - 4) + 'px,' + (b.top - 4) + 'px)';
            ring.style.width = b.width + 8 + 'px';
            ring.style.height = b.height + 8 + 'px';
            ring.classList.toggle('carries', !!carried);
        }
        if (ringOnly) return; // the hints follow with the next tick
        var now = performance.now(), about = mode + bar + !!carried + style;
        if (focus === draw.focus && about === draw.about && now - draw.time < 1000) return;
        draw.focus = focus; draw.about = about; draw.time = now;
        var list = hints(), text = JSON.stringify(list) + style;
        if (text !== shown) {
            shown = text;
            help.innerHTML = '';
            list.forEach(function (h) {
                var row = help.appendChild(document.createElement('div'));
                h[0].split(' ').forEach(function (g) {
                    var i = row.appendChild(document.createElement('i'));
                    i.className = 'g-' + g;
                    i.textContent = GLYPH[style][g];
                });
                var label = row.appendChild(document.createElement('span'));
                label.textContent = h[1];
                if (h[0] === 'Y' && mode === 'battle') { row.className = 'hold'; row.appendChild(document.createElement('b')); }
            });
        }
        // Beside the windows, never on them.
        help.style.display = '';
        var at = box(help), under = document.elementsFromPoint(at.right - 4, at.top + 4).concat(document.elementsFromPoint(at.right - 4, (at.top + at.bottom) / 2));
        var hidden = mode === 'menu' && under.some(function (e) { return e.closest('.ui-control.dialog, .l-dialog-container, .character-screen .left-panel'); });
        help.style.visibility = hidden ? 'hidden' : 'visible';
    }

    function tick() {
        if (!on) return;
        looked = null;
        var now = findMode();
        if (carried && (now !== mode || !carriedItem.isConnected || !carriedItem.offsetWidth)) { // its window is gone
            pointer('up', carried);
            carried = null;
        }
        if (now !== mode) {
            if (now === 'menu' || mode === 'menu') { focus = null; last = null; }
            mode = now;
            if (mode === 'menu') bar = false;
        }
        if ((mode === 'menu' || bar) && !carried && !usable(focus)) {
            // The old place, if only its button went; the start of the window, if a new one lies on top.
            put(first(focus && !focus.isConnected ? last : null));
            if (!focus) bar = false;
        }
        report();
        draw();
    }
    function report() {
        var state = bar ? 'bar' : mode === 'menu' && shows('.character-screen') ? 'character' : mode;
        if (state !== sent) { sent = state; window.OpenBrosNative.padMode(state); }
    }

    window.__obsPad = function (what, a, b) {
        if (what === 'off') {
            if (carried) drop();
            on = bar = false;
            sent = mode = '';
            focus = null;
            clearInterval(timer);
            if (ring) { ring.style.display = help.style.display = 'none'; }
            return;
        }
        if (!on) {
            on = true;
            timer = setInterval(tick, 150);
            tick();
        }
        looked = null;
        var inMenu = mode === 'menu' || bar;
        if (what === 'on') { style = a; shown = ''; draw.time = -1e9; draw(); }
        else if (what === 'bar') { bar = !bar && mode !== 'menu'; focus = null; tick(); if (!bar) pointer('move', { x: innerWidth / 2, y: innerHeight * 0.45 }); }
        else if (what === 'hold') { var h = help && help.querySelector('.hold'); if (h) h.classList.toggle('held', !!a); }
        else if (what === 'skill') skill(a);
        else if (what === 'speed') speed(a);
        else if (!inMenu) return;
        else if (what === 'go') go(a, b);
        else if (what === 'press') { if (carried) carry(); else press(focus, 0); }
        else if (what === 'use') { if (!carried && focus && focus.closest(GRAB)) press(focus, 2); }
        else if (what === 'carry') carry();
        else if (what === 'back') { if (carried) drop(); else if (bar) window.__obsPad('bar'); else back(); }
        else if (what === 'tab') tab(a);
        else if (what === 'main') { var m = mainButton(); if (m) press(m, 0); }
        else if (what === 'page' || what === 'scroll') {
            var at = focus && listOf(focus) || [].filter.call(document.querySelectorAll('.aciScrollBar'), seen)[0];
            if (at) scroll(at, what === 'page' ? a * box(at).height * 0.8 : a);
        }
    };
})();
"""
}
