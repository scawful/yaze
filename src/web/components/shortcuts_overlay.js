/**
 * @fileoverview Web-specific keyboard shortcut handling for yaze WASM
 * Provides browser-side keyboard event handling, mode-safe shortcut gating,
 * and an accessible HTML overlay with focus trapping, category filter chips,
 * and substring match highlighting.
 *
 * Works in coordination with the C++ KeyboardShortcuts class.
 */

(function(root) {
  'use strict';

  // Track if the overlay is currently visible (synced with C++ side)
  let overlayVisible = false;
  let activeCategory = 'all';
  let previouslyFocusedElement = null;

  // List of shortcuts to prevent browser defaults for
  const preventDefaultShortcuts = [
    { key: 's', ctrl: true, shift: false, alt: false },   // Save
    { key: 'o', ctrl: true, shift: false, alt: false },   // Open
    { key: 'w', ctrl: true, shift: false, alt: false },   // Close tab
    { key: 'f', ctrl: true, shift: false, alt: false },   // Find
    { key: 'g', ctrl: true, shift: false, alt: false },   // Find next (some browsers)
    { key: 'p', ctrl: true, shift: false, alt: false },   // Print
    { key: 'z', ctrl: true, shift: false, alt: false },   // Undo
    { key: 'y', ctrl: true, shift: false, alt: false },   // Redo
    { key: 'z', ctrl: true, shift: true, alt: false },    // Redo (alt)
    { key: '+', ctrl: true, shift: false, alt: false },   // Zoom in
    { key: '=', ctrl: true, shift: false, alt: false },   // Zoom in (no shift)
    { key: '-', ctrl: true, shift: false, alt: false },   // Zoom out
    { key: '0', ctrl: true, shift: false, alt: false },   // Reset zoom
    { key: 'F11', ctrl: false, shift: false, alt: false }, // Fullscreen
  ];

  /**
   * Pure helper: check whether a target is an editable text element.
   * Prevents web keyboard shortcuts from firing while typing (mode errors).
   * @param {EventTarget|null} target
   * @returns {boolean}
   */
  function isEditableTarget(target) {
    if (!target || typeof target !== 'object') {
      return false;
    }
    const tag = target.tagName ? String(target.tagName).toUpperCase() : '';
    if (tag === 'INPUT' || tag === 'TEXTAREA' || tag === 'SELECT') {
      return true;
    }
    if (target.isContentEditable === true) {
      return true;
    }
    if (typeof target.getAttribute === 'function') {
      const role = target.getAttribute('role');
      if (role === 'textbox' || role === 'searchbox' || role === 'combobox') {
        return true;
      }
      const ce = target.getAttribute('contenteditable');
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
   * Check if a keyboard event matches a shortcut definition
   * @param {KeyboardEvent} event
   * @param {Object} shortcut
   * @returns {boolean}
   */
  function matchesShortcut(event, shortcut) {
    const key = String(event.key || '').toLowerCase();
    const ctrl = Boolean(event.ctrlKey || event.metaKey); // Support Cmd on macOS
    const shift = Boolean(event.shiftKey);
    const alt = Boolean(event.altKey);

    return key === shortcut.key.toLowerCase() &&
           ctrl === shortcut.ctrl &&
           shift === shortcut.shift &&
           alt === shortcut.alt;
  }

  /**
   * Pure helper: split text into non-matching and matching segments for safe DOM highlighting.
   * @param {string} text
   * @param {string} query
   * @returns {Array<{text: string, match: boolean}>}
   */
  function computeHighlightSegments(text, query) {
    const source = String(text || '');
    const needle = String(query || '').trim();
    if (!needle) {
      return [{ text: source, match: false }];
    }
    const lowerSource = source.toLowerCase();
    const lowerNeedle = needle.toLowerCase();
    const segments = [];
    let cursor = 0;
    let index = lowerSource.indexOf(lowerNeedle, cursor);
    while (index !== -1) {
      if (index > cursor) {
        segments.push({ text: source.slice(cursor, index), match: false });
      }
      segments.push({ text: source.slice(index, index + needle.length), match: true });
      cursor = index + needle.length;
      index = lowerSource.indexOf(lowerNeedle, cursor);
    }
    if (cursor < source.length) {
      segments.push({ text: source.slice(cursor), match: false });
    }
    return segments.length > 0 ? segments : [{ text: source, match: false }];
  }

  function getShortcutCategories(ctrlKey) {
    const mod = ctrlKey || 'Ctrl';
    return [
      {
        id: 'file',
        name: 'File',
        shortcuts: [
          { keys: `${mod}+O`, description: 'Open ROM/Project' },
          { keys: `${mod}+S`, description: 'Save' },
          { keys: `${mod}+Shift+S`, description: 'Save As...' },
          { keys: `${mod}+W`, description: 'Close' },
        ]
      },
      {
        id: 'edit',
        name: 'Edit',
        shortcuts: [
          { keys: `${mod}+Z`, description: 'Undo' },
          { keys: `${mod}+Y`, description: 'Redo' },
          { keys: `${mod}+C`, description: 'Copy' },
          { keys: `${mod}+V`, description: 'Paste' },
          { keys: `${mod}+X`, description: 'Cut' },
          { keys: `${mod}+F`, description: 'Find' },
        ]
      },
      {
        id: 'view',
        name: 'View',
        shortcuts: [
          { keys: 'F11', description: 'Toggle Fullscreen' },
          { keys: `${mod}+G`, description: 'Toggle Grid' },
          { keys: `${mod}++`, description: 'Zoom In' },
          { keys: `${mod}+-`, description: 'Zoom Out' },
          { keys: `${mod}+0`, description: 'Reset Zoom' },
        ]
      },
      {
        id: 'navigation',
        name: 'Navigation',
        shortcuts: [
          { keys: 'Home', description: 'Go to First' },
          { keys: 'End', description: 'Go to Last' },
          { keys: 'Page Up', description: 'Previous' },
          { keys: 'Page Down', description: 'Next' },
          { keys: 'Arrow Keys', description: 'Move Selection' },
        ]
      },
      {
        id: 'emulator',
        name: 'Emulator',
        shortcuts: [
          { keys: 'Space', description: 'Play/Pause' },
          { keys: `${mod}+R`, description: 'Reset' },
          { keys: 'F', description: 'Step Frame' },
        ]
      },
    ];
  }

  /**
   * Pure helper: filter shortcut catalog by category and search query.
   * @param {Array} categories
   * @param {string} categoryId
   * @param {string} query
   * @returns {{categories: Array, visibleCount: number, totalCount: number}}
   */
  function filterShortcutCatalog(categories, categoryId, query) {
    const activeCat = String(categoryId || 'all').toLowerCase();
    const needle = String(query || '').trim().toLowerCase();
    let totalCount = 0;
    let visibleCount = 0;
    const filteredCategories = [];

    for (const cat of categories) {
      totalCount += cat.shortcuts.length;
      if (activeCat !== 'all' && cat.id !== activeCat) {
        continue;
      }
      const matching = cat.shortcuts.filter(function(shortcut) {
        if (!needle) return true;
        const hay = `${shortcut.description} ${shortcut.keys} ${cat.name}`.toLowerCase();
        return hay.indexOf(needle) !== -1;
      });
      if (matching.length > 0) {
        visibleCount += matching.length;
        filteredCategories.push({
          id: cat.id,
          name: cat.name,
          shortcuts: matching
        });
      }
    }

    return {
      categories: filteredCategories,
      visibleCount: visibleCount,
      totalCount: totalCount
    };
  }

  function getOverlayFocusableElements(overlay) {
    if (!overlay) return [];
    const nodes = overlay.querySelectorAll(
      'button:not([disabled]), input:not([disabled]), [tabindex]:not([tabindex="-1"])'
    );
    return Array.prototype.filter.call(nodes, function(node) {
      return node.offsetParent !== null && node.style.display !== 'none';
    });
  }

  function restoreFocus() {
    const prev = previouslyFocusedElement;
    previouslyFocusedElement = null;
    if (prev && prev !== document.body && document.contains(prev) &&
        typeof prev.focus === 'function') {
      try {
        prev.focus();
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

  /**
   * Handle keydown events to prevent browser defaults and manage overlay focus.
   * @param {KeyboardEvent} event
   */
  function handleKeyDown(event) {
    // Allow Escape to close the shortcuts overlay even while focused in its search input.
    if (overlayVisible && event.key === 'Escape') {
      event.preventDefault();
      event.stopPropagation();
      hideHTMLOverlay();
      return;
    }

    // While overlay is open, keep Tab focus trapped inside the modal and avoid
    // triggering canvas/global browser-default blocks.
    if (overlayVisible) {
      if (event.key === 'Tab') {
        const overlay = document.getElementById('yaze-shortcuts-overlay');
        const focusables = getOverlayFocusableElements(overlay);
        if (focusables.length > 0) {
          const first = focusables[0];
          const last = focusables[focusables.length - 1];
          if (event.shiftKey) {
            if (document.activeElement === first || !overlay.contains(document.activeElement)) {
              event.preventDefault();
              last.focus();
            }
          } else if (document.activeElement === last || !overlay.contains(document.activeElement)) {
            event.preventDefault();
            first.focus();
          }
        }
      }
      return;
    }

    // Strictly gate global shortcuts against editable inputs (mode errors).
    if (isEditableTarget(event.target) || isEditableTarget(document.activeElement)) {
      return;
    }

    // Check if we should prevent this shortcut
    for (const shortcut of preventDefaultShortcuts) {
      if (matchesShortcut(event, shortcut)) {
        event.preventDefault();
        event.stopPropagation();
        return;
      }
    }

    // Handle '?' key to toggle overlay (ignoring modified chords like Ctrl+?)
    if (!event.ctrlKey && !event.metaKey && !event.altKey &&
        (event.key === '?' || (event.key === '/' && event.shiftKey))) {
      // The C++ side handles the actual toggle on desktop; show HTML overlay on touch devices
      if (isTouchDevice()) {
        toggleHTMLOverlay();
        event.preventDefault();
      }
    }
  }

  /**
   * Check if the current device supports touch
   * @returns {boolean}
   */
  function isTouchDevice() {
    if (typeof window === 'undefined' || typeof navigator === 'undefined') {
      return false;
    }
    return ('ontouchstart' in window) ||
           (navigator.maxTouchPoints > 0) ||
           (navigator.msMaxTouchPoints > 0);
  }

  function renderHighlightedText(container, text, query) {
    container.textContent = '';
    const segments = computeHighlightSegments(text, query);
    segments.forEach(function(seg) {
      if (seg.match) {
        const mark = document.createElement('mark');
        mark.className = 'yaze-shortcut-match';
        mark.textContent = seg.text;
        container.appendChild(mark);
      } else {
        container.appendChild(document.createTextNode(seg.text));
      }
    });
  }

  /**
   * Create and show the HTML shortcuts overlay
   */
  function showHTMLOverlay() {
    if (!overlayVisible) {
      previouslyFocusedElement = document.activeElement;
    }

    let overlay = document.getElementById('yaze-shortcuts-overlay');
    if (overlay) {
      overlay.style.display = 'flex';
      overlay.setAttribute('aria-hidden', 'false');
      overlayVisible = true;
      activeCategory = 'all';
      const searchInput = overlay.querySelector('#yaze-shortcuts-search-input');
      if (searchInput) {
        searchInput.value = '';
        filterShortcuts('');
        searchInput.focus();
      }
      notifyOverlayState(true);
      return;
    }

    const isMac = typeof navigator !== 'undefined' &&
      navigator.platform && navigator.platform.toUpperCase().indexOf('MAC') >= 0;
    const ctrlKey = isMac ? 'Cmd' : 'Ctrl';
    const categories = getShortcutCategories(ctrlKey);

    overlay = document.createElement('div');
    overlay.id = 'yaze-shortcuts-overlay';
    overlay.className = 'yaze-shortcuts-overlay';
    overlay.setAttribute('aria-hidden', 'false');
    overlay.innerHTML = `
      <div class="yaze-shortcuts-modal" role="dialog" aria-modal="true" aria-labelledby="yaze-shortcuts-title">
        <div class="yaze-shortcuts-header">
          <h2 id="yaze-shortcuts-title">Keyboard Shortcuts</h2>
          <button type="button" class="yaze-shortcuts-close" aria-label="Close keyboard shortcuts">&times;</button>
        </div>
        <div class="yaze-shortcuts-search">
          <input type="text" placeholder="Search shortcuts or keys..." id="yaze-shortcuts-search-input" aria-label="Search keyboard shortcuts" autocomplete="off">
          <div class="yaze-shortcuts-chips" role="toolbar" aria-label="Filter shortcuts by category">
            ${generateCategoryChipsHTML(categories)}
          </div>
          <div class="yaze-shortcuts-meta">
            <span class="yaze-shortcuts-count" aria-live="polite"></span>
          </div>
        </div>
        <div class="yaze-shortcuts-content">
          ${generateShortcutsHTML(categories)}
          <div class="yaze-shortcuts-empty" role="status" style="display: none;">
            <span class="yaze-shortcuts-empty-msg">No shortcuts match your filter.</span>
            <button type="button" class="yaze-shortcuts-reset">Clear filters</button>
          </div>
        </div>
        <div class="yaze-shortcuts-footer">
          <span>Press <kbd>?</kbd> to toggle | <kbd>Tab</kbd> to navigate | <kbd>Esc</kbd> to close</span>
        </div>
      </div>
    `;

    document.body.appendChild(overlay);
    overlayVisible = true;
    activeCategory = 'all';

    // Event listeners
    overlay.querySelector('.yaze-shortcuts-close').addEventListener('click', hideHTMLOverlay);
    overlay.addEventListener('click', function(e) {
      if (e.target === overlay) {
        hideHTMLOverlay();
      }
    });

    // Category chip handlers
    overlay.querySelectorAll('.yaze-shortcuts-chip').forEach(function(chip) {
      chip.addEventListener('click', function() {
        activeCategory = chip.dataset.category || 'all';
        const input = overlay.querySelector('#yaze-shortcuts-search-input');
        filterShortcuts(input ? input.value : '');
      });
    });

    // Reset filter button
    const resetBtn = overlay.querySelector('.yaze-shortcuts-reset');
    if (resetBtn) {
      resetBtn.addEventListener('click', function() {
        activeCategory = 'all';
        const input = overlay.querySelector('#yaze-shortcuts-search-input');
        if (input) {
          input.value = '';
          input.focus();
        }
        filterShortcuts('');
      });
    }

    // Search functionality
    const searchInput = overlay.querySelector('#yaze-shortcuts-search-input');
    searchInput.addEventListener('input', function(e) {
      filterShortcuts(e.target.value);
    });

    filterShortcuts('');
    searchInput.focus();
    notifyOverlayState(true);
  }

  /**
   * Hide the HTML shortcuts overlay and restore prior focus
   */
  function hideHTMLOverlay() {
    const overlay = document.getElementById('yaze-shortcuts-overlay');
    if (overlay) {
      overlay.style.display = 'none';
      overlay.setAttribute('aria-hidden', 'true');
    }
    if (overlayVisible) {
      overlayVisible = false;
      notifyOverlayState(false);
      restoreFocus();
    }
  }

  /**
   * Toggle the HTML shortcuts overlay
   */
  function toggleHTMLOverlay() {
    if (overlayVisible) {
      hideHTMLOverlay();
    } else {
      showHTMLOverlay();
    }
  }

  function generateCategoryChipsHTML(categories) {
    let total = 0;
    for (const cat of categories) {
      total += cat.shortcuts.length;
    }
    let html = `<button type="button" class="yaze-shortcuts-chip" data-category="all" aria-pressed="true">All <span class="yaze-shortcuts-chip-count">${total}</span></button>`;
    for (const cat of categories) {
      html += `<button type="button" class="yaze-shortcuts-chip" data-category="${cat.id}" aria-pressed="false">${cat.name} <span class="yaze-shortcuts-chip-count">${cat.shortcuts.length}</span></button>`;
    }
    return html;
  }

  /**
   * Generate HTML for shortcuts (static fallback when C++ data isn't available)
   * @param {Array} [categoriesArg]
   * @returns {string}
   */
  function generateShortcutsHTML(categoriesArg) {
    const isMac = typeof navigator !== 'undefined' &&
      navigator.platform && navigator.platform.toUpperCase().indexOf('MAC') >= 0;
    const ctrlKey = isMac ? 'Cmd' : 'Ctrl';
    const categories = categoriesArg || getShortcutCategories(ctrlKey);

    let html = '';
    for (const category of categories) {
      html += `
        <div class="yaze-shortcuts-category" data-category="${category.id}">
          <h3 class="yaze-shortcuts-category-header">${category.name}</h3>
          <div class="yaze-shortcuts-list">
      `;
      for (const shortcut of category.shortcuts) {
        html += `
          <div class="yaze-shortcut-row" data-category="${category.id}" data-description="${shortcut.description}" data-keys="${shortcut.keys}" data-searchable="${shortcut.description.toLowerCase()} ${shortcut.keys.toLowerCase()} ${category.name.toLowerCase()}">
            <span class="yaze-shortcut-keys">${formatKeys(shortcut.keys)}</span>
            <span class="yaze-shortcut-description">${shortcut.description}</span>
          </div>
        `;
      }
      html += `
          </div>
        </div>
      `;
    }
    return html;
  }

  /**
   * Format key combination for display with keyboard styling
   * @param {string} keys
   * @returns {string}
   */
  function formatKeys(keys) {
    // Handle trailing '+' (e.g. 'Ctrl++') cleanly without empty kbd tokens.
    const normalized = String(keys || '').replace(/\+\+$/, '+Plus');
    return normalized.split('+').map(function(key) {
      const display = key === 'Plus' ? '+' : key.trim();
      return `<kbd>${display}</kbd>`;
    }).join(' + ');
  }

  /**
   * Filter shortcuts based on active category chip and search query,
   * updating match highlights, chip counts, and live result count.
   * @param {string} query
   */
  function filterShortcuts(query) {
    const overlay = document.getElementById('yaze-shortcuts-overlay');
    if (!overlay) return;

    const rows = overlay.querySelectorAll('.yaze-shortcut-row');
    const categories = overlay.querySelectorAll('.yaze-shortcuts-category');
    const trimmed = String(query || '').trim();
    const lowerQuery = trimmed.toLowerCase();

    const categoryQueryCounts = { all: 0 };
    let visibleCount = 0;
    const totalCount = rows.length;

    rows.forEach(function(row) {
      const rowCat = row.dataset.category || '';
      const searchable = row.dataset.searchable || '';
      const matchesQuery = !lowerQuery || searchable.indexOf(lowerQuery) !== -1;

      if (matchesQuery) {
        categoryQueryCounts.all += 1;
        categoryQueryCounts[rowCat] = (categoryQueryCounts[rowCat] || 0) + 1;
      }

      const matchesCategory = activeCategory === 'all' || rowCat === activeCategory;
      const isVisible = matchesQuery && matchesCategory;
      row.style.display = isVisible ? '' : 'none';

      const descEl = row.querySelector('.yaze-shortcut-description');
      if (descEl) {
        const rawDesc = row.dataset.description || descEl.textContent;
        renderHighlightedText(descEl, rawDesc, trimmed);
      }

      if (isVisible) {
        visibleCount += 1;
      }
    });

    // Hide empty categories
    categories.forEach(function(category) {
      const catId = category.dataset.category || '';
      if (activeCategory !== 'all' && catId !== activeCategory) {
        category.style.display = 'none';
        return;
      }
      const visibleRows = category.querySelectorAll('.yaze-shortcut-row:not([style*="display: none"])');
      category.style.display = visibleRows.length > 0 ? '' : 'none';
    });

    // Update category chips
    overlay.querySelectorAll('.yaze-shortcuts-chip').forEach(function(chip) {
      const catId = chip.dataset.category || 'all';
      chip.setAttribute('aria-pressed', catId === activeCategory ? 'true' : 'false');
      const countEl = chip.querySelector('.yaze-shortcuts-chip-count');
      if (countEl) {
        countEl.textContent = String(categoryQueryCounts[catId] || 0);
      }
    });

    // Update live result count
    const countLabel = overlay.querySelector('.yaze-shortcuts-count');
    if (countLabel) {
      countLabel.textContent = visibleCount === totalCount
        ? `Showing all ${totalCount} shortcuts`
        : `Showing ${visibleCount} of ${totalCount} shortcuts`;
    }

    // Toggle empty state
    const emptyEl = overlay.querySelector('.yaze-shortcuts-empty');
    if (emptyEl) {
      emptyEl.style.display = visibleCount === 0 ? 'flex' : 'none';
      const emptyMsg = emptyEl.querySelector('.yaze-shortcuts-empty-msg');
      if (emptyMsg) {
        emptyMsg.textContent = trimmed
          ? `No shortcuts match "${trimmed}".`
          : 'No shortcuts in this category.';
      }
    }
  }

  /**
   * Notify C++ side about overlay state changes
   * @param {boolean} visible
   */
  function notifyOverlayState(visible) {
    if (typeof window !== 'undefined' && window.Module && window.Module._setShortcutOverlayVisible) {
      window.Module._setShortcutOverlayVisible(visible ? 1 : 0);
    }
  }

  const shortcutsApi = {
    show: function() {
      showHTMLOverlay();
    },
    hide: function() {
      hideHTMLOverlay();
    },
    toggle: function() {
      toggleHTMLOverlay();
    },
    isVisible: function() {
      return overlayVisible;
    },
    // Called from C++ to sync state
    syncState: function(visible) {
      overlayVisible = Boolean(visible);
      const overlay = document.getElementById('yaze-shortcuts-overlay');
      if (overlay) {
        overlay.style.display = overlayVisible ? 'flex' : 'none';
        overlay.setAttribute('aria-hidden', overlayVisible ? 'false' : 'true');
      }
    },
    utils: {
      isEditableTarget: isEditableTarget,
      matchesShortcut: matchesShortcut,
      computeHighlightSegments: computeHighlightSegments,
      getShortcutCategories: getShortcutCategories,
      filterShortcutCatalog: filterShortcutCatalog,
      formatKeys: formatKeys
    }
  };

  if (root) {
    root.yazeShortcuts = shortcutsApi;
  }

  if (typeof module !== 'undefined' && module.exports) {
    module.exports = shortcutsApi;
  }

  // Initialize on DOM ready (browser only)
  function init() {
    document.addEventListener('keydown', handleKeyDown, true);

    if (!document.getElementById('yaze-shortcuts-styles') &&
        !document.querySelector('link[href*="shortcuts_overlay.css"]')) {
      const link = document.createElement('link');
      link.id = 'yaze-shortcuts-styles';
      link.rel = 'stylesheet';
      link.href = 'styles/shortcuts_overlay.css';
      document.head.appendChild(link);
    }

    console.log('YAZE shortcuts handler initialized');
  }

  if (typeof document !== 'undefined') {
    if (document.readyState === 'loading') {
      document.addEventListener('DOMContentLoaded', init);
    } else {
      init();
    }
  }

})(typeof window !== 'undefined' ? window : null);
