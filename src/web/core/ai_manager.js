/**
 * @file ai_manager.js
 * @brief Central manager for AI service authentication and requests
 *
 * Handles Google OAuth2 Device Flow for "Bring Your Own Key" (BYOK) scenarios,
 * specifically targeting users who want to use their Gemini CLI / Google One quotas.
 */

(function() {
  'use strict';

  // Wait for namespace
  if (!window.yaze) window.yaze = {};
  if (!window.yaze.core) window.yaze.core = {};

  class AiManager {
    constructor() {
      this.config = window.YAZE_CONFIG ? window.YAZE_CONFIG.ai : {};
      this.initialProviderConfig = {
        provider: this.config.provider,
        model: this.config.model,
        openaiBaseUrl: this.config.openaiBaseUrl
      };
      this.authConfig = this.config.auth || {};
      this.aiConstants = (window.yaze && window.yaze.core &&
                          window.yaze.core.constants &&
                          window.yaze.core.constants.ai)
        ? window.yaze.core.constants.ai
        : {};
      this.providerIds = this.aiConstants.providers || {};
      this.endpointDefaults = this.aiConstants.endpoints || {};
      this.defaultModels = this.aiConstants.defaultModels || {};
      this.storageKeys = (window.yaze && window.yaze.core && window.yaze.core.constants)
        ? window.yaze.core.constants.storageKeys
        : {};
      
      // Check for stored Client ID override
      const storedClientId = localStorage.getItem('yaze_ai_client_id');
      if (storedClientId) {
        this.authConfig.clientId = storedClientId;
      }
      
      // Storage keys
      this.STORAGE_KEY_TOKENS = 'yaze_ai_tokens';
      this.STORAGE_KEY_API_KEY = this.storageKeys.GEMINI_API_KEY || 'z3ed_gemini_api_key';
      this.STORAGE_KEY_OPENAI_KEY = this.storageKeys.OPENAI_API_KEY || 'z3ed_openai_api_key';
      this.STORAGE_KEY_PROVIDER = this.storageKeys.AI_PROVIDER || 'yaze_ai_provider';
      this.STORAGE_KEY_MODEL = this.storageKeys.AI_MODEL || 'yaze_ai_model';
      this.STORAGE_KEY_OPENAI_BASE = this.storageKeys.OPENAI_BASE_URL || 'yaze_openai_base_url';
      this.STORAGE_KEY_AUTONOMY = this.storageKeys.AI_AUTONOMY_MODE || 'yaze_ai_autonomy_mode';
      this.AUTONOMY_MODES = {
        SUGGEST_ONLY: 'suggest_only',
        STAGE_PROPOSAL: 'stage_proposal',
        AUTO_VERIFY: 'auto_verify'
      };
      this.PROVIDERS = {
        AUTO: this.providerIds.AUTO || 'auto',
        GEMINI: this.providerIds.GEMINI || 'gemini',
        OPENAI: this.providerIds.OPENAI || 'openai',
        LMSTUDIO: this.providerIds.LMSTUDIO || 'lmstudio',
        HALEXT: this.providerIds.HALEXT || 'halext'
      };
      this.OPENAI_BASES = {
        OPENAI: this.endpointDefaults.OPENAI || 'https://api.openai.com/v1',
        LMSTUDIO: this.endpointDefaults.LMSTUDIO || 'http://localhost:1234/v1',
        HALEXT: this.endpointDefaults.HALEXT || 'https://halext.org/v1'
      };
      this.DEFAULT_MODELS = {
        GEMINI: this.defaultModels.GEMINI || 'gemini-2.5-flash',
        OPENAI: this.defaultModels.OPENAI || 'gpt-4o-mini',
        LMSTUDIO: this.defaultModels.LMSTUDIO || '',
        HALEXT: this.defaultModels.HALEXT || ''
      };
      
      this.tokens = this.loadTokens();
      this.deviceCodeData = null; // Temp storage for polling
      this.pollInterval = null;
      this.activeRequestController = null;
      this.inFlightRequestCount = 0;

      this.reloadConfigFromStorage();
    }

    /**
     * Load tokens from local storage
     */
    loadTokens() {
      try {
        const stored = localStorage.getItem(this.STORAGE_KEY_TOKENS);
        if (stored) {
          return JSON.parse(stored);
        }
      } catch (e) {
        console.warn('[AiManager] Failed to load tokens:', e);
      }
      return null;
    }

    /**
     * Save tokens to local storage
     */
    saveTokens(tokens) {
      this.tokens = tokens;
      // Add timestamp if missing for expiry calculation
      if (!this.tokens.created_at) {
        this.tokens.created_at = Date.now();
      }
      localStorage.setItem(this.STORAGE_KEY_TOKENS, JSON.stringify(this.tokens));
      console.log('[AiManager] Tokens saved');
    }

    /**
     * Clear all auth data
     */
    logout() {
      this.tokens = null;
      localStorage.removeItem(this.STORAGE_KEY_TOKENS);
      this.stopPolling();
      console.log('[AiManager] Logged out');
    }

    /**
     * Get the best available credential (Token > API Key)
     */
    getCredential(providerOverride) {
      const provider = this.normalizeProvider(providerOverride || this.config.provider);
      if (this.isOpenAiCompatibleProvider(provider)) {
        const openaiKey = this.getStoredValue(this.STORAGE_KEY_OPENAI_KEY);
        if (openaiKey) {
          return { type: 'Bearer', value: openaiKey };
        }
        return null;
      }

      // 1. Check for OAuth Access Token
      if (this.tokens && this.tokens.access_token) {
        // TODO: Check expiry and refresh if needed
        return { type: 'Bearer', value: this.tokens.access_token };
      }

      // 2. Check for API Key (legacy/simple)
      const apiKey = sessionStorage.getItem(this.STORAGE_KEY_API_KEY) || 
                     localStorage.getItem(this.STORAGE_KEY_API_KEY);
      if (apiKey) {
        return { type: 'key', value: apiKey };
      }

      return null;
    }

    getStoredValue(key) {
      if (!key) return '';
      let value = '';
      try {
        value = sessionStorage.getItem(key) || localStorage.getItem(key) || '';
      } catch (e) {
        console.warn('[AiManager] Failed to read storage key:', key, e);
      }
      return value || '';
    }

    normalizeProvider(provider) {
      const normalized = (provider || '').toString().trim().toLowerCase();
      if (!normalized) return this.PROVIDERS.GEMINI;
      if (normalized === 'lm-studio') return this.PROVIDERS.LMSTUDIO;
      if (normalized === 'google' || normalized === 'google-gemini') {
        return this.PROVIDERS.GEMINI;
      }
      if (normalized === 'afs-bridge') {
        return this.PROVIDERS.HALEXT;
      }
      if (normalized === 'openai-compatible' || normalized === 'custom-openai') {
        return this.PROVIDERS.OPENAI;
      }
      if (normalized === this.PROVIDERS.GEMINI ||
          normalized === this.PROVIDERS.OPENAI ||
          normalized === this.PROVIDERS.LMSTUDIO ||
          normalized === this.PROVIDERS.HALEXT) {
        return normalized;
      }
      return this.PROVIDERS.GEMINI;
    }

    isOpenAiCompatibleProvider(providerOverride) {
      const provider = this.normalizeProvider(providerOverride || this.config.provider);
      return provider === this.PROVIDERS.OPENAI ||
             provider === this.PROVIDERS.LMSTUDIO ||
             provider === this.PROVIDERS.HALEXT;
    }

    isLikelyLocalBaseUrl(baseUrl) {
      const lower = (baseUrl || '').toLowerCase();
      return lower.includes('localhost') || lower.includes('127.0.0.1') ||
             lower.includes('0.0.0.0') || lower.includes('::1');
    }

    getProviderDisplayName(providerOverride) {
      const provider = this.normalizeProvider(providerOverride || this.config.provider);
      switch (provider) {
        case this.PROVIDERS.OPENAI:
          return 'OpenAI';
        case this.PROVIDERS.LMSTUDIO:
          return 'LM Studio';
        case this.PROVIDERS.HALEXT:
          return 'halext AFS bridge';
        default:
          return 'Gemini';
      }
    }

    getProviderDefaults(providerOverride) {
      const provider = this.normalizeProvider(providerOverride || this.config.provider);
      if (provider === this.PROVIDERS.OPENAI) {
        return {
          provider,
          openaiBaseUrl: this.OPENAI_BASES.OPENAI,
          model: this.DEFAULT_MODELS.OPENAI,
          requiresApiKey: true,
          apiKeyLabel: 'OpenAI API key',
          modelPlaceholder: this.DEFAULT_MODELS.OPENAI
        };
      }
      if (provider === this.PROVIDERS.LMSTUDIO) {
        return {
          provider,
          openaiBaseUrl: this.OPENAI_BASES.LMSTUDIO,
          model: this.DEFAULT_MODELS.LMSTUDIO,
          requiresApiKey: false,
          apiKeyLabel: 'LM Studio token (optional)',
          modelPlaceholder: 'Refresh models or enter a local model id'
        };
      }
      if (provider === this.PROVIDERS.HALEXT) {
        return {
          provider,
          openaiBaseUrl: this.OPENAI_BASES.HALEXT,
          model: this.DEFAULT_MODELS.HALEXT,
          requiresApiKey: true,
          apiKeyLabel: 'halext bridge token',
          modelPlaceholder: 'Refresh models from halext.org'
        };
      }
      return {
        provider: this.PROVIDERS.GEMINI,
        openaiBaseUrl: this.OPENAI_BASES.OPENAI,
        model: this.DEFAULT_MODELS.GEMINI,
        requiresApiKey: true,
        apiKeyLabel: 'Gemini API key',
        modelPlaceholder: this.DEFAULT_MODELS.GEMINI
      };
    }

    normalizeOpenAiBaseUrl(base, providerOverride) {
      const defaults = this.getProviderDefaults(providerOverride || this.config.provider);
      const fallback = defaults.openaiBaseUrl || this.OPENAI_BASES.OPENAI;
      if (!base) return fallback;
      let normalized = base.trim().replace(/\/+$/, '');
      if (!normalized.endsWith('/v1')) {
        normalized += '/v1';
      }
      return normalized;
    }

    normalizeAutonomyMode(mode) {
      const normalized = (mode || '').toString().trim().toLowerCase().replace(/[\s-]+/g, '_');
      if (normalized === this.AUTONOMY_MODES.SUGGEST_ONLY || normalized === 'suggest') {
        return this.AUTONOMY_MODES.SUGGEST_ONLY;
      }
      if (normalized === this.AUTONOMY_MODES.AUTO_VERIFY || normalized === 'auto') {
        return this.AUTONOMY_MODES.AUTO_VERIFY;
      }
      if (normalized === this.AUTONOMY_MODES.STAGE_PROPOSAL || normalized === 'stage' || normalized === 'proposal') {
        return this.AUTONOMY_MODES.STAGE_PROPOSAL;
      }
      return this.AUTONOMY_MODES.STAGE_PROPOSAL;
    }

    getAutonomyMode() {
      return this.normalizeAutonomyMode(this.config.autonomyMode);
    }

    setAutonomyMode(mode) {
      const normalized = this.normalizeAutonomyMode(mode);
      this.config.autonomyMode = normalized;
      try {
        localStorage.setItem(this.STORAGE_KEY_AUTONOMY, normalized);
      } catch (e) {
        console.warn('[AiManager] Failed to persist autonomy mode:', e);
      }
      return normalized;
    }

    getAutonomyPolicy(modeOverride) {
      const mode = this.normalizeAutonomyMode(modeOverride || this.config.autonomyMode);
      if (mode === this.AUTONOMY_MODES.SUGGEST_ONLY) {
        return {
          mode,
          label: 'Suggest Only',
          icon: '○',
          allowMutatingTools: false,
          requireConfirmation: true,
          autoVerify: false,
          promptDirective: 'Autonomy mode: SUGGEST_ONLY. Only read-only inspection/query tools are allowed; never invoke mutating tools. Describe edits as suggestions for the user.'
        };
      }
      if (mode === this.AUTONOMY_MODES.AUTO_VERIFY) {
        return {
          mode,
          label: 'Auto-Verify',
          icon: '✓',
          allowMutatingTools: true,
          requireConfirmation: false,
          autoVerify: true,
          promptDirective: 'Autonomy mode: AUTO_VERIFY. You may invoke mutating tools and should immediately pair them with verification/validation checks.'
        };
      }
      return {
        mode: this.AUTONOMY_MODES.STAGE_PROPOSAL,
        label: 'Stage Proposal',
        icon: '△',
        allowMutatingTools: true,
        requireConfirmation: true,
        autoVerify: false,
        promptDirective: 'Autonomy mode: STAGE_PROPOSAL. Stage edits as reviewable tool proposals and clearly note any mutating action requiring user confirmation.'
      };
    }

    isMutatingToolName(toolName) {
      const name = (toolName || '').toString().trim().toLowerCase();
      if (!name) return false;
      const tokens = name.split(/[^a-z0-9]+/).filter(Boolean);
      const mutatingKeywords = new Set([
        'write', 'edit', 'set', 'delete', 'remove', 'create', 'apply',
        'patch', 'place', 'save', 'import', 'move', 'rename', 'clear',
        'reset', 'update', 'mutate', 'fill', 'paint', 'commit', 'insert',
        'modify', 'replace', 'restore'
      ]);
      if (tokens.some(token => mutatingKeywords.has(token))) {
        return true;
      }
      const readOnlyKeywords = new Set([
        'inspect', 'list', 'get', 'read', 'search', 'find', 'validate',
        'verify', 'diff', 'status', 'render', 'info', 'query', 'check',
        'describe', 'summary', 'show', 'dump', 'count', 'help', 'doctor'
      ]);
      if (tokens.some(token => readOnlyKeywords.has(token))) {
        return false;
      }
      return false;
    }

    applyAutonomyGuardrails(payload, modeOverride) {
      const policy = this.getAutonomyPolicy(modeOverride);
      const base = this.normalizeStructuredAgentPayload(payload);
      const allowedCalls = [];
      const blockedCalls = [];

      base.tool_calls.forEach(call => {
        const mutating = this.isMutatingToolName(call.name);
        if (mutating && !policy.allowMutatingTools) {
          blockedCalls.push({
            name: call.name,
            args: call.args,
            mutating: true,
            blocked_reason: `Blocked by ${policy.mode} autonomy policy`
          });
          return;
        }
        allowedCalls.push({
          name: call.name,
          args: call.args,
          mutating,
          requires_confirmation: mutating ? policy.requireConfirmation : false
        });
      });

      let text = base.text || '';
      if (blockedCalls.length > 0) {
        const names = blockedCalls.map(call => call.name).join(', ');
        const note = `Blocked mutating tool call(s) in Suggest Only mode: ${names}.`;
        text = text ? `${text}\n${note}` : note;
      }

      return {
        text,
        tool_calls: allowedCalls,
        blocked_tool_calls: blockedCalls,
        autonomy_mode: policy.mode
      };
    }

    buildTrustCalibrationCue(payload, context = {}) {
      const policy = this.getAutonomyPolicy(context.autonomyMode || (payload && payload.autonomy_mode));
      const toolCalls = Array.isArray(payload && payload.tool_calls) ? payload.tool_calls : [];
      const blockedCalls = Array.isArray(payload && payload.blocked_tool_calls) ? payload.blocked_tool_calls : [];
      const mutatingToolCount = toolCalls.filter(call =>
        call && (call.mutating === true || this.isMutatingToolName(call.name))
      ).length;
      const provider = this.normalizeProvider(context.provider || this.config.provider);
      const model = context.model || this.config.model || '';

      if (context.cancelled) {
        return {
          state: 'cancelled',
          label: 'Cancelled',
          icon: '■',
          autonomyMode: policy.mode,
          provider,
          model,
          toolCallCount: 0,
          mutatingToolCount: 0,
          blockedToolCount: 0,
          reason: context.reason || 'Request cancelled before completion.'
        };
      }

      if (context.error) {
        return {
          state: 'unverified',
          label: 'Unverified',
          icon: '○',
          autonomyMode: policy.mode,
          provider,
          model,
          toolCallCount: 0,
          mutatingToolCount: 0,
          blockedToolCount: 0,
          reason: context.reason || 'Request failed before verification.'
        };
      }

      if (blockedCalls.length > 0) {
        return {
          state: 'needs_review',
          label: 'Needs review',
          icon: '△',
          autonomyMode: policy.mode,
          provider,
          model,
          toolCallCount: toolCalls.length,
          mutatingToolCount,
          blockedToolCount: blockedCalls.length,
          reason: `${blockedCalls.length} mutating tool call(s) held in ${policy.label} mode.`
        };
      }

      if (mutatingToolCount > 0 && policy.requireConfirmation) {
        return {
          state: 'needs_review',
          label: 'Needs review',
          icon: '△',
          autonomyMode: policy.mode,
          provider,
          model,
          toolCallCount: toolCalls.length,
          mutatingToolCount,
          blockedToolCount: 0,
          reason: `${mutatingToolCount} mutating tool proposal(s) require confirmation.`
        };
      }

      if (toolCalls.length > 0) {
        return {
          state: 'verified',
          label: 'Verified',
          icon: '✓',
          autonomyMode: policy.mode,
          provider,
          model,
          toolCallCount: toolCalls.length,
          mutatingToolCount,
          blockedToolCount: 0,
          reason: mutatingToolCount > 0
            ? `${toolCalls.length} tool call(s) dispatched under Auto-Verify.`
            : `${toolCalls.length} read-only tool call(s) dispatched.`
        };
      }

      return {
        state: 'unverified',
        label: 'Unverified',
        icon: '○',
        autonomyMode: policy.mode,
        provider,
        model,
        toolCallCount: 0,
        mutatingToolCount: 0,
        blockedToolCount: 0,
        reason: 'Text-only response without tool verification.'
      };
    }

    isRequestInFlight() {
      return this.inFlightRequestCount > 0 || this.activeRequestController !== null;
    }

    createAbortError(reason) {
      const err = new Error(typeof reason === 'string' && reason ? reason : 'The operation was aborted.');
      err.name = 'AbortError';
      return err;
    }

    throwIfAborted(signal) {
      if (signal && signal.aborted) {
        throw this.createAbortError(signal.reason);
      }
    }

    isAbortError(error) {
      if (!error) return false;
      if (error.name === 'AbortError') return true;
      const msg = typeof error.message === 'string' ? error.message.toLowerCase() : '';
      return msg.includes('aborted') || msg.includes('cancelled') || msg.includes('canceled');
    }

    cancelActiveRequest(reason = 'Cancelled by user') {
      if (!this.activeRequestController) {
        return false;
      }
      const controller = this.activeRequestController;
      this.activeRequestController = null;
      try {
        controller.abort(reason);
      } catch (e) {
        try {
          controller.abort();
        } catch (_) {
          // Ignore double-abort errors.
        }
      }
      return true;
    }

    createRequestAbortHandle(externalSignal) {
      if (typeof AbortController === 'undefined') {
        return {
          controller: null,
          signal: externalSignal || undefined,
          cleanup: () => {}
        };
      }

      // Cancel any superseded in-flight request before starting a new one.
      if (this.activeRequestController) {
        this.cancelActiveRequest('Superseded by new request');
      }

      const controller = new AbortController();
      this.activeRequestController = controller;
      this.inFlightRequestCount += 1;

      const onExternalAbort = () => {
        try {
          controller.abort(externalSignal.reason || 'Cancelled externally');
        } catch (_) {
          controller.abort();
        }
      };

      if (externalSignal) {
        if (externalSignal.aborted) {
          onExternalAbort();
        } else if (typeof externalSignal.addEventListener === 'function') {
          externalSignal.addEventListener('abort', onExternalAbort, { once: true });
        }
      }

      let cleaned = false;
      const cleanup = () => {
        if (cleaned) return;
        cleaned = true;
        if (this.activeRequestController === controller) {
          this.activeRequestController = null;
        }
        this.inFlightRequestCount = Math.max(0, this.inFlightRequestCount - 1);
        if (externalSignal && typeof externalSignal.removeEventListener === 'function') {
          externalSignal.removeEventListener('abort', onExternalAbort);
        }
      };

      return {
        controller,
        signal: controller.signal,
        cleanup
      };
    }

    reloadConfigFromStorage() {
      const provider = this.normalizeProvider(
        this.getStoredValue(this.STORAGE_KEY_PROVIDER) || this.initialProviderConfig.provider
      );
      const model = this.getStoredValue(this.STORAGE_KEY_MODEL);
      const openaiBase = this.getStoredValue(this.STORAGE_KEY_OPENAI_BASE);
      const autonomyMode = this.getStoredValue(this.STORAGE_KEY_AUTONOMY);
      const defaults = this.getProviderDefaults(provider);
      const initialProvider = this.normalizeProvider(this.initialProviderConfig.provider);
      const initial = provider === initialProvider ? this.initialProviderConfig : {};

      // Rebuild provider settings so removed overrides cannot retain another
      // provider's endpoint or model from a previous reload.
      this.config.provider = provider;
      this.config.model = model || initial.model || defaults.model || '';
      this.config.openaiBaseUrl = this.normalizeOpenAiBaseUrl(
        openaiBase || initial.openaiBaseUrl || defaults.openaiBaseUrl,
        provider
      );
      this.config.autonomyMode = this.normalizeAutonomyMode(
        autonomyMode || this.config.autonomyMode
      );
    }

    getConfigSnapshot() {
      const provider = this.normalizeProvider(this.config.provider || this.PROVIDERS.GEMINI);
      const defaults = this.getProviderDefaults(provider);
      return {
        provider,
        model: this.config.model || defaults.model || '',
        openaiBaseUrl: this.normalizeOpenAiBaseUrl(this.config.openaiBaseUrl || '', provider),
        autonomyMode: this.getAutonomyMode()
      };
    }

    buildCuratedModels(providerOverride, currentModel) {
      const provider = this.normalizeProvider(providerOverride || this.config.provider);
      if (!this.isOpenAiCompatibleProvider(provider)) {
        return [
          { name: 'gemini-3.5-flash', displayName: 'Gemini 3.5 Flash', local: false },
          { name: 'gemini-2.5-flash', displayName: 'Gemini 2.5 Flash', local: false },
          { name: 'gemini-2.5-pro', displayName: 'Gemini 2.5 Pro', local: false }
        ];
      }

      const models = [];
      if (currentModel) {
        models.push({ name: currentModel, displayName: currentModel, local: provider === this.PROVIDERS.LMSTUDIO });
      }
      if (provider === this.PROVIDERS.OPENAI) {
        models.push(
          { name: 'gpt-4o-mini', displayName: 'GPT-4o Mini', local: false },
          { name: 'gpt-4o', displayName: 'GPT-4o', local: false },
          { name: 'gpt-4.1-mini', displayName: 'GPT-4.1 Mini', local: false }
        );
      }
      return models;
    }

    async listAvailableModels(overrides = {}) {
      const provider = this.normalizeProvider(overrides.provider || this.config.provider);
      const explicitModel = (overrides.model || '').trim();
      if (!this.isOpenAiCompatibleProvider(provider)) {
        return this.buildCuratedModels(provider, explicitModel || this.config.model);
      }

      const baseUrl = this.normalizeOpenAiBaseUrl(
        overrides.openaiBaseUrl || this.config.openaiBaseUrl || '',
        provider
      );
      const openaiKey = overrides.openaiApiKey !== undefined
        ? overrides.openaiApiKey
        : this.getStoredValue(this.STORAGE_KEY_OPENAI_KEY);
      if (provider === this.PROVIDERS.OPENAI && !openaiKey &&
          baseUrl === this.OPENAI_BASES.OPENAI) {
        return this.buildCuratedModels(provider, explicitModel || this.config.model);
      }

      const headers = { 'Content-Type': 'application/json' };
      if (openaiKey) {
        headers.Authorization = `Bearer ${openaiKey}`;
      }

      const fetchOptions = {
        method: 'GET',
        headers
      };
      if (overrides.signal) {
        fetchOptions.signal = overrides.signal;
      }
      const response = await fetch(`${baseUrl}/models`, fetchOptions);
      if (!response.ok) {
        throw new Error(`Model discovery failed (${response.status})`);
      }

      const json = await response.json();
      const items = Array.isArray(json && json.data) ? json.data : [];
      const models = items
        .filter(entry => entry && typeof entry.id === 'string' && entry.id)
        .map(entry => ({
          name: entry.id,
          displayName: entry.id,
          provider,
          local: this.isLikelyLocalBaseUrl(baseUrl),
          owner: typeof entry.owned_by === 'string' ? entry.owned_by : ''
        }));
      if (!models.length) {
        return this.buildCuratedModels(provider, explicitModel || this.config.model);
      }
      return models;
    }

    async resolveModel(overrides = {}) {
      const provider = this.normalizeProvider(overrides.provider || this.config.provider);
      const explicitModel = (overrides.model || this.config.model || '').trim();
      if (explicitModel) {
        return explicitModel;
      }
      const defaults = this.getProviderDefaults(provider);
      if (defaults.model) {
        return defaults.model;
      }
      const models = await this.listAvailableModels(overrides);
      if (models.length > 0) {
        const resolved = models[0].name || '';
        if (resolved) {
          this.config.model = resolved;
        }
        return resolved;
      }
      return '';
    }

    async getWasmBridgeConfig(overrides = {}) {
      const snapshot = this.getConfigSnapshot();
      const provider = this.normalizeProvider(overrides.provider || snapshot.provider);
      const openaiApiKey = overrides.openaiApiKey !== undefined
        ? overrides.openaiApiKey
        : this.getStoredValue(this.STORAGE_KEY_OPENAI_KEY);
      const geminiApiKey = overrides.geminiApiKey !== undefined
        ? overrides.geminiApiKey
        : this.getStoredValue(this.STORAGE_KEY_API_KEY);
      return {
        provider,
        model: await this.resolveModel({
          provider,
          model: overrides.model || snapshot.model,
          openaiBaseUrl: overrides.openaiBaseUrl || snapshot.openaiBaseUrl,
          openaiApiKey
        }),
        apiBase: this.isOpenAiCompatibleProvider(provider)
          ? this.normalizeOpenAiBaseUrl(overrides.openaiBaseUrl || snapshot.openaiBaseUrl || '', provider)
          : '',
        apiKey: this.isOpenAiCompatibleProvider(provider) ? openaiApiKey : geminiApiKey
      };
    }

    /**
     * Start the Device Authorization Flow
     * Returns an object with verification_url and user_code to display to the user.
     */
    async startDeviceAuth() {
      const clientId = this.authConfig.clientId;
      if (!clientId) {
        throw new Error('Client ID not configured. Please set window.YAZE_CONFIG.ai.auth.clientId.');
      }

      const endpoint = this.authConfig.deviceEndpoint || 'https://oauth2.googleapis.com/device/code';
      const scope = this.authConfig.scopes || 'https://www.googleapis.com/auth/generative-language.retriever';

      console.log('[AiManager] Starting Device Auth with Client ID:', clientId);

      const params = new URLSearchParams();
      params.append('client_id', clientId);
      params.append('scope', scope);

      try {
        const response = await fetch(endpoint, {
          method: 'POST',
          headers: { 'Content-Type': 'application/x-www-form-urlencoded' },
          body: params
        });

        if (!response.ok) {
          const errText = await response.text();
          throw new Error(`Device auth request failed: ${response.status} ${errText}`);
        }

        const data = await response.json();
        // Expected response:
        // {
        //   "device_code": "...",
        //   "user_code": "...",
        //   "verification_url": "...",
        //   "expires_in": 1800,
        //   "interval": 5
        // }
        
        this.deviceCodeData = data;
        return {
          user_code: data.user_code,
          verification_url: data.verification_url,
          expires_in: data.expires_in
        };

      } catch (e) {
        console.error('[AiManager] Auth error:', e);
        throw e;
      }
    }

    /**
     * Poll for the token after user has been shown the code.
     * Returns a promise that resolves when auth is complete.
     */
    async pollForToken() {
      if (!this.deviceCodeData) {
        throw new Error('No pending device auth session.');
      }

      const { device_code, interval } = this.deviceCodeData;
      const clientId = this.authConfig.clientId;
      const tokenEndpoint = this.authConfig.tokenEndpoint || 'https://oauth2.googleapis.com/token';
      const pollIntervalMs = (interval || 5) * 1000;

      return new Promise((resolve, reject) => {
        this.stopPolling(); // Clear existing

        this.pollInterval = setInterval(async () => {
          try {
            const params = new URLSearchParams();
            params.append('client_id', clientId);
            params.append('device_code', device_code);
            params.append('grant_type', 'urn:ietf:params:oauth:grant-type:device_code');

            const response = await fetch(tokenEndpoint, {
              method: 'POST',
              headers: { 'Content-Type': 'application/x-www-form-urlencoded' },
              body: params
            });

            const data = await response.json();

            if (response.ok) {
              // Success!
              this.stopPolling();
              this.saveTokens(data);
              resolve(data);
            } else {
              // Handle standard polling errors
              if (data.error === 'authorization_pending') {
                // Keep waiting
              } else if (data.error === 'slow_down') {
                // We should increase interval, but for simplicity we just ignore this poll
              } else if (data.error === 'expired_token') {
                this.stopPolling();
                reject(new Error('Auth session expired. Please try again.'));
              } else {
                this.stopPolling();
                reject(new Error(`Auth error: ${data.error}`));
              }
            }
          } catch (e) {
            this.stopPolling();
            reject(e);
          }
        }, pollIntervalMs);
      });
    }

    stopPolling() {
      if (this.pollInterval) {
        clearInterval(this.pollInterval);
        this.pollInterval = null;
      }
    }

    buildAgentDriverSystemPrompt() {
      const policy = this.getAutonomyPolicy();
      return [
        'You are the YAZE browser AI driver.',
        'Return only valid JSON with no markdown fences or commentary.',
        'Schema:',
        '{"text":"optional reply","tool_calls":[{"tool_name":"tool_name","args":{"arg":"value"}}]}',
        'Use tool_calls when the next step should invoke a YAZE tool.',
        'Use concise text when no tool call is needed.',
        'Arguments must be valid JSON object values.',
        'If both are useful, include both text and tool_calls.',
        policy.promptDirective
      ].join('\n');
    }

    getHistoryMessageText(message) {
      if (!message || typeof message !== 'object') return '';
      if (typeof message.message === 'string' && message.message.trim()) {
        return message.message.trim();
      }
      if (!Array.isArray(message.parts)) {
        return '';
      }
      return message.parts
        .map(part => {
          if (typeof part === 'string') return part;
          if (part && typeof part.text === 'string') return part.text;
          return '';
        })
        .filter(Boolean)
        .join('\n')
        .trim();
    }

    buildOpenAiAgentMessages(history) {
      const messages = [{
        role: 'system',
        content: this.buildAgentDriverSystemPrompt()
      }];
      history.forEach(message => {
        const content = this.getHistoryMessageText(message);
        if (!content) return;
        messages.push({
          role: message && message.role === 'user' ? 'user' : 'assistant',
          content
        });
      });
      return messages;
    }

    buildGeminiAgentContents(history) {
      return history
        .map(message => {
          const text = this.getHistoryMessageText(message);
          if (!text) return null;
          return {
            role: message && message.role === 'user' ? 'user' : 'model',
            parts: [{ text }]
          };
        })
        .filter(Boolean);
    }

    normalizeStructuredToolCall(call) {
      if (!call || typeof call !== 'object') {
        return null;
      }

      const name = call.tool_name || call.name || '';
      if (!name || typeof name !== 'string') {
        return null;
      }

      const normalizedArgs = {};
      const args = call.args && typeof call.args === 'object' && !Array.isArray(call.args)
        ? call.args
        : {};
      Object.entries(args).forEach(([key, value]) => {
        if (value === undefined) {
          return;
        }
        if (typeof value === 'string' || typeof value === 'number' ||
            typeof value === 'boolean') {
          normalizedArgs[key] = value;
          return;
        }
        if (value === null) {
          normalizedArgs[key] = null;
          return;
        }
        try {
          normalizedArgs[key] = JSON.stringify(value);
        } catch (e) {
          normalizedArgs[key] = String(value);
        }
      });

      const normalizedCall = {
        name,
        args: normalizedArgs
      };
      if (typeof call.mutating === 'boolean') {
        normalizedCall.mutating = call.mutating;
      }
      if (typeof call.requires_confirmation === 'boolean') {
        normalizedCall.requires_confirmation = call.requires_confirmation;
      }
      if (typeof call.blocked_reason === 'string' && call.blocked_reason) {
        normalizedCall.blocked_reason = call.blocked_reason;
      }
      return normalizedCall;
    }

    dedupeStructuredToolCalls(toolCalls) {
      const seen = new Set();
      const deduped = [];
      (toolCalls || []).forEach(call => {
        const normalized = this.normalizeStructuredToolCall(call);
        if (!normalized) return;
        const signature = `${normalized.name}:${JSON.stringify(normalized.args)}`;
        if (seen.has(signature)) return;
        seen.add(signature);
        deduped.push(normalized);
      });
      return deduped;
    }

    normalizeStructuredAgentPayload(payload) {
      const normalized = {
        text: '',
        tool_calls: []
      };

      if (!payload || typeof payload !== 'object') {
        return normalized;
      }

      if (typeof payload.text === 'string') {
        normalized.text = payload.text;
      } else if (typeof payload.text_response === 'string') {
        normalized.text = payload.text_response;
      }

      if (Array.isArray(payload.tool_calls)) {
        normalized.tool_calls = this.dedupeStructuredToolCalls(payload.tool_calls);
      }

      if (Array.isArray(payload.blocked_tool_calls)) {
        normalized.blocked_tool_calls = this.dedupeStructuredToolCalls(payload.blocked_tool_calls);
      }

      if (typeof payload.autonomy_mode === 'string' && payload.autonomy_mode) {
        normalized.autonomy_mode = this.normalizeAutonomyMode(payload.autonomy_mode);
      }

      if (payload.trust && typeof payload.trust === 'object' && !Array.isArray(payload.trust)) {
        normalized.trust = payload.trust;
      }

      if (payload.cancelled === true) {
        normalized.cancelled = true;
      }

      return normalized;
    }

    tryParseStructuredAgentText(text) {
      if (typeof text !== 'string') {
        return null;
      }

      const trimmed = text.trim();
      if (!trimmed) {
        return null;
      }

      const candidates = [trimmed];
      const fencedMatch = trimmed.match(/^```(?:json)?\s*([\s\S]*?)\s*```$/i);
      if (fencedMatch && fencedMatch[1]) {
        candidates.push(fencedMatch[1].trim());
      }
      const firstBrace = trimmed.indexOf('{');
      const lastBrace = trimmed.lastIndexOf('}');
      if (firstBrace >= 0 && lastBrace > firstBrace) {
        candidates.push(trimmed.slice(firstBrace, lastBrace + 1));
      }

      for (const candidate of candidates) {
        try {
          const parsed = JSON.parse(candidate);
          if (parsed && typeof parsed === 'object' && !Array.isArray(parsed)) {
            return this.normalizeStructuredAgentPayload(parsed);
          }
        } catch (e) {
          // Keep trying fallback candidates.
        }
      }

      return null;
    }

    mergeStructuredToolCalls(...toolCallSets) {
      const merged = [];
      toolCallSets.forEach(toolCalls => {
        if (Array.isArray(toolCalls)) {
          merged.push(...toolCalls);
        }
      });
      return this.dedupeStructuredToolCalls(merged);
    }

    extractOpenAiContentText(content) {
      if (typeof content === 'string') {
        return content;
      }
      if (!Array.isArray(content)) {
        return '';
      }
      return content
        .map(part => {
          if (!part || typeof part !== 'object') return '';
          if (typeof part.text === 'string') return part.text;
          if (part.type === 'text' && typeof part.text === 'string') return part.text;
          return '';
        })
        .filter(Boolean)
        .join('\n');
    }

    async requestOpenAiStructuredAgentResponse(history, provider, options = {}) {
      const openaiKey = this.getStoredValue(this.STORAGE_KEY_OPENAI_KEY);
      const baseUrl = this.normalizeOpenAiBaseUrl(this.config.openaiBaseUrl || '', provider);
      if (!openaiKey && baseUrl === this.OPENAI_BASES.OPENAI) {
        throw new Error('OpenAI API key missing. Set one or use a local OpenAI-compatible endpoint.');
      }

      const model = await this.resolveModel({
        provider,
        model: this.config.model,
        openaiBaseUrl: baseUrl,
        openaiApiKey: openaiKey,
        signal: options.signal
      });
      if (!model) {
        throw new Error(`No model selected for ${this.getProviderDisplayName(provider)}. Refresh models or enter a model id.`);
      }

      const headers = { 'Content-Type': 'application/json' };
      if (openaiKey) {
        headers.Authorization = `Bearer ${openaiKey}`;
      }

      const body = {
        model,
        messages: this.buildOpenAiAgentMessages(history),
        max_tokens: Math.min(this.config.maxResponseLength || 4096, 4096),
        temperature: 0.2
      };
      if (provider === this.PROVIDERS.OPENAI && baseUrl === this.OPENAI_BASES.OPENAI) {
        body.response_format = { type: 'json_object' };
      }

      this.throwIfAborted(options.signal);
      const fetchOptions = {
        method: 'POST',
        headers,
        body: JSON.stringify(body)
      };
      if (options.signal) {
        fetchOptions.signal = options.signal;
      }
      const response = await fetch(`${baseUrl}/chat/completions`, fetchOptions);
      if (!response.ok) {
        const errText = await response.text();
        throw new Error(`OpenAI API Error (${response.status}): ${errText}`);
      }

      const json = await response.json();
      const choice = json && Array.isArray(json.choices) ? json.choices[0] : null;
      const message = choice && choice.message ? choice.message : {};
      const textPayload = this.extractOpenAiContentText(message.content);
      const parsedPayload = this.tryParseStructuredAgentText(textPayload);
      const nativeToolCalls = Array.isArray(message.tool_calls)
        ? message.tool_calls.map(call => {
            const fn = call && call.function ? call.function : {};
            let parsedArgs = {};
            if (typeof fn.arguments === 'string' && fn.arguments.trim()) {
              try {
                parsedArgs = JSON.parse(fn.arguments);
              } catch (e) {
                parsedArgs = {};
              }
            }
            return {
              name: fn.name || '',
              args: parsedArgs
            };
          })
        : [];

      return {
        text: parsedPayload ? parsedPayload.text : textPayload,
        tool_calls: this.mergeStructuredToolCalls(
          nativeToolCalls,
          parsedPayload ? parsedPayload.tool_calls : []
        )
      };
    }

    async requestGeminiStructuredAgentResponse(history, options = {}) {
      const credential = this.getCredential(this.PROVIDERS.GEMINI);
      if (!credential) {
        throw new Error('No credentials available. Please use /login or /apikey.');
      }

      const model = this.config.model || this.DEFAULT_MODELS.GEMINI || 'gemini-2.5-flash';
      let url = `https://generativelanguage.googleapis.com/v1beta/models/${model}:generateContent`;
      const headers = { 'Content-Type': 'application/json' };
      if (credential.type === 'key') {
        url += `?key=${credential.value}`;
      } else if (credential.type === 'Bearer') {
        headers.Authorization = `Bearer ${credential.value}`;
      }

      const body = {
        systemInstruction: {
          parts: [{ text: this.buildAgentDriverSystemPrompt() }]
        },
        contents: this.buildGeminiAgentContents(history),
        generationConfig: {
          maxOutputTokens: this.config.maxResponseLength || 4096,
          responseMimeType: 'application/json'
        }
      };

      this.throwIfAborted(options.signal);
      const fetchOptions = {
        method: 'POST',
        headers,
        body: JSON.stringify(body)
      };
      if (options.signal) {
        fetchOptions.signal = options.signal;
      }
      const response = await fetch(url, fetchOptions);
      if (!response.ok) {
        const errText = await response.text();
        throw new Error(`Gemini API Error (${response.status}): ${errText}`);
      }

      const json = await response.json();
      const candidate = json && Array.isArray(json.candidates) ? json.candidates[0] : null;
      const parts = candidate && candidate.content && Array.isArray(candidate.content.parts)
        ? candidate.content.parts
        : [];
      const textPayload = parts
        .map(part => (part && typeof part.text === 'string') ? part.text : '')
        .filter(Boolean)
        .join('\n');
      const parsedPayload = this.tryParseStructuredAgentText(textPayload);
      const nativeToolCalls = parts
        .filter(part => part && part.functionCall && typeof part.functionCall.name === 'string')
        .map(part => ({
          name: part.functionCall.name,
          args: part.functionCall.args || {}
        }));

      return {
        text: parsedPayload ? parsedPayload.text : textPayload,
        tool_calls: this.mergeStructuredToolCalls(
          nativeToolCalls,
          parsedPayload ? parsedPayload.tool_calls : []
        )
      };
    }

    async generateStructuredAgentResponse(history, options = {}) {
      const provider = this.normalizeProvider(this.config.provider || this.PROVIDERS.GEMINI);
      if (this.isOpenAiCompatibleProvider(provider)) {
        return this.requestOpenAiStructuredAgentResponse(history, provider, options);
      }
      return this.requestGeminiStructuredAgentResponse(history, options);
    }

    sendExternalAiResponse(response) {
      const payload = this.normalizeStructuredAgentPayload(response);
      if (window.Module && window.Module.onExternalAiResponse) {
        window.Module.onExternalAiResponse(JSON.stringify(payload));
      } else {
        console.warn('[AiManager] Module.onExternalAiResponse not available');
      }
    }

    /**
     * Process a request from the C++ Agent Service
     * @param {string} historyJson - JSON string of chat history
     * @param {object} [options] - Optional execution overrides (signal, autonomyMode)
     */
    async processAgentRequest(historyJson, options = {}) {
      console.log('[AiManager] Processing agent request from C++');
      const abortHandle = this.createRequestAbortHandle(options.signal);
      const autonomyMode = this.normalizeAutonomyMode(options.autonomyMode || this.config.autonomyMode);
      const provider = this.normalizeProvider(this.config.provider || this.PROVIDERS.GEMINI);
      const model = this.config.model || '';

      try {
        const history = JSON.parse(historyJson);
        const rawResponse = await this.generateStructuredAgentResponse(
          Array.isArray(history) ? history : [],
          { signal: abortHandle.signal }
        );
        const guarded = this.applyAutonomyGuardrails(rawResponse, autonomyMode);
        const trust = this.buildTrustCalibrationCue(guarded, {
          autonomyMode,
          provider,
          model
        });
        this.sendExternalAiResponse({
          ...guarded,
          trust
        });
      } catch (e) {
        if (this.isAbortError(e) || (abortHandle.signal && abortHandle.signal.aborted)) {
          const reason = (abortHandle.signal && typeof abortHandle.signal.reason === 'string')
            ? abortHandle.signal.reason
            : 'Request cancelled.';
          const trust = this.buildTrustCalibrationCue(null, {
            autonomyMode,
            provider,
            model,
            cancelled: true,
            reason
          });
          this.sendExternalAiResponse({
            text: 'Request cancelled.',
            tool_calls: [],
            blocked_tool_calls: [],
            autonomy_mode: autonomyMode,
            cancelled: true,
            trust
          });
          return;
        }
        console.error('[AiManager] Agent request failed:', e);
        const trust = this.buildTrustCalibrationCue(null, {
          autonomyMode,
          provider,
          model,
          error: true,
          reason: e && e.message ? e.message : 'Unknown error'
        });
        this.sendExternalAiResponse({
          text: `Error: ${e.message}`,
          tool_calls: [],
          blocked_tool_calls: [],
          autonomy_mode: autonomyMode,
          trust
        });
      } finally {
        abortHandle.cleanup();
      }
    }

    /**
     * Generate content using the Gemini API
     * @param {string} prompt The user's prompt
     * @param {object} [options] Optional request options (signal)
     * @returns {Promise<string>} The generated text
     */
    async generateContent(prompt, options = {}) {
      const provider = this.normalizeProvider(this.config.provider || this.PROVIDERS.GEMINI);
      const maxTokens = this.config.maxResponseLength || 4096;
      const abortHandle = this.createRequestAbortHandle(options.signal);

      try {
        if (this.isOpenAiCompatibleProvider(provider)) {
          const openaiKey = this.getStoredValue(this.STORAGE_KEY_OPENAI_KEY);
          const baseUrl = this.normalizeOpenAiBaseUrl(this.config.openaiBaseUrl || '', provider);
          if (!openaiKey && baseUrl === 'https://api.openai.com/v1') {
            throw new Error('OpenAI API key missing. Set one or use a local OpenAI-compatible endpoint.');
          }
          const resolvedModel = await this.resolveModel({
            provider,
            model: this.config.model,
            openaiBaseUrl: baseUrl,
            openaiApiKey: openaiKey,
            signal: abortHandle.signal
          });
          if (!resolvedModel) {
            throw new Error(`No model selected for ${this.getProviderDisplayName(provider)}. Refresh models or enter a model id.`);
          }
          const headers = { 'Content-Type': 'application/json' };
          if (openaiKey) {
            headers['Authorization'] = `Bearer ${openaiKey}`;
          }
          const body = {
            model: resolvedModel,
            messages: [
              { role: 'system', content: 'You are the YAZE web assistant. Keep replies concise and actionable.' },
              { role: 'user', content: prompt }
            ],
            max_tokens: Math.min(maxTokens, 4096),
            temperature: 0.5
          };
          this.throwIfAborted(abortHandle.signal);
          const fetchOptions = {
            method: 'POST',
            headers,
            body: JSON.stringify(body)
          };
          if (abortHandle.signal) {
            fetchOptions.signal = abortHandle.signal;
          }
          const response = await fetch(`${baseUrl}/chat/completions`, fetchOptions);
          if (!response.ok) {
            const errText = await response.text();
            throw new Error(`OpenAI API Error (${response.status}): ${errText}`);
          }
          const json = await response.json();
          const choice = json?.choices?.[0];
          const text = choice?.message?.content || '';
          return text || '(No content returned)';
        }

        const cred = this.getCredential();
        if (!cred) {
          throw new Error('No credentials available. Please use /login or /apikey.');
        }

        const model = this.config.model || 'gemini-2.5-flash';

        // Construct URL based on auth type
        let url = `https://generativelanguage.googleapis.com/v1beta/models/${model}:generateContent`;
        const headers = { 'Content-Type': 'application/json' };

        if (cred.type === 'key') {
          url += `?key=${cred.value}`;
        } else if (cred.type === 'Bearer') {
          headers['Authorization'] = `Bearer ${cred.value}`;
        }

        const body = {
          contents: [{
            parts: [{ text: prompt }]
          }],
          generationConfig: {
            maxOutputTokens: maxTokens
          }
        };

        this.throwIfAborted(abortHandle.signal);
        const fetchOptions = {
          method: 'POST',
          headers: headers,
          body: JSON.stringify(body)
        };
        if (abortHandle.signal) {
          fetchOptions.signal = abortHandle.signal;
        }
        const response = await fetch(url, fetchOptions);

        if (!response.ok) {
          const errText = await response.text();
          throw new Error(`Gemini API Error (${response.status}): ${errText}`);
        }

        const json = await response.json();

        // Parse standard Gemini response
        if (json.candidates && json.candidates.length > 0) {
          const parts = json.candidates[0].content.parts;
          return parts.map(p => p.text).join('');
        }

        return '(No content returned)';

      } catch (e) {
        if (!this.isAbortError(e)) {
          console.error('[AiManager] Generate error:', e);
        }
        throw e;
      } finally {
        abortHandle.cleanup();
      }
    }
  }

  // Export
  window.yaze.core.AiManager = AiManager;
  
  // Create singleton instance
  window.yaze.ai = new AiManager();
  console.log('[AiManager] Initialized');

})();
