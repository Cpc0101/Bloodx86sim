// Run the viewer's actual event handlers against an app serve session.
// Only layout and the DOM are simulated. Coordinates, transport, rendering
// and state changes go through the loopback server and the guest process.
import assert from "node:assert/strict";
import vm from "node:vm";
import {setImmediate as tick} from "node:timers/promises";

const origin = new URL(process.argv[2]);
assert.equal(origin.hostname, "127.0.0.1");
assert.equal(origin.protocol, "http:");
const html = await (await fetch(origin)).text();
const code = html.match(/<script nonce="\w+">([^]*?)<\/script>/)[1];
const nodes = new Map();
class Element {
    children = [];
    dataset = {};
    attributes = {};
    naturalWidth = 320;
    naturalHeight = 280;
    height = 140;
    append(...children) { this.children.push(...children); }
    replaceChildren() { this.children = []; }
    setAttribute(key, value) { this.attributes[key] = value; }
    setPointerCapture(id) { this.captured = id; }
    addEventListener(name, fn) { this["on"+name] = fn; }
    getBoundingClientRect() { return {left: 50, top: 10, width: 160, height: this.height}; }
}
function element(id) {
    if (!nodes.has(id)) nodes.set(id, new Element());
    return nodes.get(id);
}
const io = vm.createContext({
    document: {getElementById: element, createElement: () => new Element(), hidden: true},
    setTimeout: () => {}, URL, fetch: (path, options) => fetch(new URL(path, origin), options),
});
vm.runInContext(code, io);
await vm.runInContext("draw(true)", io);
function control(key) {
    return element("controls").children.flatMap(c => [c, ...c.children])
        .find(c => c.dataset.identifier === key);
}
async function settled() {
    const deadline = Date.now() + 5000;
    while (vm.runInContext("busy || working", io)) {
        if (Date.now() > deadline) throw Error("viewer did not finish drawing");
        await tick();
    }
    assert(!element("message").textContent, element("message").textContent);
}
const screen = element("screen");
const point = (x, y) => ({isPrimary: true, button: 0, pointerId: 5, clientX: 50+x/2, clientY: 10+y/2});
assert.equal(control("alerts").attributes["aria-pressed"], "false");
screen.onpointerdown(point(46, 48));
assert.equal(screen.captured, 5);
screen.onpointerup(point(46, 48));
await settled();
assert.equal(control("alerts").attributes["aria-pressed"], "true");
control("level").valueAsNumber = .625;
control("level").onchange();
await settled();
assert.equal(control("level").value, .625);
assert(!control("reset"));
screen.onpointerdown(point(111, 186));
screen.onpointercancel(point(111, 45));
screen.onpointerup(point(111, 45));
await settled();
assert(!control("reset"));
screen.onpointerdown(point(111, 186));
screen.onpointerup(point(111, 45));
await settled();
assert(control("reset"));
assert(!control("alerts"));
screen.onwheel({...point(100, 30), preventDefault() {}, deltaMode: 0, deltaX: 0, deltaY: -80});
await settled();
assert(control("alerts"));
assert(!control("reset"));
