/**
 * @fileoverview Loading indicator system for yaze WASM build
 *
 * Provides a browser-side staged loading UI with tabular-nums progress readouts,
 * aria-live="polite" accessibility announcements, reduced-motion-safe animations,
 * and cancellation support for long-running operations.
 */

(function(globalScope) {
  'use strict';

  // Store active loading indicators
  const activeIndicators = new Map();

  // Stale indicator timeout in milliseconds (5 minutes)
  const STALE_INDICATOR_TIMEOUT_MS = 5 * 60 * 1000;

  // Interval ID for stale indicator cleanup
  let staleCleanupInterval = null;

  function prefersReducedMotion() {
    try {
      if (typeof globalScope.matchMedia === 'function') {
        return globalScope.matchMedia('(prefers-reduced-motion: reduce)').matches;
      }
    } catch (_) {}
    return false;
  }

  /**
   * Compute overall [0, 1] progress from stage index, stage count, and intra-stage progress.
   */
  function computeStagedProgress(stageIndex, stageCount, stageProgress) {
    const count = Math.max(1, Math.floor(stageCount || 1));
    const idx = Math.max(0, Math.min(count - 1, Math.floor(stageIndex || 0)));
    const local = Math.max(0, Math.min(1, Number.isFinite(stageProgress) ? stageProgress : 0));
    return Math.max(0, Math.min(1, (idx + local) / count));
  }

  /**
   * Format time in seconds to human-readable string
   * @param {number} seconds - Time in seconds
   * @returns {string} Formatted time string
   */
  function formatTime(seconds) {
    const safeSeconds = Math.max(0, Math.round(seconds || 0));
    if (safeSeconds < 60) {
      return `${safeSeconds}s`;
    } else if (safeSeconds < 3600) {
      const minutes = Math.floor(safeSeconds / 60);
      const secs = safeSeconds % 60;
      return secs > 0 ? `${minutes}m ${secs}s` : `${minutes}m`;
    } else {
      const hours = Math.floor(safeSeconds / 3600);
      const minutes = Math.floor((safeSeconds % 3600) / 60);
      return minutes > 0 ? `${hours}h ${minutes}m` : `${hours}h`;
    }
  }

  function renderStageList(indicator) {
    if (!indicator.stagesList || !Array.isArray(indicator.stages) ||
        indicator.stages.length === 0) {
      return;
    }

    indicator.stagesList.innerHTML = '';
    indicator.stages.forEach((label, index) => {
      const item = document.createElement('li');
      item.className = 'yaze-loading-stage-item';

      let glyph = '○';
      let stateLabel = 'pending';
      if (index < indicator.currentStageIndex) {
        item.classList.add('completed');
        glyph = '✓';
        stateLabel = 'completed';
      } else if (index === indicator.currentStageIndex) {
        item.classList.add('active');
        item.setAttribute('aria-current', 'step');
        glyph = '●';
        stateLabel = 'in progress';
      }

      const iconSpan = document.createElement('span');
      iconSpan.className = 'yaze-loading-stage-glyph';
      iconSpan.setAttribute('aria-hidden', 'true');
      iconSpan.textContent = glyph;

      const textSpan = document.createElement('span');
      textSpan.className = 'yaze-loading-stage-label';
      textSpan.textContent = `${index + 1}. ${label}`;

      item.setAttribute('aria-label', `${label}: ${stateLabel}`);
      item.appendChild(iconSpan);
      item.appendChild(textSpan);
      indicator.stagesList.appendChild(item);
    });
  }

  /**
   * Create a new loading indicator
   * @param {number} id - Unique identifier for this loading operation
   * @param {string} taskName - Name of the task being performed
   * @param {object} [options] - Optional config ({ stages: string[], initialMessage: string })
   */
  function createLoadingIndicator(id, taskName, options) {
    if (typeof document === 'undefined') return id;

    // Remove any existing indicator with the same ID
    if (activeIndicators.has(id)) {
      removeLoadingIndicator(id);
    }

    const opts = options || {};
    const stages = Array.isArray(opts.stages) ? opts.stages.slice() : [];
    const headingId = `yaze-loading-task-${id}`;

    // Create the loading overlay
    const overlay = document.createElement('div');
    overlay.className = 'yaze-loading-overlay';
    overlay.id = `yaze-loading-${id}`;
    overlay.setAttribute('role', 'dialog');
    overlay.setAttribute('aria-modal', 'true');
    overlay.setAttribute('aria-labelledby', headingId);
    overlay.setAttribute('aria-busy', 'true');

    // Create the loading container
    const container = document.createElement('div');
    container.className = 'yaze-loading-container';

    // Add task name
    const taskLabel = document.createElement('h3');
    taskLabel.className = 'yaze-loading-task';
    taskLabel.id = headingId;
    taskLabel.textContent = taskName || 'Loading...';
    container.appendChild(taskLabel);

    // Optional staged step list
    const stagesList = document.createElement('ol');
    stagesList.className = 'yaze-loading-stages';
    stagesList.setAttribute('role', 'list');
    if (stages.length === 0) {
      stagesList.style.display = 'none';
    }
    container.appendChild(stagesList);

    // Add progress bar container
    const progressContainer = document.createElement('div');
    progressContainer.className = 'yaze-progress-container';

    const progressBar = document.createElement('div');
    progressBar.className = 'yaze-progress-bar';
    progressBar.setAttribute('role', 'progressbar');
    progressBar.setAttribute('aria-valuemin', '0');
    progressBar.setAttribute('aria-valuemax', '100');
    progressBar.setAttribute('aria-valuenow', '0');
    progressBar.setAttribute('aria-label', taskName || 'Loading progress');

    const progressFill = document.createElement('div');
    progressFill.className = 'yaze-progress-fill';
    progressFill.style.width = '0%';

    const progressText = document.createElement('span');
    progressText.className = 'yaze-progress-text';
    progressText.setAttribute('aria-hidden', 'true');
    progressText.textContent = '0%';

    progressBar.appendChild(progressFill);
    progressContainer.appendChild(progressBar);
    progressContainer.appendChild(progressText);
    container.appendChild(progressContainer);

    // Add live status message + tabular ETA readout
    const statusMessage = document.createElement('p');
    statusMessage.className = 'yaze-loading-message';
    statusMessage.setAttribute('aria-live', 'polite');
    statusMessage.setAttribute('aria-atomic', 'true');
    statusMessage.textContent = opts.initialMessage || 'Initializing...';
    container.appendChild(statusMessage);

    const etaLine = document.createElement('p');
    etaLine.className = 'yaze-loading-eta';
    etaLine.setAttribute('aria-live', 'off');
    etaLine.textContent = '';
    container.appendChild(etaLine);

    // Add cancel button (hidden by default)
    const cancelButton = document.createElement('button');
    cancelButton.type = 'button';
    cancelButton.className = 'yaze-cancel-button';
    cancelButton.textContent = 'Cancel';
    cancelButton.style.display = 'none';
    container.appendChild(cancelButton);

    overlay.appendChild(container);
    document.body.appendChild(overlay);

    const indicator = {
      id,
      overlay,
      progressBar,
      progressFill,
      progressText,
      statusMessage,
      etaLine,
      stagesList,
      stages,
      currentStageIndex: 0,
      cancelButton,
      cancelCallback: null,
      cancelled: false,
      startTime: Date.now(),
      lastAnnouncedMessage: statusMessage.textContent
    };

    renderStageList(indicator);
    activeIndicators.set(id, indicator);

    // Fade in immediately under reduced motion or on next frame
    if (prefersReducedMotion() || typeof requestAnimationFrame !== 'function') {
      overlay.classList.add('yaze-loading-visible');
    } else {
      requestAnimationFrame(() => {
        overlay.classList.add('yaze-loading-visible');
      });
    }

    // Start stale cleanup when first indicator is created (lazy initialization)
    if (activeIndicators.size === 1) {
      startStaleCleanup();
    }

    return id;
  }

  /**
   * Update loading progress
   * @param {number} id - Loading operation identifier
   * @param {number} progress - Progress value (0.0 to 1.0)
   * @param {string} [message] - Status message to display
   * @param {number|string} [stage] - Optional stage index or stage name
   */
  function updateLoadingProgress(id, progress, message, stage) {
    const indicator = activeIndicators.get(id);
    if (!indicator) return;

    const clamped = Math.max(0, Math.min(1, Number.isFinite(progress) ? progress : 0));
    const percentage = Math.round(clamped * 100);

    indicator.progressFill.style.width = `${percentage}%`;
    indicator.progressText.textContent = `${percentage}%`;
    indicator.progressBar.setAttribute('aria-valuenow', String(percentage));

    if (typeof stage === 'number' && Number.isFinite(stage) &&
        indicator.stages.length > 0) {
      const nextIdx = Math.max(0, Math.min(indicator.stages.length - 1, Math.floor(stage)));
      if (nextIdx !== indicator.currentStageIndex) {
        indicator.currentStageIndex = nextIdx;
        renderStageList(indicator);
      }
    } else if (typeof stage === 'string' && stage.length > 0) {
      let idx = indicator.stages.indexOf(stage);
      if (idx === -1) {
        indicator.stages.push(stage);
        indicator.stagesList.style.display = '';
        idx = indicator.stages.length - 1;
      }
      indicator.currentStageIndex = idx;
      renderStageList(indicator);
    }

    if (message && message.length > 0 && message !== indicator.lastAnnouncedMessage) {
      indicator.statusMessage.textContent = message;
      indicator.lastAnnouncedMessage = message;
    }

    if (!prefersReducedMotion() &&
        !indicator.progressFill.classList.contains('yaze-progress-animated')) {
      indicator.progressFill.classList.add('yaze-progress-animated');
    }

    // Tabular elapsed & estimated time remaining after 1.5s
    const elapsedMs = Date.now() - indicator.startTime;
    const elapsedSeconds = Math.floor(elapsedMs / 1000);
    if (elapsedMs > 1500 && clamped > 0.02 && clamped < 0.99) {
      const estimatedTotal = elapsedMs / clamped;
      const remainingSeconds = Math.max(1, Math.round((estimatedTotal - elapsedMs) / 1000));
      indicator.etaLine.textContent =
        `Elapsed ${formatTime(elapsedSeconds)} · ~${formatTime(remainingSeconds)} remaining`;
    } else if (elapsedMs > 1500 && clamped >= 0.99) {
      indicator.etaLine.textContent = `Elapsed ${formatTime(elapsedSeconds)} · Finishing...`;
    }
  }

  /**
   * Configure or advance staged loading progress cleanly.
   * @param {number} id - Loading operation identifier
   * @param {number|string} stageIndexOrLabel - Stage index or stage label
   * @param {number} [stageProgress=0] - Intra-stage progress in [0, 1]
   * @param {string} [message] - Optional status message
   * @param {string[]} [stageList] - Optional full stage list to initialize/replace
   */
  function setLoadingStage(id, stageIndexOrLabel, stageProgress, message, stageList) {
    const indicator = activeIndicators.get(id);
    if (!indicator) return;

    if (Array.isArray(stageList) && stageList.length > 0) {
      indicator.stages = stageList.slice();
      indicator.stagesList.style.display = '';
    }

    let stageIndex = indicator.currentStageIndex;
    if (typeof stageIndexOrLabel === 'number' && Number.isFinite(stageIndexOrLabel)) {
      stageIndex = Math.max(0, Math.floor(stageIndexOrLabel));
    } else if (typeof stageIndexOrLabel === 'string' && stageIndexOrLabel.length > 0) {
      let idx = indicator.stages.indexOf(stageIndexOrLabel);
      if (idx === -1) {
        indicator.stages.push(stageIndexOrLabel);
        indicator.stagesList.style.display = '';
        idx = indicator.stages.length - 1;
      }
      stageIndex = idx;
    }

    const total = Math.max(1, indicator.stages.length);
    stageIndex = Math.min(stageIndex, total - 1);
    indicator.currentStageIndex = stageIndex;
    renderStageList(indicator);

    const overall = computeStagedProgress(stageIndex, total, stageProgress || 0);
    const stageName = indicator.stages[stageIndex] || '';
    const displayMessage = message ||
      (stageName ? `Step ${stageIndex + 1}/${total}: ${stageName}` : '');
    updateLoadingProgress(id, overall, displayMessage, stageIndex);
  }

  function triggerIndicatorCancel(indicator) {
    if (!indicator || indicator.cancelled) return;
    indicator.cancelled = true;
    indicator.cancelButton.disabled = true;
    indicator.cancelButton.textContent = 'Cancelling...';
    indicator.statusMessage.textContent = 'Cancelling operation...';
    indicator.lastAnnouncedMessage = 'Cancelling operation...';
    if (indicator.cancelCallback) {
      indicator.cancelCallback();
    }
  }

  /**
   * Show cancel button for a loading operation
   * @param {number} id - Loading operation identifier
   * @param {function} callback - Function to call when cancel is clicked
   */
  function showCancelButton(id, callback) {
    const indicator = activeIndicators.get(id);
    if (!indicator) return;

    indicator.cancelCallback = callback || null;
    indicator.cancelButton.style.display = 'block';
    indicator.cancelButton.disabled = false;
    indicator.cancelButton.textContent = 'Cancel';
    indicator.cancelButton.onclick = function() {
      triggerIndicatorCancel(indicator);
    };
  }

  /**
   * Check if loading operation was cancelled
   * @param {number} id - Loading operation identifier
   * @returns {boolean} True if cancelled
   */
  function isLoadingCancelled(id) {
    const indicator = activeIndicators.get(id);
    return indicator ? indicator.cancelled : false;
  }

  /**
   * Remove a loading indicator
   * @param {number} id - Loading operation identifier
   */
  function removeLoadingIndicator(id) {
    const indicator = activeIndicators.get(id);
    if (!indicator) return;

    const finishRemoval = () => {
      try {
        if (indicator.overlay && indicator.overlay.parentNode) {
          indicator.overlay.parentNode.removeChild(indicator.overlay);
        }
      } catch (e) {
        console.warn('[LoadingIndicator] Error removing overlay:', e);
      }
      activeIndicators.delete(id);

      if (activeIndicators.size === 0) {
        stopStaleCleanup();
      }
    };

    try {
      indicator.overlay.setAttribute('aria-busy', 'false');
      indicator.overlay.classList.remove('yaze-loading-visible');

      if (prefersReducedMotion()) {
        finishRemoval();
      } else {
        setTimeout(finishRemoval, 300);
      }
    } catch (e) {
      console.warn('[LoadingIndicator] Error during removal, forcing cleanup:', e);
      activeIndicators.delete(id);
    }
  }

  /**
   * Emergency cleanup - remove all indicators
   */
  function removeAllLoadingIndicators() {
    for (const [, indicator] of activeIndicators.entries()) {
      try {
        if (indicator.overlay && indicator.overlay.parentNode) {
          indicator.overlay.parentNode.removeChild(indicator.overlay);
        }
      } catch (e) {
        console.warn('[LoadingIndicator] Error removing indicator:', e);
      }
    }
    activeIndicators.clear();
  }

  function cleanupStaleIndicators() {
    const now = Date.now();
    const staleIds = [];

    for (const [id, indicator] of activeIndicators.entries()) {
      if (now - indicator.startTime > STALE_INDICATOR_TIMEOUT_MS) {
        staleIds.push(id);
      }
    }

    if (staleIds.length > 0) {
      console.warn(`[LoadingIndicator] Cleaning up ${staleIds.length} stale indicator(s)`);
      for (const id of staleIds) {
        removeLoadingIndicator(id);
      }
    }
  }

  function startStaleCleanup() {
    if (staleCleanupInterval === null) {
      staleCleanupInterval = setInterval(cleanupStaleIndicators, 60 * 1000);
    }
  }

  function stopStaleCleanup() {
    if (staleCleanupInterval !== null) {
      clearInterval(staleCleanupInterval);
      staleCleanupInterval = null;
    }
  }

  if (typeof globalScope.addEventListener === 'function') {
    globalScope.addEventListener('beforeunload', function() {
      stopStaleCleanup();
      removeAllLoadingIndicators();
    });

    // Allow Escape to cancel the topmost cancellable loading indicator
    globalScope.addEventListener('keydown', function(event) {
      if (event.key !== 'Escape' || activeIndicators.size === 0) return;
      const indicators = Array.from(activeIndicators.values());
      const top = indicators[indicators.length - 1];
      if (top && top.cancelButton && top.cancelButton.style.display !== 'none' &&
          !top.cancelled) {
        event.preventDefault();
        triggerIndicatorCancel(top);
      }
    });
  }

  if (typeof document !== 'undefined' &&
      typeof document.addEventListener === 'function') {
    document.addEventListener('visibilitychange', function() {
      if (prefersReducedMotion()) return;
      if (document.hidden) {
        for (const [, indicator] of activeIndicators.entries()) {
          indicator.progressFill.style.transition = 'none';
        }
      } else {
        for (const [, indicator] of activeIndicators.entries()) {
          indicator.progressFill.style.transition = '';
        }
      }
    });
  }

  // Expose legacy globals + staged/helper API
  globalScope.createLoadingIndicator = createLoadingIndicator;
  globalScope.updateLoadingProgress = updateLoadingProgress;
  globalScope.setLoadingStage = setLoadingStage;
  globalScope.showCancelButton = showCancelButton;
  globalScope.isLoadingCancelled = isLoadingCancelled;
  globalScope.removeLoadingIndicator = removeLoadingIndicator;
  globalScope.removeAllLoadingIndicators = removeAllLoadingIndicators;
  globalScope.YazeLoadingIndicator = {
    create: createLoadingIndicator,
    update: updateLoadingProgress,
    setStage: setLoadingStage,
    showCancel: showCancelButton,
    isCancelled: isLoadingCancelled,
    remove: removeLoadingIndicator,
    removeAll: removeAllLoadingIndicators,
    computeStagedProgress: computeStagedProgress,
    formatTime: formatTime
  };

  if (typeof module !== 'undefined' && module.exports) {
    module.exports = globalScope.YazeLoadingIndicator;
  }

})(typeof window !== 'undefined' ? window : globalThis);
