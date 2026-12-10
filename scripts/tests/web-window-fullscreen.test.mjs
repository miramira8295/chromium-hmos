import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';
import { setImmediate as settle } from 'node:timers/promises';
import test from 'node:test';
import vm from 'node:vm';

const root = new URL('../../overlay/chromium-ui/engine/src/main/ets/components/webwindow/', import.meta.url);
const layout = readFileSync(new URL('WebWindowFullscreenLayout.ets', root), 'utf8')
  .replace(/^import .*;$/m, '').replace('export class', 'class');
const component = readFileSync(new URL('WebWindow.ets', root), 'utf8');
const handlers = component.slice(component.indexOf('  private initWindowListeners('),
  component.indexOf('  private fallbackPopupToTab('));
const listeners = component.slice(component.indexOf('  private hostWindowVisible:'),
  component.indexOf('  private lastExecutedBrowserCommandRevision:'));
function surfaceClass(window = {}) {
  return vm.runInNewContext(stripTypeScriptTypes(layout + '\n(class {\n' + listeners + handlers + '\n})'),
    { window, AppStorage: { get() {} }, clearTimeout });
}
const Surface = surfaceClass();

let nextWindowId = 100;
function host(edgeToEdge, id = nextWindowId++) {
  const listeners = new Map();
  return {
    edgeToEdge, writes: [], listeners,
    on(name, callback) {
      if (!listeners.has(name)) listeners.set(name, new Set());
      listeners.get(name).add(callback);
    },
    off(name, callback) {
      if (callback === undefined) listeners.delete(name);
      else listeners.get(name)?.delete(callback);
    },
    isWindowShowing: () => true,
    isInFreeWindowMode: () => true,
    getWindowProperties() { return { id, isLayoutFullScreen: this.edgeToEdge }; },
    async setWindowLayoutFullScreen(value) { this.writes.push(value); this.edgeToEdge = value; }
  };
}

function surface(win, id = 'aura_shell', Type = Surface) {
  const view = new Type();
  view.activeWindow = win;
  view.xComponentId = id;
  view.clearFocusRecoveryTimers = () => {};
  view.clearSurfaceResizeTimer = () => {};
  view.applyPwaWindowDecor = () => {};
  view.notifyCurrentBounds = () => {};
  view.notifyWindowStatus = () => {};
  view.isHostVisible = () => true;
  view.normalizeError = e => e;
  view.reportError = error => assert.fail(error);
  return view;
}

test('a page fullscreen round trip preserves an edge-to-edge host without writing its layout', async () => {
  const win = host(true);
  const view = surface(win);
  view.handleWindowAction('enterFullscreen');
  view.handleWindowAction('exitFullscreen');
  await settle();
  assert.deepEqual(win.writes, []);
  assert.equal(win.edgeToEdge, true);
});

test('a detached tab binds fullscreen and its native window id to the window containing its surface', async () => {
  const main = host(false, 11), comic = host(false, 22);
  const Type = surfaceClass({
    getLastWindow: async () => main,
    findWindow: name => name === 'comic' ? comic : main
  });
  const reported = [];
  const view = surface(null, 'aura_win_32', Type);
  view.getUIContext = () => ({ getHostContext: () => ({}), getWindowName: () => 'comic' });
  view.nativeContext = { OnWindowIdChanged: id => reported.push(id), OnVisibilityChanged() {} };
  view.initWindowListeners();
  await settle();
  view.handleWindowAction('enterFullscreen');
  await settle();
  assert.deepEqual(reported, [22]);
  assert.deepEqual(main.writes, []);
  assert.deepEqual(comic.writes, [true]);
  view.handleWindowAction('exitFullscreen');
  await settle();
  assert.deepEqual(comic.writes, [true, false]);
  assert.deepEqual(main.writes, []);
});

