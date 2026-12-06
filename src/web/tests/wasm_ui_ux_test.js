const fs = require('fs');
const path = require('path');
const vm = require('vm');
const assert = require('assert');

function loadWebFile(relativePath) {
  return fs.readFileSync(path.join(__dirname, '..', relativePath), 'utf8');
}

function makeMockElement(id, tagName = 'div') {
  const classes = new Set();
  const attrs = new Map();
  const listeners = new Map();
  const children = [];
  const el = {
    id: id || '',
    tagName: tagName.toUpperCase(),
    className: '',
    textContent: '',
    innerHTML: '',
    value: '',
    style: { cssText: '', display: '' },
    children,
    classList: {
      add(...names) { names.forEach(n => classes.add(n)); },
      remove(...names) { names.forEach(n => classes.delete(n)); },
      toggle(name, force) {
        if (force === undefined) {
          if (classes.has(name)) { classes.delete(name); return false; }
          classes.add(name); return true;
        }
        if (force) classes.add(name); else classes.delete(name);
        return !!force;
      },
      contains(name) { return classes.has(name); }
    },
    setAttribute(k, v) { attrs.set(k, String(v)); },
    getAttribute(k) { return attrs.has(k) ? attrs.get(k) : null; },
    addEventListener(type, fn) {
      if (!listeners.has(type)) listeners.set(type, []);
      listeners.get(type).push(fn);
    },
    removeEventListener(type, fn) {
      if (!listeners.has(type)) return;
      listeners.set(type, listeners.get(type).filter(f => f !== fn));
    },
    dispatchEvent(evt) {
      (listeners.get(evt.type) || []).forEach(fn => fn(evt));
    },
    appendChild(child) {
      children.push(child);
      child.parentNode = el;
      return child;
    },
    insertBefore(child, _ref) {
      children.unshift(child);
      child.parentNode = el;
      return child;
    },
    remove() {},
    focus() { el._focused = true; },
    querySelector(selector) {
      if (selector && selector.startsWith('#')) {
        const targetId = selector.slice(1);
        return children.find(c => c.id === targetId) || null;
      }
      return null;
    },
    querySelectorAll() { return []; }
  };
  return el;
}

async function testServiceWorkerOfflineAndCacheStatus() {
  const listeners = new Map();
  const staticEntries = [
    { url: 'https://yaze.local/index.html' },
    { url: 'https://yaze.local/yaze.wasm' },
    { url: 'https://yaze.local/pwa/offline.html' }
  ];
  const runtimeEntries = [
    { url: 'https://yaze.local/yaze.data' }
  ];

  const cachesMock = {
    async open(name) {
      if (name === 'yaze-cache-v4') {
        return { async keys() { return staticEntries; }, async add() {}, async put() {} };
      }
      if (name === 'yaze-runtime-v4') {
        return { async keys() { return runtimeEntries; }, async add() {}, async put() {} };
      }
      return { async keys() { return []; }, async match() { return null; }, async put() {} };
    },
    async keys() { return ['yaze-cache-v4', 'yaze-runtime-v4']; },
    async match(req) {
      if (req === './pwa/offline.html') {
        return { ok: true, status: 200, url: './pwa/offline.html', offlineFallback: true };
      }
      return null;
    }
  };

  const swContext = {
    console,
    URL,
    location: { origin: 'https://yaze.local' },
    Response: class MockResponse {
      constructor(body) { this.body = body; }
      async json() { return JSON.parse(this.body); }
    },
    caches: cachesMock,
    fetch: async () => { throw new Error('Network offline'); },
    self: {
      location: { origin: 'https://yaze.local' },
      addEventListener(type, fn) { listeners.set(type, fn); },
      skipWaiting() {},
      clients: { claim() {} }
    }
  };

  vm.createContext(swContext);
  vm.runInContext(loadWebFile('pwa/service-worker.js'), swContext);

  assert.ok(listeners.has('message'), 'service-worker must register message listener');
  assert.ok(listeners.has('fetch'), 'service-worker must register fetch listener');

  // Test GET_CACHE_STATUS response
  let statusPayload = null;
  let waitPromise = null;
  listeners.get('message')({
    data: { type: 'GET_CACHE_STATUS' },
    ports: [{ postMessage(msg) { statusPayload = msg; } }],
    waitUntil(p) { waitPromise = p; }
  });
  await waitPromise;

  assert.ok(statusPayload, 'GET_CACHE_STATUS must post a payload');
  assert.strictEqual(statusPayload.version, 'yaze-cache-v4');
  assert.strictEqual(statusPayload.staticAssetCount, 3);
  assert.strictEqual(statusPayload.runtimeAssetCount, 1);
  assert.strictEqual(statusPayload.totalAssetCount, 4);
  assert.strictEqual(statusPayload.hasWasm, true);
  assert.strictEqual(statusPayload.hasData, true);
  assert.strictEqual(statusPayload.hasAppShell, true);

  // Test offline navigation fallback resolves ./pwa/offline.html
  let fetchResponsePromise = null;
  listeners.get('fetch')({
    request: {
      method: 'GET',
      mode: 'navigate',
      url: 'https://yaze.local/editor'
    },
    respondWith(p) { fetchResponsePromise = p; }
  });
  const navResponse = await fetchResponsePromise;
  assert.ok(navResponse && navResponse.offlineFallback === true,
    'Offline navigate fetch must fall back to ./pwa/offline.html');
}

