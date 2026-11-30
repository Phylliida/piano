// The script of tools/monitor.html without a browser, for tests/test_monitor.py.
//
//   node tests/monitor_page.js tools/monitor.html < steps.json
//
// The page's script runs as it is, against the little of a browser's
// document that it uses: elements that keep their children, their classes
// and what is set on them, and draw nothing. The steps, a JSON list, are
// what happens to the page, one after the other; the answer is a JSON list
// with one entry for each:
//   {"message": {...}}     its server sends this (a "state" or a "keys")
//   {"error": true}        its server has gone
//   {"over": [tile, key]}  the pointer comes over that key of the drawing
//   {"row": tile}          ... over that tile's row of the table
//   {"leave": "board"}     the pointer leaves the drawing ("tiles": the table)
//   {"notes": [[tile, key], ...]}
//                          the answer: what the page takes each key's note for
//   {"look": true}         the answer: what the page shows
// A step that is not a question answers null. What a browser makes of the
// page's CSS, and whether the drawing looks right, nothing here can say.
"use strict";

const fs = require("fs"), vm = require("vm");

class Element {
  constructor(tag) {
    this.tag = tag.toLowerCase();
    this.nodes = [];              // elements, and strings for text
    this.parent = null;
    this.className = "";
    this.attrs = {};
    this.dataset = {};
    this.style = {};
    this.handlers = {};
    this.clientWidth = 900;
    const self = this;
    this.classList = {
      contains(name) { return self.className.split(/\s+/).includes(name); },
      add(name) { if (!this.contains(name)) self.className = (self.className + " " + name).trim(); },
      remove(name) {
        self.className = self.className.split(/\s+/).filter(c => c && c !== name).join(" ");
      },
      toggle(name, on) {
        if (on === undefined) on = !this.contains(name);
        if (on) this.add(name); else this.remove(name);
        return on;
      },
    };
  }

  get children() { return this.nodes.filter(n => n instanceof Element); }
  get lastChild() { return this.nodes[this.nodes.length - 1] || null; }

  get textContent() {
    return this.nodes.map(n => n instanceof Element ? n.textContent : n).join("");
  }
  set textContent(text) {
    for (const n of this.children) n.parent = null;
    this.nodes = String(text) === "" ? [] : [String(text)];
  }
  set innerHTML(html) { this.textContent = String(html).replace(/<[^>]*>/g, ""); }

  setAttribute(name, value) {
    if (name === "class") this.className = String(value);
    else if (name.startsWith("data-")) this.dataset[name.slice(5)] = String(value);
    else this.attrs[name] = String(value);
  }

  take(node) {
    if (!(node instanceof Element)) return String(node);
    node.remove();
    node.parent = this;
    return node;
  }
  appendChild(node) { this.nodes.push(this.take(node)); return node; }
  append(...nodes) { for (const n of nodes) this.appendChild(n); }
  prepend(...nodes) { this.nodes.unshift(...nodes.map(n => this.take(n))); }
  remove() {
    if (!this.parent) return;
    this.parent.nodes = this.parent.nodes.filter(n => n !== this);
    this.parent = null;
  }
  insertRow() { return this.appendChild(new Element("tr")); }
  insertCell() { return this.appendChild(new Element("td")); }

  addEventListener(type, handler) { (this.handlers[type] = this.handlers[type] || []).push(handler); }
  happen(type, event) { for (const handler of this.handlers[type] || []) handler(event); }

  // The two kinds of selector the page uses, and lists of them.
  matches(selector) {
    return selector.split(",").some(one => {
      one = one.trim();
      if (/^\.[\w-]+$/.test(one)) return this.classList.contains(one.slice(1));
      const m = /^(\w+)\[data-([\w-]+)\]$/.exec(one);
      if (m) return this.tag === m[1] && this.dataset[m[2]] !== undefined;
      throw new Error("a selector this document does not know: " + one);
    });
  }
  closest(selector) {
    for (let e = this; e; e = e.parent)
      if (e.matches(selector)) return e;
    return null;
  }
  all(selector, into = []) {
    for (const child of this.children) {
      if (child.matches(selector)) into.push(child);
      child.all(selector, into);
    }
    return into;
  }
}

const html = fs.readFileSync(process.argv[2], "utf8");
const byId = new Map();
for (const m of html.matchAll(/<(\w+)[^>]*\sid="([^"]+)"/g)) byId.set(m[2], new Element(m[1]));
const $ = id => {
  if (!byId.has(id)) throw new Error("the page has no element with the id " + id);
  return byId.get(id);
};
const document = {
  getElementById: $,
  createElement: tag => new Element(tag),
  createElementNS: (space, tag) => new Element(tag),
  querySelectorAll(selector) {
    const found = [];
    for (const e of byId.values()) e.all(selector, found);
    return found;
  },
};
let source = null;
class EventSource {
  constructor(url) { this.url = url; source = this; }
}
const page = vm.createContext({ document, window: { addEventListener() {} }, EventSource });
vm.runInContext(/<script>([\s\S]*)<\/script>/.exec(html)[1], page, { filename: "monitor.html" });

function look() {
  const board = $("board"), keys = {};
  for (const g of board.all(".key")) {
    keys[g.dataset.tile + "," + g.dataset.key] = {
      is: g.className, label: g.children[3].textContent, down: +g.children[1].style.opacity || 0,
    };
  }
  const text = id => $(id).textContent;
  return {
    asks: source.url,
    link: [$("link").className, text("link")],
    tuning: text("tuning"),
    legend: text("legend"),
    under: text("under"),
    empty: $("empty").style.display !== "none",
    drawn: board.style.display !== "none",
    box: (board.attrs.viewBox || "").split(" ").map(Number),
    size: [board.style.width, board.style.height],
    keys,
    tiles: board.all(".tile").map(g => [+g.dataset.tile, g.className]),
    names: board.all(".name").map(g => g.textContent),
    ports: board.all(".port").map(c => c.className),
    hubs: board.all(".hub").length,
    table: $("tiles").children.map(row => ({
      is: row.className, title: row.title || "",
      cells: row.children.map(cell => [cell.textContent, cell.className]),
    })),
    troubles: $("troubles").children.map(d => [d.textContent, d.className]),
    log: $("log").children.map(d => [d.textContent, d.className]),
    log_text: text("log"),
    stats: text("stats"),
    power: text("power"),
  };
}

function step(s) {
  if (s.message) return source.onmessage({ data: JSON.stringify(s.message) }), null;
  if (s.error) return source.onerror(), null;
  if (s.over) {
    const g = $("board").all(".key")
      .find(g => +g.dataset.tile === s.over[0] && +g.dataset.key === s.over[1]);
    return $("board").happen("mouseover", { target: g.children[0] }), null;
  }
  if (s.row !== undefined) {
    const row = $("tiles").children.find(row => +row.dataset.tile === s.row);
    return $("tiles").happen("mouseover", { target: row.children[0] }), null;
  }
  if (s.leave) return $(s.leave).happen("mouseleave", {}), null;
  if (s.notes) {
    return s.notes.map(([tile, key]) =>
      vm.runInContext(`keyNote(state.tiles.find(t => t.n === ${+tile}), ${+key})`, page));
  }
  if (s.look) return look();
  throw new Error("what step is this: " + JSON.stringify(s));
}

const steps = JSON.parse(fs.readFileSync(0, "utf8"));
process.stdout.write(JSON.stringify(steps.map(step)) + "\n");
