const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const { test } = require('node:test');

const html = fs.readFileSync(path.join(__dirname, 'index.html'), 'utf8');
const source = html.slice(html.indexOf('const Ble = {'), html.indexOf('const Coin = {'));

function harness(mtu) {
  const messages = [];
  const errors = [];
  const nodes = new Map();
  const event = {
    addEventListener() {},
    removeEventListener() {},
    async readValue() {},
    async startNotifications() { context.Ble.mtu = mtu; },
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
    Coin: { render() {}, disconnected() {} },
    Spotify: { resync() {} },
    M365: { evaluate() {} },
    setTimeout,
    clearTimeout,
  });
  vm.runInContext(`${source}; globalThis.Ble = Ble;`, context);
  context.Ble.device = device;
  return { context, messages, errors };
}

test('identifies the web connection as Browser', async () => {
  const { context, messages } = harness(517);
  await context.Ble.connect();
  await context.Ble.queue;
  assert.ok(messages.some(message => message.type === 'client' && message.name === 'Browser'));
});

test('a small MTU does not prevent connecting if the label cannot be sent', async () => {
  const { context, messages, errors } = harness(23);
  await context.Ble.connect();
  await context.Ble.queue;
  assert.equal(context.Ble.ready, true);
  assert.ok(messages.some(message => message.type === 'sync'));
  assert.ok(errors.some(([message]) => message === 'Could not identify browser to the display'));
});
