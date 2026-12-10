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
  const timers = new Map();
  const errors = [];
  let nextTimer = 0;
  const context = vm.createContext({
    storage: { get: (_key, fallback) => fallback, set() {} },
    performance: { now: () => 0 },
    navigator: { bluetooth: {} },
    $: key => {
      if (!nodes.has(key)) nodes.set(key, {
        classList: { toggle() {} },
        dataset: {},
        setAttribute(name, value) { this[name] = value; },
      });
      return nodes.get(key);
    },
    Ble: { ready: true, async send(message) { messages.push(JSON.parse(JSON.stringify(message))); } },
    M365: { evaluate() {} },
    Ui: { log(message) { errors.push(message); } },
    setTimeout(fn, delay) {
      const id = ++nextTimer;
      timers.set(id, { fn, delay });
      return id;
    },
    clearTimeout(id) { timers.delete(id); },
  });
  vm.runInContext(`${coinSource}; globalThis.Coin = Coin;`, context);
  return { coin: context.Coin, nodes, messages, timers, errors, context };
}

test('face selector follows device state and waits for confirmation of a new selection', async () => {
  const { coin, nodes, messages, timers } = pomoHarness();
  coin.event({ type: 'hello', screen: 'music' });
  assert.equal(nodes.get('faceNext').disabled, true);
  coin.event({ type: 'faces', supported: true, screen: 'music' });
  assert.equal(nodes.get('faceNext').disabled, false);
  for (const screen of ['orbit', 'radial']) {
    const previous = nodes.get('border').dataset.face;
    await coin.selectFace(screen);
    assert.deepEqual(messages.at(-1), { type: 'screen', screen });
    assert.equal(nodes.get('faceNext').disabled, true);
    assert.equal(nodes.get('border').dataset.face, previous);
    coin.event({ type: 'screen', screen });
    assert.equal(nodes.get('border').dataset.face, screen);
    assert.equal(nodes.get('faceNext').disabled, false);
    assert.equal(timers.size, 0);
  }
  coin.event({ type: 'screen', screen: 'clock' });
  assert.equal(nodes.get('border').dataset.face, 'clock');
  assert.equal(nodes.get('coinLabel').textContent, 'Clock');
});

test('face arrows follow the display order in both directions', async () => {
  const { coin, messages } = pomoHarness();
  const order = ['color', 'clock', 'pomo', 'music', 'orbit', 'radial'];
  coin.event({ type: 'hello', screen: 'color' });
  coin.event({ type: 'faces', supported: true, screen: 'color' });
  for (const direction of [1, -1]) {
    for (let i = 0; i < order.length; i++) {
      const current = coin.screen;
      const index = order.indexOf(current);
      const next = order[(index + direction + order.length) % order.length];
      await coin.cycleFace(direction);
      assert.deepEqual(messages.at(-1), { type: 'screen', screen: next });
      assert.equal(coin.screen, current);
      coin.event({ type: 'screen', screen: next });
    }
  }
});

test('face arrows skip disabled Pomodoro while awaiting device confirmation', async () => {
  const { coin, nodes, messages } = pomoHarness();
  coin.event({ type: 'hello', screen: 'clock', pomo_enabled: false });
  coin.event({ type: 'faces', supported: true, screen: 'clock' });
  await coin.cycleFace(1);
  assert.deepEqual(messages.at(-1), { type: 'screen', screen: 'music' });
  assert.equal(nodes.get('coinLabel').textContent, 'Clock');
  coin.event({ type: 'screen', screen: 'music' });
  await coin.cycleFace(-1);
  assert.deepEqual(messages.at(-1), { type: 'screen', screen: 'clock' });
  coin.event({ type: 'screen', screen: 'radial' });
  await coin.cycleFace(1);
  assert.deepEqual(messages.at(-1), { type: 'screen', screen: 'color' });
  coin.event({ type: 'screen', screen: 'color' });
  await coin.cycleFace(-1);
  assert.deepEqual(messages.at(-1), { type: 'screen', screen: 'radial' });
});

