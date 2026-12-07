/**
 * Command palette (Ctrl+K)
 * Provides focus-trapped modal navigation, category filter chips,
 * substring match highlighting, persisted recent commands, and mode-safe
 * keyboard shortcut gating.
 */
(function(root) {
  'use strict';

  var RECENT_STORAGE_KEY = 'yaze_palette_recent';
  var MAX_RECENT_COMMANDS = 6;

  var CATEGORY_DEFS = [
    { id: 'all', label: 'All' },
    { id: 'recent', label: 'Recent' },
    { id: 'file', label: 'File' },
    { id: 'editor', label: 'Editors' },
    { id: 'view', label: 'View' },
    { id: 'emulator', label: 'Emulator' },
    { id: 'ai', label: 'AI' },
    { id: 'help', label: 'Help' }
  ];

  var CATEGORY_LABELS = {
    all: 'All',
    recent: 'Recent',
    file: 'File',
    editor: 'Editor',
    view: 'View',
    emulator: 'Emulator',
    ai: 'AI',
    help: 'Help'
  };

  /**
   * Pure helper: check whether a DOM target is an editable text input.
   * Prevents global keyboard shortcuts from hijacking text entry (mode errors).
   * @param {EventTarget|null} target
   * @returns {boolean}
   */
  function isEditableTarget(target) {
    if (!target || typeof target !== 'object') {
      return false;
    }
    var tag = target.tagName ? String(target.tagName).toUpperCase() : '';
    if (tag === 'INPUT' || tag === 'TEXTAREA' || tag === 'SELECT') {
      return true;
    }
    if (target.isContentEditable === true) {
      return true;
    }
    if (typeof target.getAttribute === 'function') {
      var role = target.getAttribute('role');
      if (role === 'textbox' || role === 'searchbox' || role === 'combobox') {
        return true;
      }
      var ce = target.getAttribute('contenteditable');
      if (ce === '' || ce === 'true' || ce === 'plaintext-only') {
        return true;
      }
    }
    if (typeof target.closest === 'function') {
      if (target.closest('[contenteditable="true"], [contenteditable=""], [role="textbox"]')) {
        return true;
      }
    }
    return false;
  }

  /**
   * Pure helper: infer a command's facet category from its action name.
   * @param {string} action
   * @returns {string}
   */
  function inferCommandCategory(action) {
    var key = String(action || '').toLowerCase();
    if (key === 'open-rom' || key === 'save' || key === 'download-rom' ||
        key === 'file-manager') {
      return 'file';
    }
    if (key === 'editor-switch') {
      return 'editor';
    }
    if (key.indexOf('emulator-') === 0) {
      return 'emulator';
    }
    if (key.indexOf('ai-') === 0) {
      return 'ai';
    }
    if (key === 'docs' || key === 'about') {
      return 'help';
    }
    return 'view';
  }

  /**
   * Pure helper: compute highlight segments for safe DOM rendering.
   * @param {string} text
   * @param {string} query
   * @returns {Array<{text: string, match: boolean}>}
   */
  function computeHighlightSegments(text, query) {
    var source = String(text || '');
    var needle = String(query || '').trim();
    if (!needle) {
      return [{ text: source, match: false }];
    }
    var lowerSource = source.toLowerCase();
    var lowerNeedle = needle.toLowerCase();
    var segments = [];
    var cursor = 0;
    var index = lowerSource.indexOf(lowerNeedle, cursor);

    while (index !== -1) {
      if (index > cursor) {
        segments.push({ text: source.slice(cursor, index), match: false });
      }
      segments.push({
        text: source.slice(index, index + needle.length),
        match: true
      });
      cursor = index + needle.length;
      index = lowerSource.indexOf(lowerNeedle, cursor);
    }

    if (cursor < source.length) {
      segments.push({ text: source.slice(cursor), match: false });
    }
    return segments.length > 0 ? segments : [{ text: source, match: false }];
  }

  /**
   * Pure helper: insert/promote a command into a bounded LRU recent list.
   * @param {Array<{action: string, arg: string, label: string}>} existing
   * @param {{action: string, arg?: string, label?: string}} entry
   * @param {number} maxItems
   * @returns {Array<{action: string, arg: string, label: string}>}
   */
  function recordRecentCommand(existing, entry, maxItems) {
    var limit = typeof maxItems === 'number' && maxItems > 0 ? maxItems : MAX_RECENT_COMMANDS;
    var list = Array.isArray(existing) ? existing.slice() : [];
    if (!entry || !entry.action) {
      return list.slice(0, limit);
    }
    var action = String(entry.action);
    var arg = entry.arg ? String(entry.arg) : '';
    var label = entry.label ? String(entry.label) : action;

    var filtered = list.filter(function(item) {
      return !(item && item.action === action && (item.arg || '') === arg);
    });
    filtered.unshift({ action: action, arg: arg, label: label });
    return filtered.slice(0, limit);
  }

  /**
   * Pure helper: get key used to match a command against recent entries.
   * @param {string} action
   * @param {string} arg
   * @returns {string}
   */
  function commandKey(action, arg) {
    return String(action || '') + '\u0000' + String(arg || '');
  }

  function injectPaletteStyles() {
    if (typeof document === 'undefined' ||
        document.getElementById('yaze-palette-ux-styles')) {
      return;
    }
    var style = document.createElement('style');
    style.id = 'yaze-palette-ux-styles';
    style.textContent = [
      '.palette-facets {',
      '  display: flex;',
      '  align-items: center;',
      '  gap: 6px;',
      '  padding: 8px 14px;',
      '  border-bottom: 1px solid var(--border-color, #333);',
      '  background: var(--bg-header, #1c1c1c);',
      '  overflow-x: auto;',
      '  scrollbar-width: thin;',
      '}',
      '.palette-chip {',
      '  display: inline-flex;',
      '  align-items: center;',
      '  gap: 5px;',
      '  padding: 4px 10px;',
      '  border-radius: 999px;',
      '  border: 1px solid var(--border-color, #3c3c3c);',
      '  background: transparent;',
      '  color: var(--text-muted, #aaa);',
      '  font-family: var(--font-ui, system-ui, sans-serif);',
      '  font-size: 11px;',
      '  font-weight: 500;',
      '  cursor: pointer;',
      '  white-space: nowrap;',
      '  transition: background-color 0.12s ease, border-color 0.12s ease, color 0.12s ease;',
      '}',
      '.palette-chip:hover {',
      '  background: var(--bg-hover, rgba(255, 255, 255, 0.08));',
      '  color: var(--text-primary, #f0f0f0);',
      '}',
      '.palette-chip[aria-pressed="true"] {',
      '  background: var(--bg-selected, rgba(14, 99, 156, 0.28));',
      '  border-color: var(--accent-primary, #3794ff);',
      '  color: var(--text-primary, #ffffff);',
      '}',
      '.palette-chip:focus-visible,',
      '.palette-reset-btn:focus-visible {',
      '  outline: 2px solid var(--accent-primary, #3794ff);',
      '  outline-offset: 2px;',
      '}',
      '.palette-chip-count,',
      '.palette-status-count {',
      '  font-variant-numeric: tabular-nums;',
      '  opacity: 0.8;',
      '  font-size: 10px;',
      '}',
      '.palette-item {',
      '  justify-content: space-between;',
      '}',
      '.palette-item-label {',
      '  flex: 1;',
      '  min-width: 0;',
      '  overflow: hidden;',
      '  text-overflow: ellipsis;',
      '  white-space: nowrap;',
      '}',
      '.palette-item-meta {',
      '  display: inline-flex;',
      '  align-items: center;',
      '  gap: 6px;',
      '  flex-shrink: 0;',
      '}',
      '.palette-badge {',
      '  display: inline-flex;',
      '  align-items: center;',
      '  padding: 2px 6px;',
      '  border-radius: 4px;',
      '  font-size: 10px;',
      '  font-weight: 600;',
      '  letter-spacing: 0.03em;',
      '  text-transform: uppercase;',
      '  background: var(--bg-header, rgba(255, 255, 255, 0.06));',
      '  border: 1px solid var(--border-color, #3a3a3a);',
      '  color: var(--text-muted, #9a9a9a);',
      '}',
      '.palette-badge-recent {',
      '  border-color: var(--accent-primary, #3794ff);',
      '  color: var(--accent-primary, #3794ff);',
      '}',
      '.palette-match {',
      '  background: rgba(55, 148, 255, 0.25);',
      '  color: var(--text-primary, #ffffff);',
      '  border-radius: 2px;',
      '  padding: 0 1px;',
      '  font-weight: 600;',
      '}',
      '.palette-status-bar {',
      '  display: flex;',
      '  align-items: center;',
      '  justify-content: space-between;',
      '  padding: 6px 14px;',
      '  border-top: 1px solid var(--border-color, #333);',
      '  background: var(--bg-header, #1c1c1c);',
      '  color: var(--text-muted, #9a9a9a);',
      '  font-size: 11px;',
      '}',
      '.palette-empty-state {',
      '  display: none;',
      '  flex-direction: column;',
      '  align-items: center;',
      '  gap: 8px;',
      '  padding: 24px 16px;',
      '  text-align: center;',
      '  color: var(--text-muted, #9a9a9a);',
      '  font-size: 13px;',
      '}',
      '.palette-empty-state.visible {',
      '  display: flex;',
      '}',
      '.palette-reset-btn {',
      '  padding: 5px 12px;',
      '  border-radius: 4px;',
      '  border: 1px solid var(--border-color, #444);',
      '  background: var(--bg-header, #252525);',
      '  color: var(--text-primary, #f0f0f0);',
      '  font-size: 12px;',
      '  cursor: pointer;',
      '}',
      '.palette-reset-btn:hover {',
      '  background: var(--bg-hover, rgba(255, 255, 255, 0.1));',
      '}',
      '@media (prefers-reduced-motion: reduce) {',
      '  #command-palette, .palette-container, .palette-chip, .palette-item {',
      '    animation: none !important;',
      '    transition: none !important;',
      '  }',
      '}'
    ].join('\n');
    document.head.appendChild(style);
  }

  var palette = {
    el: null,
    container: null,
    input: null,
    results: null,
    facetsBar: null,
    emptyStateEl: null,
    statusCountEl: null,
    selectedIndex: 0,
    activeCategory: 'all',
    items: [],
    recentCommands: [],
    previouslyFocusedElement: null,
    isOpen: false,

    init: function() {
      this.el = document.getElementById('command-palette');
      this.input = document.getElementById('palette-input');
      this.results = document.getElementById('palette-results');
      if (!this.el || !this.input || !this.results) {
        return;
      }

      injectPaletteStyles();
      this.container = this.el.querySelector('.palette-container') || this.el;
      this.loadRecentCommands();
      this.setupAccessibility();
      this.buildFacetsAndFooter();

      // Snapshot original static items so categories & labels remain deterministic.
      Array.from(this.results.querySelectorAll('.palette-item')).forEach(function(item, idx) {
        if (!item.dataset.label) {
          item.dataset.label = item.textContent.trim();
        }
        if (!item.dataset.category) {
          item.dataset.category = inferCommandCategory(item.dataset.action);
        }
        if (!item.dataset.staticOrder) {
          item.dataset.staticOrder = String(idx);
        }
      });

      this.input.addEventListener('input', () => this.filter());
      this.el.addEventListener('keydown', (e) => this.handleDialogKey(e));
      this.el.addEventListener('click', (e) => {
        if (e.target === this.el) this.hide();
      });
      this.results.addEventListener('click', (e) => {
        var item = e.target.closest('.palette-item');
        if (!item) return;
        this.execute(item.dataset.action, item.dataset.arg || '', item.dataset.label || item.textContent.trim());
      });
      this.refreshItems();
    },

    setupAccessibility: function() {
      this.el.setAttribute('role', 'dialog');
      this.el.setAttribute('aria-modal', 'true');
      this.el.setAttribute('aria-label', 'Command Palette');
      this.el.setAttribute('aria-hidden', 'true');

      this.input.setAttribute('role', 'combobox');
      this.input.setAttribute('aria-autocomplete', 'list');
      this.input.setAttribute('aria-controls', 'palette-results');
      this.input.setAttribute('aria-expanded', 'false');

      this.results.setAttribute('role', 'listbox');
      this.results.setAttribute('aria-label', 'Available commands');
    },

    buildFacetsAndFooter: function() {
      if (!this.container) return;

      if (!document.getElementById('palette-categories')) {
        this.facetsBar = document.createElement('div');
        this.facetsBar.id = 'palette-categories';
        this.facetsBar.className = 'palette-facets';
        this.facetsBar.setAttribute('role', 'toolbar');
        this.facetsBar.setAttribute('aria-label', 'Filter commands by category');

        CATEGORY_DEFS.forEach((cat) => {
          var chip = document.createElement('button');
          chip.type = 'button';
          chip.className = 'palette-chip';
          chip.dataset.category = cat.id;
          chip.setAttribute('aria-pressed', cat.id === this.activeCategory ? 'true' : 'false');

          var labelSpan = document.createElement('span');
          labelSpan.textContent = cat.label;
          var countSpan = document.createElement('span');
          countSpan.className = 'palette-chip-count';
          countSpan.textContent = '0';

          chip.appendChild(labelSpan);
          chip.appendChild(countSpan);
          chip.addEventListener('click', () => {
            this.setCategory(cat.id);
            this.input.focus();
          });
          this.facetsBar.appendChild(chip);
        });

        this.container.insertBefore(this.facetsBar, this.results);
      } else {
        this.facetsBar = document.getElementById('palette-categories');
      }

      if (!document.getElementById('palette-empty-state')) {
        this.emptyStateEl = document.createElement('div');
        this.emptyStateEl.id = 'palette-empty-state';
        this.emptyStateEl.className = 'palette-empty-state';
        this.emptyStateEl.setAttribute('role', 'status');

        var msg = document.createElement('span');
        msg.className = 'palette-empty-message';
        msg.textContent = 'No commands match the current filter.';

        var resetBtn = document.createElement('button');
        resetBtn.type = 'button';
        resetBtn.className = 'palette-reset-btn';
        resetBtn.textContent = 'Reset filter';
        resetBtn.addEventListener('click', () => {
          this.activeCategory = 'all';
          this.input.value = '';
          this.updateCategoryChips();
          this.filter();
          this.input.focus();
        });

        this.emptyStateEl.appendChild(msg);
        this.emptyStateEl.appendChild(resetBtn);
        this.container.appendChild(this.emptyStateEl);
      } else {
        this.emptyStateEl = document.getElementById('palette-empty-state');
      }

      if (!document.getElementById('palette-status-bar')) {
        var statusBar = document.createElement('div');
        statusBar.id = 'palette-status-bar';
        statusBar.className = 'palette-status-bar';

        this.statusCountEl = document.createElement('span');
        this.statusCountEl.className = 'palette-status-count';
        this.statusCountEl.setAttribute('aria-live', 'polite');

        var hintEl = document.createElement('span');
        hintEl.textContent = '↑↓ Navigate · Enter Run · Tab Filter · Esc Close';

        statusBar.appendChild(this.statusCountEl);
        statusBar.appendChild(hintEl);
        this.container.appendChild(statusBar);
      } else {
        this.statusCountEl = document.querySelector('#palette-status-bar .palette-status-count');
      }
    },

    loadRecentCommands: function() {
      try {
        var raw = localStorage.getItem(RECENT_STORAGE_KEY);
        if (!raw) {
          this.recentCommands = [];
          return;
        }
        var parsed = JSON.parse(raw);
        this.recentCommands = Array.isArray(parsed)
          ? parsed.slice(0, MAX_RECENT_COMMANDS)
          : [];
      } catch (e) {
        this.recentCommands = [];
      }
    },

    saveRecentCommands: function() {
      try {
        localStorage.setItem(RECENT_STORAGE_KEY, JSON.stringify(this.recentCommands));
      } catch (e) {
        // Ignore quota / private browsing storage failures.
      }
    },

    getRecentRankMap: function() {
      var map = {};
      for (var i = 0; i < this.recentCommands.length; i++) {
        var rec = this.recentCommands[i];
        if (rec && rec.action) {
          map[commandKey(rec.action, rec.arg || '')] = i;
        }
      }
      return map;
    },

    setCategory: function(categoryId) {
      this.activeCategory = categoryId || 'all';
      this.updateCategoryChips();
      this.filter();
    },

    refreshItems: function() {
      this.items = Array.from(this.results.querySelectorAll('.palette-item'));
      this.items.forEach(function(item, index) {
        item.setAttribute('role', 'option');
        if (!item.id) {
          item.id = 'palette-option-' + index;
        }
        if (!item.dataset.label) {
          item.dataset.label = item.textContent.trim();
        }
        if (!item.dataset.category) {
          item.dataset.category = inferCommandCategory(item.dataset.action);
        }
      });
    },

    getFallbackEditors: function() {
      return [
        { name: 'Overworld' },
        { name: 'Dungeon' },
        { name: 'Graphics' },
        { name: 'Palette' },
        { name: 'Sprite' },
        { name: 'Screen' },
        { name: 'Assembly' },
        { name: 'Music' },
        { name: 'Message' },
        { name: 'Hex' },
        { name: 'Settings' }
      ];
    },

    getAvailableEditors: function() {
      if (typeof getAvailableEditorsForShell === 'function') {
        return getAvailableEditorsForShell();
      }

      var control = window.yaze && window.yaze.control ? window.yaze.control : null;
      if (control && typeof control.getAvailableEditors === 'function') {
        try {
          var editors = control.getAvailableEditors();
          if (Array.isArray(editors) && editors.length > 0) {
            return editors;
          }
        } catch (e) {
          console.warn('Failed to query editors for palette:', e);
        }
      }

      return this.getFallbackEditors();
    },

    getAvailableWindows: function() {
      var control = window.yaze && window.yaze.control ? window.yaze.control : null;
      if (control && typeof control.getAvailableWindows === 'function') {
        try {
          var windows = control.getAvailableWindows();
          if (Array.isArray(windows)) {
            return windows.filter(function(windowInfo) {
              return windowInfo && windowInfo.id && windowInfo.display_name &&
                     windowInfo.enabled !== false;
            });
          }
        } catch (e) {
          console.warn('Failed to query windows for palette:', e);
        }
      }
      return [];
    },

    removeDynamicItems: function() {
      this.results.querySelectorAll('.palette-item[data-dynamic="true"]').forEach(function(item) {
        item.remove();
      });
    },

    appendDynamicItem: function(label, action, arg, category) {
      var item = document.createElement('div');
      item.className = 'palette-item';
      item.dataset.dynamic = 'true';
      item.dataset.action = action;
      item.dataset.label = label;
      item.dataset.category = category || inferCommandCategory(action);
      if (arg) {
        item.dataset.arg = arg;
      }
      item.textContent = label;
      this.results.appendChild(item);
    },

    refreshDynamicItems: function() {
      this.removeDynamicItems();

      this.getAvailableEditors().forEach((editor) => {
        if (!editor || !editor.name) return;
        this.appendDynamicItem('Editor: ' + editor.name, 'editor-switch', editor.name, 'editor');
      });

      this.getAvailableWindows().forEach((windowInfo) => {
        var prefix = windowInfo.visible ? 'Window: Focus ' : 'Window: Show ';
        this.appendDynamicItem(prefix + windowInfo.display_name,
            'window-open', windowInfo.id, 'view');
      });

      this.refreshItems();
      this.reorderWithRecents();
    },

    reorderWithRecents: function() {
      var recentRanks = this.getRecentRankMap();
      var ordered = this.items.slice().sort(function(a, b) {
        var keyA = commandKey(a.dataset.action, a.dataset.arg || '');
        var keyB = commandKey(b.dataset.action, b.dataset.arg || '');
        var rankA = Object.prototype.hasOwnProperty.call(recentRanks, keyA)
          ? recentRanks[keyA] : Number.MAX_SAFE_INTEGER;
        var rankB = Object.prototype.hasOwnProperty.call(recentRanks, keyB)
          ? recentRanks[keyB] : Number.MAX_SAFE_INTEGER;
        if (rankA !== rankB) {
          return rankA - rankB;
        }
        return 0;
      });

      ordered.forEach((item, idx) => {
        item.id = 'palette-option-' + idx;
        this.results.appendChild(item);
      });
      this.items = ordered;
    },

    renderItemContent: function(item, query, isRecent) {
      var label = item.dataset.label || item.textContent.trim();
      var category = item.dataset.category || inferCommandCategory(item.dataset.action);

      item.textContent = '';

      var labelWrap = document.createElement('span');
      labelWrap.className = 'palette-item-label';
      var segments = computeHighlightSegments(label, query);
      segments.forEach(function(seg) {
        if (seg.match) {
          var mark = document.createElement('mark');
          mark.className = 'palette-match';
          mark.textContent = seg.text;
          labelWrap.appendChild(mark);
        } else {
          labelWrap.appendChild(document.createTextNode(seg.text));
        }
      });

      var meta = document.createElement('span');
      meta.className = 'palette-item-meta';

      if (isRecent) {
        var recentBadge = document.createElement('span');
        recentBadge.className = 'palette-badge palette-badge-recent';
        recentBadge.textContent = 'Recent';
        meta.appendChild(recentBadge);
      }

      var catBadge = document.createElement('span');
      catBadge.className = 'palette-badge';
      catBadge.textContent = CATEGORY_LABELS[category] || category;
      meta.appendChild(catBadge);

      item.appendChild(labelWrap);
      item.appendChild(meta);
    },

    updateCategoryChips: function() {
      if (!this.facetsBar) return;
      var query = (this.input ? this.input.value : '').trim().toLowerCase();
      var recentRanks = this.getRecentRankMap();
      var counts = { all: 0, recent: 0 };

      this.items.forEach(function(item) {
        var label = (item.dataset.label || '').toLowerCase();
        var cat = item.dataset.category || 'view';
        var matchesQuery = !query || label.indexOf(query) !== -1 || cat.indexOf(query) !== -1;
        if (!matchesQuery) return;
        counts.all += 1;
        counts[cat] = (counts[cat] || 0) + 1;
        var key = commandKey(item.dataset.action, item.dataset.arg || '');
        if (Object.prototype.hasOwnProperty.call(recentRanks, key)) {
          counts.recent += 1;
        }
      });

      // If user is on Recent with 0 recents, fall back cleanly to All.
      if (this.activeCategory === 'recent' && counts.recent === 0) {
        this.activeCategory = 'all';
      }

      this.facetsBar.querySelectorAll('.palette-chip').forEach((chip) => {
        var catId = chip.dataset.category;
        var count = counts[catId] || 0;
        var countEl = chip.querySelector('.palette-chip-count');
        if (countEl) {
          countEl.textContent = String(count);
        }
        // Hide Recent chip when no recent commands exist yet.
        if (catId === 'recent') {
          chip.style.display = this.recentCommands.length > 0 ? '' : 'none';
        }
        chip.setAttribute('aria-pressed', catId === this.activeCategory ? 'true' : 'false');
      });
    },

    getFocusableElements: function() {
      if (!this.el) return [];
      var nodes = this.el.querySelectorAll(
        'input:not([disabled]), button:not([disabled]), [tabindex]:not([tabindex="-1"])'
      );
      return Array.prototype.filter.call(nodes, function(node) {
        return node.offsetParent !== null && node.style.display !== 'none';
      });
    },

    restoreFocus: function() {
      var prev = this.previouslyFocusedElement;
      this.previouslyFocusedElement = null;
      if (prev && prev !== document.body && document.contains(prev) &&
          typeof prev.focus === 'function') {
        try {
          prev.focus();
          return;
        } catch (e) {
          // Fall through to canvas focus.
        }
      }
      var canvas = document.getElementById('canvas');
      if (canvas && typeof canvas.focus === 'function') {
        try {
          canvas.focus();
        } catch (e) {
          // Ignore focus errors.
        }
      }
    },

    show: function() {
      if (!this.el || !this.input) return;
      if (!this.isOpen) {
        this.previouslyFocusedElement = document.activeElement;
      }
      this.isOpen = true;
      this.activeCategory = 'all';
      this.el.style.display = 'flex';
      this.el.setAttribute('aria-hidden', 'false');
      this.input.setAttribute('aria-expanded', 'true');
      this.refreshDynamicItems();
      this.input.value = '';
      this.filter();
      this.input.focus();
    },

    hide: function(options) {
      if (!this.el) return;
      var shouldRestore = !options || options.restoreFocus !== false;
      this.isOpen = false;
      this.el.style.display = 'none';
      this.el.setAttribute('aria-hidden', 'true');
      if (this.input) {
        this.input.setAttribute('aria-expanded', 'false');
        this.input.removeAttribute('aria-activedescendant');
      }
      if (shouldRestore) {
        this.restoreFocus();
      } else {
        this.previouslyFocusedElement = null;
      }
    },

    filter: function() {
      var rawQuery = this.input ? this.input.value : '';
      var query = rawQuery.trim().toLowerCase();
      var recentRanks = this.getRecentRankMap();

      this.updateCategoryChips();

      var visibleCount = 0;
      this.items.forEach((item) => {
        var label = item.dataset.label || '';
        var cat = item.dataset.category || 'view';
        var key = commandKey(item.dataset.action, item.dataset.arg || '');
        var isRecent = Object.prototype.hasOwnProperty.call(recentRanks, key);

        var matchesQuery = !query ||
          label.toLowerCase().indexOf(query) !== -1 ||
          cat.indexOf(query) !== -1;
        var matchesCategory = this.activeCategory === 'all' ||
          (this.activeCategory === 'recent' ? isRecent : cat === this.activeCategory);
        var match = matchesQuery && matchesCategory;

        item.classList.toggle('hidden', !match);
        if (match) {
          visibleCount += 1;
          this.renderItemContent(item, rawQuery.trim(), isRecent);
        }
      });

      if (this.emptyStateEl) {
        this.emptyStateEl.classList.toggle('visible', visibleCount === 0);
        var msg = this.emptyStateEl.querySelector('.palette-empty-message');
        if (msg) {
          msg.textContent = query
            ? 'No commands match "' + rawQuery.trim() + '".'
            : 'No commands in this category.';
        }
      }

      if (this.statusCountEl) {
        this.statusCountEl.textContent = visibleCount === this.items.length
          ? visibleCount + ' commands'
          : visibleCount + ' of ' + this.items.length + ' commands';
      }

      this.selectedIndex = visibleCount > 0 ? 0 : -1;
      this.updateSelection();
    },

    updateSelection: function() {
      var visible = this.items.filter(function(i) {
        return !i.classList.contains('hidden');
      });
      if (visible.length === 0) {
        this.selectedIndex = -1;
        if (this.input) {
          this.input.removeAttribute('aria-activedescendant');
        }
        return;
      }
      if (this.selectedIndex < 0) {
        this.selectedIndex = 0;
      } else if (this.selectedIndex >= visible.length) {
        this.selectedIndex = visible.length - 1;
      }

      visible.forEach((item, i) => {
        var isSelected = i === this.selectedIndex;
        item.classList.toggle('selected', isSelected);
        item.setAttribute('aria-selected', isSelected ? 'true' : 'false');
        if (isSelected) {
          if (this.input && item.id) {
            this.input.setAttribute('aria-activedescendant', item.id);
          }
          if (typeof item.scrollIntoView === 'function') {
            item.scrollIntoView({ block: 'nearest' });
          }
        }
      });
    },

    handleDialogKey: function(e) {
      if (!this.isOpen) return;

      // Focus trap for Tab / Shift+Tab inside the modal dialog.
      if (e.key === 'Tab') {
        var focusables = this.getFocusableElements();
        if (focusables.length > 0) {
          var first = focusables[0];
          var last = focusables[focusables.length - 1];
          if (e.shiftKey) {
            if (document.activeElement === first || !this.el.contains(document.activeElement)) {
              e.preventDefault();
              last.focus();
            }
          } else if (document.activeElement === last || !this.el.contains(document.activeElement)) {
            e.preventDefault();
            first.focus();
          }
        }
        return;
      }

      if (e.key === 'Escape') {
        e.preventDefault();
        e.stopPropagation();
        this.hide();
        return;
      }

      if (e.target === this.input) {
        this.handleKey(e);
      }
    },

    handleKey: function(e) {
      var visible = this.items.filter(function(i) {
        return !i.classList.contains('hidden');
      });
      if (e.key === 'ArrowDown' || (e.ctrlKey && e.key === 'n')) {
        e.preventDefault();
        if (visible.length > 0) {
          this.selectedIndex = (this.selectedIndex + 1) % visible.length;
          this.updateSelection();
        }
      } else if (e.key === 'ArrowUp' || (e.ctrlKey && e.key === 'p')) {
        e.preventDefault();
        if (visible.length > 0) {
          this.selectedIndex = this.selectedIndex <= 0
            ? visible.length - 1
            : this.selectedIndex - 1;
          this.updateSelection();
        }
      } else if (e.key === 'Enter') {
        e.preventDefault();
        if (this.selectedIndex >= 0 && visible[this.selectedIndex]) {
          var selectedItem = visible[this.selectedIndex];
          this.execute(
            selectedItem.dataset.action,
            selectedItem.dataset.arg || '',
            selectedItem.dataset.label || selectedItem.textContent.trim()
          );
        }
      }
    },

    execute: function(action, arg, label) {
      if (action) {
        this.recentCommands = recordRecentCommand(
          this.recentCommands,
          { action: action, arg: arg || '', label: label || action },
          MAX_RECENT_COMMANDS
        );
        this.saveRecentCommands();
      }
      // Restore prior focus first so any action that opens its own dialog/input
      // cleanly takes focus afterward, while non-modal actions return focus.
      this.hide({ restoreFocus: true });
      switch (action) {
        case 'open-rom': document.getElementById('rom-input').click(); break;
        case 'save': saveRom(false); break;
        case 'download-rom': saveRom(true); break;
        case 'settings': showSettings(); break;
        case 'fullscreen': window.toggleFullscreen(); break;
        case 'terminal': toggleTerminal(); break;
        case 'collab': toggleCollabConsole(); break;
        case 'shortcuts': showShortcuts(); break;
        case 'theme-default': setTheme('default'); break;
        case 'theme-halext': setTheme('halext'); break;
        case 'docs': window.open('./docs/', '_blank'); break;
        case 'about': showAbout(); break;
        case 'file-manager': fileManager.show(); break;
        // Emulator
        case 'emulator-show': triggerEmulatorAction('show'); break;
        case 'emulator-run': triggerEmulatorAction('run'); break;
        case 'emulator-pause': triggerEmulatorAction('pause'); break;
        case 'emulator-reset': triggerEmulatorAction('reset'); break;
        // AI Tools
        case 'ai-app-state': aiTools.getAppState(); break;
        case 'ai-editor-state': aiTools.getEditorState(); break;
        case 'ai-api-ref': aiTools.dumpAPIReference(); break;
        case 'editor-switch':
          if (arg) switchToEditor(arg);
          break;
        case 'window-open':
          if (window.yaze && window.yaze.control && typeof window.yaze.control.openWindow === 'function') {
            window.yaze.control.openWindow(arg);
          } else if (window.showYazeToast) {
            window.showYazeToast('Window API not ready yet', 'warning');
          }
          break;
      }
    }
  };

  var paletteUtils = {
    isEditableTarget: isEditableTarget,
    inferCommandCategory: inferCommandCategory,
    computeHighlightSegments: computeHighlightSegments,
    recordRecentCommand: recordRecentCommand,
    commandKey: commandKey,
    CATEGORY_DEFS: CATEGORY_DEFS
  };

  if (root) {
    root.palette = palette;
    root.yazePaletteUtils = paletteUtils;
  }

  if (typeof module !== 'undefined' && module.exports) {
    module.exports = {
      palette: palette,
      utils: paletteUtils
    };
  }

  if (typeof document !== 'undefined') {
    document.addEventListener('DOMContentLoaded', function() {
      palette.init();
    });

    // Global keyboard shortcut (Ctrl/Cmd+K) gated against editable inputs.
    document.addEventListener('keydown', function(e) {
      if ((e.ctrlKey || e.metaKey) && !e.altKey && !e.shiftKey &&
          e.key && e.key.toLowerCase() === 'k') {
        if (palette.isOpen) {
          e.preventDefault();
          palette.hide();
          return;
        }
        if (isEditableTarget(e.target) || isEditableTarget(document.activeElement)) {
          return;
        }
        e.preventDefault();
        palette.show();
      }
    });
  }
})(typeof window !== 'undefined' ? window : null);
