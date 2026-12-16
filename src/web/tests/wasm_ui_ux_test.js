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

function testFileManagerRenamePreservesExistingFiles() {
  const directory = '/.yaze/projects';
  const original = directory + '/first.yproj';
  const existing = directory + '/second.yproj';
  const renamed = directory + '/renamed.yproj';
  const blocked = directory + '/blocked.yproj';
  const files = new Map([[original, 'first project'], [existing, 'second project']]);
  const dialog = makeMockElement('rename-dialog');
  const input = makeMockElement('rename-input', 'input');
  input.select = () => {};
  const error = makeMockElement('rename-error', 'p');
  const elements = new Map([dialog, input, error].map(el => [el.id, el]));
  let writes = 0;
  let syncs = 0;
  const ctx = {
    console,
    document: { getElementById(id) { return elements.get(id) || null; }, addEventListener() {} },
    window: {},
    Module: {},
    FS: {
      stat(name) {
        if (!files.has(name)) throw new Error('not found');
        return { size: files.get(name).length };
      },
      readdir(dir) {
        assert.strictEqual(dir, directory);
        return ['.', '..', ...Array.from(files.keys(), name => name.split('/').pop())];
      },
      rename(from, to) {
        if (to === blocked) throw new Error('rename unavailable');
        files.set(to, files.get(from));
        files.delete(from);
        writes++;
      }
    }
  };
  ctx.window.yaze = { core: { ready: () => new Promise(() => {}) } };
  vm.createContext(ctx);
  vm.runInContext(loadWebFile('core/filesystem_manager.js'), ctx);
  vm.runInContext(loadWebFile('components/file_manager_ui.js'), ctx);
  const disk = ctx.FilesystemManager;
  disk.ensureReady = () => true;
  disk.syncAll = () => { syncs++; };
  const fm = ctx.window.fileManager;

  assert.strictEqual(disk.renameFile(original, existing), false,
    'A direct storage-layer rename must not silently replace a cached project');
  assert.strictEqual(files.get(original), 'first project');
  assert.strictEqual(files.get(existing), 'second project');

  fm.renameFile(original);
  input.value = 'second.yproj';
  fm.confirmRename();
  assert.strictEqual(dialog.style.display, 'flex');
  assert.strictEqual(fm.pendingRenamePath, original);
  assert.match(error.textContent, /already exists/);
  assert.strictEqual(input.getAttribute('aria-invalid'), 'true');

  input.value = 'nested/renamed.yproj';
  fm.confirmRename();
  assert.match(error.textContent, /filename, not a path/);
  input.value = 'blocked.yproj';
  fm.confirmRename();
  assert.match(error.textContent, /Could not rename/);
  assert.strictEqual(dialog.style.display, 'flex');
  assert.strictEqual(writes, 0);
  assert.strictEqual(syncs, 0);

  input.value = 'renamed.yproj';
  fm.confirmRename();
  assert.strictEqual(fm.pendingRenamePath, null);
  assert.strictEqual(dialog.style.display, 'none');
  assert.strictEqual(error.textContent, '');
  assert.strictEqual(files.has(original), false);
  assert.strictEqual(files.get(renamed), 'first project');
  assert.strictEqual(files.get(existing), 'second project');
  assert.strictEqual(writes, 1);
  assert.strictEqual(syncs, 1);

  fm.renameFile(renamed);
  fm.confirmRename();
  assert.strictEqual(dialog.style.display, 'none');
  assert.strictEqual(files.get(renamed), 'first project');
  assert.strictEqual(writes, 1, 'An unchanged filename is a no-op');
  assert.strictEqual(syncs, 1);

  const shell = loadWebFile('shell.html');
  assert.match(shell, /id="rename-input"[^>]+aria-describedby="rename-error"/);
  assert.match(shell, /id="rename-error"[^>]+role="alert"/);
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

function testWebZoomLadderInterceptorsAndReset() {
  // 1. Verify shell.html exposes always-accessible 100% reset and zoom buttons
  const shellHtml = loadWebFile('shell.html');
  assert.ok(shellHtml.includes('id="zoom-level"') && shellHtml.includes('onclick="resetZoom()"'),
    'shell.html must expose clickable #zoom-level button wired to resetZoom()');
  assert.ok(shellHtml.includes('id="zoom-in-btn"') && shellHtml.includes('onclick="zoomIn()"'),
    'shell.html must expose #zoom-in-btn');
  assert.ok(shellHtml.includes('id="zoom-out-btn"') && shellHtml.includes('onclick="zoomOut()"'),
    'shell.html must expose #zoom-out-btn');
  assert.ok(shellHtml.includes('data-zoom-level="1.0"'),
    'shell.html canvas must default to data-zoom-level="1.0"');

  // 2. Verify WasmControlApi exports SetCanvasZoom, GetCanvasZoom, ResetCanvasView
  const apiHeader = fs.readFileSync(
    path.join(__dirname, '..', '..', 'app', 'platform', 'wasm', 'wasm_control_api.h'), 'utf8');
  const apiImpl = fs.readFileSync(
    path.join(__dirname, '..', '..', 'app', 'platform', 'wasm', 'wasm_control_api.cc'), 'utf8');
  for (const sym of ['SetCanvasZoom', 'GetCanvasZoom', 'ResetCanvasView']) {
    assert.ok(apiHeader.includes(`static std::string ${sym}(`),
      `wasm_control_api.h must declare WasmControlApi::${sym}`);
    assert.ok(apiImpl.includes(`extern "C" EMSCRIPTEN_KEEPALIVE float ${sym}(`),
      `wasm_control_api.cc must export extern "C" EMSCRIPTEN_KEEPALIVE ${sym}`);
  }

  // 3. Execute app.js in a sandboxed DOM context to test zoom ladder, WASM wiring,
  //    browser wheel/keyboard zoom interception, and true-size 100% reset
  const canvasEl = makeMockElement('canvas', 'canvas');
  canvasEl.dataset = { zoomLevel: '1.0' };
  canvasEl.parentElement = { clientWidth: 1024, clientHeight: 768 };
  canvasEl.matches = () => false;

  const containerEl = makeMockElement('canvas-container', 'div');
  const zoomLabelEl = makeMockElement('zoom-level', 'button');
  zoomLabelEl.textContent = '100%';
  const statusEl = makeMockElement('status', 'div');
  const progressEl = makeMockElement('progress', 'progress');
  const spinnerEl = makeMockElement('spinner', 'div');
  const loadingOverlayEl = makeMockElement('loading-overlay', 'div');

  const elements = new Map([
    ['canvas', canvasEl],
    ['canvas-container', containerEl],
    ['zoom-level', zoomLabelEl],
    ['status', statusEl],
    ['progress', progressEl],
    ['spinner', spinnerEl],
    ['loading-overlay', loadingOverlayEl]
  ]);

  const winListeners = new Map();
  const docListeners = new Map();
  const bodyEl = makeMockElement('body', 'body');
  const doc = {
    readyState: 'complete',
    hidden: false,
    body: bodyEl,
    documentElement: makeMockElement('html', 'html'),
    activeElement: canvasEl,
    getElementById(id) { return elements.get(id) || null; },
    createElement(tag) { return makeMockElement('', tag); },
    querySelector() { return null; },
    querySelectorAll() { return []; },
    addEventListener(type, fn) {
      if (!docListeners.has(type)) docListeners.set(type, []);
      docListeners.get(type).push(fn);
    },
    removeEventListener() {}
  };

  let wasmZoom = 1.0;
  let setZoomCalls = [];
  let resetCalls = 0;
  const mockModule = {
    _SetCanvasZoom(scale) {
      setZoomCalls.push(scale);
      wasmZoom = scale;
      return wasmZoom;
    },
    _GetCanvasZoom() {
      return wasmZoom;
    },
    _ResetCanvasView() {
      resetCalls += 1;
      wasmZoom = 1.0;
      return 1.0;
    },
    ccall(name, _ret, _types, args) {
      if (name === 'SetCanvasZoom') return mockModule._SetCanvasZoom(args[0]);
      if (name === 'GetCanvasZoom') return mockModule._GetCanvasZoom();
      if (name === 'ResetCanvasView') return mockModule._ResetCanvasView();
      return null;
    }
  };

  function MockWorker() {}
  const win = {
    document: doc,
    location: { hostname: 'yaze.halext.org', origin: 'https://yaze.halext.org', search: '', pathname: '/' },
    navigator: { userAgent: 'Mozilla/5.0 (Macintosh)', serviceWorker: null },
    innerWidth: 1280,
    innerHeight: 800,
    devicePixelRatio: 1,
    Worker: MockWorker,
    Module: mockModule,
    addEventListener(type, fn) {
      if (!winListeners.has(type)) winListeners.set(type, []);
      winListeners.get(type).push(fn);
    },
    removeEventListener() {},
    dispatchEvent(evt) {
      (winListeners.get(evt.type) || []).forEach(fn => fn(evt));
    }
  };
  win.window = win;

  const appCtx = {
    console: { log() {}, warn() {}, error() {} },
    Date,
    Math,
    Number,
    Array,
    Object,
    String,
    Boolean,
    RegExp,
    Map,
    Set,
    WeakMap,
    Promise,
    URL,
    URLSearchParams,
    Worker: MockWorker,
    setTimeout() { return 1; },
    clearTimeout() {},
    setInterval() { return 1; },
    clearInterval() {},
    requestAnimationFrame() { return 1; },
    cancelAnimationFrame() {},
    document: doc,
    window: win,
    navigator: win.navigator,
    location: win.location,
    localStorage: { getItem() { return null; }, setItem() {}, removeItem() {} },
    sessionStorage: { getItem() { return null; }, setItem() {}, removeItem() {} },
    Event: function Event(type) { this.type = type; },
    CustomEvent: function CustomEvent(type, init) { this.type = type; this.detail = init && init.detail; }
  };

  vm.createContext(appCtx);
  vm.runInContext(loadWebFile('core/namespace.js'), appCtx);
  vm.runInContext(loadWebFile('app.js'), appCtx);
  // Point Module to our mock after app.js initializes window.Module
  appCtx.window.Module = mockModule;
  appCtx.Module = mockModule;

  const zu = appCtx.window.yazeZoomUtils;
  assert.ok(zu, 'app.js must export window.yazeZoomUtils');

  // Verify default true 1:1 size (100%)
  assert.strictEqual(appCtx.window.yaze.utils.zoom.current, 1.0, 'Default zoom must be 1.0 (100%)');
  assert.strictEqual(zoomLabelEl.textContent, '100%', 'Default #zoom-level must be 100%');
  assert.strictEqual(canvasEl.dataset.zoomLevel, '1.0', 'Default canvas data-zoom-level must be 1.0');

  // Verify smooth zoom ladder passes cleanly through 1.0 from both directions
  assert.strictEqual(zu.nextZoomStop(1.0, 1), 1.25);
  assert.strictEqual(zu.nextZoomStop(1.25, 1), 1.5);
  assert.strictEqual(zu.nextZoomStop(1.0, -1), 0.85);
  assert.strictEqual(zu.nextZoomStop(0.85, -1), 0.75);
  assert.strictEqual(zu.nextZoomStop(0.85, 1), 1.0, 'Stepping in from 85% must land on exact 100%');
  assert.strictEqual(zu.nextZoomStop(1.25, -1), 1.0, 'Stepping out from 125% must land on exact 100%');
  assert.strictEqual(zu.nextZoomStop(0.15, 1), 0.25, 'Stepping in from unified <25% lands on 25%');

  // Verify zoomIn / zoomOut / resetZoom call wired WASM exports & update readout
  appCtx.window.zoomIn();
  assert.strictEqual(appCtx.window.yaze.utils.zoom.current, 1.25);
  assert.strictEqual(zoomLabelEl.textContent, '125%');
  assert.strictEqual(wasmZoom, 1.25);

  appCtx.window.zoomOut();
  assert.strictEqual(appCtx.window.yaze.utils.zoom.current, 1.0);
  assert.strictEqual(zoomLabelEl.textContent, '100%');

  appCtx.window.zoomOut();
  assert.strictEqual(appCtx.window.yaze.utils.zoom.current, 0.85);
  assert.strictEqual(zoomLabelEl.textContent, '85%');

  appCtx.window.resetZoom();
  assert.strictEqual(resetCalls, 1, 'resetZoom must invoke ResetCanvasView');
  assert.strictEqual(appCtx.window.yaze.utils.zoom.current, 1.0);
  assert.strictEqual(zoomLabelEl.textContent, '100%');
  assert.strictEqual(canvasEl.dataset.zoomLevel, '1.0');

  // Verify browser Ctrl/Cmd+wheel interception on #canvas prevents browser page zoom
  // without stopping propagation to SDL/ImGui
  let wheelPrevented = false;
  let wheelStopped = false;
  canvasEl.dispatchEvent({
    type: 'wheel',
    ctrlKey: true,
    metaKey: false,
    deltaY: -120,
    preventDefault() { wheelPrevented = true; },
    stopPropagation() { wheelStopped = true; }
  });
  assert.strictEqual(wheelPrevented, true, 'Ctrl+wheel on #canvas must call preventDefault()');
  assert.strictEqual(wheelStopped, false, 'Ctrl+wheel must NOT stopPropagation so SDL receives zoom');

  let plainWheelPrevented = false;
  canvasEl.dispatchEvent({
    type: 'wheel',
    ctrlKey: false,
    metaKey: false,
    deltaY: 60,
    preventDefault() { plainWheelPrevented = true; }
  });
  assert.strictEqual(plainWheelPrevented, false, 'Plain wheel without Ctrl/Cmd must not be intercepted');

  // Verify Ctrl/Cmd + = / - / 0 keyboard interception targets canvas and never zooms page
  let keyPrevented = false;
  let keyStopped = false;
  win.dispatchEvent({
    type: 'keydown',
    key: '=',
    code: 'Equal',
    ctrlKey: true,
    metaKey: false,
    altKey: false,
    target: canvasEl,
    preventDefault() { keyPrevented = true; },
    stopPropagation() { keyStopped = true; }
  });
  assert.strictEqual(keyPrevented, true, 'Ctrl+= must prevent browser page zoom');
  assert.strictEqual(keyStopped, true, 'Ctrl+= on canvas must stopPropagation to avoid ImGui font zoom');
  assert.strictEqual(appCtx.window.yaze.utils.zoom.current, 1.25);

  win.dispatchEvent({
    type: 'keydown',
    key: '0',
    code: 'Digit0',
    ctrlKey: false,
    metaKey: true,
    altKey: false,
    target: canvasEl,
    preventDefault() {},
    stopPropagation() {}
  });
  assert.strictEqual(appCtx.window.yaze.utils.zoom.current, 1.0, 'Cmd+0 must reset to exact 100%');

  // Editable target must NOT trigger zoom shortcuts
  const inputEl = makeMockElement('search', 'input');
  assert.strictEqual(
    zu.resolveZoomShortcutAction({ key: '0', ctrlKey: true, target: inputEl }),
    null,
    'Zoom shortcut must ignore editable input targets'
  );

  // 4. Verify touch_gestures.js zoom alignment & unit-detent reset
  const tg = require('../components/touch_gestures.js');
  tg.reset();
  assert.strictEqual(tg.getState().currentScale, 1.0, 'Touch gestures must default to 1.0 scale');
  assert.strictEqual(tg.getConfig().maxZoom, 5.0, 'Touch gestures maxZoom must align with 5.0');
  assert.strictEqual(tg.applyUnitZoomDetent(0.98), 1.0, 'Unit detent must snap near-100% to exact 1.0');
  assert.strictEqual(tg.applyUnitZoomDetent(1.03), 1.0, 'Unit detent must snap 103% to exact 1.0');
  assert.strictEqual(tg.applyUnitZoomDetent(0.75), 0.75, 'Unit detent must preserve 75%');
  assert.strictEqual(tg.applyUnitZoomDetent(1.5), 1.5, 'Unit detent must preserve 150%');
  tg.setScale(2.5);
  assert.strictEqual(tg.getState().currentScale, 2.5);
  tg.resetZoom();
  assert.strictEqual(tg.getState().currentScale, 1.0, 'touch_gestures.resetZoom must return to 1.0');
}

async function main() {
  await testServiceWorkerOfflineAndCacheStatus();
  testOfflineHtmlMarkup();
  testFileManagerUiOfflineAndDeleteGuard();
  testFileManagerRenamePreservesExistingFiles();
  testCollaborationUiSyncBadgeAndFocusSafety();
  testAiManagerAutonomyAndTrustUnit();
  testWebZoomLadderInterceptorsAndReset();
  console.log('wasm_ui_ux_test passed');
}

main().catch(err => {
  console.error(err);
  process.exit(1);
});
