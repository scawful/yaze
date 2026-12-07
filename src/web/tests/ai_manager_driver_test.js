const fs = require('fs');
const path = require('path');
const vm = require('vm');
const assert = require('assert');

function makeStorage() {
  const store = new Map();
  return {
    getItem(key) {
      return store.has(key) ? store.get(key) : null;
    },
    setItem(key, value) {
      store.set(key, String(value));
    },
    removeItem(key) {
      store.delete(key);
    }
  };
}

function loadScript(relativePath) {
  return fs.readFileSync(path.join(__dirname, '..', relativePath), 'utf8');
}

async function main() {
  const localStorage = makeStorage();
  const sessionStorage = makeStorage();
  let capturedResponse = null;

  const context = {
    console,
    setInterval,
    clearInterval,
    URLSearchParams,
    AbortController,
    localStorage,
    sessionStorage,
    document: {
      createElement() {
        return { textContent: '', innerHTML: '' };
      }
    },
    window: {
      YAZE_CONFIG: {
        ai: {
          provider: 'openai',
          model: 'site-model',
          openaiBaseUrl: 'https://site.example/api/v1',
          auth: {}
        }
      }
    }
  };

  context.window.window = context.window;
  context.window.document = context.document;
  context.window.localStorage = localStorage;
  context.window.sessionStorage = sessionStorage;
  context.window.console = console;
  context.window.Module = {
    onExternalAiResponse(json) {
      capturedResponse = JSON.parse(json);
    }
  };

  context.fetch = async () => ({
    ok: true,
    json: async () => ({}),
    text: async () => 'ok'
  });
  context.window.fetch = context.fetch;

  vm.createContext(context);
  vm.runInContext(loadScript('core/namespace.js'), context);
  vm.runInContext(loadScript('core/ai_manager.js'), context);

  const ai = context.window.yaze.ai;
  if (!ai) {
    throw new Error('AiManager was not initialized');
  }

  assert.strictEqual(ai.getConfigSnapshot().provider, 'openai');
  assert.strictEqual(ai.getConfigSnapshot().openaiBaseUrl, 'https://site.example/api/v1');
  assert.strictEqual(ai.getConfigSnapshot().model, 'site-model');
  localStorage.setItem('yaze_ai_provider', 'lmstudio');
  localStorage.setItem('yaze_openai_base_url', 'http://localhost:8123');
  ai.reloadConfigFromStorage();
  assert.strictEqual(ai.getConfigSnapshot().openaiBaseUrl, 'http://localhost:8123/v1');

  localStorage.removeItem('yaze_openai_base_url');
  ai.reloadConfigFromStorage();
  assert.strictEqual(ai.getConfigSnapshot().openaiBaseUrl, 'http://localhost:1234/v1');

  localStorage.setItem('yaze_ai_provider', 'halext');
  ai.reloadConfigFromStorage();
  assert.strictEqual(ai.getConfigSnapshot().openaiBaseUrl, 'https://halext.org/v1');

  localStorage.setItem('yaze_openai_base_url', 'https://bridge.example/custom/');
  localStorage.setItem('yaze_ai_model', 'custom-model');
  ai.reloadConfigFromStorage();
  assert.strictEqual(ai.getConfigSnapshot().openaiBaseUrl, 'https://bridge.example/custom/v1');
  assert.strictEqual(ai.getConfigSnapshot().model, 'custom-model');

  localStorage.removeItem('yaze_ai_provider');
  localStorage.removeItem('yaze_openai_base_url');
  localStorage.removeItem('yaze_ai_model');
  ai.reloadConfigFromStorage();
  assert.strictEqual(ai.getConfigSnapshot().provider, 'openai');
  assert.strictEqual(ai.getConfigSnapshot().openaiBaseUrl, 'https://site.example/api/v1');
  assert.strictEqual(ai.getConfigSnapshot().model, 'site-model');

  ai.config.provider = 'openai';
  ai.config.model = 'gpt-4o-mini';
  ai.config.openaiBaseUrl = 'https://api.openai.com/v1';
  sessionStorage.setItem('z3ed_openai_api_key', 'test-key');
  context.fetch = async () => ({
    ok: true,
    json: async () => ({
      choices: [{
        message: {
          content: JSON.stringify({
            text: 'Need to inspect the room first.',
            tool_calls: [{
              tool_name: 'room-inspect',
              args: { room_id: 5, verbose: true }
            }]
          })
        }
      }]
    }),
    text: async () => 'ok'
  });
  context.window.fetch = context.fetch;

  await ai.processAgentRequest(JSON.stringify([
    { role: 'user', parts: [{ text: 'inspect room 5' }] }
  ]));

  if (!capturedResponse ||
      !Array.isArray(capturedResponse.tool_calls) ||
      capturedResponse.tool_calls.length !== 1) {
    throw new Error('Structured OpenAI tool call was not forwarded');
  }
  if (capturedResponse.tool_calls[0].name !== 'room-inspect') {
    throw new Error('OpenAI tool name mismatch');
  }
  if (capturedResponse.tool_calls[0].args.room_id !== 5 ||
      capturedResponse.tool_calls[0].args.verbose !== true) {
    throw new Error('OpenAI tool args mismatch');
  }

  capturedResponse = null;
  ai.config.provider = 'gemini';
  ai.config.model = 'gemini-2.5-flash';
  sessionStorage.setItem('z3ed_gemini_api_key', 'gem-key');
  context.fetch = async () => ({
    ok: true,
    json: async () => ({
      candidates: [{
        content: {
          parts: [
            { functionCall: { name: 'resource-list', args: { type: 'dungeon' } } },
            { text: JSON.stringify({ text: 'Listed dungeon resources.' }) }
          ]
        }
      }]
    }),
    text: async () => 'ok'
  });
  context.window.fetch = context.fetch;

  await ai.processAgentRequest(JSON.stringify([
    { role: 'user', parts: [{ text: 'list dungeon resources' }] }
  ]));

  if (!capturedResponse ||
      !Array.isArray(capturedResponse.tool_calls) ||
      capturedResponse.tool_calls.length !== 1 ||
      capturedResponse.tool_calls[0].name !== 'resource-list') {
    throw new Error('Gemini function call was not forwarded');
  }
  if (capturedResponse.text !== 'Listed dungeon resources.') {
    throw new Error('Gemini text payload mismatch');
  }
  assert.strictEqual(capturedResponse.trust.state, 'verified');
  assert.strictEqual(capturedResponse.trust.toolCallCount, 1);

  // Adjustable autonomy persistence + prompt directive
  assert.strictEqual(ai.getAutonomyMode(), 'stage_proposal');
  ai.setAutonomyMode('suggest_only');
  assert.strictEqual(localStorage.getItem('yaze_ai_autonomy_mode'), 'suggest_only');
  ai.reloadConfigFromStorage();
  assert.strictEqual(ai.getConfigSnapshot().autonomyMode, 'suggest_only');
  assert.ok(ai.buildAgentDriverSystemPrompt().includes('SUGGEST_ONLY'));

  // suggest_only blocks mutating tools while forwarding read-only inspection tools
  capturedResponse = null;
  ai.config.provider = 'openai';
  ai.config.model = 'gpt-4o-mini';
  ai.config.openaiBaseUrl = 'https://api.openai.com/v1';
  context.fetch = async () => ({
    ok: true,
    json: async () => ({
      choices: [{
        message: {
          content: JSON.stringify({
            text: 'Inspecting room and proposing tile edit.',
            tool_calls: [
              { tool_name: 'room-inspect', args: { room_id: 5 } },
              { tool_name: 'room-edit', args: { room_id: 5, tile: 12 } }
            ]
          })
        }
      }]
    }),
    text: async () => 'ok'
  });
  context.window.fetch = context.fetch;

  await ai.processAgentRequest(JSON.stringify([
    { role: 'user', parts: [{ text: 'inspect and edit room 5' }] }
  ]));

  assert.strictEqual(capturedResponse.autonomy_mode, 'suggest_only');
  assert.strictEqual(capturedResponse.tool_calls.length, 1);
  assert.strictEqual(capturedResponse.tool_calls[0].name, 'room-inspect');
  assert.strictEqual(capturedResponse.blocked_tool_calls.length, 1);
  assert.strictEqual(capturedResponse.blocked_tool_calls[0].name, 'room-edit');
  assert.strictEqual(capturedResponse.trust.state, 'needs_review');
  assert.strictEqual(capturedResponse.trust.blockedToolCount, 1);

  // stage_proposal forwards mutating tool calls marked requires_confirmation
  capturedResponse = null;
  ai.setAutonomyMode('stage_proposal');
  await ai.processAgentRequest(JSON.stringify([
    { role: 'user', parts: [{ text: 'stage edit for room 5' }] }
  ]));

  assert.strictEqual(capturedResponse.autonomy_mode, 'stage_proposal');
  assert.strictEqual(capturedResponse.tool_calls.length, 2);
  assert.strictEqual(capturedResponse.blocked_tool_calls.length, 0);
  const stagedEdit = capturedResponse.tool_calls.find(c => c.name === 'room-edit');
  assert.ok(stagedEdit);
  assert.strictEqual(stagedEdit.mutating, true);
  assert.strictEqual(stagedEdit.requires_confirmation, true);
  assert.strictEqual(capturedResponse.trust.state, 'needs_review');

  // auto_verify dispatches mutating tools without confirmation gate and marks verified
  capturedResponse = null;
  ai.setAutonomyMode('auto_verify');
  await ai.processAgentRequest(JSON.stringify([
    { role: 'user', parts: [{ text: 'auto-verify room 5 edit' }] }
  ]));

  assert.strictEqual(capturedResponse.autonomy_mode, 'auto_verify');
  assert.strictEqual(capturedResponse.tool_calls.length, 2);
  const autoEdit = capturedResponse.tool_calls.find(c => c.name === 'room-edit');
  assert.strictEqual(autoEdit.requires_confirmation, false);
  assert.strictEqual(capturedResponse.trust.state, 'verified');

  // AbortController cancellation for in-flight requests
  capturedResponse = null;
  let fetchSignalSeen = null;
  let notifyFetchStarted = null;
  const fetchStarted = new Promise(resolve => { notifyFetchStarted = resolve; });
  context.fetch = (_url, opts) => new Promise((_resolve, reject) => {
    fetchSignalSeen = opts && opts.signal;
    if (notifyFetchStarted) notifyFetchStarted();
    const rejectAbort = () => {
      const err = new Error('The operation was aborted.');
      err.name = 'AbortError';
      reject(err);
    };
    if (fetchSignalSeen) {
      if (fetchSignalSeen.aborted) {
        rejectAbort();
        return;
      }
      fetchSignalSeen.addEventListener('abort', rejectAbort, { once: true });
    }
  });
  context.window.fetch = context.fetch;

  const inflightPromise = ai.processAgentRequest(JSON.stringify([
    { role: 'user', parts: [{ text: 'slow request to cancel' }] }
  ]));
  await fetchStarted;
  assert.strictEqual(ai.isRequestInFlight(), true);
  assert.strictEqual(ai.cancelActiveRequest('User pressed Stop'), true);
  await inflightPromise;

  assert.ok(fetchSignalSeen && fetchSignalSeen.aborted);
  assert.strictEqual(ai.isRequestInFlight(), false);
  assert.strictEqual(capturedResponse.cancelled, true);
  assert.strictEqual(capturedResponse.trust.state, 'cancelled');
  assert.strictEqual(capturedResponse.tool_calls.length, 0);

  console.log('ai_manager_driver_test passed');
}

main().catch(error => {
  console.error(error);
  process.exit(1);
});
