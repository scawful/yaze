/**
 * @fileoverview Unified theme definitions for yaze web and ImGui
 *
 * This file serves as the single source of truth for all themes available in yaze.
 * Themes defined here can be used in both the web UI (CSS variables) and the
 * ImGui C++ UI (via WASM bindings).
 *
 * Theme Structure:
 * - Each theme has CSS variable mappings (hex fallbacks + optional OKLCH tokens)
 *   and ImGui color mappings
 * - Themes are synchronized bidirectionally between web and ImGui
 */

(function(globalScope) {
  'use strict';

  /**
   * CSS variable to theme property mapping
   * Maps CSS custom property names to theme JSON keys from C++
   */
  const CSS_TO_THEME_MAP = {
    '--bg-app': 'background',
    '--bg-header': 'menu_bar_bg',
    '--bg-panel': 'surface',
    '--bg-input': 'frame_bg',
    '--bg-hover': 'button_hovered',
    '--bg-selected': 'button_active',
    '--surface-elevated': 'surface',
    '--text-primary': 'text_primary',
    '--text-secondary': 'text_secondary',
    '--text-muted': 'text_disabled',
    '--text-accent': 'primary',
    '--text-on-accent': 'background',
    '--accent-primary': 'primary',
    '--accent-hover': 'button_hovered',
    '--accent-dim': 'secondary',
    '--border-color': 'border',
    '--border-focus': 'accent',
    '--focus-ring': 'accent',
    '--status-success': 'success',
    '--status-warning': 'warning',
    '--status-error': 'error'
  };

  /**
   * Theme definitions
   * Each theme includes sRGB hex fallbacks, perceptually balanced OKLCH tokens
   * (applied when the browser supports oklch()), and ImGui-compatible RGBA arrays.
   */
  const THEMES = {
    // YAZE Classic (matches ImGui YAZE Tre theme)
    'yaze_classic': {
      name: 'YAZE Classic',
      description: 'The original YAZE green theme',
      author: 'yaze',
      css: {
        '--bg-app': '#0a0c0a',
        '--bg-header': '#121612',
        '--bg-panel': '#0e110e',
        '--bg-input': '#1c221d',
        '--bg-hover': '#293829',
        '--bg-selected': '#364d36',
        '--surface-elevated': '#181e18',
        '--text-primary': '#e8ece8',
        '--text-secondary': '#bcc7bc',
        '--text-muted': '#8f9e8f',
        '--text-accent': '#8ec28e',
        '--text-on-accent': '#0a0c0a',
        '--accent-primary': '#5c735c',
        '--accent-hover': '#7d9b7d',
        '--accent-dim': '#2e422e',
        '--border-color': '#425542',
        '--border-focus': '#8ec28e',
        '--focus-ring': '#9dd19d',
        '--status-success': '#74b874',
        '--status-warning': '#ffc832',
        '--status-error': '#ef5350',
        '--control-radius': '5px'
      },
      oklch: {
        '--bg-app': 'oklch(0.15 0.008 145)',
        '--bg-header': 'oklch(0.19 0.012 145)',
        '--bg-panel': 'oklch(0.17 0.010 145)',
        '--bg-input': 'oklch(0.24 0.014 145)',
        '--surface-elevated': 'oklch(0.22 0.013 145)',
        '--text-primary': 'oklch(0.93 0.008 145)',
        '--text-secondary': 'oklch(0.80 0.016 145)',
        '--text-muted': 'oklch(0.67 0.018 145)',
        '--text-accent': 'oklch(0.76 0.085 145)',
        '--accent-primary': 'oklch(0.54 0.055 145)',
        '--accent-hover': 'oklch(0.66 0.068 145)',
        '--focus-ring': 'oklch(0.80 0.095 145)',
        '--status-success': 'oklch(0.72 0.115 145)',
        '--status-warning': 'oklch(0.84 0.155 85)',
        '--status-error': 'oklch(0.66 0.195 25)'
      },
      imgui: {
        primary: [92, 115, 92, 255],
        secondary: [71, 92, 71, 255],
        accent: [142, 194, 142, 255],
        background: [10, 12, 10, 255],
        text_primary: [232, 236, 232, 255],
        text_secondary: [188, 199, 188, 255],
        text_disabled: [143, 158, 143, 255],
        error: [239, 83, 80, 255],
        warning: [255, 200, 50, 255],
        success: [116, 184, 116, 255],
        info: [70, 170, 255, 255]
      }
    },

    // Hacker Green (default web theme)
    'hacker_green': {
      name: 'Hacker Green',
      description: 'Minimalist dark theme with perceptually balanced green accents',
      author: 'yaze',
      css: {
        '--bg-app': '#0d0f0e',
        '--bg-header': '#121514',
        '--bg-panel': '#111413',
        '--bg-input': '#1a1f1d',
        '--bg-hover': '#212925',
        '--bg-selected': '#24332b',
        '--surface-elevated': '#181c1a',
        '--text-primary': '#dce3df',
        '--text-secondary': '#a1aba6',
        '--text-muted': '#808a84',
        '--text-accent': '#38d989',
        '--text-on-accent': '#09110d',
        '--accent-primary': '#00cc66',
        '--accent-hover': '#38e890',
        '--accent-dim': '#008844',
        '--border-color': '#2e3833',
        '--border-focus': '#38d989',
        '--focus-ring': '#4ef09e',
        '--status-success': '#38d989',
        '--status-warning': '#f5b335',
        '--status-error': '#ff6363',
        '--control-radius': '3px'
      },
      oklch: {
        '--bg-app': 'oklch(0.16 0.006 155)',
        '--bg-header': 'oklch(0.19 0.008 155)',
        '--bg-panel': 'oklch(0.18 0.007 155)',
        '--bg-input': 'oklch(0.23 0.010 155)',
        '--surface-elevated': 'oklch(0.21 0.009 155)',
        '--text-primary': 'oklch(0.90 0.008 155)',
        '--text-secondary': 'oklch(0.73 0.012 155)',
        '--text-muted': 'oklch(0.62 0.012 155)',
        '--text-accent': 'oklch(0.78 0.165 155)',
        '--accent-primary': 'oklch(0.73 0.175 155)',
        '--accent-hover': 'oklch(0.81 0.175 155)',
        '--focus-ring': 'oklch(0.84 0.165 155)',
        '--status-success': 'oklch(0.78 0.165 155)',
        '--status-warning': 'oklch(0.81 0.155 78)',
        '--status-error': 'oklch(0.69 0.195 24)'
      },
      imgui: {
        primary: [0, 204, 102, 255],
        secondary: [0, 136, 68, 255],
        accent: [56, 217, 137, 255],
        background: [13, 15, 14, 255],
        text_primary: [220, 227, 223, 255],
        text_secondary: [161, 171, 166, 255],
        text_disabled: [128, 138, 132, 255],
        error: [255, 99, 99, 255],
        warning: [245, 179, 53, 255],
        success: [56, 217, 137, 255],
        info: [70, 170, 255, 255]
      }
    },

    // Modern (VS Code style)
    'modern': {
      name: 'Modern Dark',
      description: 'VS Code inspired dark theme with balanced neutral contrast',
      author: 'yaze',
      css: {
        '--bg-app': '#1e1e1e',
        '--bg-header': '#252526',
        '--bg-panel': '#1e1e1e',
        '--bg-input': '#323438',
        '--bg-hover': '#2a2d2e',
        '--bg-selected': '#37373d',
        '--surface-elevated': '#2b2d30',
        '--text-primary': '#dcdcdc',
        '--text-secondary': '#aeb4bc',
        '--text-muted': '#8c929a',
        '--text-accent': '#56d4bc',
        '--text-on-accent': '#ffffff',
        '--accent-primary': '#0e84d8',
        '--accent-hover': '#2fa0f0',
        '--accent-dim': '#005f9e',
        '--border-color': '#383a3e',
        '--border-focus': '#2fa0f0',
        '--focus-ring': '#5cb8ff',
        '--status-success': '#56d4bc',
        '--status-warning': '#e5c04a',
        '--status-error': '#f48771',
        '--control-radius': '4px'
      },
      oklch: {
        '--bg-app': 'oklch(0.23 0.004 250)',
        '--bg-header': 'oklch(0.26 0.005 250)',
        '--bg-panel': 'oklch(0.23 0.004 250)',
        '--bg-input': 'oklch(0.32 0.007 250)',
        '--surface-elevated': 'oklch(0.29 0.006 250)',
        '--text-primary': 'oklch(0.89 0.004 250)',
        '--text-secondary': 'oklch(0.76 0.010 250)',
        '--text-muted': 'oklch(0.65 0.010 250)',
        '--text-accent': 'oklch(0.80 0.115 175)',
        '--accent-primary': 'oklch(0.61 0.155 245)',
        '--accent-hover': 'oklch(0.69 0.155 245)',
        '--focus-ring': 'oklch(0.77 0.145 240)',
        '--status-success': 'oklch(0.80 0.115 175)',
        '--status-warning': 'oklch(0.82 0.135 88)',
        '--status-error': 'oklch(0.73 0.145 28)'
      },
      imgui: {
        primary: [14, 132, 216, 255],
        secondary: [0, 95, 158, 255],
        accent: [47, 160, 240, 255],
        background: [30, 30, 30, 255],
        text_primary: [220, 220, 220, 255],
        text_secondary: [174, 180, 188, 255],
        text_disabled: [140, 146, 154, 255],
        error: [244, 135, 113, 255],
        warning: [229, 192, 74, 255],
        success: [86, 212, 188, 255],
        info: [86, 212, 188, 255]
      }
    },

    // Halext Purple
    'halext': {
      name: 'Halext Purple',
      description: 'Premium purple theme with legible lavender contrast',
      author: 'halext.org',
      css: {
        '--bg-app': '#0f0b15',
        '--bg-header': '#16121d',
        '--bg-panel': '#130f1a',
        '--bg-input': '#231e30',
        '--bg-hover': '#2d2640',
        '--bg-selected': '#3d2e5e',
        '--surface-elevated': '#1d1729',
        '--text-primary': '#f0edf6',
        '--text-secondary': '#b9abc9',
        '--text-muted': '#9b8bb0',
        '--text-accent': '#b89dfc',
        '--text-on-accent': '#0f0b15',
        '--accent-primary': '#8b5cf6',
        '--accent-hover': '#a78bfa',
        '--accent-dim': '#6d28d9',
        '--border-color': '#352d4b',
        '--border-focus': '#a78bfa',
        '--focus-ring': '#c4b5fd',
        '--status-success': '#34d399',
        '--status-warning': '#fbbf24',
        '--status-error': '#f87171',
        '--control-radius': '6px'
      },
      oklch: {
        '--bg-app': 'oklch(0.16 0.024 295)',
        '--bg-header': 'oklch(0.19 0.026 295)',
        '--bg-panel': 'oklch(0.18 0.025 295)',
        '--bg-input': 'oklch(0.25 0.036 295)',
        '--surface-elevated': 'oklch(0.22 0.032 295)',
        '--text-primary': 'oklch(0.95 0.012 295)',
        '--text-secondary': 'oklch(0.76 0.035 295)',
        '--text-muted': 'oklch(0.66 0.042 295)',
        '--text-accent': 'oklch(0.77 0.145 290)',
        '--accent-primary': 'oklch(0.62 0.215 290)',
        '--accent-hover': 'oklch(0.73 0.165 290)',
        '--focus-ring': 'oklch(0.83 0.115 290)',
        '--status-success': 'oklch(0.78 0.145 162)',
        '--status-warning': 'oklch(0.84 0.165 82)',
        '--status-error': 'oklch(0.72 0.175 22)'
      },
      imgui: {
        primary: [139, 92, 246, 255],
        secondary: [109, 40, 217, 255],
        accent: [184, 157, 252, 255],
        background: [15, 11, 21, 255],
        text_primary: [240, 237, 246, 255],
        text_secondary: [185, 171, 201, 255],
        text_disabled: [155, 139, 176, 255],
        error: [248, 113, 113, 255],
        warning: [251, 191, 36, 255],
        success: [52, 211, 153, 255],
        info: [139, 92, 246, 255]
      }
    }
  };

  /**
   * Detect browser OKLCH color support for progressive enhancement
   * @returns {boolean}
   */
  function supportsOklch() {
    return typeof CSS !== 'undefined' &&
           typeof CSS.supports === 'function' &&
           CSS.supports('color', 'oklch(0.65 0.15 150)');
  }

  /**
   * Parse hex (#rgb or #rrggbb) or rgb() string into [r, g, b, a]
   * @param {string} cssColor - CSS color string
   * @returns {number[]} [r, g, b, a] array
   */
  function cssColorToImgui(cssColor) {
    if (typeof cssColor !== 'string') {
      return [128, 128, 128, 255];
    }
    const trimmed = cssColor.trim();
    if (trimmed.startsWith('#')) {
      const hex = trimmed.slice(1);
      if (hex.length === 3) {
        const r = parseInt(hex[0] + hex[0], 16);
        const g = parseInt(hex[1] + hex[1], 16);
        const b = parseInt(hex[2] + hex[2], 16);
        return [r, g, b, 255];
      }
      if (hex.length >= 6) {
        const r = parseInt(hex.slice(0, 2), 16);
        const g = parseInt(hex.slice(2, 4), 16);
        const b = parseInt(hex.slice(4, 6), 16);
        return [r, g, b, 255];
      }
    }
    const match = trimmed.match(/rgba?\((\d+),\s*(\d+),\s*(\d+)(?:,\s*([\d.]+))?\)/);
    if (match) {
      return [
        parseInt(match[1], 10),
        parseInt(match[2], 10),
        parseInt(match[3], 10),
        match[4] ? Math.round(parseFloat(match[4]) * 255) : 255
      ];
    }
    return [128, 128, 128, 255];
  }

  /**
   * Compute WCAG 2.1 relative luminance for an RGB triple [0..255]
   * @param {number[]} rgb
   * @returns {number}
   */
  function computeRelativeLuminance(rgb) {
    const channels = [rgb[0] || 0, rgb[1] || 0, rgb[2] || 0].map(function(c) {
      const srgb = Math.max(0, Math.min(255, c)) / 255;
      return srgb <= 0.03928
        ? srgb / 12.92
        : Math.pow((srgb + 0.055) / 1.055, 2.4);
    });
    return 0.2126 * channels[0] + 0.7152 * channels[1] + 0.0722 * channels[2];
  }

  /**
   * Compute WCAG 2.1 contrast ratio between two CSS colors (hex/rgb) or RGB arrays
   * @param {string|number[]} fg
   * @param {string|number[]} bg
   * @returns {number} Contrast ratio in [1, 21]
   */
  function computeContrastRatio(fg, bg) {
    const fgRgb = Array.isArray(fg) ? fg : cssColorToImgui(fg);
    const bgRgb = Array.isArray(bg) ? bg : cssColorToImgui(bg);
    const l1 = computeRelativeLuminance(fgRgb);
    const l2 = computeRelativeLuminance(bgRgb);
    const lighter = Math.max(l1, l2);
    const darker = Math.min(l1, l2);
    return (lighter + 0.05) / (darker + 0.05);
  }

  /**
   * Audit contrast ratios of a named theme against WCAG AA thresholds
   * @param {string} themeName
   * @returns {Object|null}
   */
  function validateThemeContrast(themeName) {
    const theme = THEMES[themeName];
    if (!theme || !theme.css) {
      return null;
    }
    const bg = theme.css['--bg-app'];
    const panel = theme.css['--bg-panel'] || bg;
    const primary = computeContrastRatio(theme.css['--text-primary'], bg);
    const secondary = computeContrastRatio(theme.css['--text-secondary'], bg);
    const muted = computeContrastRatio(theme.css['--text-muted'], panel);
    const accent = computeContrastRatio(theme.css['--text-accent'], bg);
    const focus = computeContrastRatio(theme.css['--focus-ring'] || theme.css['--border-focus'], bg);
    return {
      theme: themeName,
      primaryRatio: Number(primary.toFixed(2)),
      secondaryRatio: Number(secondary.toFixed(2)),
      mutedRatio: Number(muted.toFixed(2)),
      accentRatio: Number(accent.toFixed(2)),
      focusRatio: Number(focus.toFixed(2)),
      passesAA: primary >= 7.0 && secondary >= 4.5 && muted >= 4.5 && accent >= 4.5 && focus >= 3.0
    };
  }

  /**
   * Get a theme by name
   * @param {string} themeName - The theme identifier
   * @returns {Object|null} Theme definition or null if not found
   */
  function getTheme(themeName) {
    return THEMES[themeName] || null;
  }

  /**
   * Get all available theme names
   * @returns {string[]} Array of theme identifiers
   */
  function getAvailableThemes() {
    return Object.keys(THEMES);
  }

  /**
   * Apply a theme's CSS variables to the document
   * @param {string} themeName - The theme identifier
   */
  function applyTheme(themeName) {
    const theme = THEMES[themeName];
    if (!theme || !theme.css) {
      console.warn('Theme not found:', themeName);
      return false;
    }

    if (typeof document === 'undefined' || !document.documentElement) {
      return false;
    }

    const root = document.documentElement;

    // Clear any inline styles from C++ sync
    Object.keys(CSS_TO_THEME_MAP).forEach(function(prop) {
      root.style.removeProperty(prop);
    });
    root.style.removeProperty('--control-radius');

    // Set theme attribute for CSS selector-based theming
    if (document.body) {
      document.body.setAttribute('data-theme', themeName === 'hacker_green' ? 'default' : themeName);
    }

    // Apply sRGB hex fallbacks first
    Object.entries(theme.css).forEach(function(entry) {
      root.style.setProperty(entry[0], entry[1]);
    });

    // Progressive enhancement: apply perceptually uniform OKLCH tokens if supported
    if (theme.oklch && supportsOklch()) {
      Object.entries(theme.oklch).forEach(function(entry) {
        root.style.setProperty(entry[0], entry[1]);
      });
    }

    // Store preference safely
    try {
      if (typeof localStorage !== 'undefined') {
        localStorage.setItem('yaze-theme', themeName);
      }
    } catch (e) {
      // Ignore storage errors in restricted environments
    }

    // Notify C++ if WASM is ready
    if (typeof Module !== 'undefined' && Module.controlSetTheme) {
      try {
        Module.controlSetTheme(themeName);
      } catch (e) {
        console.warn('Failed to sync theme to C++:', e);
      }
    }

    console.log('Theme applied:', theme.name);
    return true;
  }

  /**
   * Apply theme from C++ exported JSON data
   * @param {string} jsonStr - JSON string from C++ ExportCurrentThemeJson
   */
  function applyThemeFromCpp(jsonStr) {
    try {
      const themeData = JSON.parse(jsonStr);
      const colors = themeData.colors;
      if (typeof document === 'undefined' || !document.documentElement) {
        return false;
      }
      const root = document.documentElement;

      if (colors) {
        Object.entries(CSS_TO_THEME_MAP).forEach(function(entry) {
          const cssVar = entry[0];
          const themeKey = entry[1];
          if (colors[themeKey]) {
            root.style.setProperty(cssVar, colors[themeKey]);
          }
        });
      }

      if (themeData.style) {
        const rounding = themeData.style.frame_rounding || 5;
        root.style.setProperty('--control-radius', rounding + 'px');
      }

      if (document.body) {
        document.body.setAttribute('data-theme', 'synced');
      }
      try {
        if (typeof localStorage !== 'undefined') {
          localStorage.setItem('yaze-theme', 'synced');
        }
      } catch (e) {
        // Ignore storage errors
      }

      console.log('Theme synced from C++:', themeData.name || 'Unknown');
      return true;
    } catch (e) {
      console.error('Error applying C++ theme data:', e);
      return false;
    }
  }

  /**
   * Sync theme with C++ (pull from C++ and apply to CSS)
   * @returns {boolean} True if sync was successful
   */
  function syncFromCpp() {
    if (typeof Module !== 'undefined' && Module.settingsGetCurrentThemeData) {
      try {
        const data = Module.settingsGetCurrentThemeData();
        if (data) {
          return applyThemeFromCpp(data);
        }
      } catch (e) {
        console.warn('Failed to sync theme from C++:', e);
      }
    }
    return false;
  }

  const api = {
    themes: THEMES,
    cssToThemeMap: CSS_TO_THEME_MAP,
    getTheme: getTheme,
    getAvailableThemes: getAvailableThemes,
    applyTheme: applyTheme,
    applyThemeFromCpp: applyThemeFromCpp,
    syncFromCpp: syncFromCpp,
    cssColorToImgui: cssColorToImgui,
    computeRelativeLuminance: computeRelativeLuminance,
    computeContrastRatio: computeContrastRatio,
    validateThemeContrast: validateThemeContrast,
    supportsOklch: supportsOklch
  };

  if (globalScope) {
    globalScope.YazeThemes = api;
    if (globalScope.yaze) {
      globalScope.yaze.themes = api;
    }
  }

  if (typeof module !== 'undefined' && module.exports) {
    module.exports = api;
  }

})(typeof window !== 'undefined' ? window : globalThis);
