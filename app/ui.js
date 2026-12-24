/* OLUI: renders the controls of a light from its schema (schema.json).
 *
 * Classic script, shared by the light's own web page and the Bluetooth app; also loads in Node
 * (vm) for the tests. Emits the same hooks as the light's page: data-control="<control id>" (power,
 * mode, spread, chips, grads, wheel, wheel2, brightness, white, speed, speed2, current) and
 * data-preset="<key>", and uses
 * the page's CSS classes.
 *
 *   const s = OLUI.sender((values) => send(values), 150);
 *   const ui = OLUI.render(container, schema, { onChange: s.change, busy: s.busy, switchHost });
 *   ui.update(values)                    // live state (poll or event), held back during input
 *   ui.update(values, { response: true }) // the answer to our own change
 *   ui.destroy()
 *
 * Settings (settings_schema.json): OLUI.renderSettings(container, settings, opts), see below. Used by the app;
 * the light's page loads the same file and may use it as well.
 *
 * Options: onChange(part) gets every user change (fields of the light, including "sets" such as
 * on:true); busy() tells whether a change is still on its way; switchHost (optional element)
 * receives the power switch, e.g. a page header; without it the switch sits in a row on top.
 *
 * Any control may carry "show":{"<field>":[numbers], ...}: it is shown only while every listed
 * field's value is in its list (AND); a missing field counts as matching, e.g. from an older light.
 * Not applied to the switch in switchHost. A preset chip is marked active (class "chip on",
 * aria-pressed) while every field of its v except "on" equals the current values. "c2" gives the
 * chip's dot a second colour (a gradient).
 *
 * View flags: a chip {"key","name","ui":"<flag>"} (no v) toggles a local flag 0/1 that is never
 * sent; "show" may test it like a field. It is active while the flag is 1. When values from the
 * light (ui.update without response: loading, another phone) change the active chips of its visible
 * row, the flag opens if no other chip of the row matches and closes if one does. Local input never
 * flips it (no wheel vanishing under the finger); a row shown by local input starts closed; tapping
 * a chip of the row closes it.
 */
