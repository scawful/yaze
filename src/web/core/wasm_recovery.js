/**
 * WASM Module Recovery System
 *
 * Automatically detects WASM crashes (abort, OOM, WebGL context loss, or
 * unresponsiveness) and surfaces actionable recovery options:
 * - Retry module reinitialization (preserving ROM data in IndexedDB)
 * - Reload without cache (clears Cache Storage + cache-busting reload)
 * - Export diagnostics bundle (JSON download + clipboard copy)
 */

(function(globalScope) {
  'use strict';

  let moduleHealthy = true;
  let recoveryAttempts = 0;
  const MAX_RECOVERY_ATTEMPTS = 3;
  let lastRomPath = null;
  let lastCrashReport = null;
  let boundCanvas = null;

  /**
   * Classify a crash or runtime failure into an actionable category.
   * @param {string} errorMessage
   * @returns {{ category: string, title: string, badge: string, guidance: string }}
   */
  function classifyCrashReason(errorMessage) {
    const msg = String(errorMessage || '').toLowerCase();

    if (msg.includes('out of memory') || msg.includes('cannot enlarge memory') ||
        msg.includes('webassembly.memory') || msg.includes('oom') ||
        msg.includes('allocation failed') || msg.includes('rangeerror')) {
      return {
        category: 'oom',
        title: 'Out of Memory',
        badge: 'MEMORY LIMIT',
        guidance: 'The browser ran out of WebAssembly memory. Close other heavy tabs or reload without cache to reclaim memory.'
      };
    }

    if (msg.includes('webgl') || msg.includes('context lost') ||
        msg.includes('context_lost') || msg.includes('gpu')) {
      return {
        category: 'context_loss',
        title: 'Graphics Context Lost',
        badge: 'WEBGL CONTEXT',
        guidance: 'The browser reset the WebGL graphics context (e.g. after sleep or GPU pressure). Retry recovery or reload the page.'
      };
    }

    if (msg.includes('abort') || msg.includes('unreachable') ||
        msg.includes('memory access') || msg.includes('runtimeerror')) {
      return {
        category: 'abort',
        title: 'WASM Runtime Aborted',
        badge: 'RUNTIME ABORT',
        guidance: 'The WebAssembly module aborted unexpectedly. Your ROM data in browser storage is preserved—retry recovery or reload without cache.'
      };
    }

    if (msg.includes('unresponsive') || msg.includes('timeout')) {
      return {
        category: 'unresponsive',
        title: 'Editor Unresponsive',
        badge: 'HEALTH CHECK',
        guidance: 'The WASM runtime stopped responding to health probes. Retry recovery or reload the page.'
      };
    }

    return {
      category: 'unknown',
      title: 'Editor Crashed',
      badge: 'WASM ERROR',
      guidance: 'The WASM module encountered an error. Your ROM data is safely stored—try recovering, reloading without cache, or exporting diagnostics.'
    };
  }

  /**
   * Check if the WASM module is responsive
   */
  function isModuleHealthy() {
    if (typeof Module === 'undefined') return false;
    if (!Module.calledRun) return false;

    try {
      if (Module._malloc && Module._free) {
        const ptr = Module._malloc(4);
        if (ptr) {
          Module._free(ptr);
          return true;
        }
      }
      return false;
    } catch (_) {
      return false;
    }
  }

  /**
   * Save recovery state before crash
   */
  function saveRecoveryState() {
    const state = {
      timestamp: Date.now(),
      editor: null,
      romPath: lastRomPath,
      visiblePanels: []
    };

    try {
      if (globalScope.yaze && globalScope.yaze.control) {
        const editor = globalScope.yaze.control.getCurrentEditor();
        if (editor && !editor.error) state.editor = editor.name;

        const cards = globalScope.yaze.control.getVisiblePanels();
        if (Array.isArray(cards)) state.visiblePanels = cards;
      }
    } catch (_) {
      // Module might be dead, ignore
    }

    try {
      if (typeof localStorage !== 'undefined') {
        localStorage.setItem('yaze_recovery_state', JSON.stringify(state));
      }
    } catch (e) {
      console.warn('[Recovery] Could not save state:', e);
    }

    return state;
  }

  /**
   * Load recovery state after reload
   */
  function loadRecoveryState() {
    try {
      if (typeof localStorage === 'undefined') return null;
      const json = localStorage.getItem('yaze_recovery_state');
      if (json) {
        const state = JSON.parse(json);
        if (Date.now() - state.timestamp < 5 * 60 * 1000) {
          return state;
        }
      }
    } catch (e) {
      console.warn('[Recovery] Could not load state:', e);
    }
    return null;
  }

  /**
   * Clear recovery state
   */
  function clearRecoveryState() {
    try {
      if (typeof localStorage !== 'undefined') {
        localStorage.removeItem('yaze_recovery_state');
      }
    } catch (_) {}
  }

  /**
   * Build a structured diagnostics payload safe to serialize and export.
   */
  function buildDiagnosticsReport(errorMessage, savedState) {
    const classification = classifyCrashReason(errorMessage);
    const state = savedState || loadRecoveryState() || {};
    let wasmHeapBytes = null;
    try {
      if (typeof Module !== 'undefined' && Module.HEAPU8) {
        wasmHeapBytes = Module.HEAPU8.byteLength;
      }
    } catch (_) {}

    let jsMemory = null;
    try {
      if (typeof performance !== 'undefined' && performance.memory) {
        jsMemory = {
          usedJSHeapSize: performance.memory.usedJSHeapSize,
          totalJSHeapSize: performance.memory.totalJSHeapSize,
          jsHeapSizeLimit: performance.memory.jsHeapSizeLimit
        };
      }
    } catch (_) {}

    return {
      app: 'yaze-wasm',
      timestampIso: new Date().toISOString(),
      category: classification.category,
      title: classification.title,
      message: String(errorMessage || 'Unknown WASM error'),
      recoveryAttempts: recoveryAttempts,
      maxRecoveryAttempts: MAX_RECOVERY_ATTEMPTS,
      moduleHealthy: moduleHealthy,
      romPath: state.romPath || lastRomPath || null,
      activeEditor: state.editor || null,
      visiblePanels: Array.isArray(state.visiblePanels) ? state.visiblePanels : [],
      wasmHeapBytes: wasmHeapBytes,
      jsMemory: jsMemory,
      online: typeof navigator !== 'undefined' ? Boolean(navigator.onLine) : null,
      userAgent: typeof navigator !== 'undefined' ? navigator.userAgent : 'node',
      url: typeof location !== 'undefined' ? location.href : null
    };
  }

  /**
   * Export diagnostics as a downloadable JSON file and attempt clipboard copy.
   */
  async function exportDiagnostics(customMessage) {
    const report = lastCrashReport || buildDiagnosticsReport(customMessage);
    const jsonText = JSON.stringify(report, null, 2);
    let copied = false;
    let downloaded = false;

    try {
      if (typeof navigator !== 'undefined' && navigator.clipboard &&
          typeof navigator.clipboard.writeText === 'function') {
        await navigator.clipboard.writeText(jsonText);
        copied = true;
      }
    } catch (_) {
      // Clipboard may require focus/permissions; continue to download
    }

    try {
      if (typeof document !== 'undefined' && typeof Blob !== 'undefined' &&
          typeof URL !== 'undefined' && typeof URL.createObjectURL === 'function') {
        const blob = new Blob([jsonText], { type: 'application/json' });
        const url = URL.createObjectURL(blob);
        const link = document.createElement('a');
        const stamp = report.timestampIso.replace(/[:.]/g, '-');
        link.href = url;
        link.download = `yaze-wasm-diagnostics-${stamp}.json`;
        document.body.appendChild(link);
        link.click();
        link.remove();
        setTimeout(() => URL.revokeObjectURL(url), 1000);
        downloaded = true;
      }
    } catch (e) {
      console.warn('[Recovery] Failed to download diagnostics:', e);
    }

    const feedback = downloaded && copied
      ? 'Diagnostics downloaded and copied to clipboard.'
      : (downloaded
          ? 'Diagnostics JSON downloaded.'
          : (copied ? 'Diagnostics copied to clipboard.' : 'Diagnostics logged to console.'));
    if (!downloaded && !copied) {
      console.info('[Recovery Diagnostics]', jsonText);
    }
    updateRecoveryStatus(feedback);
    return { report, downloaded, copied };
  }

  /**
   * Clear browser Cache Storage + unregister stale service workers (if any)
   * and perform a cache-busting reload.
   */
  async function reloadWithoutCache() {
    updateRecoveryStatus('Clearing cached assets and reloading...');
    try {
      if (typeof caches !== 'undefined' && typeof caches.keys === 'function') {
        const keys = await caches.keys();
        await Promise.all(keys.map((key) => caches.delete(key)));
      }
    } catch (e) {
      console.warn('[Recovery] Cache clear failed:', e);
    }

    try {
      if (typeof navigator !== 'undefined' && navigator.serviceWorker &&
          typeof navigator.serviceWorker.getRegistrations === 'function') {
        const regs = await navigator.serviceWorker.getRegistrations();
        await Promise.all(regs.map((reg) => reg.unregister()));
      }
    } catch (e) {
      console.warn('[Recovery] Service worker unregister failed:', e);
    }

    if (typeof globalScope.location !== 'undefined') {
      try {
        const nextUrl = new URL(globalScope.location.href);
        nextUrl.searchParams.set('_yaze_nocache', String(Date.now()));
        globalScope.location.replace(nextUrl.toString());
        return;
      } catch (_) {
        globalScope.location.reload();
      }
    }
  }

  function escapeHtml(text) {
    if (typeof document === 'undefined') {
      return String(text)
        .replace(/&/g, '&amp;')
        .replace(/</g, '&lt;')
        .replace(/>/g, '&gt;');
    }
    const div = document.createElement('div');
    div.textContent = String(text);
    return div.innerHTML;
  }

  function injectRecoveryStyles() {
    if (typeof document === 'undefined') return;
    if (document.getElementById('yaze-recovery-styles')) return;

    const style = document.createElement('style');
    style.id = 'yaze-recovery-styles';
    style.textContent = `
      #yaze-recovery-overlay {
        position: fixed;
        inset: 0;
        background: rgba(0, 0, 0, 0.85);
        display: flex;
        align-items: center;
        justify-content: center;
        padding: 16px;
        z-index: 100000;
        font-family: -apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, sans-serif;
      }
      .yaze-recovery-content {
        background: #1e1e1e;
        border: 1px solid #ff6b6b;
        border-radius: 10px;
        padding: 28px;
        width: min(560px, 100%);
        text-align: center;
        color: #f3f4f6;
        box-shadow: 0 12px 40px rgba(0, 0, 0, 0.5);
      }
      .yaze-recovery-badge {
        display: inline-flex;
        align-items: center;
        gap: 6px;
        padding: 4px 12px;
        border-radius: 999px;
        background: rgba(255, 107, 107, 0.16);
        border: 1px solid rgba(255, 107, 107, 0.55);
        color: #ffb3b3;
        font-size: 12px;
        font-weight: 700;
        letter-spacing: 0.04em;
        margin-bottom: 12px;
      }
      .yaze-recovery-content h2 {
        margin: 0 0 12px 0;
        color: #ff8a8a;
        font-size: 22px;
      }
      .yaze-recovery-error {
        background: #2a2a2a;
        padding: 12px;
        border-radius: 6px;
        font-family: ui-monospace, SFMono-Regular, Menlo, Monaco, Consolas, monospace;
        font-size: 12px;
        color: #ffb3b3;
        word-break: break-word;
        margin: 12px 0;
        text-align: left;
      }
      .yaze-recovery-guidance {
        color: #d1d5db;
        font-size: 14px;
        line-height: 1.5;
        margin: 0 0 16px 0;
      }
      .yaze-recovery-buttons {
        display: flex;
        gap: 10px;
        justify-content: center;
        margin-top: 20px;
        flex-wrap: wrap;
      }
      .yaze-recovery-btn {
        min-height: 44px;
        min-width: 132px;
        padding: 10px 18px;
        border: 1px solid transparent;
        border-radius: 6px;
        cursor: pointer;
        font-size: 14px;
        font-weight: 600;
        transition: background-color 0.2s ease, border-color 0.2s ease;
      }
      .yaze-recovery-btn:focus-visible {
        outline: 2px solid #ffffff;
        outline-offset: 2px;
      }
      .yaze-recovery-btn:disabled {
        opacity: 0.55;
        cursor: not-allowed;
      }
      .yaze-recovery-btn.primary {
        background: #2e7d32;
        color: #ffffff;
      }
      .yaze-recovery-btn.primary:hover:not(:disabled) {
        background: #388e3c;
      }
      .yaze-recovery-btn.action {
        background: #1565c0;
        color: #ffffff;
      }
      .yaze-recovery-btn.action:hover:not(:disabled) {
        background: #1976d2;
      }
      .yaze-recovery-btn.secondary {
        background: #374151;
        color: #e5e7eb;
        border-color: #4b5563;
      }
      .yaze-recovery-btn.secondary:hover:not(:disabled) {
        background: #4b5563;
      }
      .yaze-recovery-meta {
        margin-top: 16px;
        font-size: 12px;
        color: #9ca3af;
        font-variant-numeric: tabular-nums;
      }
      .yaze-recovery-progress {
        margin-top: 12px;
        min-height: 18px;
        font-size: 13px;
        color: #86efac;
        font-variant-numeric: tabular-nums;
      }
      @media (prefers-reduced-motion: reduce) {
        .yaze-recovery-btn {
          transition: none;
        }
      }
    `;
    document.head.appendChild(style);
  }

  /**
   * Create the recovery overlay UI
   */
  function createRecoveryOverlay(errorMessage) {
    if (typeof document === 'undefined') return null;

    const existing = document.getElementById('yaze-recovery-overlay');
    if (existing) existing.remove();

    injectRecoveryStyles();

    const classification = classifyCrashReason(errorMessage);
    const retriesExhausted = recoveryAttempts >= MAX_RECOVERY_ATTEMPTS;

    const overlay = document.createElement('div');
    overlay.id = 'yaze-recovery-overlay';
    overlay.setAttribute('role', 'alertdialog');
    overlay.setAttribute('aria-modal', 'true');
    overlay.setAttribute('aria-labelledby', 'yaze-recovery-title');
    overlay.innerHTML = `
      <div class="yaze-recovery-content">
        <div class="yaze-recovery-badge" aria-label="Failure category">
          <span aria-hidden="true">⚠</span>
          <span>${escapeHtml(classification.badge)}</span>
        </div>
        <h2 id="yaze-recovery-title">${escapeHtml(classification.title)}</h2>
        <p class="yaze-recovery-error">${escapeHtml(errorMessage || 'The WASM module encountered an error')}</p>
        <p class="yaze-recovery-guidance">${escapeHtml(classification.guidance)}</p>
        <div class="yaze-recovery-buttons">
          <button type="button" class="yaze-recovery-btn primary" id="yaze-recovery-retry" ${retriesExhausted ? 'disabled' : ''}>
            Retry Recovery
          </button>
          <button type="button" class="yaze-recovery-btn action" id="yaze-recovery-hard-reload">
            Reload Without Cache
          </button>
          <button type="button" class="yaze-recovery-btn secondary" id="yaze-recovery-export">
            Export Diagnostics
          </button>
          <button type="button" class="yaze-recovery-btn secondary" id="yaze-recovery-reload">
            Reload Page
          </button>
          <button type="button" class="yaze-recovery-btn secondary" id="yaze-recovery-dismiss">
            Continue Anyway
          </button>
        </div>
        <p class="yaze-recovery-progress" aria-live="polite" aria-atomic="true">${retriesExhausted ? 'Maximum automatic recovery retries reached. Use Reload Without Cache.' : ''}</p>
        <p class="yaze-recovery-meta">Recovery attempts: ${recoveryAttempts}/${MAX_RECOVERY_ATTEMPTS}</p>
      </div>
    `;

    document.body.appendChild(overlay);

    const retryBtn = document.getElementById('yaze-recovery-retry');
    const hardReloadBtn = document.getElementById('yaze-recovery-hard-reload');
    const exportBtn = document.getElementById('yaze-recovery-export');
    const reloadBtn = document.getElementById('yaze-recovery-reload');
    const dismissBtn = document.getElementById('yaze-recovery-dismiss');

    if (retryBtn) retryBtn.onclick = attemptRecovery;
    if (hardReloadBtn) hardReloadBtn.onclick = reloadWithoutCache;
    if (exportBtn) exportBtn.onclick = () => exportDiagnostics(errorMessage);
    if (reloadBtn) reloadBtn.onclick = () => globalScope.location.reload();
    if (dismissBtn) dismissBtn.onclick = dismissRecovery;

    const focusTarget = retriesExhausted ? hardReloadBtn : retryBtn;
    if (focusTarget && typeof focusTarget.focus === 'function') {
      focusTarget.focus();
    }

    return overlay;
  }

  /**
   * Attempt to recover the WASM module
   */
  async function attemptRecovery() {
    if (recoveryAttempts >= MAX_RECOVERY_ATTEMPTS) {
      updateRecoveryStatus(
        'Maximum recovery attempts reached. Use Reload Without Cache or Export Diagnostics.'
      );
      return false;
    }

    recoveryAttempts++;
    const overlay = typeof document !== 'undefined'
      ? document.getElementById('yaze-recovery-overlay')
      : null;

    if (overlay) {
      const retryBtn = document.getElementById('yaze-recovery-retry');
      if (retryBtn) {
        retryBtn.disabled = true;
        retryBtn.textContent = 'Recovering...';
      }
      const meta = overlay.querySelector('.yaze-recovery-meta');
      if (meta) {
        meta.textContent = `Recovery attempts: ${recoveryAttempts}/${MAX_RECOVERY_ATTEMPTS}`;
      }
      updateRecoveryStatus('Reinitializing WASM module...');
    }

    try {
      const savedState = loadRecoveryState();
      console.log('[Recovery] Attempting module reinitialization...');

      if (typeof createYazeModule === 'function') {
        const newModule = await createYazeModule({
          canvas: typeof document !== 'undefined'
            ? document.getElementById('canvas')
            : null,
          print: console.log,
          printErr: console.error
        });

        globalScope.Module = newModule;
        moduleHealthy = true;

        console.log('[Recovery] Module reinitialized successfully');

        if (savedState && savedState.romPath) {
          updateRecoveryStatus('Restoring ROM data...');
          if (globalScope.FilesystemManager && FilesystemManager.ready) {
            console.log('[Recovery] ROM should be available at:', savedState.romPath);
          }
        }

        if (overlay) overlay.remove();
        clearRecoveryState();

        if (globalScope.showYazeToast) {
          globalScope.showYazeToast('Editor recovered successfully!', 'success', 3000);
        }

        return true;
      } else {
        throw new Error('createYazeModule not available - reload required');
      }
    } catch (e) {
      console.error('[Recovery] Recovery failed:', e);
      lastCrashReport = buildDiagnosticsReport(e.message || String(e));

      if (overlay) {
        const retryBtn = document.getElementById('yaze-recovery-retry');
        if (retryBtn) {
          retryBtn.disabled = recoveryAttempts >= MAX_RECOVERY_ATTEMPTS;
          retryBtn.textContent = 'Retry Recovery';
        }
        updateRecoveryStatus(`Recovery failed: ${e.message || String(e)}`);
      }

      return false;
    }
  }

  function updateRecoveryStatus(message) {
    if (typeof document === 'undefined') return;
    const progress = document.querySelector('#yaze-recovery-overlay .yaze-recovery-progress');
    if (progress) progress.textContent = message;
  }

  /**
   * Dismiss the recovery overlay and continue (may not work)
   */
  function dismissRecovery() {
    if (typeof document !== 'undefined') {
      const overlay = document.getElementById('yaze-recovery-overlay');
      if (overlay) overlay.remove();
    }

    if (globalScope.showYazeToast) {
      globalScope.showYazeToast('Editor may be unstable. Save your work frequently.', 'warning', 5000);
    }
  }

  /**
   * Handle WASM crash
   */
  function handleCrash(errorMessage) {
    moduleHealthy = false;
    const savedState = saveRecoveryState();
    lastCrashReport = buildDiagnosticsReport(errorMessage, savedState);
    createRecoveryOverlay(errorMessage);
  }

  /**
   * Track ROM loads for recovery
   */
  function trackRomLoad(path) {
    lastRomPath = path;
  }

  /**
   * Attach WebGL context loss & restore listeners to canvas
   */
  function attachCanvasContextListeners(canvasEl) {
    if (typeof document === 'undefined') return false;
    const canvas = canvasEl || document.getElementById('canvas');
    if (!canvas || canvas === boundCanvas) return false;

    canvas.addEventListener('webglcontextlost', (event) => {
      event.preventDefault();
      if (moduleHealthy) {
        handleCrash('WebGL context lost on #canvas');
      }
    });

    canvas.addEventListener('webglcontextrestored', () => {
      moduleHealthy = isModuleHealthy();
      const overlay = document.getElementById('yaze-recovery-overlay');
      if (overlay && moduleHealthy) {
        overlay.remove();
        if (globalScope.showYazeToast) {
          globalScope.showYazeToast('WebGL graphics context restored.', 'success', 3000);
        }
      }
    });

    boundCanvas = canvas;
    return true;
  }

  // Hook into global error handlers in browser environments
  if (typeof globalScope !== 'undefined' && typeof document !== 'undefined') {
    const originalOnError = globalScope.onerror;
    globalScope.onerror = function(message, source, lineno, colno, error) {
      const text = String(message || (error && error.message) || '');
      const isFatalWasm =
        (source && source.includes('.wasm')) ||
        text.includes('RuntimeError') ||
        text.includes('unreachable') ||
        text.includes('memory access') ||
        text.includes('Cannot enlarge memory') ||
        text.includes('Out of memory') ||
        text.includes('Aborted');

      if (isFatalWasm && moduleHealthy) {
        handleCrash(text);
      }

      if (originalOnError) {
        return originalOnError.call(globalScope, message, source, lineno, colno, error);
      }
      return false;
    };

    const originalOnUnhandled = globalScope.onunhandledrejection;
    globalScope.onunhandledrejection = function(event) {
      const error = event && event.reason;
      if (error && moduleHealthy) {
        const message = error.message || String(error);
        const lower = message.toLowerCase();
        if (lower.includes('wasm') || lower.includes('runtimeerror') ||
            lower.includes('out of memory') || lower.includes('webassembly') ||
            lower.includes('aborted')) {
          handleCrash(message);
        }
      }

      if (originalOnUnhandled) {
        return originalOnUnhandled.call(globalScope, event);
      }
    };

    // Hook Emscripten Module.onAbort if present
    if (typeof Module !== 'undefined' && Module) {
      const prevOnAbort = Module.onAbort;
      Module.onAbort = function(what) {
        if (moduleHealthy) {
          handleCrash('WASM Aborted: ' + String(what || 'unknown'));
        }
        if (typeof prevOnAbort === 'function') {
          prevOnAbort.call(Module, what);
        }
      };
    }
  }

  // Periodic health check (optional, disabled by default)
  let healthCheckInterval = null;

  function startHealthCheck(intervalMs) {
    intervalMs = intervalMs || 5000;
    if (healthCheckInterval) clearInterval(healthCheckInterval);

    healthCheckInterval = setInterval(() => {
      if (!isModuleHealthy() && moduleHealthy) {
        moduleHealthy = false;
        handleCrash('WASM module became unresponsive');
      }
    }, intervalMs);
  }

  function stopHealthCheck() {
    if (healthCheckInterval) {
      clearInterval(healthCheckInterval);
      healthCheckInterval = null;
    }
  }

  if (typeof globalScope.addEventListener === 'function') {
    globalScope.addEventListener('load', () => {
      attachCanvasContextListeners();
      const savedState = loadRecoveryState();
      if (savedState) {
        console.log('[Recovery] Found recovery state from previous session:', savedState);
      }
    });
  }

  // Expose recovery API
  const recoveryApi = {
    isHealthy: () => moduleHealthy,
    checkHealth: isModuleHealthy,
    handleCrash: handleCrash,
    attemptRecovery: attemptRecovery,
    reloadWithoutCache: reloadWithoutCache,
    exportDiagnostics: exportDiagnostics,
    buildDiagnosticsReport: buildDiagnosticsReport,
    classifyCrashReason: classifyCrashReason,
    attachCanvasContextListeners: attachCanvasContextListeners,
    trackRomLoad: trackRomLoad,
    startHealthCheck: startHealthCheck,
    stopHealthCheck: stopHealthCheck,
    getRecoveryState: loadRecoveryState,
    clearRecoveryState: clearRecoveryState,
    MAX_RECOVERY_ATTEMPTS: MAX_RECOVERY_ATTEMPTS
  };

  if (typeof globalScope !== 'undefined') {
    globalScope.yazeRecovery = recoveryApi;
  }
  if (typeof module !== 'undefined' && module.exports) {
    module.exports = recoveryApi;
  }

  console.log('[Recovery] WASM recovery system initialized');

})(typeof window !== 'undefined' ? window : globalThis);