function testOfflineHtmlMarkup() {
  const html = loadWebFile('pwa/offline.html');
  assert.ok(html.includes('tabular-nums'), 'offline.html must use tabular-nums for metrics');
  assert.ok(html.includes('prefers-reduced-motion: reduce'), 'offline.html must respect prefers-reduced-motion');
  assert.ok(html.includes('role="status"') && html.includes('aria-live="polite"'),
    'offline.html must expose an accessible live status badge');
  assert.ok(html.includes('GET_CACHE_STATUS'), 'offline.html must query service worker cache status');
  assert.ok(html.includes('min-height: 44px'), 'offline.html controls must meet >=44px hit target');
}

function testFileManagerUiOfflineAndDeleteGuard() {
  const elements = new Map();
  const modal = makeMockElement('file-manager-modal');
  const dialog = makeMockElement('delete-confirm-dialog');
  const msg = makeMockElement('delete-confirm-message', 'p');
  const cancelBtn = makeMockElement('delete-cancel-btn', 'button');
  dialog.appendChild(msg);
  dialog.appendChild(cancelBtn);
  elements.set('file-manager-modal', modal);
  elements.set('delete-confirm-dialog', dialog);
  elements.set('delete-confirm-message', msg);
  elements.set('delete-cancel-btn', cancelBtn);

  const deletedPaths = [];
  const doc = {
    activeElement: null,
    body: makeMockElement('body', 'body'),
    getElementById(id) { return elements.get(id) || null; },
    createElement(tag) {
      const el = makeMockElement('', tag);
      return el;
    },
    addEventListener() {}
  };

  const nav = { onLine: false };
  const fmContext = {
    console,
    Date,
    Math,
    Number,
    navigator: nav,
    document: doc,
    window: {
      addEventListener() {}
    },
    FilesystemManager: {
      getFileInfo(p) {
        return { path: p, size: 2097152 };
      },
      deleteFile(p) {
        deletedPaths.push(p);
        return true;
      },
      listFiles() { return []; },
      getDirectoryListing() { return []; },
      getStorageUsage() {
        return Promise.resolve({ usage: 50 * 1024 * 1024, quota: 100 * 1024 * 1024 });
      }
    }
  };
  fmContext.window.document = doc;
  fmContext.window.navigator = nav;

  vm.createContext(fmContext);
  vm.runInContext(loadWebFile('components/file_manager_ui.js'), fmContext);

  const fm = fmContext.window.fileManager;
  assert.ok(fm, 'fileManager must be exposed on window');

  // Storage summary formatting + severity thresholds
  const okSummary = fm.formatStorageSummary({ usage: 10 * 1024 * 1024, quota: 100 * 1024 * 1024 });
  assert.strictEqual(okSummary.severity, 'normal');
  assert.strictEqual(okSummary.percent, 10);
  const warnSummary = fm.formatStorageSummary({ usage: 80 * 1024 * 1024, quota: 100 * 1024 * 1024 });
  assert.strictEqual(warnSummary.severity, 'warning');
  const critSummary = fm.formatStorageSummary({ usage: 95 * 1024 * 1024, quota: 100 * 1024 * 1024 });
  assert.strictEqual(critSummary.severity, 'critical');

  // Offline freshness state (non-color-only symbol + label + relative time)
  const now = 1_700_000_000_000;
  fm.lastSyncedAt = now - 120_000;
  const offlineState = fm.getOfflineFreshnessState({ nowMs: now });
  assert.strictEqual(offlineState.online, false);
  assert.strictEqual(offlineState.symbol, '○');
  assert.ok(offlineState.statusLabel.includes('Offline'));
  assert.ok(offlineState.freshnessLabel.includes('2m ago'));

  nav.onLine = true;
  const onlineState = fm.getOfflineFreshnessState({ nowMs: now });
  assert.strictEqual(onlineState.online, true);
  assert.strictEqual(onlineState.symbol, '●');
  assert.ok(onlineState.statusLabel.includes('Online'));

  // Cached ROM delete description warns explicitly
  const romWarn = fm.describeDeleteConfirmation('/.yaze/roms/oos168.sfc', { size: 2097152 });
  assert.strictEqual(romWarn.isCachedAsset, true);
  assert.ok(romWarn.message.includes('oos168.sfc'));
  assert.ok(romWarn.message.includes('cached local copy'));

  // Destructive delete guard: deleteFile stages confirmation and does NOT delete immediately
  fm.deleteFile('/.yaze/roms/oos168.sfc');
  assert.strictEqual(deletedPaths.length, 0, 'deleteFile must not delete before confirmation');
  assert.strictEqual(fm.pendingDeletePath, '/.yaze/roms/oos168.sfc');
  assert.strictEqual(dialog.style.display, 'flex');
  assert.strictEqual(cancelBtn._focused, true, 'Cancel button should be focused first on destructive dialog');

  // Cancelling leaves file untouched
  fm.cancelDelete();
  assert.strictEqual(deletedPaths.length, 0);
  assert.strictEqual(fm.pendingDeletePath, null);
  assert.strictEqual(fm.confirmDelete(), false);

  // Explicit confirm deletes once and clears pendingDeletePath
  fm.deleteFile('/.yaze/roms/oos168.sfc');
  assert.strictEqual(fm.confirmDelete(), true);
  assert.deepStrictEqual(deletedPaths, ['/.yaze/roms/oos168.sfc']);
  assert.strictEqual(fm.pendingDeletePath, null);
}