test('face selection is gated for older firmware, invalid faces, and disabled Pomodoro', async () => {
  const { coin, nodes, messages } = pomoHarness();
  coin.event({ type: 'hello', screen: 'music' });
  assert.equal(nodes.get('faceNext').disabled, true);
  await assert.rejects(coin.selectFace('orbit'), /updated firmware/);
  coin.event({ type: 'hello', screen: 'music', pomo_enabled: false });
  coin.event({ type: 'faces', supported: true, screen: 'music' });
  await assert.rejects(coin.selectFace('unknown'), /unavailable/);
  await assert.rejects(coin.selectFace('waves'), /unavailable/);
  await assert.rejects(coin.selectFace('pomo'), /unavailable/);
  assert.equal(messages.length, 0);
});

test('face rejection, timeout, write failure, and disconnect do not leave the selector stuck', async () => {
  const { coin, nodes, timers, errors, context } = pomoHarness();
  coin.event({ type: 'hello', screen: 'music' });
  coin.event({ type: 'faces', supported: true, screen: 'music' });
  await coin.selectFace('orbit');
  coin.event({ type: 'screen', ok: false });
  assert.match(nodes.get('faceStatus').textContent, /rejected/);
  assert.equal(coin.screen, 'music');
  assert.equal(timers.size, 0);
  await coin.selectFace('radial');
  [...timers.values()][0].fn();
  assert.equal(nodes.get('faceNext').disabled, false);
  assert.match(nodes.get('faceStatus').textContent, /No confirmation/);
  assert.ok(errors.some(message => /No confirmation/.test(message)));
  timers.clear();
  context.Ble.send = async () => { throw new Error('Write failed'); };
  await assert.rejects(coin.selectFace('radial'), /Write failed/);
  assert.equal(timers.size, 0);
  assert.equal(nodes.get('faceNext').disabled, false);
  context.Ble.send = async () => {};
  await coin.selectFace('radial');
  coin.disconnected();
  assert.equal(timers.size, 0);
  assert.equal(nodes.get('faceNext').disabled, true);
});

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
  const revoked = [];
  const context = vm.createContext({
    storage: { get: () => ({}) },
    Ble: { ready: true },
    URL: { revokeObjectURL(url) { revoked.push(url); } },
    Ui: { status(...args) { statuses.push(args); } },
    OAuth: { fetch },
    $: key => {
      if (!nodes.has(key)) nodes.set(key, {
        setAttribute(name, value) { this[name] = value; },
        removeAttribute(name) { delete this[name]; },
      });
      return nodes.get(key);
    },
  });
  vm.runInContext(`${spotifySource}; globalThis.Spotify = Spotify;`, context);
  const spotify = context.Spotify;
  spotify.requestPoll = () => {};
  spotify.hasPlayback = true;
  spotify.playing = true;
  spotify.renderControls();
  return { spotify, nodes, statuses, revoked };
}

test('music face artwork follows and clears the current cover', () => {
  const { spotify, nodes, revoked } = spotifyHarness(async () => {});
  spotify.showCover('blob:cover');
  assert.equal(nodes.get('faceCover').src, 'blob:cover');
  assert.equal(nodes.get('faceCover').hidden, false);
  spotify.showCover(null);
  assert.equal(nodes.get('faceCover').hidden, true);
  assert.equal(nodes.get('faceCover').src, undefined);
  assert.deepEqual(revoked, ['blob:cover']);
});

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
  const statuses = [];
  const nodes = new Map();
  const timers = new Map();
  let nextTimer = 0;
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
  const device = {
    id: 'orb',
    addEventListener() {},
    removeEventListener() {},
    gatt: { connected: true, async connect() { return server; }, disconnect() { this.connected = false; } },
  };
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
      status(...args) { statuses.push(args); },
      log(message, error) { errors.push([message, error]); },
      task(promise, message) { promise.catch(error => errors.push([message, error])); },
    },
    Coin: { render() {}, disconnected() {}, event() {} },
    Spotify: { resync() {}, disconnected() {} },
    M365: { evaluate() {} },
    setTimeout(fn, delay) {
      const id = ++nextTimer;
      timers.set(id, { fn, delay });
      return id;
    },
    clearTimeout(id) { timers.delete(id); },
  });
  vm.runInContext(`${source}; globalThis.Ble = Ble;`, context);
  context.Ble.device = device;
  return { context, messages, errors, nodes, device, server, timers, statuses };
}

