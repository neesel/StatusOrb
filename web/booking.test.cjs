const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const { test } = require('node:test');

const html = fs.readFileSync(path.join(__dirname, 'index.html'), 'utf8');
const calendarSource = html.slice(html.indexOf('const M365 = {'), html.indexOf("$('redirect').textContent"));
const encodeSource = html.slice(html.indexOf('  encode(message) {'), html.indexOf('  send(message) {'));

function harness() {
  let now = 1_000_000;
  const values = new Map([['m365Token', {}], ['showBooking', true], ['auto', false]]);
  const nodes = new Map();
  const messages = [];
  const context = vm.createContext({
    Date: class extends Date { static now() { return now; } },
    enc: new TextEncoder(),
    storage: {
      get: (key, fallback) => values.has(key) ? values.get(key) : fallback,
      set: (key, value) => values.set(key, value),
      del: key => values.delete(key),
    },
    $: key => {
      if (!nodes.has(key)) nodes.set(key, {});
      return nodes.get(key);
    },
    Ui: { log: () => {}, status: () => {} },
    Coin: { color: 'red', bookingSupported: true },
    Ble: { ready: true, generation: 1, mtu: 517 },
  });
  vm.runInContext(`Ble.encode = ({${encodeSource}}).encode; ${calendarSource}; globalThis.calendar = M365;`, context);
  context.Ble.send = message => {
    messages.push(JSON.parse(new TextDecoder().decode(context.Ble.encode(message))));
    return Promise.resolve();
  };
  return { context, messages, values, setNow: value => { now = value; } };
}

const settle = () => new Promise(resolve => setImmediate(resolve));

test('only active busy bookings are shown, choosing the earliest end', async () => {
  const { context, messages } = harness();
  context.calendar.items = [
    { start: 900_000, end: 1_050_000, status: 'free', subject: 'Free' },
    { start: 900_000, end: 1_120_000, status: 'busy', subject: 'Long' },
    { start: 950_000, end: 1_060_000, status: 'busy', subject: 'Soonest' },
    { start: 1_010_000, end: 1_030_000, status: 'busy', subject: 'Future' },
  ];
  context.calendar.evaluate();
  await settle();
  assert.deepEqual(messages, [{ type: 'booking', title: 'Soonest', remaining: 60 }]);
});

test('refreshes countdown and clears at the exact end or when disabled', async () => {
  const { context, messages, setNow } = harness();
  context.calendar.items = [{ start: 900_000, end: 1_060_000, status: 'busy', subject: 'Booking' }];
  context.calendar.evaluate();
  await settle();
  setNow(1_030_000);
  context.calendar.evaluate();
  await settle();
  assert.equal(messages.at(-1).remaining, 30);
  context.calendar.setShowBooking(false);
  await settle();
  assert.equal(messages.at(-1).remaining, 0);
  context.calendar.setShowBooking(true);
  await settle();
  setNow(1_060_000);
  context.calendar.evaluate();
  await settle();
  assert.equal(messages.at(-1).remaining, 0);
});

test('clears on calendar loss, green colour or sign-out and resends after reconnect', async () => {
  const { context, messages, values } = harness();
  const booking = { start: 900_000, end: 1_060_000, status: 'busy', subject: 'Booking' };
  context.calendar.items = [booking];
  context.calendar.evaluate();
  await settle();
  context.Coin.color = 'green';
  context.calendar.evaluate();
  await settle();
  assert.equal(messages.at(-1).remaining, 0);
  context.Coin.color = 'red';
  context.Ble.generation++;
  context.calendar.evaluate();
  await settle();
  assert.equal(messages.at(-1).title, 'Booking');
  context.calendar.items = null;
  context.calendar.evaluate();
  await settle();
  assert.equal(messages.at(-1).remaining, 0);
  context.calendar.items = [booking];
  context.calendar.evaluate();
  await settle();
  values.delete('m365Token');
  context.calendar.signedOut();
  await settle();
  assert.equal(messages.at(-1).remaining, 0);
});

test('long Unicode titles fit negotiated CTRL size without splitting characters', () => {
  const { context } = harness();
  context.Ble.mtu = 185;
  const bytes = context.Ble.encode({ type: 'booking', title: '\u{1f680}'.repeat(200), remaining: 3661 });
  assert.ok(bytes.length <= 182);
  const message = JSON.parse(new TextDecoder('utf-8', { fatal: true }).decode(bytes));
  assert.equal(message.remaining, 3661);
  assert.ok(!message.title.includes('\ufffd'));
});