function testCollaborationUiSyncBadgeAndFocusSafety() {
  const canvasEl = makeMockElement('canvas', 'canvas');
  const elements = new Map();
  const body = makeMockElement('body', 'body');
  const doc = {
    readyState: 'loading',
    activeElement: canvasEl,
    body,
    getElementById(id) { return elements.get(id) || null; },
    createElement(tag) {
      const el = makeMockElement('', tag);
      return el;
    },
    addEventListener() {}
  };

  const collabContext = {
    console,
    Date,
    Math,
    Number,
    setInterval() { return 1; },
    clearInterval() {},
    setTimeout() { return 1; },
    document: doc,
    window: {
      addEventListener() {},
      location: { search: '' }
    }
  };
  collabContext.window.document = doc;

  vm.createContext(collabContext);
  vm.runInContext(loadWebFile('components/collaboration_ui.js'), collabContext);

  const collab = collabContext.window.yazeCollab;
  assert.ok(collab && typeof collab.formatSyncBadgeState === 'function',
    'yazeCollab.formatSyncBadgeState must be exported');

  const now = 1_700_000_000_000;
  const connected = collab.formatSyncBadgeState({
    syncState: 'connected',
    users: [{ id: '1' }, { id: '2' }],
    lastSyncedAt: now - 5_000
  }, now);
  assert.strictEqual(connected.syncState, 'connected');
  assert.strictEqual(connected.label, 'Connected');
  assert.ok(connected.badgeText.includes('●') && connected.badgeText.includes('Connected'));
  assert.ok(connected.metaText.includes('2 peers') && connected.metaText.includes('just now'));

  const reconnecting = collab.formatSyncBadgeState({
    syncState: 'reconnecting',
    users: [{ id: '1' }],
    lastSyncedAt: now - 45_000
  }, now);
  assert.strictEqual(reconnecting.syncState, 'reconnecting');
  assert.ok(reconnecting.badgeText.includes('↻') && reconnecting.badgeText.includes('Reconnecting'));
  assert.ok(reconnecting.metaText.includes('1 peer') && reconnecting.metaText.includes('45s ago'));

  const offline = collab.formatSyncBadgeState({
    syncState: 'offline',
    users: [],
    lastSyncedAt: null
  }, now);
  assert.strictEqual(offline.syncState, 'offline');
  assert.ok(offline.badgeText.includes('○') && offline.badgeText.includes('Offline'));
  assert.ok(offline.metaText.includes('Local only'));

  // Status updates must never steal focus from the canvas
  collab.updateStatus(true, 'connected');
  assert.strictEqual(doc.activeElement, canvasEl, 'updateStatus must not steal canvas focus');
  assert.strictEqual(collab.state.syncState, 'connected');
  collab.updateStatus(false, 'reconnecting');
  assert.strictEqual(collab.state.syncState, 'reconnecting');
  assert.strictEqual(doc.activeElement, canvasEl, 'reconnecting status must not steal canvas focus');

  // CSS sanity checks
  const css = loadWebFile('styles/collaboration_ui.css');
  assert.ok(css.includes('tabular-nums'), 'collaboration_ui.css must apply tabular-nums');
  assert.ok(css.includes(':focus-visible'), 'collaboration_ui.css must define :focus-visible styles');
  assert.ok(css.includes('prefers-reduced-motion: reduce'),
    'collaboration_ui.css must honor prefers-reduced-motion');
}

