/* OLUI: renders the controls of a light from its schema (schema.json).
 *
 * Classic script, shared by the light's own web page and the Bluetooth app; also loads in Node
 * (vm) for the tests. Emits the same hooks as the light's page: data-control="power|wheel|
 * brightness|white|current" and data-preset="<key>", and uses the page's CSS classes.
 *
 *   const s = OLUI.sender((values) => send(values), 150);
 *   const ui = OLUI.render(container, schema, { onChange: s.change, busy: s.busy, switchHost });
 *   ui.update(values)                    // live state (poll or event), held back during input
 *   ui.update(values, { response: true }) // the answer to our own change
 *   ui.destroy()
 *
 * Options: onChange(part) gets every user change (fields of the light, including "sets" such as
 * on:true); busy() tells whether a change is still on its way; switchHost (optional element)
 * receives the power switch, e.g. a page header; without it the switch sits in a row on top.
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
          checkValues(i, p.v, "preset " + p.key);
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
    const parts = []; // {c, input, paint(state, apply)}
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

    function paint(response) {
      const st = {
        response: response, now: Date.now(), lastInput: lastInput, dragging: dragging,
        sending: opts.busy ? !!opts.busy() : false, focused: false,
      };
      for (const p of parts) {
        st.focused = !!p.input && doc.activeElement === p.input;
        p.paint(controlState(p.c, model), shouldApply(p.c.type, st));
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
        if (held()) deferPaint(); else paint(false);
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
        if (opts.switchHost) {
          opts.switchHost.append(b);
          nodes.push(b);
        } else {
          const row = el("div", "power-row");
          const lab = el("span");
          lab.textContent = c.label || "";
          row.append(lab, b);
          place(row);
        }
        parts.push({ c: c, input: null, paint: function (s) {
          b.className = "switch" + (s.on ? " on" : "");
          b.setAttribute("aria-checked", s.on ? "true" : "false");
        } });
      } else if (c.type === "color") {
        parts.push(colorWheel(c));
      } else if (c.type === "presets") {
        const box = el("div", "chips");
        box.dataset.control = c.id;
        for (const p of c.items) {
          const b = el("button", "chip");
          b.type = "button";
          b.dataset.preset = p.key;
          if (p.c) {
            const i = el("i");
            i.style.background = p.c;
            b.append(i);
          }
          b.append(p.name);
          on(b, "click", function () { userChange(Object.assign({}, p.v)); });
          box.append(b);
        }
        place(box);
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
        parts.push({ c: c, input: input, paint: function (s, apply) {
          if (apply) input.value = String(s.value);
          val.textContent = formatValue(c.display, +input.value, c.min, c.max);
        } });
      } else if (c.type === "readout") {
        const st = el("div", "stat");
        st.dataset.control = c.id;
        place(st);
        parts.push({ c: c, input: null, paint: function (s) {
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

      return { c: c, input: null, redraw: function () { w.size = 0; draw(); }, paint: function (s, apply) {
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
        paint(response);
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

  root.OLUI = {
    render: render,
    sender: sender,
    validate: validate,
    controlState: controlState,
    shouldApply: shouldApply,
    formatValue: formatValue,
    hsv2rgb: hsv2rgb,
    rgb2hs: rgb2hs,
    HOLD_MS: HOLD_MS,
  };
})(typeof window !== "undefined" ? window : globalThis);
