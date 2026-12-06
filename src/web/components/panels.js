/**
 * VSCode-style bottom panel system with localStorage state persistence,
 * per-tab scroll position restoration, reduced-motion support, and Esc
 * resize cancellation.
 */
(function(globalScope) {
  'use strict';

  var STORAGE_KEY = 'yaze-panels-state';
  var VALID_TABS = ['terminal', 'problems', 'output'];
  var MIN_HEIGHT = 100;
  var DEFAULT_HEIGHT = 250;

  function clampHeight(height, viewportHeight) {
    var vh = Number.isFinite(viewportHeight) && viewportHeight > 0 ? viewportHeight : 900;
    var maxH = Math.max(MIN_HEIGHT, Math.round(vh * 0.7));
    var parsed = parseInt(height, 10);
    if (!Number.isFinite(parsed)) return DEFAULT_HEIGHT;
    return Math.min(Math.max(parsed, MIN_HEIGHT), maxH);
  }

  function sanitizeTab(tab) {
    return VALID_TABS.indexOf(tab) !== -1 ? tab : 'terminal';
  }

  function sanitizeScrollOffsets(raw) {
    var offsets = { terminal: 0, problems: 0, output: 0 };
    if (!raw || typeof raw !== 'object') return offsets;
    VALID_TABS.forEach(function(name) {
      var val = Number(raw[name]);
      offsets[name] = Number.isFinite(val) && val >= 0 ? Math.round(val) : 0;
    });
    return offsets;
  }

  function serializeState(panelObj) {
    return JSON.stringify({
      open: !!panelObj.isOpen,
      activeTab: sanitizeTab(panelObj.activeTab),
      height: clampHeight(panelObj.height, typeof window !== 'undefined' ? window.innerHeight : 900),
      maximized: !!panelObj.maximized,
      scrollOffsets: sanitizeScrollOffsets(panelObj.scrollOffsets)
    });
  }

  function parseState(rawJson, viewportHeight) {
    var fallback = {
      open: false,
      activeTab: 'terminal',
      height: DEFAULT_HEIGHT,
      maximized: false,
      scrollOffsets: { terminal: 0, problems: 0, output: 0 }
    };
    if (!rawJson || typeof rawJson !== 'string') return fallback;
    try {
      var data = JSON.parse(rawJson);
      if (!data || typeof data !== 'object') return fallback;
      return {
        open: data.open === true,
        activeTab: sanitizeTab(data.activeTab),
        height: clampHeight(data.height, viewportHeight),
        maximized: data.maximized === true,
        scrollOffsets: sanitizeScrollOffsets(data.scrollOffsets)
      };
    } catch (e) {
      return fallback;
    }
  }

  function prefersReducedMotion() {
    return typeof window !== 'undefined' &&
           typeof window.matchMedia === 'function' &&
           window.matchMedia('(prefers-reduced-motion: reduce)').matches;
  }

  function getScrollContainerForTab(tab) {
    if (typeof document === 'undefined') return null;
    if (tab === 'terminal') return document.getElementById('terminal-output');
    if (tab === 'problems') return document.getElementById('problems-list');
    if (tab === 'output') return document.getElementById('output-log');
    return null;
  }

  var panels = {
    container: null,
    activeTab: 'terminal',
    height: DEFAULT_HEIGHT,
    isOpen: false,
    maximized: false,
    scrollOffsets: { terminal: 0, problems: 0, output: 0 },
    _scrollSaveTimer: null,

    STORAGE_KEY: STORAGE_KEY,
    clampHeight: clampHeight,
    serializeState: serializeState,
    parseState: parseState,

    init: function() {
      if (typeof document === 'undefined') return;
      this.container = document.getElementById('panel-container');
      this.setupResize();
      this.setupScrollPersistence();
      this.restoreState();
      this.updateToggles();
    },

    loadSavedState: function() {
      var raw = null;
      var legacyHeight = null;
      try {
        if (typeof localStorage !== 'undefined') {
          raw = localStorage.getItem(STORAGE_KEY);
          legacyHeight = localStorage.getItem('yaze-terminal-height');
        }
      } catch (e) {
        // Ignore storage errors
      }
      var vh = typeof window !== 'undefined' ? window.innerHeight : 900;
      var parsed = parseState(raw, vh);
      if (!raw && legacyHeight) {
        parsed.height = clampHeight(legacyHeight, vh);
      }
      return parsed;
    },

    saveState: function() {
      this.captureCurrentScrollOffset();
      try {
        if (typeof localStorage !== 'undefined') {
          localStorage.setItem(STORAGE_KEY, serializeState(this));
          localStorage.setItem('yaze-terminal-height', String(Math.round(this.height)));
        }
      } catch (e) {
        // Ignore storage errors in private mode
      }
    },

    restoreState: function() {
      if (!this.container) return;
      var saved = this.loadSavedState();
      this.activeTab = saved.activeTab;
      this.height = saved.height;
      this.maximized = saved.maximized;
      this.scrollOffsets = saved.scrollOffsets;
      this.isOpen = saved.open;

      this._applyTabDom(this.activeTab);

      if (this.isOpen) {
        this.container.classList.remove('panel-collapsed');
        this.container.style.height = this.maximized ? '70vh' : (this.height + 'px');
        this.restoreScrollOffset(this.activeTab);
        this.animateResize();
      } else {
        this.container.classList.add('panel-collapsed');
      }
      this.updateToggles();
    },

    captureScrollOffset: function(tab) {
      var name = sanitizeTab(tab);
      var el = getScrollContainerForTab(name);
      if (el) {
        this.scrollOffsets[name] = Math.max(0, Math.round(el.scrollTop));
      }
    },

    captureCurrentScrollOffset: function() {
      this.captureScrollOffset(this.activeTab);
    },

    restoreScrollOffset: function(tab) {
      var name = sanitizeTab(tab);
      var targetTop = this.scrollOffsets[name] || 0;
      var apply = function() {
        var el = getScrollContainerForTab(name);
        if (!el) return;
        var maxScroll = Math.max(0, el.scrollHeight - el.clientHeight);
        el.scrollTop = Math.min(targetTop, maxScroll);
      };
      if (typeof requestAnimationFrame === 'function') {
        requestAnimationFrame(apply);
      } else {
        apply();
      }
    },

    setupScrollPersistence: function() {
      if (typeof document === 'undefined') return;
      var self = this;
      VALID_TABS.forEach(function(tab) {
        var el = getScrollContainerForTab(tab);
        if (!el) return;
        el.addEventListener('scroll', function() {
          self.scrollOffsets[tab] = Math.max(0, Math.round(el.scrollTop));
          if (self._scrollSaveTimer) {
            clearTimeout(self._scrollSaveTimer);
          }
          self._scrollSaveTimer = setTimeout(function() {
            self._scrollSaveTimer = null;
            self.saveState();
          }, 120);
        }, { passive: true });
      });

      if (typeof window !== 'undefined') {
        window.addEventListener('beforeunload', function() {
          self.saveState();
        });
      }
    },

    toggle: function(panel) {
      if (!this.container) return;
      if (this.container.classList.contains('panel-collapsed')) {
        this.open(panel);
      } else if (this.activeTab === panel) {
        this.close();
      } else {
        this.switchTab(panel);
      }
    },

    open: function(panel) {
      if (!this.container) return;
      this.isOpen = true;
      this.container.classList.remove('panel-collapsed');
      this.container.style.height = this.maximized ? '70vh' : (this.height + 'px');
      if (panel) {
        this.switchTab(panel);
      } else {
        this.restoreScrollOffset(this.activeTab);
        this.saveState();
      }
      this.updateToggles();
      if ((panel || this.activeTab) === 'terminal') {
        focusTerminalInput();
      }
      this.animateResize();
    },

    close: function() {
      if (!this.container) return;
      this.captureCurrentScrollOffset();
      if (!this.maximized && this.container.offsetHeight >= MIN_HEIGHT) {
        this.height = this.container.offsetHeight;
      }
      this.isOpen = false;
      this.container.classList.add('panel-collapsed');
      this.updateToggles();
      this.saveState();
      this.animateResize();
    },

    animateResize: function() {
      var triggerResize = function() {
        if (typeof scheduleResize === 'function') {
          scheduleResize();
        } else if (typeof resizeCanvasToContainer === 'function') {
          resizeCanvasToContainer();
        }
      };

      if (prefersReducedMotion() || typeof requestAnimationFrame !== 'function') {
        triggerResize();
        return;
      }

      var start = Date.now();
      var duration = 200; // Match CSS transition
      function step() {
        var now = Date.now();
        triggerResize();
        if (now - start < duration) {
          requestAnimationFrame(step);
        }
      }
      requestAnimationFrame(step);
    },

    _applyTabDom: function(panel) {
      if (typeof document === 'undefined') return;
      document.querySelectorAll('.panel-tab').forEach(function(tab) {
        var active = tab.dataset.panel === panel;
        tab.classList.toggle('active', active);
        tab.setAttribute('aria-selected', active ? 'true' : 'false');
      });
      document.querySelectorAll('.panel-view').forEach(function(view) {
        view.classList.toggle('active', view.id === 'panel-' + panel);
      });
    },

    switchTab: function(panel) {
      var target = sanitizeTab(panel);
      this.captureCurrentScrollOffset();
      this.activeTab = target;
      this._applyTabDom(target);
      this.updateToggles();
      this.restoreScrollOffset(target);
      this.saveState();

      if (target === 'terminal') {
        focusTerminalInput();
      }

      if (target === 'problems' && typeof paletteInspector !== 'undefined') {
        paletteInspector.refresh();
      }
    },

    clear: function() {
      if (this.activeTab === 'terminal') {
        var output = document.getElementById('terminal-output');
        if (output) output.innerHTML = '';
        this.scrollOffsets.terminal = 0;
      } else if (this.activeTab === 'problems') {
        var list = document.getElementById('problems-list');
        if (list) list.innerHTML = '<div class="problems-empty">No problems detected</div>';
        this.clearProblemBadge();
        this.scrollOffsets.problems = 0;
      } else if (this.activeTab === 'output') {
        var log = document.getElementById('output-log');
        if (log) log.innerHTML = '';
        this.scrollOffsets.output = 0;
      }
      this.saveState();
    },

    maximize: function() {
      if (!this.container) return;
      this.maximized = !this.maximized;
      if (this.maximized) {
        this.container.style.height = '70vh';
      } else {
        this.container.style.height = this.height + 'px';
      }
      this.saveState();
      this.animateResize();
    },

    updateToggles: function() {
      if (typeof document === 'undefined' || !this.container) return;
      var isOpen = !this.container.classList.contains('panel-collapsed');
      var activeTab = this.activeTab;
      document.querySelectorAll('.panel-toggle').forEach(function(btn) {
        var isActive = isOpen && btn.dataset.panel === activeTab;
        btn.classList.toggle('active', isActive);
        btn.setAttribute('aria-expanded', isActive ? 'true' : 'false');
      });
    },

    setupResize: function() {
      var handle = document.getElementById('panel-resize-handle');
      if (!handle || !this.container) return;
      var self = this;
      var startY = 0;
      var startHeight = DEFAULT_HEIGHT;
      var resizing = false;

      handle.addEventListener('mousedown', function(e) {
        resizing = true;
        startY = e.clientY;
        startHeight = self.container.offsetHeight || self.height;
        document.body.style.cursor = 'ns-resize';
        document.addEventListener('mousemove', onMouseMove);
        document.addEventListener('mouseup', onMouseUp);
        document.addEventListener('keydown', onResizeKeyDown, true);
        e.preventDefault();
      });

      function cleanupListeners() {
        resizing = false;
        document.body.style.cursor = '';
        document.removeEventListener('mousemove', onMouseMove);
        document.removeEventListener('mouseup', onMouseUp);
        document.removeEventListener('keydown', onResizeKeyDown, true);
      }

      function onMouseMove(e) {
        if (!resizing) return;
        var delta = startY - e.clientY;
        var newHeight = clampHeight(startHeight + delta, window.innerHeight);
        self.maximized = false;
        self.container.style.height = newHeight + 'px';
        if (typeof resizeCanvasToContainer === 'function') {
          requestAnimationFrame(resizeCanvasToContainer);
        }
      }

      function onResizeKeyDown(e) {
        if (!resizing || e.key !== 'Escape') return;
        e.preventDefault();
        e.stopPropagation();
        self.container.style.height = startHeight + 'px';
        self.height = startHeight;
        cleanupListeners();
        if (typeof resizeCanvasToContainer === 'function') {
          resizeCanvasToContainer();
        }
      }

      function onMouseUp() {
        if (!resizing) return;
        self.height = clampHeight(self.container.offsetHeight, window.innerHeight);
        self.maximized = false;
        cleanupListeners();
        self.saveState();
        if (typeof resizeCanvasToContainer === 'function') {
          resizeCanvasToContainer();
        }
      }
    },

    // API for adding problems/output
    addProblem: function(message, type) {
      var list = document.getElementById('problems-list');
      if (!list) return;
      var empty = list.querySelector('.problems-empty');
      if (empty) empty.remove();
      var item = document.createElement('div');
      item.className = 'problem-item' + (type === 'warning' ? ' warning' : type === 'info' ? ' info' : '');
      item.textContent = message;
      list.appendChild(item);
      this.updateProblemBadge();
    },

    addOutput: function(message) {
      var log = document.getElementById('output-log');
      if (!log) return;
      var nearBottom = (log.scrollHeight - log.scrollTop - log.clientHeight) <= 24;
      log.textContent += message + '\n';
      if (nearBottom) {
        log.scrollTop = log.scrollHeight;
        this.scrollOffsets.output = Math.round(log.scrollTop);
      }
    },

    // Update problem count badge on the Problems tab
    updateProblemBadge: function() {
      var list = document.getElementById('problems-list');
      var tab = document.querySelector('.panel-tab[data-panel="problems"]');
      if (!list || !tab) return;

      var errorCount = list.querySelectorAll('.problem-item:not(.warning):not(.info)').length;
      var warningCount = list.querySelectorAll('.problem-item.warning').length;

      var existingBadge = tab.querySelector('.badge');
      if (existingBadge) existingBadge.remove();

      if (errorCount > 0) {
        var badge = document.createElement('span');
        badge.className = 'badge tabular-nums';
        badge.textContent = errorCount;
        tab.appendChild(badge);
      } else if (warningCount > 0) {
        var warnBadge = document.createElement('span');
        warnBadge.className = 'badge warning tabular-nums';
        warnBadge.textContent = warningCount;
        tab.appendChild(warnBadge);
      }
    },

    clearProblemBadge: function() {
      var tab = document.querySelector('.panel-tab[data-panel="problems"]');
      if (tab) {
        var badge = tab.querySelector('.badge');
        if (badge) badge.remove();
      }
    }
  };

  function focusTerminalInput() {
    if (typeof document === 'undefined') return;
    var input = document.getElementById('terminal-input');
    if (input) {
      input.focus();
      var len = input.value.length;
      if (typeof input.setSelectionRange === 'function') {
        input.setSelectionRange(len, len);
      }
    }
  }

  if (globalScope) {
    globalScope.panels = panels;
    globalScope.toggleTerminal = function() {
      panels.toggle('terminal');
    };
    globalScope.focusTerminalInput = focusTerminalInput;
  }

  if (typeof module !== 'undefined' && module.exports) {
    module.exports = panels;
  }

  if (typeof document !== 'undefined') {
    document.addEventListener('DOMContentLoaded', function() {
      panels.init();
    });
  }
})(typeof window !== 'undefined' ? window : globalThis);