function testAiManagerAutonomyAndTrustUnit() {
  const store = new Map();
  const storage = {
    getItem(k) { return store.has(k) ? store.get(k) : null; },
    setItem(k, v) { store.set(k, String(v)); },
    removeItem(k) { store.delete(k); }
  };

  const ctx = {
    console,
    setInterval() { return 1; },
    clearInterval() {},
    URLSearchParams,
    AbortController,
    localStorage: storage,
    sessionStorage: storage,
    document: { createElement() { return { textContent: '', innerHTML: '' }; } },
    window: { YAZE_CONFIG: { ai: { provider: 'gemini', model: 'gemini-2.5-flash' } } }
  };
  ctx.window.window = ctx.window;
  ctx.window.document = ctx.document;
  ctx.window.localStorage = storage;
  ctx.window.sessionStorage = storage;

  vm.createContext(ctx);
  vm.runInContext(loadWebFile('core/namespace.js'), ctx);
  vm.runInContext(loadWebFile('core/ai_manager.js'), ctx);

  const ai = ctx.window.yaze.ai;
  assert.strictEqual(ai.normalizeAutonomyMode('SUGGEST-ONLY'), 'suggest_only');
  assert.strictEqual(ai.normalizeAutonomyMode('auto_verify'), 'auto_verify');
  assert.strictEqual(ai.normalizeAutonomyMode('unknown'), 'stage_proposal');

  assert.strictEqual(ai.isMutatingToolName('room-inspect'), false);
  assert.strictEqual(ai.isMutatingToolName('dungeon-doctor'), false);
  assert.strictEqual(ai.isMutatingToolName('overworld-tile-write'), true);
  assert.strictEqual(ai.isMutatingToolName('sprite-delete'), true);

  // Suggest-only blocks mutating tools and calibrates trust to needs_review
  const guarded = ai.applyAutonomyGuardrails({
    text: 'Draft plan.',
    tool_calls: [
      { tool_name: 'room-inspect', args: { id: 1 } },
      { tool_name: 'sprite-delete', args: { id: 2 } }
    ]
  }, 'suggest_only');
  assert.strictEqual(guarded.tool_calls.length, 1);
  assert.strictEqual(guarded.blocked_tool_calls.length, 1);
  const cue = ai.buildTrustCalibrationCue(guarded, { autonomyMode: 'suggest_only' });
  assert.strictEqual(cue.state, 'needs_review');
  assert.strictEqual(cue.icon, '△');

  // Idle cancellation returns false cleanly
  assert.strictEqual(ai.isRequestInFlight(), false);
  assert.strictEqual(ai.cancelActiveRequest(), false);
}

async function main() {
  await testServiceWorkerOfflineAndCacheStatus();
  testOfflineHtmlMarkup();
  testFileManagerUiOfflineAndDeleteGuard();
  testCollaborationUiSyncBadgeAndFocusSafety();
  testAiManagerAutonomyAndTrustUnit();
  console.log('wasm_ui_ux_test passed');
}

main().catch(err => {
  console.error(err);
  process.exit(1);
});
