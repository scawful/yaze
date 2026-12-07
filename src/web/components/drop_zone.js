/**
 * Yaze Drop Zone Handler
 * Provides drag and drop ROM/Save/Project loading with inline validation and
 * Esc pointer cancellation for the WASM build.
 */

(function(globalScope) {
  'use strict';

  // Configuration
  const config = {
    validExtensions: ['sfc', 'smc', 'zip', 'srm', 'sav', 'yproj', 'yaze', 'zsproj'],
    romExtensions: ['sfc', 'smc', 'zip'],
    saveExtensions: ['srm', 'sav'],
    projectExtensions: ['yproj', 'yaze', 'zsproj'],
    maxFileSize: 10 * 1024 * 1024, // 10MB
    errorDismissMs: 4500,
    messages: {
      dropHere: 'Drop file here',
      supported: 'ROMs (.sfc, .smc, .zip), Saves (.srm, .sav), Projects (.yproj)',
      loading: 'Processing file...',
      invalidType: 'Unsupported file type.',
      tooLarge: 'File exceeds the 10 MB size limit.',
      emptyFile: 'File is empty (0 B).',
      readError: 'Failed to read file.',
      cancelled: 'File drop cancelled.',
      multipleFiles: 'Please drop only one file at a time.'
    }
  };

  // State
  let state = {
    initialized: false,
    dragCounter: 0,
    overlay: null,
    activeReader: null,
    retryTimer: null,
    errorTimer: null,
    hideTimer: null,
    lastFocusedElement: null,
    callbacks: {
      onDrop: null,
      onError: null,
      onCancel: null,
      onDragEnter: null,
      onDragLeave: null
    }
  };

  /**
   * Format file size for display (tabular-friendly)
   * @param {number} bytes
   * @returns {string}
   */
  function formatFileSize(bytes) {
    if (!Number.isFinite(bytes) || bytes < 0) return '0 B';
    if (bytes < 1024) return bytes + ' B';
    if (bytes < 1024 * 1024) return (bytes / 1024).toFixed(1) + ' KB';
    return (bytes / (1024 * 1024)).toFixed(2) + ' MB';
  }

  /**
   * Extract lowercase extension without leading dot
   * @param {string} filename
   * @returns {string}
   */
  function getFileExtension(filename) {
    if (typeof filename !== 'string') return '';
    const trimmed = filename.trim();
    const dot = trimmed.lastIndexOf('.');
    if (dot <= 0 || dot === trimmed.length - 1) return '';
    return trimmed.slice(dot + 1).toLowerCase();
  }

  /**
   * Classify file extension into a human-friendly category
   * @param {string} ext
   * @param {Object} cfg
   * @returns {string|null}
   */
  function classifyExtension(ext, cfg) {
    const activeCfg = cfg || config;
    if ((activeCfg.romExtensions || config.romExtensions).includes(ext)) return 'ROM';
    if ((activeCfg.saveExtensions || config.saveExtensions).includes(ext)) return 'Save';
    if ((activeCfg.projectExtensions || config.projectExtensions).includes(ext)) return 'Project';
    return null;
  }

  /**
   * Pure validator for dropped files (safe for unit tests without DOM)
   * @param {FileList|Array<{name: string, size: number}>} files
   * @param {Object} [cfgOverride]
   * @returns {{valid: boolean, code: string, reason: string, file: Object|null, ext: string, category: string|null}}
   */
  function validateDroppedFiles(files, cfgOverride) {
    const activeCfg = Object.assign({}, config, cfgOverride || {});
    const messages = Object.assign({}, config.messages, (cfgOverride && cfgOverride.messages) || {});

    if (!files || files.length === 0) {
      return {
        valid: false,
        code: 'no_files',
        reason: 'No files dropped.',
        file: null,
        ext: '',
        category: null
      };
    }

    if (files.length > 1) {
      return {
        valid: false,
        code: 'multiple_files',
        reason: messages.multipleFiles + ' (' + files.length + ' files dropped.)',
        file: null,
        ext: '',
        category: null
      };
    }

    const file = files[0];
    const filename = file && typeof file.name === 'string' ? file.name : '';
    const ext = getFileExtension(filename);
    const allowed = activeCfg.validExtensions || config.validExtensions;

    if (!ext || !allowed.includes(ext)) {
      const shownExt = ext ? '.' + ext : '(no extension)';
      return {
        valid: false,
        code: 'invalid_type',
        reason: messages.invalidType + ' Got ' + shownExt + '. Supported: ' +
                allowed.map(function(e) { return '.' + e; }).join(', '),
        file: file,
        ext: ext,
        category: null
      };
    }

    const size = file && typeof file.size === 'number' ? file.size : 0;
    if (size <= 0) {
      return {
        valid: false,
        code: 'empty_file',
        reason: messages.emptyFile + ' (' + filename + ')',
        file: file,
        ext: ext,
        category: classifyExtension(ext, activeCfg)
      };
    }

    if (size > activeCfg.maxFileSize) {
      return {
        valid: false,
        code: 'too_large',
        reason: 'File too large (' + formatFileSize(size) + ' > ' +
                formatFileSize(activeCfg.maxFileSize) + ' max).',
        file: file,
        ext: ext,
        category: classifyExtension(ext, activeCfg)
      };
    }

    return {
      valid: true,
      code: 'ok',
      reason: '',
      file: file,
      ext: ext,
      category: classifyExtension(ext, activeCfg)
    };
  }

  /**
   * Check if a file has a valid extension
   * @param {string} filename
   * @returns {boolean}
   */
  function isValidRomFile(filename) {
    const ext = getFileExtension(filename);
    return ext.length > 0 && config.validExtensions.includes(ext);
  }

  /**
   * Clear pending timers safely
   */
  function clearTimers() {
    if (state.retryTimer) {
      clearTimeout(state.retryTimer);
      state.retryTimer = null;
    }
    if (state.errorTimer) {
      clearTimeout(state.errorTimer);
      state.errorTimer = null;
    }
    if (state.hideTimer) {
      clearTimeout(state.hideTimer);
      state.hideTimer = null;
    }
  }

  /**
   * Restore focus to previously active element after overlay dismiss
   */
  function restoreFocus() {
    if (state.lastFocusedElement && typeof state.lastFocusedElement.focus === 'function') {
      try {
        state.lastFocusedElement.focus();
      } catch (e) {
        // Ignore detached element focus failures
      }
    }
    state.lastFocusedElement = null;
  }

  /**
   * Reset overlay DOM back to default idle state
   */
  function resetOverlayView() {
    if (!state.overlay) return;
    state.overlay.classList.remove(
      'yaze-drop-active',
      'yaze-drop-loading',
      'yaze-drop-error',
      'yaze-drop-invalid'
    );
    state.overlay.setAttribute('aria-hidden', 'true');

    const iconEl = state.overlay.querySelector('.yaze-drop-icon');
    const textEl = state.overlay.querySelector('.yaze-drop-text');
    const infoEl = state.overlay.querySelector('.yaze-drop-info');
    const progressEl = state.overlay.querySelector('.yaze-drop-progress');
    const errorEl = state.overlay.querySelector('.yaze-drop-error-banner');
    const cancelBtn = state.overlay.querySelector('.yaze-drop-cancel-btn');

    if (iconEl) iconEl.textContent = 'upload_file';
    if (textEl) textEl.textContent = config.messages.dropHere;
    if (infoEl) infoEl.textContent = config.messages.supported;
    if (progressEl) {
      progressEl.style.display = 'none';
      const progressBar = progressEl.querySelector('.yaze-drop-progress-bar');
      if (progressBar) progressBar.style.width = '0%';
    }
    if (errorEl) {
      errorEl.style.display = 'none';
      errorEl.textContent = '';
    }
    if (cancelBtn) {
      cancelBtn.style.display = 'none';
    }
  }

  /**
   * Cancel any active drag, loading, or error state (pointer cancellation)
   * @param {string} [reason]
   */
  function cancelDrop(reason) {
    const wasVisible = !!(
      state.overlay &&
      (state.overlay.classList.contains('yaze-drop-active') ||
       state.overlay.classList.contains('yaze-drop-loading') ||
       state.overlay.classList.contains('yaze-drop-error'))
    );

    clearTimers();
    state.dragCounter = 0;

    if (state.activeReader) {
      try {
        state.activeReader.abort();
      } catch (e) {
        // Ignore abort errors on already-finished readers
      }
      state.activeReader = null;
    }

    resetOverlayView();
    restoreFocus();

    if (wasVisible && state.callbacks.onCancel) {
      state.callbacks.onCancel(reason || config.messages.cancelled);
    }
    return wasVisible;
  }

  /**
   * Create the drop zone overlay element
   */
  function createOverlay() {
    state.overlay = document.getElementById('yaze-drop-overlay');
    if (state.overlay) {
      return;
    }

    state.overlay = document.createElement('div');
    state.overlay.id = 'yaze-drop-overlay';
    state.overlay.className = 'yaze-drop-overlay';
    state.overlay.setAttribute('role', 'dialog');
    state.overlay.setAttribute('aria-modal', 'true');
    state.overlay.setAttribute('aria-hidden', 'true');
    state.overlay.setAttribute('aria-label', 'File drop target');
    state.overlay.innerHTML = [
      '<div class="yaze-drop-content">',
      '  <span class="material-symbols-outlined yaze-drop-icon" aria-hidden="true">upload_file</span>',
      '  <div class="yaze-drop-text">' + config.messages.dropHere + '</div>',
      '  <div class="yaze-drop-info">' + config.messages.supported + '</div>',
      '  <div class="yaze-drop-error-banner" role="alert" aria-live="assertive" style="display: none;"></div>',
      '  <div class="yaze-drop-progress" style="display: none;">',
      '    <div class="yaze-drop-progress-bar"></div>',
      '  </div>',
      '  <div class="yaze-drop-footer">',
      '    <span class="yaze-drop-cancel-hint">Press <kbd>Esc</kbd> to cancel</span>',
      '    <button type="button" class="yaze-drop-cancel-btn" style="display: none;">Cancel</button>',
      '  </div>',
      '</div>'
    ].join('\n');

    const cancelBtn = state.overlay.querySelector('.yaze-drop-cancel-btn');
    if (cancelBtn) {
      cancelBtn.addEventListener('click', function() {
        cancelDrop('User cancelled drop');
      });
    }

    // Clicking outside the card while an error banner is displayed dismisses it
    state.overlay.addEventListener('click', function(e) {
      if (e.target === state.overlay && state.overlay.classList.contains('yaze-drop-error')) {
        cancelDrop('Dismissed drop error');
      }
    });

    document.body.appendChild(state.overlay);
  }

  /**
   * Register drag, drop, blur, and Esc cancellation handlers
   */
  function registerEventHandlers() {
    document.addEventListener('dragenter', handleDragEnter, false);
    document.addEventListener('dragover', handleDragOver, false);
    document.addEventListener('dragleave', handleDragLeave, false);
    document.addEventListener('drop', handleDrop, false);
    document.addEventListener('keydown', handleKeyDown, true);
    window.addEventListener('blur', handleWindowBlur, false);
    window.addEventListener('dragend', handleWindowBlur, false);
  }

  /**
   * Check if drag event contains files
   * @param {DragEvent} e
   * @returns {boolean}
   */
  function containsFiles(e) {
    if (e && e.dataTransfer && e.dataTransfer.types) {
      for (let i = 0; i < e.dataTransfer.types.length; i++) {
        if (e.dataTransfer.types[i] === 'Files') {
          return true;
        }
      }
    }
    return false;
  }

  /**
   * Handle Escape key for pointer cancellation
   * @param {KeyboardEvent} e
   */
  function handleKeyDown(e) {
    if (e.key !== 'Escape') return;
    if (!state.overlay) return;
    const isVisible =
      state.overlay.classList.contains('yaze-drop-active') ||
      state.overlay.classList.contains('yaze-drop-loading') ||
      state.overlay.classList.contains('yaze-drop-error');
    if (isVisible) {
      e.preventDefault();
      e.stopPropagation();
      cancelDrop(config.messages.cancelled);
    }
  }

  /**
   * Clean up drag overlay if browser window loses focus mid-drag
   */
  function handleWindowBlur() {
    if (state.dragCounter > 0) {
      cancelDrop('Drag left window');
    }
  }

  /**
   * Provide live drag-over affordance when DataTransfer exposes item count
   * @param {DragEvent} e
   */
  function updateDragAffordance(e) {
    if (!state.overlay || !e || !e.dataTransfer) return;
    const items = e.dataTransfer.items;
    const textEl = state.overlay.querySelector('.yaze-drop-text');
    const infoEl = state.overlay.querySelector('.yaze-drop-info');
    if (items && items.length > 1) {
      state.overlay.classList.add('yaze-drop-invalid');
      if (textEl) textEl.textContent = 'Drop a single file';
      if (infoEl) infoEl.textContent = config.messages.multipleFiles;
      e.dataTransfer.dropEffect = 'none';
      return;
    }
    state.overlay.classList.remove('yaze-drop-invalid');
    if (textEl) textEl.textContent = config.messages.dropHere;
    if (infoEl) infoEl.textContent = config.messages.supported;
    e.dataTransfer.dropEffect = 'copy';
  }

  /**
   * Handle drag enter event
   * @param {DragEvent} e
   */
  function handleDragEnter(e) {
    if (containsFiles(e)) {
      e.preventDefault();
      e.stopPropagation();

      state.dragCounter++;
      if (state.dragCounter === 1 && state.overlay) {
        clearTimers();
        state.lastFocusedElement = document.activeElement;
        state.overlay.classList.remove('yaze-drop-error', 'yaze-drop-loading');
        state.overlay.classList.add('yaze-drop-active');
        state.overlay.setAttribute('aria-hidden', 'false');
        const errorEl = state.overlay.querySelector('.yaze-drop-error-banner');
        if (errorEl) errorEl.style.display = 'none';
        updateDragAffordance(e);
        if (state.callbacks.onDragEnter) {
          state.callbacks.onDragEnter();
        }
      }
    }
  }

  /**
   * Handle drag over event
   * @param {DragEvent} e
   */
  function handleDragOver(e) {
    if (containsFiles(e)) {
      e.preventDefault();
      e.stopPropagation();
      updateDragAffordance(e);
    }
  }

  /**
   * Handle drag leave event
   * @param {DragEvent} e
   */
  function handleDragLeave(e) {
    e.preventDefault();
    e.stopPropagation();

    state.dragCounter = Math.max(0, state.dragCounter - 1);
    if (state.dragCounter === 0 && state.overlay) {
      state.overlay.classList.remove('yaze-drop-active', 'yaze-drop-invalid');
      state.overlay.setAttribute('aria-hidden', 'true');
      restoreFocus();
      if (state.callbacks.onDragLeave) {
        state.callbacks.onDragLeave();
      }
    }
  }

  /**
   * Handle drop event
   * @param {DragEvent} e
   */
  function handleDrop(e) {
    e.preventDefault();
    e.stopPropagation();

    state.dragCounter = 0;
    if (state.overlay) {
      state.overlay.classList.remove('yaze-drop-active', 'yaze-drop-invalid');
    }

    const files = e.dataTransfer ? e.dataTransfer.files : null;
    const validation = validateDroppedFiles(files, config);
    if (!validation.valid) {
      showError(validation.reason);
      return;
    }

    processFile(validation.file, validation);
  }

  /**
   * Process a validated dropped file
   * @param {File} file
   * @param {Object} [validation]
   */
  function processFile(file, validation) {
    const check = validation || validateDroppedFiles([file], config);
    if (!check.valid) {
      showError(check.reason);
      return;
    }

    // Ensure FS is ready before processing
    if (typeof FilesystemManager !== 'undefined' && typeof FilesystemManager.ensureReady === 'function') {
      if (!FilesystemManager.ensureReady(true)) {
        console.log('[DropZone] FS not ready, retrying in 500ms...');
        showLoading(file.name, file.size, 'Waiting for filesystem...');
        state.retryTimer = setTimeout(function() {
          state.retryTimer = null;
          processFile(file, check);
        }, 500);
        return;
      }
    }

    // Show loading state
    showLoading(file.name, file.size, check.category ? ('Loading ' + check.category + '...') : config.messages.loading);

    // Read file with cancellation support
    const reader = new FileReader();
    state.activeReader = reader;

    reader.onload = function() {
      if (state.activeReader !== reader) return;
      state.activeReader = null;
      hideLoading();

      const data = new Uint8Array(reader.result);

      if (state.callbacks.onDrop) {
        state.callbacks.onDrop(file.name, data);
      }

      if (typeof FilesystemManager !== 'undefined') {
        const ext = check.ext;
        try {
          if (config.romExtensions.includes(ext)) {
            if (typeof Module !== 'undefined') {
              FilesystemManager.handleRomData(file.name, data);
              console.log('[DropZone] ROM data passed to FilesystemManager');
            }
          } else if (config.saveExtensions.includes(ext)) {
            const savePath = '/.yaze/saves/' + file.name;
            FilesystemManager.writeFile(savePath, data);
            FilesystemManager.syncAll();
            if (typeof globalScope.showYazeToast === 'function') {
              globalScope.showYazeToast('Save file imported: ' + file.name + ' (reload ROM to apply)', 'success');
            }
          } else if (config.projectExtensions.includes(ext)) {
            const projPath = '/.yaze/projects/' + file.name;
            FilesystemManager.writeFile(projPath, data);
            FilesystemManager.syncAll();
            if (typeof globalScope.showYazeToast === 'function') {
              globalScope.showYazeToast('Project imported: ' + file.name, 'success');
            }
          }
        } catch (err) {
          console.error('[DropZone] Error processing file:', err);
          showError('Failed to process file: ' + err.message);
        }
      }
    };

    reader.onerror = function() {
      if (state.activeReader !== reader) return;
      state.activeReader = null;
      showError(config.messages.readError + ' (' + file.name + ')');
    };

    reader.onabort = function() {
      if (state.activeReader === reader) {
        state.activeReader = null;
      }
    };

    reader.onprogress = function(e) {
      if (state.activeReader !== reader) return;
      if (e.lengthComputable) {
        updateProgress(e.loaded / e.total);
      }
    };

    reader.readAsArrayBuffer(file);
  }

  /**
   * Show loading state
   * @param {string} filename
   * @param {number} filesize
   * @param {string} [statusLabel]
   */
  function showLoading(filename, filesize, statusLabel) {
    if (!state.overlay) return;
    state.overlay.classList.remove('yaze-drop-error', 'yaze-drop-invalid');
    state.overlay.classList.add('yaze-drop-loading');
    state.overlay.setAttribute('aria-hidden', 'false');

    const iconEl = state.overlay.querySelector('.yaze-drop-icon');
    const textEl = state.overlay.querySelector('.yaze-drop-text');
    const infoEl = state.overlay.querySelector('.yaze-drop-info');
    const progressEl = state.overlay.querySelector('.yaze-drop-progress');
    const cancelBtn = state.overlay.querySelector('.yaze-drop-cancel-btn');

    if (iconEl) iconEl.textContent = 'hourglass_top';
    if (textEl) textEl.textContent = statusLabel || config.messages.loading;
    if (infoEl) infoEl.textContent = filename + ' (' + formatFileSize(filesize) + ')';
    if (progressEl) progressEl.style.display = 'block';
    if (cancelBtn) {
      cancelBtn.textContent = 'Cancel';
      cancelBtn.style.display = 'inline-flex';
    }
  }

  /**
   * Update progress bar
   * @param {number} progress Value between 0 and 1
   */
  function updateProgress(progress) {
    if (!state.overlay) return;
    const progressBar = state.overlay.querySelector('.yaze-drop-progress-bar');
    if (progressBar) {
      const clamped = Math.max(0, Math.min(1, progress));
      progressBar.style.width = (clamped * 100).toFixed(1) + '%';
    }
  }

  /**
   * Hide loading state
   */
  function hideLoading() {
    clearTimers();
    state.hideTimer = setTimeout(function() {
      state.hideTimer = null;
      resetOverlayView();
      restoreFocus();
    }, 350);
  }

  /**
   * Show inline, non-blocking error banner (dismissible with Esc or button)
   * @param {string} message
   */
  function showError(message) {
    if (state.callbacks.onError) {
      state.callbacks.onError(message);
    }

    console.error('YazeDropZone:', message);

    if (typeof globalScope.showYazeToast === 'function' && message) {
      globalScope.showYazeToast('Drop error: ' + message, 'error');
    }

    if (!state.overlay || !message) return;

    clearTimers();
    state.overlay.classList.remove('yaze-drop-active', 'yaze-drop-loading', 'yaze-drop-invalid');
    state.overlay.classList.add('yaze-drop-error');
    state.overlay.setAttribute('aria-hidden', 'false');

    const iconEl = state.overlay.querySelector('.yaze-drop-icon');
    const textEl = state.overlay.querySelector('.yaze-drop-text');
    const infoEl = state.overlay.querySelector('.yaze-drop-info');
    const errorEl = state.overlay.querySelector('.yaze-drop-error-banner');
    const progressEl = state.overlay.querySelector('.yaze-drop-progress');
    const cancelBtn = state.overlay.querySelector('.yaze-drop-cancel-btn');

    if (iconEl) iconEl.textContent = 'error_outline';
    if (textEl) textEl.textContent = 'Cannot open dropped file';
    if (infoEl) infoEl.textContent = config.messages.supported;
    if (errorEl) {
      errorEl.textContent = message;
      errorEl.style.display = 'block';
    }
    if (progressEl) progressEl.style.display = 'none';
    if (cancelBtn) {
      cancelBtn.textContent = 'Dismiss';
      cancelBtn.style.display = 'inline-flex';
      cancelBtn.focus();
    }

    state.errorTimer = setTimeout(function() {
      state.errorTimer = null;
      resetOverlayView();
      restoreFocus();
    }, config.errorDismissMs);
  }

  const api = {
    init: function(options) {
      const opts = options || {};
      if (state.initialized) {
        console.warn('YazeDropZone already initialized');
        return;
      }

      Object.assign(config, opts.config || {});
      Object.assign(state.callbacks, opts.callbacks || {});

      createOverlay();
      registerEventHandlers();

      state.initialized = true;
      console.log('YazeDropZone initialized');
    },

    setCallback: function(name, callback) {
      if (Object.prototype.hasOwnProperty.call(state.callbacks, name)) {
        state.callbacks[name] = callback;
      }
    },

    setEnabled: function(enabled) {
      if (state.overlay) {
        state.overlay.style.pointerEvents = enabled ? 'auto' : 'none';
      }
    },

    showMessage: function(message, info) {
      if (state.overlay) {
        const textEl = state.overlay.querySelector('.yaze-drop-text');
        const infoEl = state.overlay.querySelector('.yaze-drop-info');
        if (textEl) textEl.textContent = message;
        if (infoEl) infoEl.textContent = info || '';
      }
    },

    cancel: cancelDrop,
    validateDroppedFiles: validateDroppedFiles,
    isValidRomFile: isValidRomFile,
    formatFileSize: formatFileSize,
    getFileExtension: getFileExtension,

    destroy: function() {
      if (!state.initialized) return;

      cancelDrop('Destroyed');

      document.removeEventListener('dragenter', handleDragEnter, false);
      document.removeEventListener('dragover', handleDragOver, false);
      document.removeEventListener('dragleave', handleDragLeave, false);
      document.removeEventListener('drop', handleDrop, false);
      document.removeEventListener('keydown', handleKeyDown, true);
      window.removeEventListener('blur', handleWindowBlur, false);
      window.removeEventListener('dragend', handleWindowBlur, false);

      if (state.overlay && state.overlay.parentNode) {
        state.overlay.parentNode.removeChild(state.overlay);
      }

      state.initialized = false;
      state.overlay = null;
      console.log('YazeDropZone destroyed');
    }
  };

  if (globalScope) {
    globalScope.YazeDropZone = api;
  }

  if (typeof module !== 'undefined' && module.exports) {
    module.exports = api;
  }

  // NOTE: Auto-initialization is disabled because the C++ WasmDropHandler
  // (in wasm_drop_handler.cc) sets up its own drop zone via setupDropZone_impl.
  // Having both active would cause duplicate handling of drop events.
  // If you need JS-only drop handling, call YazeDropZone.init() manually.
})(typeof window !== 'undefined' ? window : globalThis);
