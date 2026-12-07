const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const { test } = require('node:test');

const html = fs.readFileSync(path.join(__dirname, 'index.html'), 'utf8');
const source = html.slice(html.indexOf('const Ble = {'), html.indexOf('const Coin = {'));

function harness(mtu, reportedMtu = mtu, subscriptionMtu = null) {
  const messages = [];
  const errors = [];
  const nodes = new Map();
  let eventHandler;
  const event = {
    addEventListener(_type, handler) { eventHandler = handler; },
    removeEventListener() {},
    async readValue() {
      const bytes = new TextEncoder().encode(JSON.stringify(reportedMtu == null ? {} : { mtu: reportedMtu }));
      return new DataView(bytes.buffer);
    },
    async startNotifications() {
      if (subscriptionMtu != null) {
        const bytes = new TextEncoder().encode(JSON.stringify({ mtu: subscriptionMtu }));
        eventHandler({ target: { value: new DataView(bytes.buffer) } });
      }
    },
  };
  const ctrl = {
    async writeValueWithResponse(bytes) {
      messages.push(JSON.parse(new TextDecoder().decode(bytes)));
    },
  };
  const server = {
    connected: true,
    async getPrimaryService() {
      return { async getCharacteristic(uuid) {
        return uuid === 2 ? ctrl : uuid === 4 ? event : {};
      } };
    },
  };
  const device = { gatt: { connected: true, async connect() { return server; }, disconnect() {} } };
  const context = vm.createContext({
    UUID: n => n,
    enc: new TextEncoder(),
    dec: new TextDecoder(),
    navigator: {},
    storage: { get() {} },
    $: key => {
      if (!nodes.has(key)) nodes.set(key, {});
      return nodes.get(key);
    },
    Ui: {
      status() {},
      log(message, error) { errors.push([message, error]); },
      task(promise, message) { promise.catch(error => errors.push([message, error])); },
    },
    Coin: { render() {}, disconnected() {}, event() {} },
    Spotify: { resync() {} },
    M365: { evaluate() {} },
    setTimeout,
    clearTimeout,
  });
  vm.runInContext(`${source}; globalThis.Ble = Ble;`, context);
  context.Ble.device = device;
  return { context, messages, errors, nodes };
}

test('identifies the web connection as Browser', async () => {
  const { context, messages } = harness(517);
  await context.Ble.connect();
  await context.Ble.queue;
  assert.ok(messages.some(message => message.type === 'client' && message.name === 'Browser'));
});

test('a small MTU does not prevent connecting if the label cannot be sent', async () => {
  const { context, messages, errors, nodes } = harness(23);
  await context.Ble.connect();
  await context.Ble.queue;
  assert.equal(context.Ble.ready, true);
  assert.ok(messages.some(message => message.type === 'sync'));
  assert.ok(errors.some(([message]) => message === 'Could not identify browser to the display'));
  assert.match(nodes.get('mtuWarning').textContent, /MTU 23 is too small/);
});

test('reports an unknown MTU instead of claiming the default is negotiated', async () => {
  const { context, nodes } = harness(23, null);
  await context.Ble.connect();
  assert.equal(context.Ble.mtuKnown, false);
  assert.match(nodes.get('mtuWarning').textContent, /has not reported/);
});

test('uses a compact MTU event and retries browser identification after negotiation', async () => {
  const { context, messages, nodes } = harness(23);
  await context.Ble.connect();
  const bytes = new TextEncoder().encode('{"mtu":185}');
  context.Ble.event({ target: { value: new DataView(bytes.buffer) } });
  await context.Ble.queue;
  assert.equal(context.Ble.mtu, 185);
  assert.equal(nodes.get('mtuWarning').hidden, true);
  assert.ok(messages.some(message => message.type === 'client' && message.name === 'Browser'));
});

test('uses an MTU reported on subscription after an earlier read', async () => {
  const { context, messages, nodes } = harness(23, 23, 185);
  await context.Ble.connect();
  await context.Ble.queue;
  assert.equal(context.Ble.mtu, 185);
  assert.equal(nodes.get('mtuWarning').hidden, true);
  assert.ok(messages.some(message => message.type === 'client' && message.name === 'Browser'));
});
