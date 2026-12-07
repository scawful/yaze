/**
 * @fileoverview Browser-side error handling and notification system for yaze WASM
 * Provides focus-trapped modal dialogs, accessible non-color-only severity badges,
 * duplicate-toast coalescing with count badges, copy-diagnostics actions,
 * progress indicators, and safe confirmation dialogs.
 */

(function(root) {
  'use strict';

  const MAX_VISIBLE_TOASTS = 5;
  const MAX_DIAGNOSTICS_LOG = 25;
  const DEFAULT_TOAST_DURATION_MS = 3500;
  const ERROR_TOAST_DURATION_MS = 6500;

  const SEVERITY_TABLE = {
    error: {
      type: 'error',
      icon: '\u2715',
      label: 'ERROR',
      role: 'alert',
      ariaLive: 'assertive',
      defaultDuration: ERROR_TOAST_DURATION_MS
    },
    warning: {
      type: 'warning',
      icon: '\u26A0',
      label: 'WARNING',
      role: 'alert',
      ariaLive: 'assertive',
      defaultDuration: 5000
    },
    success: {
      type: 'success',
      icon: '\u2713',
      label: 'SUCCESS',
      role: 'status',
      ariaLive: 'polite',
      defaultDuration: DEFAULT_TOAST_DURATION_MS
    },
    info: {
      type: 'info',
      icon: '\u2139',
      label: 'INFO',
      role: 'status',
      ariaLive: 'polite',
      defaultDuration: DEFAULT_TOAST_DURATION_MS
    }
  };

  // Active toasts keyed by `${type}:${message}` for duplicate coalescing.
  const activeToasts = new Map();
  // Bounded ring buffer of recent notifications for diagnostics export.
  const diagnosticsLog = [];
  let modalSeq = 0;

  /**
   * Pure helper: normalize severity metadata (always icon + label + ARIA role).
   * @param {string} type
   * @returns {{type: string, icon: string, label: string, role: string, ariaLive: string, defaultDuration: number}}
   */
  function getSeverityMeta(type) {
    const key = String(type || 'info').toLowerCase();
    return SEVERITY_TABLE[key] || SEVERITY_TABLE.info;
  }

  /**
   * Pure helper: compute coalescing key for duplicate toast suppression.
   * @param {string} type
   * @param {string} message
   * @returns {string}
   */
  function buildToastCoalesceKey(type, message) {
    const meta = getSeverityMeta(type);
    return meta.type + ':' + String(message || '').trim();
  }

  /**
   * Pure helper: append or coalesce a diagnostics log entry inside a bounded ring.
   * @param {Array} log
   * @param {{severity: string, title?: string, message: string, timestamp?: string}} event
   * @param {number} maxEntries
   * @returns {Object} The created or coalesced entry
   */
  function recordDiagnosticsEntry(log, event, maxEntries) {
    const limit = typeof maxEntries === 'number' && maxEntries > 0 ? maxEntries : MAX_DIAGNOSTICS_LOG;
    const meta = getSeverityMeta(event && event.severity);
    const title = event && event.title ? String(event.title) : '';
    const message = event && event.message ? String(event.message) : '';
    const timestamp = (event && event.timestamp) || new Date().toISOString();

    const last = log.length > 0 ? log[log.length - 1] : null;
    if (last && last.severity === meta.type && last.title === title && last.message === message) {
      last.count += 1;
      last.lastSeen = timestamp;
      return last;
    }

    const entry = {
      severity: meta.type,
      label: meta.label,
      title: title,
      message: message,
      count: 1,
      timestamp: timestamp,
      lastSeen: timestamp
    };
    log.push(entry);
    while (log.length > limit) {
      log.shift();
    }
    return entry;
  }

  /**
   * Pure helper: format a plain-text diagnostics report for clipboard copying.
   * @param {Object} primary
   * @param {Array} recentLog
   * @param {Object} [envInfo]
   * @returns {string}
   */
  function formatDiagnosticsReport(primary, recentLog, envInfo) {
    const meta = getSeverityMeta(primary && primary.severity);
    const env = envInfo || {};
    const lines = [
      '=== YAZE Web Diagnostics ===',
      'Timestamp: ' + ((primary && (primary.lastSeen || primary.timestamp)) || new Date().toISOString()),
      'Severity: ' + meta.label + (primary && primary.count > 1 ? ' (x' + primary.count + ')' : ''),
    ];
    if (primary && primary.title) {
      lines.push('Title: ' + primary.title);
    }
    lines.push('Message: ' + ((primary && primary.message) || '(none)'));
    if (env.url) {
      lines.push('Location: ' + env.url);
    }
    if (env.userAgent) {
      lines.push('User-Agent: ' + env.userAgent);
    }
    if (env.viewport) {
      lines.push('Viewport: ' + env.viewport);
    }
    if (typeof env.wasmReady === 'boolean') {
      lines.push('WASM Ready: ' + (env.wasmReady ? 'yes' : 'no'));
    }

    const history = Array.isArray(recentLog) ? recentLog : [];
    if (history.length > 0) {
      lines.push('', 'Recent Events (' + history.length + '):');
      history.slice(-10).forEach(function(item) {
        const countSuffix = item.count > 1 ? ' [x' + item.count + ']' : '';
        const titlePrefix = item.title ? item.title + ': ' : '';
        lines.push(
          '  [' + item.lastSeen + '] ' + item.label + ' ' +
          titlePrefix + item.message + countSuffix
        );
      });
    }
    return lines.join('\n');
  }

  function collectEnvironmentInfo() {
    const info = {};
    if (typeof window !== 'undefined') {
      if (window.location) {
        info.url = window.location.pathname + window.location.search;
      }
      info.viewport = window.innerWidth + 'x' + window.innerHeight;
      if (window.yaze && window.yaze.core && window.yaze.core.state) {
        info.wasmReady = Boolean(window.yaze.core.state.wasmReady);
      }
    }
    if (typeof navigator !== 'undefined' && navigator.userAgent) {
      info.userAgent = navigator.userAgent;
    }
    return info;
  }

  function copyTextToClipboard(text) {
    if (typeof navigator !== 'undefined' && navigator.clipboard &&
        typeof navigator.clipboard.writeText === 'function') {
      return navigator.clipboard.writeText(text).then(
        function() { return true; },
        function() { return fallbackCopyText(text); }
      );
    }
    return Promise.resolve(fallbackCopyText(text));
  }

  function fallbackCopyText(text) {
    if (typeof document === 'undefined' || !document.body) {
      return false;
    }
    const area = document.createElement('textarea');
    area.value = text;
    area.setAttribute('readonly', '');
    area.style.position = 'fixed';
    area.style.left = '-9999px';
    document.body.appendChild(area);
    area.select();
    let ok = false;
    try {
      ok = document.execCommand('copy');
    } catch (e) {
      ok = false;
    }
    area.remove();
    return ok;
  }

  function getFocusableElements(container) {
    if (!container) return [];
    const nodes = container.querySelectorAll(
      'button:not([disabled]), [href], input:not([disabled]), select:not([disabled]), textarea:not([disabled]), [tabindex]:not([tabindex="-1"])'
    );
    return Array.prototype.filter.call(nodes, function(node) {
      return node.offsetParent !== null;
    });
  }

  function trapFocus(container, event) {
    if (event.key !== 'Tab') return;
    const focusables = getFocusableElements(container);
    if (focusables.length === 0) return;
    const first = focusables[0];
    const last = focusables[focusables.length - 1];
    if (event.shiftKey) {
      if (document.activeElement === first || !container.contains(document.activeElement)) {
        event.preventDefault();
        last.focus();
      }
    } else if (document.activeElement === last || !container.contains(document.activeElement)) {
      event.preventDefault();
      first.focus();
    }
  }

  function restoreFocus(previousEl) {
    if (previousEl && previousEl !== document.body && document.contains(previousEl) &&
        typeof previousEl.focus === 'function') {
      try {
        previousEl.focus();
        return;
      } catch (e) {
        // Fall through to canvas focus.
      }
    }
    const canvas = document.getElementById('canvas');
    if (canvas && typeof canvas.focus === 'function') {
      try {
        canvas.focus();
      } catch (e) {
        // Ignore focus errors.
      }
    }
  }

  // Utility function to escape HTML
  function escapeHtml(text) {
    const div = document.createElement('div');
    div.textContent = String(text === undefined || text === null ? '' : text);
    return div.innerHTML;
  }

  // Utility function to create DOM element with classes
  function createElement(tag, classes, content) {
    const element = document.createElement(tag);
    if (classes) {
      if (Array.isArray(classes)) {
        element.classList.add(...classes);
      } else {
        element.className = classes;
      }
    }
    if (content !== undefined && content !== null) {
      if (typeof content === 'string') {
        element.innerHTML = content;
      } else if (content instanceof Node) {
        element.appendChild(content);
      } else {
        element.textContent = String(content);
      }
    }
    return element;
  }

  function attachCopyButtonBehavior(button, getReportText) {
    let resetTimer = null;
    button.addEventListener('click', function() {
      const report = getReportText();
      copyTextToClipboard(report).then(function(copied) {
        if (resetTimer) {
          clearTimeout(resetTimer);
        }
        const originalText = button.dataset.originalLabel || 'Copy diagnostics';
        button.textContent = copied ? '\u2713 Copied' : 'Copy failed';
        button.setAttribute('aria-label', copied ? 'Diagnostics copied to clipboard' : 'Failed to copy diagnostics');
        resetTimer = setTimeout(function() {
          button.textContent = originalText;
          button.setAttribute('aria-label', originalText);
          resetTimer = null;
        }, 2000);
      });
    });
  }

  function dismissToastEntry(key, entry) {
    if (!entry || entry.dismissed) return;
    entry.dismissed = true;
    if (entry.hideTimer) {
      clearTimeout(entry.hideTimer);
      entry.hideTimer = null;
    }
    activeToasts.delete(key);
    entry.el.classList.add('yaze-toast-hiding');
    const prefersReducedMotion = typeof window !== 'undefined' &&
      window.matchMedia &&
      window.matchMedia('(prefers-reduced-motion: reduce)').matches;
    if (prefersReducedMotion) {
      entry.el.remove();
    } else {
      setTimeout(function() {
        entry.el.remove();
      }, 260);
    }
  }

  function evictExcessToasts() {
    if (activeToasts.size < MAX_VISIBLE_TOASTS) {
      return;
    }
    // Prefer evicting the oldest non-error toast before evicting an error.
    let candidateKey = null;
    let candidateEntry = null;
    for (const pair of activeToasts.entries()) {
      const key = pair[0];
      const entry = pair[1];
      if (!candidateEntry) {
        candidateKey = key;
        candidateEntry = entry;
      }
      if (entry.type !== 'error') {
        candidateKey = key;
        candidateEntry = entry;
        break;
      }
    }
    if (candidateKey && candidateEntry) {
      dismissToastEntry(candidateKey, candidateEntry);
    }
  }

  /**
   * Show a modal dialog with severity badge, copy-diagnostics button (for warnings/errors),
   * focus trapping, and focus restoration on close.
   * @param {string} title - Dialog title
   * @param {string} message - Dialog message
   * @param {string} type - Dialog type (error, warning, info, success)
   */
  function showYazeModal(title, message, type) {
    const meta = getSeverityMeta(type);
    const previousFocus = document.activeElement;
    const logEntry = recordDiagnosticsEntry(diagnosticsLog, {
      severity: meta.type,
      title: title,
      message: message
    });

    // Remove any existing modal
    const existingModal = document.querySelector('.yaze-modal-overlay:not(.yaze-confirm-overlay)');
    if (existingModal) {
      existingModal.remove();
    }

    modalSeq += 1;
    const titleId = 'yaze-modal-title-' + modalSeq;
    const descId = 'yaze-modal-body-' + modalSeq;

    const overlay = createElement('div', 'yaze-modal-overlay');
    const content = createElement('div', `yaze-modal-content yaze-modal-${meta.type}`);
    content.setAttribute('role', meta.type === 'error' || meta.type === 'warning' ? 'alertdialog' : 'dialog');
    content.setAttribute('aria-modal', 'true');
    content.setAttribute('aria-labelledby', titleId);
    content.setAttribute('aria-describedby', descId);

    const header = createElement('div', 'yaze-modal-header');
    header.innerHTML = `
      <span class="yaze-severity-badge yaze-severity-${meta.type}" aria-label="Severity: ${meta.label}">
        <span class="yaze-severity-icon" aria-hidden="true">${meta.icon}</span>
        <span class="yaze-severity-label">${meta.label}</span>
      </span>
      <h2 class="yaze-modal-title" id="${titleId}">${escapeHtml(title)}</h2>
    `;

    const body = createElement('div', 'yaze-modal-body');
    body.id = descId;
    body.innerHTML = `<p>${escapeHtml(message)}</p>`;

    const footer = createElement('div', 'yaze-modal-footer');

    if (meta.type === 'error' || meta.type === 'warning') {
      const copyButton = createElement(
        'button',
        'yaze-modal-button yaze-modal-button-secondary yaze-diagnostics-copy-btn',
        'Copy diagnostics'
      );
      copyButton.type = 'button';
      copyButton.dataset.originalLabel = 'Copy diagnostics';
      copyButton.setAttribute('aria-label', 'Copy diagnostics');
      attachCopyButtonBehavior(copyButton, function() {
        return formatDiagnosticsReport(logEntry, diagnosticsLog, collectEnvironmentInfo());
      });
      footer.appendChild(copyButton);
    }

    const okButton = createElement('button', 'yaze-modal-button yaze-modal-button-primary', 'OK');
    okButton.type = 'button';

    function closeModal() {
      overlay.remove();
      restoreFocus(previousFocus);
    }

    okButton.onclick = closeModal;
    footer.appendChild(okButton);

    content.appendChild(header);
    content.appendChild(body);
    content.appendChild(footer);
    overlay.appendChild(content);
    document.body.appendChild(overlay);

    okButton.focus();

    overlay.addEventListener('keydown', function(e) {
      if (e.key === 'Escape') {
        e.preventDefault();
        e.stopPropagation();
        closeModal();
        return;
      }
      trapFocus(content, e);
    });

    overlay.addEventListener('click', function(e) {
      if (e.target === overlay) {
        closeModal();
      }
    });
  }

  /**
   * Show a toast notification with non-color-only severity badge, duplicate-error
   * coalescing + count badge, ARIA live region, and copy-diagnostics on errors/warnings.
   * @param {string} message - Toast message
   * @param {string} type - Toast type (info, success, warning, error)
   * @param {number} [duration] - Duration in milliseconds
   */
  function showYazeToast(message, type, duration) {
    const meta = getSeverityMeta(type);
    const effectiveDuration = (typeof duration === 'number' && duration > 0)
      ? duration
      : meta.defaultDuration;
    const text = String(message === undefined || message === null ? '' : message);
    const key = buildToastCoalesceKey(meta.type, text);

    const logEntry = recordDiagnosticsEntry(diagnosticsLog, {
      severity: meta.type,
      message: text
    });

    // Coalesce duplicate active toasts instead of spawning toast storms.
    const existing = activeToasts.get(key);
    if (existing && !existing.dismissed && document.contains(existing.el)) {
      existing.count += 1;
      existing.logEntry = logEntry;
      if (existing.countBadge) {
        existing.countBadge.textContent = '\u00D7' + existing.count;
        existing.countBadge.setAttribute('aria-label', 'Occurred ' + existing.count + ' times');
        existing.countBadge.style.display = 'inline-flex';
      }
      existing.el.classList.remove('yaze-toast-bumped');
      // Reflow so pulse replays cleanly on repeated occurrences.
      void existing.el.offsetWidth;
      existing.el.classList.add('yaze-toast-bumped');

      if (existing.hideTimer) {
        clearTimeout(existing.hideTimer);
      }
      existing.hideTimer = setTimeout(function() {
        dismissToastEntry(key, existing);
      }, effectiveDuration);
      return;
    }

    // Create toast container if it doesn't exist
    let container = document.getElementById('yaze-toast-container');
    if (!container) {
      container = createElement('div', null, null);
      container.id = 'yaze-toast-container';
      container.className = 'yaze-toast-container';
      container.setAttribute('aria-relevant', 'additions text');
      document.body.appendChild(container);
    }

    evictExcessToasts();

    const toast = createElement('div', ['yaze-toast', `yaze-toast-${meta.type}`]);
    toast.setAttribute('role', meta.role);
    toast.setAttribute('aria-live', meta.ariaLive);
    toast.setAttribute('aria-atomic', 'true');
    toast.dataset.severity = meta.type;

    const badge = createElement('span', ['yaze-severity-badge', `yaze-severity-${meta.type}`]);
    badge.innerHTML =
      `<span class="yaze-severity-icon" aria-hidden="true">${meta.icon}</span>` +
      `<span class="yaze-severity-label">${meta.label}</span>`;

    const msgSpan = createElement('span', 'yaze-toast-message');
    msgSpan.textContent = text;

    const countBadge = createElement('span', 'yaze-toast-count');
    countBadge.style.display = 'none';

    const actionsWrap = createElement('div', 'yaze-toast-actions');

    const entry = {
      el: toast,
      type: meta.type,
      count: 1,
      countBadge: countBadge,
      logEntry: logEntry,
      hideTimer: null,
      dismissed: false
    };

    if (meta.type === 'error' || meta.type === 'warning') {
      const copyBtn = createElement('button', 'yaze-toast-copy', 'Copy diagnostics');
      copyBtn.type = 'button';
      copyBtn.dataset.originalLabel = 'Copy diagnostics';
      copyBtn.setAttribute('aria-label', 'Copy diagnostics');
      attachCopyButtonBehavior(copyBtn, function() {
        return formatDiagnosticsReport(entry.logEntry, diagnosticsLog, collectEnvironmentInfo());
      });
      actionsWrap.appendChild(copyBtn);
    }

    const closeButton = createElement('button', 'yaze-toast-close', '\u00D7');
    closeButton.type = 'button';
    closeButton.setAttribute('aria-label', 'Dismiss notification');
    closeButton.onclick = function() {
      dismissToastEntry(key, entry);
    };
    actionsWrap.appendChild(closeButton);

    toast.appendChild(badge);
    toast.appendChild(msgSpan);
    toast.appendChild(countBadge);
    toast.appendChild(actionsWrap);

    container.appendChild(toast);
    activeToasts.set(key, entry);

    entry.hideTimer = setTimeout(function() {
      dismissToastEntry(key, entry);
    }, effectiveDuration);
  }

  /**
   * Show a progress indicator
   * @param {string} task - Task description
   * @param {number} progress - Progress value (0.0 to 1.0)
   */
  function showYazeProgress(task, progress) {
    let container = document.getElementById('yaze-progress-container');
    const clamped = Math.max(0, Math.min(1, Number(progress) || 0));

    if (!container) {
      container = createElement('div', null, null);
      container.id = 'yaze-progress-container';
      container.className = 'yaze-progress-container';
      container.setAttribute('role', 'status');
      container.setAttribute('aria-live', 'polite');

      const content = createElement('div', 'yaze-progress-content');

      const label = createElement('div', 'yaze-progress-label');
      label.id = 'yaze-progress-label';

      const barContainer = createElement('div', 'yaze-progress-bar-container');
      barContainer.setAttribute('role', 'progressbar');
      barContainer.setAttribute('aria-valuemin', '0');
      barContainer.setAttribute('aria-valuemax', '100');
      const bar = createElement('div', 'yaze-progress-bar');
      bar.id = 'yaze-progress-bar';
      barContainer.appendChild(bar);

      const percentage = createElement('div', 'yaze-progress-percentage');
      percentage.id = 'yaze-progress-percentage';

      const cancelButton = createElement('button', 'yaze-progress-cancel', 'Cancel');
      cancelButton.type = 'button';
      cancelButton.onclick = function() {
        if (window.Module && window.Module._cancelCurrentOperation) {
          window.Module._cancelCurrentOperation();
        }
        hideYazeProgress();
      };

      content.appendChild(label);
      content.appendChild(barContainer);
      content.appendChild(percentage);
      content.appendChild(cancelButton);
      container.appendChild(content);
      document.body.appendChild(container);
    }

    const label = document.getElementById('yaze-progress-label');
    const bar = document.getElementById('yaze-progress-bar');
    const barWrap = bar ? bar.parentElement : null;
    const percentage = document.getElementById('yaze-progress-percentage');
    const pct = Math.round(clamped * 100);

    if (label) label.textContent = task;
    if (bar) bar.style.width = pct + '%';
    if (barWrap) barWrap.setAttribute('aria-valuenow', String(pct));
    if (percentage) percentage.textContent = pct + '%';

    container.style.display = 'flex';
  }

  /**
   * Hide the progress indicator
   */
  function hideYazeProgress() {
    const container = document.getElementById('yaze-progress-container');
    if (container) {
      container.style.display = 'none';
    }
  }

  /**
   * Show a focus-trapped confirmation dialog with safe focus restoration.
   * @param {string} message - Confirmation message
   * @param {function} callback - Callback function(result: boolean)
   */
  function showYazeConfirm(message, callback) {
    const previousFocus = document.activeElement;
    const existingModal = document.querySelector('.yaze-confirm-overlay');
    if (existingModal) {
      existingModal.remove();
    }

    modalSeq += 1;
    const titleId = 'yaze-confirm-title-' + modalSeq;
    const descId = 'yaze-confirm-body-' + modalSeq;

    const overlay = createElement('div', 'yaze-modal-overlay yaze-confirm-overlay');
    const content = createElement('div', 'yaze-modal-content yaze-modal-confirm');
    content.setAttribute('role', 'alertdialog');
    content.setAttribute('aria-modal', 'true');
    content.setAttribute('aria-labelledby', titleId);
    content.setAttribute('aria-describedby', descId);

    const header = createElement('div', 'yaze-modal-header');
    header.innerHTML = `
      <span class="yaze-severity-badge yaze-severity-warning" aria-label="Confirmation required">
        <span class="yaze-severity-icon" aria-hidden="true">\u26A0</span>
        <span class="yaze-severity-label">CONFIRM</span>
      </span>
      <h2 class="yaze-modal-title" id="${titleId}">Confirm Action</h2>
    `;

    const body = createElement('div', 'yaze-modal-body');
    body.id = descId;
    body.innerHTML = `<p>${escapeHtml(message)}</p>`;

    const footer = createElement('div', 'yaze-modal-footer');
    let settled = false;

    function finish(result) {
      if (settled) return;
      settled = true;
      overlay.remove();
      restoreFocus(previousFocus);
      if (typeof callback === 'function') {
        callback(result);
      }
    }

    const cancelButton = createElement('button', 'yaze-modal-button yaze-modal-button-secondary', 'Cancel');
    cancelButton.type = 'button';
    cancelButton.onclick = function() {
      finish(false);
    };

    const confirmButton = createElement('button', 'yaze-modal-button yaze-modal-button-primary', 'Confirm');
    confirmButton.type = 'button';
    confirmButton.onclick = function() {
      finish(true);
    };

    footer.appendChild(cancelButton);
    footer.appendChild(confirmButton);

    content.appendChild(header);
    content.appendChild(body);
    content.appendChild(footer);
    overlay.appendChild(content);
    document.body.appendChild(overlay);

    // Focus Cancel by default on confirmation dialogs to reduce accidental commitment.
    cancelButton.focus();

    overlay.addEventListener('keydown', function(e) {
      if (e.key === 'Escape') {
        e.preventDefault();
        e.stopPropagation();
        finish(false);
        return;
      }
      trapFocus(content, e);
    });

    overlay.addEventListener('click', function(e) {
      if (e.target === overlay) {
        finish(false);
      }
    });
  }

  const errorHandlerApi = {
    getSeverityMeta: getSeverityMeta,
    buildToastCoalesceKey: buildToastCoalesceKey,
    recordDiagnosticsEntry: recordDiagnosticsEntry,
    formatDiagnosticsReport: formatDiagnosticsReport,
    getDiagnosticsLog: function() {
      return diagnosticsLog.slice();
    },
    clearDiagnosticsLog: function() {
      diagnosticsLog.length = 0;
    },
    MAX_VISIBLE_TOASTS: MAX_VISIBLE_TOASTS,
    MAX_DIAGNOSTICS_LOG: MAX_DIAGNOSTICS_LOG
  };

  if (root) {
    root.showYazeModal = showYazeModal;
    root.showYazeToast = showYazeToast;
    root.showYazeProgress = showYazeProgress;
    root.hideYazeProgress = hideYazeProgress;
    root.showYazeConfirm = showYazeConfirm;
    root.yazeErrorHandler = errorHandlerApi;
  }

  if (typeof module !== 'undefined' && module.exports) {
    module.exports = errorHandlerApi;
  }

  if (typeof document !== 'undefined') {
    if (document.readyState === 'loading') {
      document.addEventListener('DOMContentLoaded', function() {
        console.log('Yaze error handler initialized');
      });
    } else {
      console.log('Yaze error handler initialized');
    }
  }

})(typeof window !== 'undefined' ? window : null);
