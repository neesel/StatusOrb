const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const { test } = require('node:test');

const html = fs.readFileSync(path.join(__dirname, 'index.html'), 'utf8');
const source = html.slice(html.indexOf('const Ble = {'), html.indexOf('const Coin = {'));
const coinSource = html.slice(html.indexOf('const Coin = {'), html.indexOf('const OAuth = {'));
const spotifySource = html.slice(html.indexOf('const Spotify = {'), html.indexOf('const M365 = {'));

function pomoHarness() {
  const messages = [];
  const nodes = new Map();
  const context = vm.createContext({
    storage: { get: (_key, fallback) => fallback, set() {} },
    performance: { now: () => 0 },
    navigator: { bluetooth: {} },
    $: key => {
      if (!nodes.has(key)) nodes.set(key, { classList: { toggle() {} } });
      return nodes.get(key);
    },
    Ble: { ready: true, async send(message) { messages.push(JSON.parse(JSON.stringify(message))); } },
    M365: { evaluate() {} },
  });
  vm.runInContext(`${coinSource}; globalThis.Coin = Coin;`, context);
  return { coin: context.Coin, nodes, messages };
}

test('browser starts the next short and long breaks without replacing them with focus minutes', async () => {
  const { coin, nodes, messages } = pomoHarness();
  for (const [phase, duration, round, label] of [
    ['short_break', 300, 1, 'Short break'],
    ['long_break', 900, 4, 'Long break'],
    ['focus', 1500, 1, 'Focus'],
  ]) {
    coin.event({ type: 'pomo', state: 'done', duration, remaining: duration, phase, round });
    assert.equal(nodes.get('pomoStatus').textContent, `Next: ${label} ${round}/4`);
    await coin.pomoCommand();
    assert.deepEqual(messages.at(-1), { type: 'pomo', cmd: 'start' });
  }
});

test('configures all cycle durations without overwriting unsaved edits', async () => {
  const { coin, nodes, messages } = pomoHarness();
  const event = { type: 'pomo', state: 'idle', duration: 1500, remaining: 1500,
    phase: 'focus', round: 1, focus: 25, short_break: 5, long_break: 15 };
  coin.event(event);
  assert.equal(nodes.get('pomoConfig').hidden, false);
  assert.equal(nodes.get('pomoFocus').value, 25);
  nodes.get('pomoFocus').value = '40';
  nodes.get('pomoShort').value = '7';
  coin.pomoConfigDirty = true;
  coin.event(event);
  assert.equal(nodes.get('pomoFocus').value, '40');
  await coin.configurePomo();
  assert.deepEqual(messages.at(-1), { type: 'pomo', cmd: 'configure', focus: 40, short_break: 7, long_break: 15 });
  coin.event({ ...event, focus: 40, short_break: 7 });
  assert.equal(nodes.get('pomoFocus').value, 40);
});

test('rejects invalid cycle durations without sending them', async () => {
  const { coin, nodes, messages } = pomoHarness();
  coin.event({ type: 'pomo', state: 'idle', duration: 1500, remaining: 1500,
    phase: 'focus', round: 1, focus: 25, short_break: 5, long_break: 15 });
  nodes.get('pomoShort').value = '1.5';
  await assert.rejects(coin.configurePomo(), /whole minutes/);
  assert.equal(messages.length, 0);
});

test('browser duration edits and older firmware retain their existing start behavior', async () => {
  const { coin, messages } = pomoHarness();
  coin.event({ type: 'pomo', state: 'idle', duration: 1500, remaining: 1500 });
  coin.setMinutes(40);
  await coin.pomoCommand();
  assert.equal(messages.at(-1).minutes, 40);
  coin.event({ type: 'pomo', state: 'paused', duration: 2400, remaining: 1200, phase: 'focus', round: 2 });
  await coin.pomoCommand();
  assert.deepEqual(messages.at(-1), { type: 'pomo', cmd: 'start' });
});

function spotifyHarness(fetch) {
  const nodes = new Map();
  const statuses = [];
  const context = vm.createContext({
    storage: { get: () => ({}) },
    Ble: { ready: true },
    Ui: { status(...args) { statuses.push(args); } },
    OAuth: { fetch },
    $: key => {
      if (!nodes.has(key)) nodes.set(key, { setAttribute(name, value) { this[name] = value; } });
      return nodes.get(key);
    },
  });
  vm.runInContext(`${spotifySource}; globalThis.Spotify = Spotify;`, context);
  const spotify = context.Spotify;
  spotify.requestPoll = () => {};
  spotify.hasPlayback = true;
  spotify.playing = true;
  spotify.renderControls();
  return { spotify, nodes, statuses };
}

test('miniplayer sends pause and next commands and reflects playback availability', async () => {
  const requests = [];
  const { spotify, nodes } = spotifyHarness(async (_provider, url, options) => {
    requests.push({ url, method: options.method });
    return { ok: true };
  });
  assert.equal(nodes.get('playerToggle')['aria-label'], 'Pause');
  assert.equal(nodes.get('playerToggle').disabled, false);
  await spotify.command('toggle');
  await spotify.command('next');
  assert.deepEqual(requests.map(r => [r.url.split('/').at(-1), r.method]), [['pause', 'PUT'], ['next', 'POST']]);
  spotify.disconnected();
  assert.equal(nodes.get('playerNext').disabled, true);
});

test('Spotify control errors show the actual 403 reason and remain until a successful command', async () => {
  let response = { ok: false, status: 403, headers: { get: () => 'application/json' },
    json: async () => ({ error: { message: 'Insufficient client scope' } }) };
  const { spotify, nodes, statuses } = spotifyHarness(async () => response);
  await assert.rejects(spotify.command('next'), /Insufficient client scope.*reconnect Spotify/);
  assert.equal(nodes.get('playerError').hidden, false);
  assert.match(nodes.get('playerError').textContent, /Insufficient client scope/);
  assert.match(statuses.at(-1)[2], /Insufficient client scope/);
  response = { ok: true };
  await spotify.command('next');
  assert.equal(nodes.get('playerError').hidden, true);
});

test('Spotify reports restriction and non-JSON errors without assuming Premium is missing', async () => {
  const { spotify, nodes } = spotifyHarness(async () => ({
    ok: false, status: 403, headers: { get: () => 'application/json' },
    json: async () => ({ error: { message: 'Restriction violated', reason: 'RESTRICTION_VIOLATED' } }),
  }));
  await assert.rejects(spotify.command('next'), /Restriction violated.*RESTRICTION_VIOLATED/);
  assert.doesNotMatch(nodes.get('playerError').textContent, /Premium/);
  const error = await spotify.responseError({ status: 403, headers: { get: () => 'text/html' } }, 'control');
  assert.match(error.message, /HTTP 403/);
  assert.doesNotMatch(error.message, /Premium/);
});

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
    Spotify: { resync() {}, disconnected() {} },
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
