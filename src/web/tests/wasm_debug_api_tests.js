/**
 * WASM Debug API Test Suite
 *
 * Tests for the yazeDebug API, window.yaze.control, window.yaze.gui, and window.aiTools.
 * Run these tests in the browser console after the WASM module has loaded.
 *
 * Usage:
 *   await window.runWasmDebugApiTests()
 *
 * Or run individual test groups:
 *   window.wasmDebugTests.runControlAPITests()
 *   await window.wasmDebugTests.runGuiAPITests()
 *   window.wasmDebugTests.runAiToolsTests()
 */

(function() {
  'use strict';

  // Test utilities
  const TestUtils = {
    passed: 0,
    failed: 0,
    skipped: 0,
    results: [],

    reset: function() {
      this.passed = 0;
      this.failed = 0;
      this.skipped = 0;
      this.results = [];
    },

    assert: function(condition, testName, details) {
      if (condition) {
        this.passed++;
        this.results.push({ name: testName, status: 'PASS', details: details });
        console.log(`✅ PASS: ${testName}`);
      } else {
        this.failed++;
        this.results.push({ name: testName, status: 'FAIL', details: details });
        console.error(`❌ FAIL: ${testName}`, details);
      }
    },

    skip: function(testName, reason) {
      this.skipped++;
      this.results.push({ name: testName, status: 'SKIP', details: reason });
      console.warn(`⏭️ SKIP: ${testName} - ${reason}`);
    },

    assertEqual: function(actual, expected, testName) {
      const condition = actual === expected;
      this.assert(condition, testName, { actual, expected });
    },

    assertType: function(value, expectedType, testName) {
      const actualType = typeof value;
      this.assert(actualType === expectedType, testName, { actualType, expectedType, value });
    },

    assertExists: function(value, testName) {
      this.assert(value !== undefined && value !== null, testName, { value });
    },

    assertFunction: function(obj, funcName, testName) {
      const exists = obj && typeof obj[funcName] === 'function';
      this.assert(exists, testName, { funcName, hasObj: !!obj, type: obj ? typeof obj[funcName] : 'undefined' });
    },

    assertArray: function(value, testName) {
      this.assert(Array.isArray(value), testName, { isArray: Array.isArray(value), value });
    },

    assertObject: function(value, testName) {
      this.assert(value !== null && typeof value === 'object' && !Array.isArray(value), testName, { type: typeof value, value });
    },

    assertProperty: function(obj, prop, testName) {
      this.assert(obj && prop in obj, testName, { hasProp: obj && prop in obj, prop, keys: obj ? Object.keys(obj) : [] });
    },

    summary: function() {
      console.log('\n=== Test Summary ===');
      console.log(`Total: ${this.passed + this.failed + this.skipped}`);
      console.log(`Passed: ${this.passed}`);
      console.log(`Failed: ${this.failed}`);
      console.log(`Skipped: ${this.skipped}`);

      if (this.failed > 0) {
        console.log('\nFailed tests:');
        this.results.filter(r => r.status === 'FAIL').forEach(r => {
          console.log(`  - ${r.name}: ${JSON.stringify(r.details)}`);
        });
      }

      return {
        total: this.passed + this.failed + this.skipped,
        passed: this.passed,
        failed: this.failed,
        skipped: this.skipped,
        results: this.results
      };
    }
  };

  // Test: Module readiness
  function testModuleReadiness() {
    console.log('\n--- Module Readiness Tests ---');

    TestUtils.assertExists(window.Module, 'Module exists on window');

    if (window.Module) {
      const hasCalledRun = window.Module.calledRun === true;
      const hasCcall = typeof window.Module.ccall === 'function';
      const hasProcessCommand = typeof window.Module._Z3edProcessCommand === 'function';
      const hasWasmReadyFlag = !!(window.yaze && window.yaze.core &&
                                  window.yaze.core.state &&
                                  window.yaze.core.state.wasmReady);

      const isReady = hasWasmReadyFlag || hasCalledRun || hasCcall || hasProcessCommand;
      TestUtils.assertEqual(isReady, true, 'Module is ready (wasmReady/calledRun/ccall)');
    } else {
      TestUtils.skip('Module.calledRun check', 'Module not loaded');
    }
  }

  // Test: window.yaze namespace
  function testYazeNamespace() {
    console.log('\n--- Yaze Namespace Tests ---');

    TestUtils.assertExists(window.yaze, 'window.yaze namespace exists');

    if (window.yaze) {
      TestUtils.assertExists(window.yaze.control, 'window.yaze.control exists');
      TestUtils.assertExists(window.yaze.gui, 'window.yaze.gui exists');
      TestUtils.assertExists(window.yaze.editor, 'window.yaze.editor exists');
      TestUtils.assertExists(window.yaze.data, 'window.yaze.data exists');
      TestUtils.assertExists(window.yaze.session, 'window.yaze.session exists');
    } else {
      TestUtils.skip('Yaze submodules', 'window.yaze not available');
    }
  }

  // Test: Control API functions exist
  function testControlAPIFunctions() {
    console.log('\n--- Control API Function Tests ---');

    if (!window.yaze || !window.yaze.control) {
      TestUtils.skip('Control API tests', 'window.yaze.control not available');
      return;
    }

    const control = window.yaze.control;

    // Core editor functions
    TestUtils.assertFunction(control, 'switchEditor', 'switchEditor function exists');
    TestUtils.assertFunction(control, 'getCurrentEditor', 'getCurrentEditor function exists');
    TestUtils.assertFunction(control, 'getAvailableEditors', 'getAvailableEditors function exists');

    // Panel functions
    TestUtils.assertFunction(control, 'openPanel', 'openPanel function exists');
    TestUtils.assertFunction(control, 'closePanel', 'closePanel function exists');
    TestUtils.assertFunction(control, 'togglePanel', 'togglePanel function exists');
    TestUtils.assertFunction(control, 'getVisiblePanels', 'getVisiblePanels function exists');
    TestUtils.assertFunction(control, 'getAvailablePanels', 'getAvailablePanels function exists');

    // Layout functions
    TestUtils.assertFunction(control, 'setPanelLayout', 'setPanelLayout function exists');
    TestUtils.assertFunction(control, 'getAvailableLayouts', 'getAvailableLayouts function exists');

    // ROM functions
    TestUtils.assertFunction(control, 'getRomStatus', 'getRomStatus function exists');

    // Ready check
    TestUtils.assertFunction(control, 'isReady', 'isReady function exists');
  }

  // Test: Control API returns valid data
  function testControlAPIData() {
    console.log('\n--- Control API Data Tests ---');

    if (!window.yaze || !window.yaze.control) {
      TestUtils.skip('Control API data tests', 'window.yaze.control not available');
      return;
    }

    const control = window.yaze.control;

    // Test isReady
    if (typeof control.isReady === 'function') {
      const isReady = control.isReady();
      TestUtils.assertType(isReady, 'boolean', 'isReady returns boolean');
    }

    // Test getCurrentEditor
    if (typeof control.getCurrentEditor === 'function') {
      const editor = control.getCurrentEditor();
      TestUtils.assertObject(editor, 'getCurrentEditor returns object');
      if (editor && !editor.error) {
        TestUtils.assertProperty(editor, 'name', 'Editor has name property');
      }
    }

    // Test getAvailableEditors
    if (typeof control.getAvailableEditors === 'function') {
      const editors = control.getAvailableEditors();
      TestUtils.assertArray(editors, 'getAvailableEditors returns array');
      if (Array.isArray(editors)) {
        TestUtils.assert(editors.length > 0, 'Has available editors', { count: editors.length });
      }
    }

    // Test getRomStatus
    if (typeof control.getRomStatus === 'function') {
      const romStatus = control.getRomStatus();
      TestUtils.assertObject(romStatus, 'getRomStatus returns object');
      if (romStatus && !romStatus.error) {
        TestUtils.assertProperty(romStatus, 'loaded', 'ROM status has loaded property');
      }
    }

    // Test getVisiblePanels
    if (typeof control.getVisiblePanels === 'function') {
      const cards = control.getVisiblePanels();
      TestUtils.assertArray(cards, 'getVisiblePanels returns array');
    }

    // Test getAvailablePanels
    if (typeof control.getAvailablePanels === 'function') {
      const cards = control.getAvailablePanels();
      TestUtils.assertArray(cards, 'getAvailablePanels returns array');
    }
  }

  // Test: Core state and utilities
  function testCoreStateApi() {
    console.log('\n--- Core State Tests ---');

    if (!window.yaze || !window.yaze.core) {
      TestUtils.skip('Core state tests', 'window.yaze.core not available');
      return;
    }

    const core = window.yaze.core;
    TestUtils.assertProperty(core, 'state', 'core.state exists');
    if (core.state) {
      TestUtils.assertType(core.state.wasmReady, 'boolean', 'core.state.wasmReady is boolean');
      TestUtils.assertType(core.state.fsReady, 'boolean', 'core.state.fsReady is boolean');
    }

    TestUtils.assertProperty(core, 'Module', 'core.Module getter exists');
    TestUtils.assertProperty(core, 'FS', 'core.FS getter exists');
  }

  function testUtilsApi() {
    console.log('\n--- Utils API Tests ---');

    if (!window.yaze || !window.yaze.utils) {
      TestUtils.skip('Utils API tests', 'window.yaze.utils not available');
      return;
    }

    const utils = window.yaze.utils;
    TestUtils.assertFunction(utils, 'resizeCanvas', 'resizeCanvas function exists');
    TestUtils.assertFunction(utils, 'toggleFullscreen', 'toggleFullscreen function exists');
    TestUtils.assertFunction(utils, 'debounce', 'debounce helper exists');
    TestUtils.assertFunction(utils, 'throttle', 'throttle helper exists');

    TestUtils.assertProperty(utils, 'zoom', 'zoom helper exists');
    if (utils.zoom) {
      TestUtils.assertFunction(utils.zoom, 'in', 'zoom.in exists');
      TestUtils.assertFunction(utils.zoom, 'out', 'zoom.out exists');
      TestUtils.assertFunction(utils.zoom, 'reset', 'zoom.reset exists');
    }

    TestUtils.assertProperty(utils, 'serviceWorker', 'serviceWorker helper exists');
    if (utils.serviceWorker) {
      TestUtils.assertFunction(utils.serviceWorker, 'update', 'serviceWorker.update exists');
      TestUtils.assertFunction(utils.serviceWorker, 'dismiss', 'serviceWorker.dismiss exists');
      TestUtils.assertProperty(utils.serviceWorker, 'manager', 'serviceWorker.manager exists');
    }
  }

  // Test: GUI Automation API
  function testGuiAPIFunctions() {
    console.log('\n--- GUI API Function Tests ---');

    if (!window.yaze || !window.yaze.gui) {
      TestUtils.skip('GUI API tests', 'window.yaze.gui not available');
      return;
    }

    const gui = window.yaze.gui;

    TestUtils.assertFunction(gui, 'discover', 'discover function exists');
    TestUtils.assertFunction(gui, 'click', 'click function exists');
    TestUtils.assertFunction(gui, 'doubleClick', 'doubleClick function exists');
    TestUtils.assertFunction(gui, 'drag', 'drag function exists');
    TestUtils.assertFunction(gui, 'getElementBounds', 'getElementBounds function exists');
    TestUtils.assertFunction(gui, 'waitForElement', 'waitForElement function exists');
    TestUtils.assertFunction(gui, 'takeScreenshot', 'takeScreenshot function exists');
    TestUtils.assertFunction(gui, 'getSelection', 'getSelection function exists');
    TestUtils.assertFunction(gui, 'setSelection', 'setSelection function exists');
    TestUtils.assertFunction(gui, 'pressKey', 'pressKey function exists');
    TestUtils.assertFunction(gui, 'type', 'type function exists');
    TestUtils.assertFunction(gui, 'scroll', 'scroll function exists');
    TestUtils.assertFunction(gui, 'getCanvasInfo', 'getCanvasInfo function exists');
    TestUtils.assertFunction(gui, 'isReady', 'isReady function exists');
    TestUtils.assertFunction(gui, 'updateCanvasState', 'updateCanvasState function exists');
    TestUtils.assertFunction(gui, 'getAvailablePanels', 'GUI getAvailablePanels exists');
    TestUtils.assertFunction(gui, 'showPanel', 'showPanel function exists');
    TestUtils.assertFunction(gui, 'hidePanel', 'hidePanel function exists');
    TestUtils.assertFunction(gui, 'startAutoUpdate', 'startAutoUpdate function exists');
    TestUtils.assertFunction(gui, 'stopAutoUpdate', 'stopAutoUpdate function exists');
  }

  // Test: GUI API data
  function testGuiAPIData() {
    console.log('\n--- GUI API Data Tests ---');

    if (!window.yaze || !window.yaze.gui) {
      TestUtils.skip('GUI API data tests', 'window.yaze.gui not available');
      return;
    }

    const gui = window.yaze.gui;

    // Test getCanvasInfo
    if (typeof gui.getCanvasInfo === 'function') {
      const canvasInfo = gui.getCanvasInfo();
      TestUtils.assertObject(canvasInfo, 'getCanvasInfo returns object');
      if (canvasInfo && !canvasInfo.error) {
        TestUtils.assertProperty(canvasInfo, 'width', 'Canvas info has width');
        TestUtils.assertProperty(canvasInfo, 'height', 'Canvas info has height');
      }
    }

    // Test takeScreenshot
    if (typeof gui.takeScreenshot === 'function') {
      const screenshot = gui.takeScreenshot();
      TestUtils.assertObject(screenshot, 'takeScreenshot returns object');
      if (screenshot && !screenshot.error) {
        TestUtils.assertProperty(screenshot, 'dataUrl', 'Screenshot has dataUrl');
        TestUtils.assert(screenshot.dataUrl.startsWith('data:image/'), 'Screenshot dataUrl is valid', { prefix: screenshot.dataUrl.substring(0, 20) });
      }
    }

    // Test discover
    if (typeof gui.discover === 'function') {
      const elements = gui.discover();
      TestUtils.assertObject(elements, 'discover returns object');
      if (elements && !elements.error) {
        TestUtils.assertProperty(elements, 'elements', 'Discover result has elements array');
      }
    }

    // Test updateCanvasState
    if (typeof gui.updateCanvasState === 'function') {
      const state = gui.updateCanvasState();
      TestUtils.assertObject(state, 'updateCanvasState returns object');
    }
  }

  // Mock the C bridge, not embind: unrelated Asyncify work must not own these
  // getter results. The actual browser exercises the generated ccall adapter.
  async function testGuiAvailablePanelsResults() {
    if (typeof Module === 'undefined' || !window.yaze?.gui || !window.yaze?.control) {
      TestUtils.skip('GUI panel result tests', 'Module or GUI helper unavailable');
      return;
    }
    const names = ['ccall', '_GetAvailablePanelsFromWeb'];
    const originals = names.map(name => Object.getOwnPropertyDescriptor(Module, name));
    const expected = [{ id: 'overworld.canvas', visible: true }];
    try {
      Module._GetAvailablePanelsFromWeb = () => {};
      Module.ccall = (name, type, argTypes, args, options) => {
        TestUtils.assertEqual(name, 'GetAvailablePanelsFromWeb', 'Panels use C export');
        TestUtils.assertEqual(type, 'string', 'Panels copy C string');
        TestUtils.assertEqual(argTypes.length + args.length, 0, 'Panels take no arguments');
        const value = JSON.stringify(expected);
        return options?.async ? Promise.resolve(value) : value;
      };
      for (const query of [
        () => window.yaze.gui.getAvailablePanels(),
        () => window.yaze.control.getAvailableWindows(),
        () => window.yaze.control.getAvailablePanels()
      ]) {
        const result = query();
        TestUtils.assertEqual(JSON.stringify(await result), JSON.stringify(expected),
          'Panel consumers preserve actual array shape');
      }
      TestUtils.assertArray(window.yaze.control.getAvailableWindows(), 'Control windows remain synchronous');
      TestUtils.assertArray(window.yaze.control.getAvailablePanels(), 'Control panels remain synchronous');
      Module.ccall = () => Promise.reject(new Error('panel query rejected'));
      let result = await window.yaze.gui.getAvailablePanels();
      TestUtils.assertEqual(result.error, 'panel query rejected', 'GUI panels catch rejection');
      TestUtils.assertEqual(result.cards.length, 0, 'Rejected panels retain empty cards');
      Module.ccall = () => '';
      result = await window.yaze.gui.getAvailablePanels();
      TestUtils.assertType(result.error, 'string', 'Empty return remains an error');
      Module.ccall = () => '[]';
      TestUtils.assertArray(await window.yaze.gui.getAvailablePanels(), 'Empty native registry is valid');
      delete Module._GetAvailablePanelsFromWeb;
      result = await window.yaze.gui.getAvailablePanels();
      TestUtils.assertEqual(result.error, 'Module not ready', 'Missing panel export stays explicit');
    } finally {
      names.forEach((name, i) => {
        if (originals[i]) Object.defineProperty(Module, name, originals[i]);
        else delete Module[name];
      });
    }
  }

  async function testEditorControlResults() {
    const control = window.yaze?.control;
    if (typeof Module === 'undefined' || !control) {
      TestUtils.skip('Editor control result tests', 'Module or control helper unavailable');
      return;
    }
    const names = ['ccall', '_GetCurrentEditorFromWeb', '_SwitchEditorFromWeb',
      'controlGetCurrentEditor', 'controlSwitchEditor'];
    const originals = names.map(name => Object.getOwnPropertyDescriptor(Module, name));
    const expected = { name: 'Dungeon', type: 2, active: true };
    try {
      Module._GetCurrentEditorFromWeb = () => {};
      Module._SwitchEditorFromWeb = () => {};
      Module.controlGetCurrentEditor = Module.controlSwitchEditor = () => {
        throw new Error('Unsafe embind editor adapter used');
      };
      Module.ccall = (name, type, argTypes, args, options) => {
        TestUtils.assertEqual(type, 'string', 'Editor controls copy C strings');
        if (name === 'GetCurrentEditorFromWeb') {
          TestUtils.assertEqual(argTypes.length + args.length, 0, 'Current editor takes no arguments');
          TestUtils.assert(!options?.async, 'Current editor remains synchronous');
          return JSON.stringify(expected);
        }
        TestUtils.assertEqual(name, 'SwitchEditorFromWeb', 'Editor switch uses C export');
        TestUtils.assertEqual(argTypes[0], 'string', 'Editor switch passes string argument');
        TestUtils.assertEqual(args[0], 'Dungeon', 'Editor switch preserves requested name');
        TestUtils.assertEqual(options.async, true, 'Editor switch awaits its own result');
        return Promise.resolve(JSON.stringify({ success: true, editor: args[0] }));
      };
      const current = control.getCurrentEditor();
      TestUtils.assert(!current?.then, 'Current editor preserves synchronous callers');
      TestUtils.assertEqual(JSON.stringify(current), JSON.stringify(expected), 'Current editor preserves native data');
      const switched = await control.switchEditor('Dungeon');
      TestUtils.assertEqual(switched.editor, 'Dungeon', 'Editor switch resolves native result');
      TestUtils.assertEqual(switched.success, true, 'Editor switch preserves native success');

      Module.ccall = () => JSON.stringify({ error: 'Unknown editor' });
      TestUtils.assertEqual((await control.switchEditor('Dungeon')).error, 'Unknown editor', 'Editor switch preserves native error');
      Module.ccall = () => Promise.reject(new Error('editor switch rejected'));
      TestUtils.assertEqual((await control.switchEditor('Dungeon')).error, 'editor switch rejected', 'Editor switch catches rejection');
      Module.ccall = () => '{malformed';
      TestUtils.assertType(control.getCurrentEditor().error, 'string', 'Current editor reports malformed JSON');
      delete Module._GetCurrentEditorFromWeb;
      delete Module._SwitchEditorFromWeb;
      TestUtils.assertEqual(control.getCurrentEditor().error, 'API not ready', 'Missing current editor export stays explicit');
      TestUtils.assertEqual((await control.switchEditor('Dungeon')).error, 'API not ready', 'Missing editor switch export stays explicit');
    } finally {
      names.forEach((name, i) => {
        if (originals[i]) Object.defineProperty(Module, name, originals[i]);
        else delete Module[name];
      });
    }
  }

  async function testCurrentMapResults() {
    if (typeof Module === 'undefined' || !window.yaze?.editor) {
      TestUtils.skip('Current map result tests', 'Module or editor helper unavailable');
      return;
    }
    const names = ['ccall', '_GetCurrentOverworldMapFromWeb'];
    const originals = names.map(name => Object.getOwnPropertyDescriptor(Module, name));
    const expected = { map_id: 162, world: 2, map_count: 192 };
    try {
      Module._GetCurrentOverworldMapFromWeb = () => {};
      Module.ccall = (name, type, argTypes, args, options) => {
        TestUtils.assertEqual(name, 'GetCurrentOverworldMapFromWeb', 'Current map uses C export');
        TestUtils.assertEqual(type, 'string', 'Current map copies C string');
        TestUtils.assertEqual(argTypes.length + args.length, 0, 'Current map takes no arguments');
        TestUtils.assertEqual(options.async, true, 'Current map preserves Promise contract');
        return Promise.resolve(JSON.stringify(expected));
      };
      let result = await window.yaze.editor.getCurrentMap();
      TestUtils.assertEqual(JSON.stringify(result), JSON.stringify(expected), 'Current map preserves data');
      if (window.aiTools?.getMapData) {
        const data = await window.aiTools.getMapData();
        TestUtils.assertEqual(JSON.stringify(data), JSON.stringify(expected), 'AI map caller preserves data');
      }
      Module.ccall = () => Promise.reject(new Error('map query rejected'));
      result = await window.yaze.editor.getCurrentMap();
      TestUtils.assertEqual(result.error, 'map query rejected', 'Current map catches rejection');
      Module.ccall = () => '{malformed';
      result = await window.yaze.editor.getCurrentMap();
      TestUtils.assertType(result.error, 'string', 'Malformed map JSON reports error');
      Module.ccall = () => JSON.stringify({ error: 'Overworld editor not active' });
      result = await window.yaze.editor.getCurrentMap();
      TestUtils.assertEqual(result.error, 'Overworld editor not active', 'Current map preserves native error');
      delete Module._GetCurrentOverworldMapFromWeb;
      result = await window.yaze.editor.getCurrentMap();
      TestUtils.assertEqual(result.error, 'API not ready', 'Missing map export stays explicit');
    } finally {
      names.forEach((name, i) => {
        if (originals[i]) Object.defineProperty(Module, name, originals[i]);
        else delete Module[name];
      });
    }
  }

  // Test: AI Tools API
  function testAiToolsFunctions() {
    console.log('\n--- AI Tools Function Tests ---');

    if (!window.aiTools) {
      TestUtils.skip('AI Tools tests', 'window.aiTools not available');
      return;
    }

    TestUtils.assertFunction(window.aiTools, 'getAppState', 'getAppState function exists');
    TestUtils.assertFunction(window.aiTools, 'getEditorState', 'getEditorState function exists');
    TestUtils.assertFunction(window.aiTools, 'getVisiblePanels', 'getVisiblePanels function exists');
    TestUtils.assertFunction(window.aiTools, 'getAvailablePanels', 'getAvailablePanels function exists');
    TestUtils.assertFunction(window.aiTools, 'navigateTo', 'navigateTo function exists');
    TestUtils.assertFunction(window.aiTools, 'jumpToRoom', 'jumpToRoom function exists');
    TestUtils.assertFunction(window.aiTools, 'jumpToMap', 'jumpToMap function exists');
    TestUtils.assertFunction(window.aiTools, 'getRoomData', 'getRoomData function exists');
    TestUtils.assertFunction(window.aiTools, 'getMapData', 'getMapData function exists');
    TestUtils.assertFunction(window.aiTools, 'dumpAPIReference', 'dumpAPIReference function exists');
  }

  // Test: window.yaze.ai manager API
  function testAiManagerFunctions() {
    console.log('\n--- AI Manager Function Tests ---');

    if (!window.yaze || !window.yaze.ai) {
      TestUtils.skip('AI manager tests', 'window.yaze.ai not available');
      return;
    }

    const ai = window.yaze.ai;
    TestUtils.assertFunction(ai, 'generateContent', 'generateContent function exists');
    TestUtils.assertFunction(ai, 'startDeviceAuth', 'startDeviceAuth function exists');
    TestUtils.assertFunction(ai, 'pollForToken', 'pollForToken function exists');
    TestUtils.assertFunction(ai, 'logout', 'logout function exists');
    TestUtils.assertFunction(ai, 'reloadConfigFromStorage', 'reloadConfigFromStorage function exists');
    TestUtils.assertFunction(ai, 'getConfigSnapshot', 'getConfigSnapshot function exists');
    TestUtils.assertFunction(ai, 'listAvailableModels', 'listAvailableModels function exists');
    TestUtils.assertFunction(ai, 'isOpenAiCompatibleProvider', 'isOpenAiCompatibleProvider function exists');

    if (typeof ai.reloadConfigFromStorage === 'function' &&
        typeof ai.getConfigSnapshot === 'function') {
      const prevProvider = localStorage.getItem('yaze_ai_provider');
      const prevModel = localStorage.getItem('yaze_ai_model');
      const prevBase = localStorage.getItem('yaze_openai_base_url');

      localStorage.setItem('yaze_ai_provider', 'openai');
      localStorage.setItem('yaze_ai_model', 'gpt-4o-mini');
      localStorage.setItem('yaze_openai_base_url', 'http://localhost:1234');

      ai.reloadConfigFromStorage();
      const cfg = ai.getConfigSnapshot();
      TestUtils.assertEqual(cfg.provider, 'openai', 'AI manager provider override');
      TestUtils.assertEqual(cfg.model, 'gpt-4o-mini', 'AI manager model override');
      TestUtils.assertEqual(cfg.openaiBaseUrl, 'http://localhost:1234/v1', 'AI manager base URL normalization');

      localStorage.setItem('yaze_ai_provider', 'lmstudio');
      localStorage.removeItem('yaze_openai_base_url');
      ai.reloadConfigFromStorage();
      const lmCfg = ai.getConfigSnapshot();
      TestUtils.assertEqual(lmCfg.provider, 'lmstudio', 'AI manager LM Studio provider override');
      TestUtils.assertEqual(lmCfg.openaiBaseUrl, 'http://localhost:1234/v1', 'AI manager LM Studio base default');

      localStorage.setItem('yaze_ai_provider', 'halext');
      localStorage.removeItem('yaze_openai_base_url');
      ai.reloadConfigFromStorage();
      const halextCfg = ai.getConfigSnapshot();
      TestUtils.assertEqual(halextCfg.provider, 'halext', 'AI manager halext provider override');
      TestUtils.assertEqual(halextCfg.openaiBaseUrl, 'https://halext.org/v1', 'AI manager halext base default');

      if (prevProvider) localStorage.setItem('yaze_ai_provider', prevProvider);
      else localStorage.removeItem('yaze_ai_provider');
      if (prevModel) localStorage.setItem('yaze_ai_model', prevModel);
      else localStorage.removeItem('yaze_ai_model');
      if (prevBase) localStorage.setItem('yaze_openai_base_url', prevBase);
      else localStorage.removeItem('yaze_openai_base_url');

      ai.reloadConfigFromStorage();
    }
  }

  // Test: AI Tools data
  function testAiToolsData() {
    console.log('\n--- AI Tools Data Tests ---');

    if (!window.aiTools) {
      TestUtils.skip('AI Tools data tests', 'window.aiTools not available');
      return;
    }

    // Test getAppState
    const appState = window.aiTools.getAppState();
    TestUtils.assertObject(appState, 'getAppState returns object');
    if (appState) {
      TestUtils.assertProperty(appState, 'timestamp', 'App state has timestamp');
      TestUtils.assertProperty(appState, 'moduleReady', 'App state has moduleReady');
      TestUtils.assertProperty(appState, 'yazeApiReady', 'App state has yazeApiReady');
    }

    // Test dumpAPIReference
    const apiRef = window.aiTools.dumpAPIReference();
    TestUtils.assertObject(apiRef, 'dumpAPIReference returns object');
    if (apiRef) {
      TestUtils.assertProperty(apiRef, 'modules', 'API reference has modules');
      TestUtils.assertProperty(apiRef, 'editors', 'API reference has editors list');
    }
  }

  // Test: yazeDebug compatibility API
  function testYazeDebugAPI() {
    console.log('\n--- yazeDebug Compatibility API Tests ---');

    if (!window.yazeDebug) {
      TestUtils.skip('yazeDebug tests', 'window.yazeDebug not available');
      return;
    }

    // Check for expected functions
    TestUtils.assertFunction(window.yazeDebug, 'dumpAll', 'yazeDebug.dumpAll exists');

    // Check for cards namespace
    if (window.yazeDebug.cards) {
      TestUtils.assertFunction(window.yazeDebug.cards, 'show', 'yazeDebug.cards.show exists');
      TestUtils.assertFunction(window.yazeDebug.cards, 'hide', 'yazeDebug.cards.hide exists');
      TestUtils.assertFunction(window.yazeDebug.cards, 'showGroup', 'yazeDebug.cards.showGroup exists');
    } else {
      TestUtils.skip('yazeDebug.cards tests', 'cards namespace not available');
    }

    // Check for async wrappers
    TestUtils.assertFunction(window.yazeDebug, 'switchToEditorAsync', 'switchToEditorAsync exists');
  }

  // Test: Editor switching (non-destructive)
  async function testEditorSwitching() {
    console.log('\n--- Editor Switching Tests ---');

    if (!window.yaze || !window.yaze.control || typeof window.yaze.control.switchEditor !== 'function') {
      TestUtils.skip('Editor switching tests', 'switchEditor not available');
      return;
    }

    const control = window.yaze.control;

    // Get current editor to restore later
    const originalEditor = control.getCurrentEditor();
    if (!originalEditor || originalEditor.error) {
      TestUtils.skip('Editor switching', 'Cannot get current editor');
      return;
    }

    // ROM-less smoke runs must exercise an editor that supports an empty
    // session. Keep the Dungeon path when a ROM fixture is actually loaded.
    const romStatus = control.getRomStatus();
    if (!romStatus || romStatus.error || typeof romStatus.loaded !== 'boolean') {
      TestUtils.assert(false, 'Editor switching has a valid ROM status', { romStatus });
      return;
    }
    const targetEditor = romStatus.loaded ? 'Dungeon' : 'Graphics';
    const switched = await control.switchEditor(targetEditor);
    TestUtils.assert(switched && switched.success === true, 'Editor switch succeeds', { switched });
    await new Promise(r => setTimeout(r, 100)); // Small delay for switch

    const afterSwitch = control.getCurrentEditor();
    TestUtils.assert(afterSwitch && afterSwitch.name === targetEditor, `Can switch to ${targetEditor} editor`, { currentEditor: afterSwitch });

    // Restore an existing editor; a fresh session may have started at None.
    if (originalEditor.name && originalEditor.name !== 'None' && originalEditor.name !== targetEditor) {
      await control.switchEditor(originalEditor.name);
    }
  }

  // Test: Panel operations (non-destructive)
  async function testPanelOperations() {
    console.log('\n--- Panel Operations Tests ---');

    if (!window.yaze || !window.yaze.control) {
      TestUtils.skip('Panel operations tests', 'window.yaze.control not available');
      return;
    }

    const control = window.yaze.control;

    // Get initial card state
    const initialPanels = control.getVisiblePanels();
    if (!Array.isArray(initialPanels)) {
      TestUtils.skip('Panel operations', 'Cannot get visible cards');
      return;
    }

    // Test togglePanel (if a card is available)
    const availablePanels = control.getAvailablePanels();
    if (Array.isArray(availablePanels) && availablePanels.length > 0) {
      const testPanel = availablePanels[0];
      const cardId = testPanel.id || testPanel;

      // Toggle card
      const toggleResult = control.togglePanel(cardId);
      TestUtils.assertObject(toggleResult, 'togglePanel returns object');

      // Toggle back to restore state
      await new Promise(r => setTimeout(r, 50));
      control.togglePanel(cardId);
    } else {
      TestUtils.skip('Panel toggle test', 'No available cards');
    }
  }

  // Run all tests
  async function runAllTests() {
    console.log('========================================');
    console.log('  WASM Debug API Test Suite');
    console.log('========================================');

    TestUtils.reset();

    // Module and namespace tests
    testModuleReadiness();
    testYazeNamespace();

    // Control API tests
    testControlAPIFunctions();
    testControlAPIData();
    testCoreStateApi();
    testUtilsApi();

    // GUI API tests
    testGuiAPIFunctions();
    testGuiAPIData();
    await testGuiAvailablePanelsResults();
    await testCurrentMapResults();
    await testEditorControlResults();

    // AI Tools tests
    testAiToolsFunctions();
    testAiToolsData();
    testAiManagerFunctions();

    // yazeDebug compatibility
    testYazeDebugAPI();

    // Interactive tests (non-destructive)
    await testEditorSwitching();
    await testPanelOperations();

    return TestUtils.summary();
  }

  // Expose test functions
  window.wasmDebugTests = {
    TestUtils: TestUtils,
    testModuleReadiness: testModuleReadiness,
    testYazeNamespace: testYazeNamespace,
    testControlAPIFunctions: testControlAPIFunctions,
    testControlAPIData: testControlAPIData,
    testCoreStateApi: testCoreStateApi,
    testUtilsApi: testUtilsApi,
    testGuiAPIFunctions: testGuiAPIFunctions,
    testGuiAPIData: testGuiAPIData,
    testGuiAvailablePanelsResults: testGuiAvailablePanelsResults,
    testCurrentMapResults: testCurrentMapResults,
    testEditorControlResults: testEditorControlResults,
    testAiToolsFunctions: testAiToolsFunctions,
    testAiToolsData: testAiToolsData,
    testAiManagerFunctions: testAiManagerFunctions,
    testYazeDebugAPI: testYazeDebugAPI,
    testEditorSwitching: testEditorSwitching,
    testPanelOperations: testPanelOperations,
    runAll: runAllTests,

    // Test groups
    runControlAPITests: function() {
      TestUtils.reset();
      testControlAPIFunctions();
      testControlAPIData();
      return TestUtils.summary();
    },

    runGuiAPITests: async function() {
      TestUtils.reset();
      testGuiAPIFunctions();
      testGuiAPIData();
      await testGuiAvailablePanelsResults();
      return TestUtils.summary();
    },

    runAiToolsTests: function() {
      TestUtils.reset();
      testAiToolsFunctions();
      testAiToolsData();
      return TestUtils.summary();
    },

    runAiManagerTests: function() {
      TestUtils.reset();
      testAiManagerFunctions();
      return TestUtils.summary();
    }
  };

  // Main entry point
  window.runWasmDebugApiTests = runAllTests;

  console.log('[wasm_debug_api_tests] Tests loaded. Run: await window.runWasmDebugApiTests()');

})();