test('reconnects before discovering services when Windows returns a disconnected GATT server', async () => {
  const { context, device, server, timers, errors } = harness(185);
  let connections = 0;
  device.gatt.connect = async () => {
    server.connected = ++connections > 1;
    return server;
  };
  const discover = server.getPrimaryService;
  server.getPrimaryService = async () => {
    assert.equal(server.connected, true);
    return discover();
  };
  const connecting = context.Ble.connect();
  await new Promise(setImmediate);
  const retry = [...timers.values()].find(timer => timer.delay === 500);
  assert.ok(retry);
  retry.fn();
  await connecting;
  assert.equal(connections, 2);
  assert.equal(context.Ble.ready, true);
  assert.ok(errors.some(([message]) => /reconnecting once/.test(message)));
  assert.equal([...timers.values()].filter(timer => timer.delay !== 500).length, 0);
});

test('reports the failing stage and pairing guidance when service discovery keeps disconnecting', async () => {
  const { context, device, server, timers, statuses } = harness(185);
  device.gatt.connect = async () => {
    server.connected = true;
    return server;
  };
  server.getPrimaryService = async () => {
    server.connected = false;
    throw new Error('GATT Server is disconnected. Cannot retrieve services.');
  };
  const connecting = context.Ble.connect();
  const rejected = assert.rejects(connecting, /discovering services.*GATT Server is disconnected.*pair StatusOrb in Bluetooth Settings/);
  await new Promise(setImmediate);
  [...timers.values()].find(timer => timer.delay === 500).fn();
  await rejected;
  assert.equal(context.Ble.ready, false);
  assert.equal(context.Ble.server, null);
  assert.match(statuses.at(-1)[2], /discovering services.*Check Bluetooth pairing/);
  assert.equal([...timers.values()].filter(timer => timer.delay === 1000).length, 1);
});

test('does not retry discovery errors on a still-connected server', async () => {
  const { context, server, timers } = harness(185);
  server.getPrimaryService = async () => { throw new Error('Service not found'); };
  await assert.rejects(context.Ble.connect(), /Service not found/);
  assert.equal([...timers.values()].some(timer => timer.delay === 500), false);
});

test('pauses automatic reconnect while choosing a device and resumes after cancellation', async () => {
  const { context, timers } = harness(185);
  let cancel;
  context.navigator.bluetooth = {
    requestDevice: () => new Promise((_resolve, reject) => { cancel = reject; }),
  };
  context.Ble.schedule();
  assert.equal(timers.size, 1);
  const choosing = context.Ble.choose();
  assert.equal(timers.size, 0);
  context.Ble.disconnected();
  assert.equal(timers.size, 0);
  cancel(new Error('User cancelled'));
  await assert.rejects(choosing, /User cancelled/);
  assert.equal(context.Ble.choosing, false);
  assert.equal(timers.size, 1);
});

test('selecting a new orb replaces the old link and ignores its delayed disconnect event', async () => {
  const { context, device, server, timers } = harness(185);
  const selected = {
    ...device, id: 'new-orb',
    gatt: { connected: true, async connect() { return server; } },
  };
  const saved = [];
  context.storage.set = (...args) => saved.push(args);
  context.navigator.bluetooth = { requestDevice: async () => selected };
  context.Ble.schedule();
  await context.Ble.choose();
  assert.equal(device.gatt.connected, false);
  assert.equal(context.Ble.device, selected);
  assert.equal(context.Ble.ready, true);
  assert.equal(timers.size, 0);
  assert.deepEqual(saved, [['orbId', 'new-orb']]);
  context.Ble.disconnected({ target: device });
  assert.equal(context.Ble.ready, true);
  assert.equal(timers.size, 0);
});

test('forgetting an orb during connection does not discover services or reconnect it', async () => {
  const { context, device, server, timers } = harness(185);
  let finishConnect;
  device.gatt.connect = () => new Promise(resolve => { finishConnect = resolve; });
  let discoveries = 0;
  server.getPrimaryService = async () => { discoveries++; };
  let disconnects = 0;
  server.disconnect = () => { disconnects++; };
  context.storage.del = () => {};
  const connecting = context.Ble.connect();
  await context.Ble.forget();
  finishConnect(server);
  await assert.rejects(connecting, /Connection cancelled/);
  assert.equal(discoveries, 0);
  assert.equal(disconnects, 1);
  assert.equal(timers.size, 0);
  assert.equal(context.Ble.ready, false);
});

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