test('closing a surface preserves the shell and sibling surface listeners on the same window', async () => {
  const win = host(false);
  const shellResize = () => {};
  win.on('windowSizeChange', shellResize);
  const Type = surfaceClass({ findWindow: () => win, getLastWindow: async () => win });
  const bind = async id => {
    const view = surface(null, id, Type);
    view.getUIContext = () => ({ getWindowName: () => 'main', getHostContext: () => ({}) });
    view.initWindowListeners();
    await settle();
    return view;
  };
  const main = await bind('aura_shell');
  const initial = new Set(win.listeners.get('windowSizeChange'));
  const pwa = await bind('aura_pwa_7');
  assert.equal(win.listeners.get('windowSizeChange').size, initial.size + 1);
  pwa.removeWindowListeners();
  assert.deepEqual(win.listeners.get('windowSizeChange'), initial);
  main.removeWindowListeners();
  assert.deepEqual(win.listeners.get('windowSizeChange'), new Set([shellResize]));
});

test('a surface with no window name can retry when attached without borrowing the topmost window', async () => {
  const foreground = host(false), comic = host(false);
  let name = '';
  const Type = surfaceClass({ findWindow: () => comic, getLastWindow: async () => foreground });
  const view = surface(null, 'aura_win_49', Type);
  view.getUIContext = () => ({ getWindowName: () => name, getHostContext: () => ({}) });
  view.initWindowListeners();
  await settle();
  view.handleWindowAction('enterFullscreen');
  await settle();
  assert.deepEqual(foreground.writes, []);
  assert.deepEqual(comic.writes, []);
  name = 'comic';
  view.initWindowListeners();
  view.initWindowListeners();
  assert.equal(comic.listeners.get('windowSizeChange').size, 1);
  view.handleWindowAction('enterFullscreen');
  await settle();
  view.removeWindowListeners();
  await settle();
  assert.deepEqual(comic.writes, [true, false]);
  assert.deepEqual(foreground.writes, []);
});

test('a windowed host restores its layout after a delayed enter and duplicate requests', async () => {
  const win = host(false);
  const view = surface(win);
  const gate = Promise.withResolvers();
  const write = win.setWindowLayoutFullScreen.bind(win);
  win.setWindowLayoutFullScreen = async value => {
    if (value) await gate.promise;
    await write(value);
  };
  view.handleWindowAction('enterFullscreen');
  view.handleWindowAction('enterFullscreen');
  view.handleWindowAction('exitFullscreen');
  view.handleWindowAction('exitFullscreen');
  await settle();
  gate.resolve();
  await settle();
  assert.deepEqual(win.writes, [true, false]);
});

test('releasing a surface updates its original host when several surfaces and windows overlap', async () => {
  const first = host(false);
  const second = host(true);
  const main = surface(first);
  const incognito = surface(first, 'aura_win_2');
  main.handleWindowAction('enterFullscreen');
  incognito.handleWindowAction('enterFullscreen');
  main.removeWindowListeners();
  main.activeWindow = second;
  main.handleWindowAction('exitFullscreen');
  await settle();
  assert.deepEqual(first.writes, [true]);
  assert.deepEqual(second.writes, []);
  incognito.removeWindowListeners();
  await settle();
  assert.deepEqual(first.writes, [true, false]);
});

test('separate JS wrappers for one native window retain its layout until its last fullscreen surface exits', async () => {
  const shared = host(false), other = host(false);
  const alias = {
    getWindowProperties: () => shared.getWindowProperties(),
    setWindowLayoutFullScreen: value => shared.setWindowLayoutFullScreen(value)
  };
  const main = surface(shared), pwa = surface(alias, 'aura_pwa_9');
  const detached = surface(other, 'aura_win_17');
  main.handleWindowAction('enterFullscreen');
  pwa.handleWindowAction('enterFullscreen');
  detached.handleWindowAction('enterFullscreen');
  await settle();
  main.handleWindowAction('exitFullscreen');
  await settle();
  assert.deepEqual(shared.writes, [true]);
  assert.deepEqual(other.writes, [true]);
  detached.handleWindowAction('exitFullscreen');
  pwa.handleWindowAction('exitFullscreen');
  await settle();
  assert.deepEqual(other.writes, [true, false]);
  assert.deepEqual(shared.writes, [true, false]);
});