(function (root) {
  "use strict";

  const HOLD_MS = 1500; // live updates wait this long after the last input (as the page's poll did)
  const FIELD = /^[a-z][a-z0-9_]{0,31}$/;
  const ID = /^[a-z][a-z0-9_-]{0,31}$/;
  const COLOR = /^#[0-9a-fA-F]{3,8}$/;
  const TYPES = ["switch", "color", "presets", "slider", "readout"];

  /* ------------------------------------------------------------ pure helpers */

  function hsv2rgb(h, s, v) {
    const f = (n) => { const k = (n + h / 60) % 6; return v - v * s * Math.max(0, Math.min(k, 4 - k, 1)); };
    return [Math.round(f(5) * 255), Math.round(f(3) * 255), Math.round(f(1) * 255)];
  }

  function rgb2hs(r, g, b) {
    const mx = Math.max(r, g, b), mn = Math.min(r, g, b), d = mx - mn;
    let h = 0;
    if (d) {
      if (mx === r) h = ((g - b) / d) % 6; else if (mx === g) h = (b - r) / d + 2; else h = (r - g) / d + 4;
      h *= 60; if (h < 0) h += 360;
    }
    return [h, mx ? d / mx : 0];
  }

  const num = (v, dflt) => (typeof v === "number" && isFinite(v) ? v : dflt);

  function formatValue(display, v, min, max) {
    if (display === "percent") return Math.round(((v - min) * 100) / (max - min)) + " %";
    if (display === "amps") return (v / 1000).toFixed(1) + " A";
    return String(v);
  }

  function fail(i, msg) { throw new Error("schema: control " + i + ": " + msg); }

  function checkShow(i, show) {
    if (!show || typeof show !== "object" || Array.isArray(show)) fail(i, "show must be an object");
    const keys = Object.keys(show);
    if (!keys.length) fail(i, "show needs a field");
    for (const k of keys) {
      if (!FIELD.test(k)) fail(i, "show: bad field name " + k);
      const list = show[k];
      if (!Array.isArray(list) || !list.length || !list.every((v) => typeof v === "number" && isFinite(v))) fail(i, "show needs a list of numbers for " + k);
    }
  }

  // Whether a control is shown for the given values (see "show" above).
  function visible(c, values) {
    if (!c.show) return true;
    values = values || {};
    return Object.keys(c.show).every((k) => values[k] === undefined || c.show[k].indexOf(values[k]) >= 0);
  }

  // Whether a preset matches the values: every field of v except "on" (at least one) is equal;
  // a view chip (ui) while its flag is 1.
  function presetActive(p, values) {
    values = values || {};
    if (p.ui !== undefined) return values[p.ui] === 1;
    const keys = Object.keys(p.v).filter((k) => k !== "on");
    return keys.length > 0 && keys.every((k) => values[k] === p.v[k]);
  }

  function checkValues(i, obj, what) {
    if (!obj || typeof obj !== "object" || Array.isArray(obj)) fail(i, what + " must be an object");
    for (const k of Object.keys(obj)) {
      if (!FIELD.test(k)) fail(i, what + ": bad field name " + k);
      const v = obj[k];
      if (typeof v !== "boolean" && !(typeof v === "number" && isFinite(v))) fail(i, what + "." + k + " must be a number or boolean");
    }
  }

  // Checks a schema and returns the controls this renderer knows. Unknown control types are
  // skipped (a newer light may offer more); malformed known controls throw.
  function validate(schema) {
    if (!schema || typeof schema !== "object") throw new Error("schema: not an object");
    if (schema.schema !== 1) throw new Error("schema: unsupported version " + schema.schema);
    if (typeof schema.kind !== "string") throw new Error("schema: kind missing");
    if (!Array.isArray(schema.controls)) throw new Error("schema: controls missing");
    const ids = new Set();
    const out = [];
    schema.controls.forEach((c, i) => {
      if (!c || typeof c !== "object" || typeof c.type !== "string") fail(i, "type missing");
      if (TYPES.indexOf(c.type) < 0) return;
      if (typeof c.id !== "string" || !ID.test(c.id)) fail(i, "bad id");
      if (ids.has(c.id)) fail(i, "duplicate id " + c.id);
      ids.add(c.id);
      if (c.label !== undefined && typeof c.label !== "string") fail(i, "label must be text");
      if (c.sets !== undefined) checkValues(i, c.sets, "sets");
      if (c.show !== undefined) checkShow(i, c.show);
      if (c.type === "color") {
        if (!Array.isArray(c.fields) || c.fields.length !== 3 || !c.fields.every((f) => typeof f === "string" && FIELD.test(f))) fail(i, "fields must be 3 field names");
      } else if (c.type === "presets") {
        if (!Array.isArray(c.items) || !c.items.length) fail(i, "items missing");
        const keys = new Set();
        for (const p of c.items) {
          if (!p || typeof p.key !== "string" || !ID.test(p.key) || keys.has(p.key)) fail(i, "bad or duplicate preset key");
          keys.add(p.key);
          if (typeof p.name !== "string") fail(i, "preset name missing");
          if (p.c !== undefined && (typeof p.c !== "string" || !COLOR.test(p.c))) fail(i, "bad preset colour");
          if (p.c2 !== undefined && (typeof p.c2 !== "string" || !COLOR.test(p.c2) || p.c === undefined)) fail(i, "bad preset colour");
          if (p.ui !== undefined) {
            if (typeof p.ui !== "string" || !FIELD.test(p.ui) || p.v !== undefined) fail(i, "preset " + p.key + ": ui needs a flag name and no v");
          } else {
            checkValues(i, p.v, "preset " + p.key);
          }
        }
      } else {
        if (typeof c.field !== "string" || !FIELD.test(c.field)) fail(i, "bad field");
      }
      if (c.type === "slider") {
        if (typeof c.min !== "number" || typeof c.max !== "number" || !(c.min < c.max)) fail(i, "min < max needed");
        if (c.display !== undefined && c.display !== "percent" && c.display !== "raw") fail(i, "bad display");
        if (c.track !== undefined && (typeof c.track !== "string" || !COLOR.test(c.track))) fail(i, "bad track colour");
      }
      if (c.type === "readout") {
        if (c.display !== undefined && c.display !== "amps" && c.display !== "raw") fail(i, "bad display");
        if (c.badge !== undefined && (!c.badge || typeof c.badge.field !== "string" || !FIELD.test(c.badge.field) || typeof c.badge.text !== "string")) fail(i, "bad badge");
      }
      out.push(c);
    });
    return out;
  }

  // What a control shows for the given values.
  function controlState(c, values) {
    values = values || {};
    switch (c.type) {
      case "switch":
        return { on: values[c.field] === true };
      case "color": {
        const r = num(values[c.fields[0]], 0), g = num(values[c.fields[1]], 0), b = num(values[c.fields[2]], 0);
        const hs = rgb2hs(r, g, b);
        return { r: r, g: g, b: b, show: r + g + b > 0, h: hs[0], s: hs[1] };
      }
      case "slider": {
        const v = Math.min(c.max, Math.max(c.min, num(values[c.field], c.min)));
        return { value: v, text: formatValue(c.display, v, c.min, c.max) };
      }
      case "readout": {
        const text = (c.label ? c.label + ": " : "") + formatValue(c.display, num(values[c.field], 0));
        return { text: text, badge: c.badge && values[c.badge.field] === true ? c.badge.text : null };
      }
      case "presets":
        return { active: c.items.filter((p) => presetActive(p, values)).map((p) => p.key) };
      default:
        return {};
    }
  }

  // Drag guard. response: values answer our own change (the page's renderDetail(true)): only the
  // wheel being dragged and the focused slider keep their local value. Otherwise (live state):
  // nothing changes while dragging, while a change is on its way or within HOLD_MS of the last input.
  function shouldApply(type, st) {
    if (st.response) {
      if (type === "color") return !st.dragging;
      if (type === "slider") return !st.focused;
      return true;
    }
    return !(st.dragging || st.sending || st.now - st.lastInput < HOLD_MS);
  }

  // Sends at most every `ms` milliseconds; changes are merged and the last value always arrives.
  // sendFn(values) returns a promise and reports its own errors.
  function sender(sendFn, ms) {
    ms = ms || 150;
    let pending = {};
    let timer = null;
    let sending = false;
    async function flush() {
      timer = null;
      if (sending) { timer = setTimeout(flush, 50); return; }
      const body = pending;
      pending = {};
      if (Object.keys(body).length === 0) return;
      sending = true;
      try {
        await sendFn(body);
      } catch (e) {
        if (root.console) root.console.error(e);
      } finally {
        sending = false;
      }
    }
    return {
      change: function (part) {
        Object.assign(pending, part);
        if (!timer) timer = setTimeout(flush, ms);
      },
      busy: function () { return sending || timer !== null; },
      cancel: function () { clearTimeout(timer); timer = null; pending = {}; },
    };
  }

  /* ------------------------------------------------------------ rendering */

  function render(container, schema, opts) {
    opts = opts || {};
    const controls = validate(schema);
    const doc = container.ownerDocument;
    const win = doc.defaultView || root;
    const model = {};
    const view = {}; // local view flags of ui chips, never sent
    const autos = []; // {c, flag, sig}: rows whose flag opens when none of their chips matches
    const parts = []; // {c, input, node, paint(state, apply), redraw?}; node: hidden by "show", may be null
    const nodes = []; // created top-level nodes, removed on destroy
    const listeners = [];
    let lastInput = 0;
    let dragging = false;
    let deferTimer = null;
    let destroyed = false;

    const el = (tag, cls) => { const e = doc.createElement(tag); if (cls) e.className = cls; return e; };
    const on = (t, type, fn) => { t.addEventListener(type, fn); listeners.push([t, type, fn]); };
    const place = (node) => { container.append(node); nodes.push(node); };

    function userChange(part) {
      Object.assign(model, part);
      lastInput = Date.now();
      paint(true);
      if (opts.onChange) opts.onChange(part);
    }

    const merged = () => Object.assign({}, model, view);

    // View flags follow their row (see above). outside: the values came from the light, not from
    // this user's input or the answer to it.
    function autoView(outside) {
      for (const a of autos) {
        const vals = merged();
        if (!visible(a.c, vals)) { a.sig = null; continue; } // judged again when the row shows
        const sig = a.c.items.filter((p) => p.ui === undefined && presetActive(p, vals)).map((p) => p.key).join(",");
        if (sig !== a.sig) {
          if (outside) view[a.flag] = sig ? 0 : 1;
          else if (a.sig === null) view[a.flag] = 0; // the row was shown by local input: closed
          a.sig = sig;
        }
      }
    }

    function paint(response, outside) {
      const st = {
        response: response, now: Date.now(), lastInput: lastInput, dragging: dragging,
        sending: opts.busy ? !!opts.busy() : false, focused: false,
      };
      autoView(!!outside);
      const vals = merged();
      for (const p of parts) {
        let shown = false;
        if (p.node) {
          const was = !p.node.hidden;
          p.node.hidden = !visible(p.c, vals);
          shown = !was && !p.node.hidden;
        }
        st.focused = !!p.input && doc.activeElement === p.input;
        p.paint(controlState(p.c, vals), shouldApply(p.c.type, st));
        if (shown && p.redraw) p.redraw(); // the wheel had no width while hidden
      }
    }

    function held() {
      return dragging || (opts.busy && opts.busy()) || Date.now() - lastInput < HOLD_MS;
    }

    function deferPaint() {
      if (deferTimer) return;
      const wait = Math.max(50, lastInput + HOLD_MS - Date.now());
      deferTimer = setTimeout(function () {
        deferTimer = null;
        if (destroyed) return;
        if (held()) deferPaint(); else paint(false, true);
      }, wait);
    }

    for (const c of controls) {
      if (c.type === "switch") {
        const b = el("button", "switch");
        b.type = "button";
        b.dataset.control = c.id;
        b.setAttribute("role", "switch");
        b.setAttribute("aria-label", c.label || c.id);
        on(b, "click", function () {
          const part = {};
          part[c.field] = model[c.field] !== true;
          userChange(part);
        });
        let row = null;
        if (opts.switchHost) {
          opts.switchHost.append(b);
          nodes.push(b);
        } else {
          row = el("div", "power-row");
          const lab = el("span");
          lab.textContent = c.label || "";
          row.append(lab, b);
          place(row);
        }
        parts.push({ c: c, input: null, node: row, paint: function (s) {
          b.className = "switch" + (s.on ? " on" : "");
          b.setAttribute("aria-checked", s.on ? "true" : "false");
        } });
      } else if (c.type === "color") {
        parts.push(colorWheel(c));
      } else if (c.type === "presets") {
        const box = el("div", "chips");
        box.dataset.control = c.id;
        const chips = [];
        const flags = c.items.filter((p) => p.ui !== undefined).map((p) => p.ui);
        for (const f of flags) {
          view[f] = 0;
          autos.push({ c: c, flag: f, sig: null });
        }
        for (const p of c.items) {
          const b = el("button", "chip");
          b.type = "button";
          b.dataset.preset = p.key;
          if (p.c) {
            const i = el("i");
            i.style.background = p.c2 ? "linear-gradient(90deg, " + p.c + ", " + p.c2 + ")" : p.c;
            b.append(i);
          }
          b.append(p.name);
          if (p.ui !== undefined) {
            on(b, "click", function () { view[p.ui] = view[p.ui] === 1 ? 0 : 1; paint(true); });
          } else {
            on(b, "click", function () {
              for (const f of flags) view[f] = 0; // a chosen colour closes the row's custom view
              userChange(Object.assign({}, p.v));
            });
          }
          box.append(b);
          chips.push({ key: p.key, b: b });
        }
        place(box);
        parts.push({ c: c, input: null, node: box, paint: function (s) {
          for (const x of chips) {
            const active = s.active.indexOf(x.key) >= 0;
            x.b.className = "chip" + (active ? " on" : "");
            x.b.setAttribute("aria-pressed", active ? "true" : "false");
          }
        } });
      } else if (c.type === "slider") {
        const wrap = el("div", "slider");
        const lab = el("div", "lab");
        const name = el("span");
        name.textContent = c.label || c.id;
        const val = el("b");
        lab.append(name, val);
        const input = el("input");
        input.type = "range";
        input.min = String(c.min);
        input.max = String(c.max);
        input.dataset.control = c.id;
        input.setAttribute("aria-label", c.label || c.id);
        if (c.track) input.style.setProperty("--track", "linear-gradient(90deg, #222 0%, " + c.track + " 100%)");
        on(input, "input", function () {
          const part = Object.assign({}, c.sets);
          part[c.field] = +input.value;
          userChange(part);
        });
        wrap.append(lab, input);
        place(wrap);
        parts.push({ c: c, input: input, node: wrap, paint: function (s, apply) {
          if (apply) input.value = String(s.value);
          val.textContent = formatValue(c.display, +input.value, c.min, c.max);
        } });
      } else if (c.type === "readout") {
        const st = el("div", "stat");
        st.dataset.control = c.id;
        place(st);
        parts.push({ c: c, input: null, node: st, paint: function (s) {
          st.textContent = s.text;
          if (s.badge) {
            const b = el("span", "badge");
            b.textContent = s.badge;
            st.append(b);
          }
        } });
      }
    }

    function colorWheel(c) {
      const wrap = el("div", "wheel-wrap");
      wrap.dataset.control = c.id;
      const canvas = el("canvas");
      canvas.setAttribute("aria-label", c.label || "Colour wheel");
      wrap.append(canvas);
      place(wrap);
      const w = { base: null, size: 0, h: 0, s: 0, show: false };

      function draw() {
        if (!canvas.getContext || typeof root.ImageData === "undefined") return;
        const dpr = Math.min(win.devicePixelRatio || 1, 2);
        const size = Math.round(canvas.clientWidth * dpr);
        if (!size) return;
        if (size !== w.size) {
          w.size = size;
          canvas.width = canvas.height = size;
          const img = new root.ImageData(size, size), R = size / 2;
          for (let y = 0; y < size; y++) {
            for (let x = 0; x < size; x++) {
              const dx = x + 0.5 - R, dy = y + 0.5 - R, d = Math.hypot(dx, dy);
              const i = (y * size + x) * 4;
              if (d > R) continue;
              const rgb = hsv2rgb((Math.atan2(dy, dx) * 180 / Math.PI + 360) % 360, Math.min(1, d / (R - 1)), 1);
              img.data[i] = rgb[0]; img.data[i + 1] = rgb[1]; img.data[i + 2] = rgb[2];
              img.data[i + 3] = d > R - 1.5 ? Math.max(0, (R - d) / 1.5) * 255 : 255;
            }
          }
          w.base = doc.createElement("canvas");
          w.base.width = w.base.height = size;
          w.base.getContext("2d").putImageData(img, 0, 0);
        }
        const ctx = canvas.getContext("2d");
        ctx.clearRect(0, 0, size, size);
        ctx.drawImage(w.base, 0, 0);
        if (!w.show) return;
        const R = size / 2, a = w.h * Math.PI / 180, rr = w.s * (R - 1);
        const x = R + Math.cos(a) * rr, y = R + Math.sin(a) * rr, m = size * 0.045;
        const rgb = hsv2rgb(w.h, w.s, 1);
        ctx.beginPath(); ctx.arc(x, y, m + 3 * dpr, 0, Math.PI * 2); ctx.fillStyle = "rgba(0,0,0,.45)"; ctx.fill();
        ctx.beginPath(); ctx.arc(x, y, m, 0, Math.PI * 2); ctx.fillStyle = "rgb(" + rgb.join(",") + ")"; ctx.fill();
        ctx.lineWidth = 3 * dpr; ctx.strokeStyle = "#fff"; ctx.stroke();
      }

      function pick(e) {
        const rect = canvas.getBoundingClientRect();
        const R = rect.width / 2, dx = e.clientX - rect.left - R, dy = e.clientY - rect.top - R;
        if (!R) return;
        w.h = (Math.atan2(dy, dx) * 180 / Math.PI + 360) % 360;
        w.s = Math.min(1, Math.hypot(dx, dy) / R);
        w.show = true;
        draw();
        const rgb = hsv2rgb(w.h, w.s, 1);
        const part = Object.assign({}, c.sets);
        part[c.fields[0]] = rgb[0]; part[c.fields[1]] = rgb[1]; part[c.fields[2]] = rgb[2];
        wrap.dataset.rgb = rgb.join(",");
        userChange(part);
      }

      on(wrap, "pointerdown", function (e) {
        dragging = true;
        if (wrap.setPointerCapture) wrap.setPointerCapture(e.pointerId);
        pick(e);
      });
      on(wrap, "pointermove", function (e) { if (dragging) pick(e); });
      const endDrag = function () { dragging = false; };
      on(wrap, "pointerup", endDrag);
      on(wrap, "pointercancel", endDrag);
      if (win.addEventListener) on(win, "resize", function () { w.size = 0; draw(); });

      return { c: c, input: null, node: wrap, redraw: function () { w.size = 0; draw(); }, paint: function (s, apply) {
        if (!apply) return;
        w.show = s.show;
        w.h = s.h;
        w.s = s.s;
        wrap.dataset.rgb = s.r + "," + s.g + "," + s.b;
        draw();
      } };
    }

    return {
      update: function (values, o) {
        if (destroyed || !values || typeof values !== "object") return;
        Object.assign(model, values);
        const response = !!(o && o.response);
        if (!response && held()) { deferPaint(); return; }
        paint(response, !response); // a response answers our own change: it never flips a view flag
      },
      // Call when the container became visible or changed size (the wheel needs a real width).
      redraw: function () { for (const p of parts) if (p.redraw) p.redraw(); },
      values: function () { return Object.assign({}, model); },
      destroy: function () {
        destroyed = true;
        clearTimeout(deferTimer);
        for (const l of listeners) l[0].removeEventListener(l[1], l[2]);
        for (const n of nodes) n.remove();
        parts.length = 0;
      },
    };
  }

  /* ------------------------------------------------------------ settings (settings_schema.json) */

  const OP = /^[a-z][a-z0-9_.]{0,31}$/;
  const ITEM_TYPES = ["info", "action", "form"];
  const KINDS = ["text", "password", "network"];

  function sfail(where, msg) { throw new Error("settings: " + where + ": " + msg); }

  // Checks a settings description and returns its groups with the items this renderer knows.
  // Unknown item types are skipped (a newer light may offer more); malformed groups and items throw.
  function validateSettings(settings) {
    if (!settings || typeof settings !== "object") throw new Error("settings: not an object");
    if (settings.settings !== 1) throw new Error("settings: unsupported version " + settings.settings);
    if (!Array.isArray(settings.groups)) throw new Error("settings: groups missing");
    const gids = new Set();
    const ids = new Set();
    return settings.groups.map(function (g, gi) {
      const gw = "group " + gi;
      if (!g || typeof g !== "object") sfail(gw, "not an object");
      if (typeof g.id !== "string" || !ID.test(g.id) || gids.has(g.id)) sfail(gw, "bad or duplicate id");
      gids.add(g.id);
      if (typeof g.label !== "string") sfail(gw, "label missing");
      if (g.role !== "admin" && g.role !== "user") sfail(gw, "role must be admin or user");
      if (!Array.isArray(g.items)) sfail(gw, "items missing");
      const items = [];
      g.items.forEach(function (it, ii) {
        const w = g.id + " item " + ii;
        if (!it || typeof it !== "object" || typeof it.type !== "string") sfail(w, "type missing");
        if (ITEM_TYPES.indexOf(it.type) < 0) return;
        if (typeof it.id !== "string" || !ID.test(it.id) || ids.has(it.id)) sfail(w, "bad or duplicate id");
        ids.add(it.id);
        if (typeof it.op !== "string" || !OP.test(it.op)) sfail(w, "bad op");
        if (it.type === "action") {
          if (typeof it.label !== "string") sfail(w, "label missing");
          if (it.confirm !== undefined && typeof it.confirm !== "string") sfail(w, "confirm must be text");
        } else if (it.type === "form") {
          if (typeof it.submit !== "string") sfail(w, "submit missing");
          if (it.confirm !== undefined && typeof it.confirm !== "string") sfail(w, "confirm must be text");
          if (!Array.isArray(it.inputs) || !it.inputs.length) sfail(w, "inputs missing");
          const names = new Set();
          for (const f of it.inputs) {
            if (!f || typeof f.name !== "string" || !FIELD.test(f.name) || names.has(f.name)) sfail(w, "bad or duplicate input name");
            names.add(f.name);
            if (typeof f.label !== "string") sfail(w, "input label missing");
            if (KINDS.indexOf(f.kind) < 0) sfail(w, "bad input kind");
            if (f.kind === "network" && (typeof f.scan !== "string" || !OP.test(f.scan))) sfail(w, "network needs a scan op");
            if (f.kind !== "network" && f.scan !== undefined) sfail(w, "scan only for network");
            if (f.optional !== undefined && typeof f.optional !== "boolean") sfail(w, "optional must be true or false");
            if (f.repeat !== undefined && typeof f.repeat !== "boolean") sfail(w, "repeat must be true or false");
          }
        }
        items.push(it);
      });
      return { id: g.id, label: g.label, role: g.role, items: items };
    });
  }

  /* Renders the groups of the phone's role, one card each.
   *
   *   const s = OLUI.renderSettings(container, settings, { request, role, onRole, onRestart, onForget, errText, confirm });
   *   s.refresh(["wifi"])  // read the info items with these ids again (settings event)
   *   s.destroy()
   *
   * request(op, args) returns a promise of the reply data. Actions and forms show data.message, and data.text in a
   * <pre class="log"> below it. A reply with role ("admin"/"user") calls onRole(role); one with forget: true calls
   * onForget(data) (the light forgot this phone), otherwise one with restart: true calls onRestart(data).
   * errText(e) turns an error into text; confirm(text) asks (default: window.confirm), for actions and forms with
   * confirm. Everything from the light is set as text (textContent), never as HTML. */
  function renderSettings(container, settings, opts) {
    opts = opts || {};
    const groups = validateSettings(settings).filter(function (g) { return g.role === opts.role; });
    const doc = container.ownerDocument;
    const win = doc.defaultView || root;
    const nodes = [];
    const listeners = [];
    const infos = [];
    let destroyed = false;

    const el = (tag, cls) => { const e = doc.createElement(tag); if (cls) e.className = cls; return e; };
    const on = (t, type, fn) => { t.addEventListener(type, fn); listeners.push([t, type, fn]); };
    const errText = (e) => (opts.errText ? opts.errText(e) : (e && e.message) || String(e));
    const ask = (text) => (opts.confirm ? opts.confirm(text) : !win.confirm || win.confirm(text));
    const setMsg = (box, text, isErr) => { box.textContent = text || ""; box.className = "msg" + (isErr ? " err" : ""); };

    // A reply's text (diagnostics, log) as plain text; hidden while there is none.
    function textBox() {
      const pre = el("pre", "log");
      pre.hidden = true;
      return pre;
    }
    const setText = (pre, text) => { pre.textContent = text || ""; pre.hidden = !text; };

    function handleReply(data, box, pre) {
      if (destroyed) return;
      const text = data && typeof data.text === "string" ? data.text : "";
      setMsg(box, data && typeof data.message === "string" ? data.message : text ? "" : "Done.", false);
      setText(pre, text);
      if (data && (data.role === "admin" || data.role === "user") && opts.onRole) opts.onRole(data.role);
      if (data && data.forget === true) { if (opts.onForget) opts.onForget(data); } // the phone is gone: no reconnect
      else if (data && data.restart === true && opts.onRestart) opts.onRestart(data);
    }

    function info(it) {
      const box = el("div", "stat");
      box.dataset.control = it.id;
      let seq = 0;
      const load = async function () {
        const n = ++seq;
        try {
          const d = await opts.request(it.op, {});
          if (destroyed || n !== seq) return;
          box.textContent = d && typeof d.text === "string" ? d.text : "";
          box.className = "stat";
        } catch (e) {
          if (destroyed || n !== seq) return;
          box.textContent = errText(e);
          box.className = "stat err";
        }
      };
      infos.push({ id: it.id, load: load });
      load();
      return [box];
    }

    function action(it) {
      const b = el("button", "btn sec");
      b.type = "button";
      b.dataset.control = it.id;
      b.textContent = it.label;
      const msg = el("div", "msg");
      const pre = textBox();
      on(b, "click", async function () {
        if (it.confirm && !ask(it.confirm)) return;
        b.disabled = true;
        setMsg(msg, "", false);
        setText(pre, "");
        try {
          handleReply(await opts.request(it.op, {}), msg, pre);
        } catch (e) {
          if (!destroyed) setMsg(msg, errText(e), true);
        } finally {
          b.disabled = false;
        }
      });
      return [b, msg, pre];
    }

    function input(it, f, suffix, labelText) {
      const id = "set_" + it.id + "_" + f.name + suffix;
      const lab = el("label", "f");
      lab.htmlFor = id;
      lab.textContent = labelText;
      const inp = el("input");
      inp.id = id;
      inp.type = f.kind === "password" ? "password" : "text";
      inp.dataset.input = f.name + suffix;
      inp.setAttribute("autocomplete", f.kind === "password" ? "new-password" : "off");
      inp.setAttribute("autocapitalize", "off");
      inp.setAttribute("spellcheck", "false");
      return { lab: lab, inp: inp };
    }

    function form(it) {
      const box = el("div", "form");
      box.dataset.control = it.id;
      const msg = el("div", "msg");
      const pre = textBox();
      const fields = []; // {f, inp, again}
      for (const f of it.inputs) {
        const main = input(it, f, "", f.label);
        box.append(main.lab);
        if (f.kind === "network") {
          const row = el("div", "net-row");
          const search = el("button", "chip");
          search.type = "button";
          search.dataset.search = f.name;
          search.textContent = "Search";
          const list = el("div", "chips");
          list.dataset.networks = f.name;
          on(search, "click", async function () {
            search.disabled = true;
            list.textContent = "";
            setMsg(msg, "Searching…", false);
            try {
              const d = await opts.request(f.scan, {});
              if (destroyed) return;
              const nets = (d && Array.isArray(d.networks) ? d.networks : [])
                .filter(function (n) { return n && typeof n.ssid === "string" && n.ssid; })
                .sort(function (a, b) { return num(b.rssi, -127) - num(a.rssi, -127); });
              const seen = new Set();
              for (const n of nets) {
                if (seen.has(n.ssid)) continue; // strongest first, each name once
                seen.add(n.ssid);
                const c = el("button", "chip");
                c.type = "button";
                c.dataset.ssid = n.ssid;
                c.textContent = n.ssid + (n.secure === false ? " (open)" : "");
                on(c, "click", function () { main.inp.value = n.ssid; list.textContent = ""; setMsg(msg, "", false); });
                list.append(c);
              }
              setMsg(msg, seen.size ? "Tap your network, or type the name of a hidden one." : "No networks found. Type the name of a hidden one.", false);
            } catch (e) {
              if (!destroyed) setMsg(msg, errText(e), true);
            } finally {
              search.disabled = false;
            }
          });
          row.append(main.inp, search);
          box.append(row, list);
        } else {
          box.append(main.inp);
        }
        let again = null;
        if (f.repeat) {
          const rep = input(it, f, "_again", f.kind === "password" ? "Repeat the password" : "Repeat");
          box.append(rep.lab, rep.inp);
          again = rep.inp;
        }
        fields.push({ f: f, inp: main.inp, again: again });
      }
      function clearPasswords() {
        for (const x of fields) {
          if (x.f.kind !== "password") continue;
          x.inp.value = "";
          if (x.again) x.again.value = "";
        }
      }
      const submit = el("button", "btn");
      submit.type = "button";
      submit.dataset.submit = it.id;
      submit.textContent = it.submit;
      on(submit, "click", async function () {
        const args = {};
        for (const x of fields) {
          const v = x.inp.value;
          if (!v && !x.f.optional) { setMsg(msg, "Please fill in: " + x.f.label, true); return; }
          if (x.again && x.again.value !== v) { setMsg(msg, "The two entries do not match.", true); return; }
          args[x.f.name] = v; // the repeat field is never sent
        }
        if (it.confirm && !ask(it.confirm)) { clearPasswords(); return; }
        submit.disabled = true;
        setMsg(msg, "Sending…", false);
        setText(pre, "");
        try {
          handleReply(await opts.request(it.op, args), msg, pre);
        } catch (e) {
          if (!destroyed) setMsg(msg, errText(e), true);
        } finally {
          submit.disabled = false;
          clearPasswords();
        }
      });
      box.append(submit, msg, pre);
      return [box];
    }

    for (const g of groups) {
      const card = el("div", "card");
      card.dataset.group = g.id;
      const h = el("h2");
      h.textContent = g.label;
      card.append(h);
      for (const it of g.items) {
        const parts = it.type === "info" ? info(it) : it.type === "action" ? action(it) : form(it);
        for (const p of parts) card.append(p);
      }
      container.append(card);
      nodes.push(card);
    }

    return {
      refresh: function (ids) {
        if (destroyed || !Array.isArray(ids)) return;
        for (const i of infos) if (ids.indexOf(i.id) >= 0) i.load();
      },
      groups: function () { return groups.map(function (g) { return g.id; }); },
      destroy: function () {
        destroyed = true;
        for (const l of listeners) l[0].removeEventListener(l[1], l[2]);
        for (const n of nodes) n.remove();
        listeners.length = 0;
        infos.length = 0;
      },
    };
  }

  root.OLUI = {
    render: render,
    renderSettings: renderSettings,
    validateSettings: validateSettings,
    sender: sender,
    validate: validate,
    controlState: controlState,
    visible: visible,
    presetActive: presetActive,
    shouldApply: shouldApply,
    formatValue: formatValue,
    hsv2rgb: hsv2rgb,
    rgb2hs: rgb2hs,
    HOLD_MS: HOLD_MS,
  };
})(typeof window !== "undefined" ? window : globalThis);
