/**
 * Pixel Inspector for debugging palette & color values
 * Supports hover-intent dwell delay + instant toggle, freeze/unfreeze on click,
 * Esc dismissal, and tabular Hex / SNES RGB555 / XY readouts.
 */
(function(globalScope) {
  'use strict';

  var STORAGE_KEY_DWELL = 'yaze-pixel-inspector-dwell';
  var DEFAULT_DWELL_MS = 180;
  var DEFAULT_DEADBAND_PX = 3;

  function clampByte(v) {
    var n = Number(v);
    if (!Number.isFinite(n)) return 0;
    return Math.max(0, Math.min(255, Math.round(n)));
  }

  function padHex(value, width) {
    return (value >>> 0).toString(16).toUpperCase().padStart(width, '0');
  }

  /**
   * Convert 8-bit RGB channels to uppercase #RRGGBB hex string
   */
  function rgbToHex(r, g, b) {
    return '#' + padHex(clampByte(r), 2) + padHex(clampByte(g), 2) + padHex(clampByte(b), 2);
  }

  /**
   * Convert 8-bit RGB channels to SNES 15-bit BGR555 word ($XXXX)
   */
  function rgbToSnes555(r, g, b) {
    var r5 = clampByte(r) >> 3;
    var g5 = clampByte(g) >> 3;
    var b5 = clampByte(b) >> 3;
    var word = (b5 << 10) | (g5 << 5) | r5;
    return '$' + padHex(word, 4);
  }

  /**
   * Format XY coordinates with stable width for tabular display
   */
  function formatXY(x, y) {
    var nx = Number.isFinite(Number(x)) ? Math.round(Number(x)) : 0;
    var ny = Number.isFinite(Number(y)) ? Math.round(Number(y)) : 0;
    return 'X: ' + String(nx).padStart(4, ' ') + '  Y: ' + String(ny).padStart(4, ' ');
  }

  /**
   * Determine if pointer moved beyond the hover-intent deadband
   */
  function exceedsDeadband(prevPos, nextPos, deadbandPx) {
    if (!prevPos || !nextPos) return true;
    var limit = typeof deadbandPx === 'number' ? deadbandPx : DEFAULT_DEADBAND_PX;
    var dx = nextPos.x - prevPos.x;
    var dy = nextPos.y - prevPos.y;
    return (dx * dx + dy * dy) > (limit * limit);
  }

  function loadDwellPreference() {
    try {
      if (typeof localStorage !== 'undefined') {
        var saved = localStorage.getItem(STORAGE_KEY_DWELL);
        if (saved === 'false') return false;
        if (saved === 'true') return true;
      }
    } catch (e) {
      // Ignore storage errors
    }
    return true;
  }

  function saveDwellPreference(enabled) {
    try {
      if (typeof localStorage !== 'undefined') {
        localStorage.setItem(STORAGE_KEY_DWELL, enabled ? 'true' : 'false');
      }
    } catch (e) {
      // Ignore storage errors
    }
  }

  var pixelInspector = {
    enabled: false,
    hoverIntentEnabled: true,
    dwellMs: DEFAULT_DWELL_MS,
    deadbandPx: DEFAULT_DEADBAND_PX,
    frozen: false,
    el: null,
    _dwellTimer: null,
    _rafId: null,
    _pendingCoords: null,
    _lastSampledCoords: null,
    _lastResult: null,

    rgbToHex: rgbToHex,
    rgbToSnes555: rgbToSnes555,
    formatXY: formatXY,
    exceedsDeadband: exceedsDeadband,

    init: function() {
      if (typeof document === 'undefined') return;
      this.hoverIntentEnabled = loadDwellPreference();
      this.el = document.getElementById('pixel-inspector');
      var canvas = document.getElementById('canvas');
      if (canvas) {
        canvas.addEventListener('mousemove', this.onMouseMove.bind(this));
        canvas.addEventListener('mouseleave', this.onMouseLeave.bind(this));
        canvas.addEventListener('click', this.onClick.bind(this));
      }
      document.addEventListener('keydown', this.onKeyDown.bind(this));
      this.syncControls();
    },

    toggle: function() {
      this.enabled = !this.enabled;
      if (!this.enabled) {
        this.cancelPendingDwell();
        this.frozen = false;
      }
      if (this.el) {
        this.el.style.display = this.enabled ? 'block' : 'none';
        this.el.setAttribute('aria-hidden', this.enabled ? 'false' : 'true');
      }
      var canvas = typeof document !== 'undefined' ? document.getElementById('canvas') : null;
      if (canvas) {
        canvas.style.cursor = this.enabled ? 'crosshair' : '';
      }
      var btn = typeof document !== 'undefined' ? document.getElementById('pixel-inspector-btn') : null;
      if (btn) {
        btn.classList.toggle('active', this.enabled);
        btn.setAttribute('aria-pressed', this.enabled ? 'true' : 'false');
      }
      this.syncControls();
    },

    setHoverIntent: function(enabled) {
      this.hoverIntentEnabled = !!enabled;
      this.cancelPendingDwell();
      saveDwellPreference(this.hoverIntentEnabled);
      this.syncControls();
    },

    toggleHoverIntent: function() {
      this.setHoverIntent(!this.hoverIntentEnabled);
    },

    toggleFreeze: function() {
      this.frozen = !this.frozen;
      if (this.frozen) {
        this.cancelPendingDwell();
      }
      this.syncControls();
    },

    cancelPendingDwell: function() {
      if (this._dwellTimer) {
        clearTimeout(this._dwellTimer);
        this._dwellTimer = null;
      }
      if (this._rafId && typeof cancelAnimationFrame === 'function') {
        cancelAnimationFrame(this._rafId);
        this._rafId = null;
      }
      this._pendingCoords = null;
    },

    syncControls: function() {
      if (typeof document === 'undefined') return;
      var dwellBtn = document.getElementById('inspector-dwell-toggle');
      if (dwellBtn) {
        dwellBtn.textContent = this.hoverIntentEnabled ? 'Dwell' : 'Instant';
        dwellBtn.classList.toggle('active', this.hoverIntentEnabled);
        dwellBtn.setAttribute('aria-pressed', this.hoverIntentEnabled ? 'true' : 'false');
        dwellBtn.title = this.hoverIntentEnabled
          ? 'Hover-intent dwell active (' + this.dwellMs + 'ms) - click for instant sampling'
          : 'Instant sampling active - click to enable ' + this.dwellMs + 'ms hover-intent dwell';
      }
      var freezeBtn = document.getElementById('inspector-freeze-toggle');
      if (freezeBtn) {
        freezeBtn.textContent = this.frozen ? 'Frozen' : 'Live';
        freezeBtn.classList.toggle('active', this.frozen);
        freezeBtn.setAttribute('aria-pressed', this.frozen ? 'true' : 'false');
        freezeBtn.title = this.frozen
          ? 'Sample frozen - click or press canvas to resume live inspection'
          : 'Click canvas or this button to freeze current sample';
      }
      var hintEl = document.getElementById('inspector-hint');
      if (hintEl) {
        hintEl.textContent = this.frozen
          ? 'Sample frozen · Click Live or canvas to resume · Esc closes'
          : (this.hoverIntentEnabled
              ? 'Hover ' + this.dwellMs + 'ms to sample · Click to freeze/log · Esc closes'
              : 'Instant hover · Click to freeze/log · Esc closes');
      }
    },

    onKeyDown: function(e) {
      if (!this.enabled || e.key !== 'Escape') return;
      var t = e.target;
      if (t && (t.tagName === 'INPUT' || t.tagName === 'TEXTAREA' || t.isContentEditable)) {
        return;
      }
      if (t && t.closest && t.closest('.modal')) {
        return;
      }
      e.preventDefault();
      this.toggle();
    },

    onMouseLeave: function() {
      this.cancelPendingDwell();
    },

    onMouseMove: function(e) {
      if (!this.enabled || this.frozen) return;
      if (typeof Module === 'undefined' || typeof Module.samplePixelAt !== 'function') return;

      var canvas = document.getElementById('canvas');
      if (!canvas) return;

      var rect = canvas.getBoundingClientRect();
      var x = Math.floor(e.clientX - rect.left);
      var y = Math.floor(e.clientY - rect.top);
      var nextCoords = { x: x, y: y };

      if (!this.hoverIntentEnabled) {
        this._pendingCoords = nextCoords;
        if (!this._rafId && typeof requestAnimationFrame === 'function') {
          var self = this;
          this._rafId = requestAnimationFrame(function() {
            self._rafId = null;
            if (self._pendingCoords && self.enabled && !self.frozen) {
              self.sampleAt(self._pendingCoords.x, self._pendingCoords.y);
            }
          });
        } else if (typeof requestAnimationFrame !== 'function') {
          this.sampleAt(x, y);
        }
        return;
      }

      // Hover-intent dwell: ignore tiny jitter within deadband of last pending point
      if (this._pendingCoords && !exceedsDeadband(this._pendingCoords, nextCoords, this.deadbandPx)) {
        return;
      }

      this._pendingCoords = nextCoords;
      if (this._dwellTimer) {
        clearTimeout(this._dwellTimer);
      }
      var selfDwell = this;
      this._dwellTimer = setTimeout(function() {
        selfDwell._dwellTimer = null;
        if (selfDwell.enabled && !selfDwell.frozen && selfDwell._pendingCoords) {
          selfDwell.sampleAt(selfDwell._pendingCoords.x, selfDwell._pendingCoords.y);
        }
      }, this.dwellMs);
    },

    sampleAt: function(x, y) {
      if (typeof Module === 'undefined' || typeof Module.samplePixelAt !== 'function') return null;
      this._lastSampledCoords = { x: x, y: y };
      var resultStr = Module.samplePixelAt(x, y);
      if (!resultStr) return null;

      try {
        var result = JSON.parse(resultStr);
        this._lastResult = result;
        this.updateDisplay(result);
        return result;
      } catch (err) {
        console.error('Pixel inspector parse error:', err);
        return null;
      }
    },

    onClick: function(e) {
      if (!this.enabled) return;

      // Sample clicked coordinate immediately if live, then toggle freeze for easy inspection
      if (!this.frozen && typeof Module !== 'undefined' && typeof Module.samplePixelAt === 'function') {
        var canvas = document.getElementById('canvas');
        if (canvas) {
          var rect = canvas.getBoundingClientRect();
          this.sampleAt(Math.floor(e.clientX - rect.left), Math.floor(e.clientY - rect.top));
        }
      }
      this.toggleFreeze();

      var xyEl = document.getElementById('inspector-xy');
      var hexEl = document.getElementById('inspector-hex');
      var snesEl = document.getElementById('inspector-rgb555');
      var indexEl = document.getElementById('inspector-index');
      var actualEl = document.getElementById('inspector-actual-rgb');
      var expectedEl = document.getElementById('inspector-expected-rgb');
      console.log('Pixel Inspector Snapshot:');
      console.log('  Position:', xyEl ? xyEl.textContent : '-');
      console.log('  Hex:', hexEl ? hexEl.textContent : '-');
      console.log('  SNES RGB555:', snesEl ? snesEl.textContent : '-');
      console.log('  Index:', indexEl ? indexEl.textContent : '-');
      console.log('  Actual:', actualEl ? actualEl.textContent : '-');
      console.log('  Expected:', expectedEl ? expectedEl.textContent : '-');
    },

    updateDisplay: function(result) {
      if (typeof document === 'undefined' || !result) return;
      var xyEl = document.getElementById('inspector-xy');
      var hexEl = document.getElementById('inspector-hex');
      var snesEl = document.getElementById('inspector-rgb555');
      var indexEl = document.getElementById('inspector-index');
      var actualRgbEl = document.getElementById('inspector-actual-rgb');
      var expectedRgbEl = document.getElementById('inspector-expected-rgb');
      var actualSwatchEl = document.getElementById('inspector-actual-swatch');
      var expectedSwatchEl = document.getElementById('inspector-expected-swatch');
      var statusEl = document.getElementById('inspector-status');

      if (xyEl) xyEl.textContent = formatXY(result.x, result.y);
      if (indexEl) {
        var idx = Number.isFinite(Number(result.palette_index))
          ? Number(result.palette_index)
          : null;
        indexEl.textContent = idx !== null
          ? ('$' + padHex(idx, 2) + ' (' + idx + ')')
          : '-';
      }

      if (result.actual && result.actual.length >= 3) {
        var ar = clampByte(result.actual[0]);
        var ag = clampByte(result.actual[1]);
        var ab = clampByte(result.actual[2]);
        if (hexEl) hexEl.textContent = rgbToHex(ar, ag, ab);
        if (snesEl) snesEl.textContent = rgbToSnes555(ar, ag, ab);
        if (actualRgbEl) {
          actualRgbEl.textContent = 'rgb(' +
            String(ar).padStart(3, ' ') + ', ' +
            String(ag).padStart(3, ' ') + ', ' +
            String(ab).padStart(3, ' ') + ')';
        }
        if (actualSwatchEl) {
          actualSwatchEl.style.backgroundColor = 'rgb(' + ar + ',' + ag + ',' + ab + ')';
        }
      }

      if (result.expected && result.expected.length >= 3) {
        var er = clampByte(result.expected[0]);
        var eg = clampByte(result.expected[1]);
        var eb = clampByte(result.expected[2]);
        if (expectedRgbEl) {
          expectedRgbEl.textContent = 'rgb(' +
            String(er).padStart(3, ' ') + ', ' +
            String(eg).padStart(3, ' ') + ', ' +
            String(eb).padStart(3, ' ') + ')';
        }
        if (expectedSwatchEl) {
          expectedSwatchEl.style.backgroundColor = 'rgb(' + er + ',' + eg + ',' + eb + ')';
        }
      }

      if (statusEl) {
        if (result.matches) {
          statusEl.textContent = '✓ Match';
          statusEl.style.color = 'var(--status-success, #38d989)';
        } else {
          statusEl.textContent = '✕ Mismatch';
          statusEl.style.color = 'var(--status-error, #ff6363)';
        }
      }
    }
  };

  if (globalScope) {
    globalScope.pixelInspector = pixelInspector;
  }

  if (typeof module !== 'undefined' && module.exports) {
    module.exports = pixelInspector;
  }

  if (typeof document !== 'undefined') {
    document.addEventListener('DOMContentLoaded', function() {
      pixelInspector.init();
    });
  }
})(typeof window !== 'undefined' ? window : globalThis);
