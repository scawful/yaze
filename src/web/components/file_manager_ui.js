/**
 * File Manager UI
 */
var fileManager = {
  el: null,
  currentCategory: 'roms',
  pendingDeletePath: null,
  pendingRenamePath: null,
  lastSyncedAt: null,
  previousFocusEl: null,
  _fallbackDeleteDialog: null,

  // Category to directory mapping
  categoryDirs: {
    roms: '/.yaze/roms',
    projects: '/.yaze/projects',
    saves: '/.yaze/saves',
    recent: null  // Special handling
  },

  // File extension icons
  fileIcons: {
    '.sfc': 'memory',
    '.smc': 'memory',
    '.srm': 'save',
    '.sav': 'save',
    '.yaze': 'folder',
    '.yproj': 'folder',
    '.md': 'description',
    'default': 'insert_drive_file'
  },

  init: function() {
    this.el = document.getElementById('file-manager-modal');
    if (!this.el) {
      return;
    }

    // Close on backdrop click
    this.el.addEventListener('click', (e) => {
      if (e.target === this.el) this.hide();
    });

    // Global Escape handling for file manager & confirmation dialogs
    document.addEventListener('keydown', (e) => {
      if (e.key !== 'Escape') return;
      if (this.pendingDeletePath) {
        e.preventDefault();
        this.cancelDelete();
        return;
      }
      if (this.pendingRenamePath) {
        e.preventDefault();
        this.cancelRename();
        return;
      }
      if (this.el && this.el.style.display === 'flex') {
        e.preventDefault();
        this.hide();
      }
    });

    // Listen for online/offline transitions to refresh local-first badge
    window.addEventListener('online', () => this.updateOfflineFreshnessBanner());
    window.addEventListener('offline', () => this.updateOfflineFreshnessBanner());

    // Setup file upload handler
    var uploadInput = document.getElementById('file-upload-input');
    if (uploadInput) {
      uploadInput.addEventListener('change', (e) => {
        if (e.target.files && e.target.files[0]) {
          this.handleUpload(e.target.files[0]);
          e.target.value = ''; // Reset for re-upload
        }
      });
    }

    // Handle Enter/Escape keys in rename input
    var renameInput = document.getElementById('rename-input');
    if (renameInput) {
      renameInput.addEventListener('keydown', (e) => {
        if (e.key === 'Enter') {
          e.preventDefault();
          this.confirmRename();
        } else if (e.key === 'Escape') {
          e.preventDefault();
          this.cancelRename();
        }
      });
    }

    this.ensureFreshnessBanner();
    this.updateOfflineFreshnessBanner();
  },

  show: function() {
    if (!this.el) return;
    this.previousFocusEl = document.activeElement || null;
    this.el.style.display = 'flex';
    this.ensureFreshnessBanner();
    this.updateOfflineFreshnessBanner();
    this.refreshList();
    this.updateStorageInfo();
  },

  hide: function() {
    if (!this.el) return;
    this.el.style.display = 'none';
    this.restoreFocus();
  },

  restoreFocus: function() {
    if (this.previousFocusEl && typeof this.previousFocusEl.focus === 'function') {
      try {
        this.previousFocusEl.focus();
      } catch (e) {
        // Ignore if element is detached
      }
    }
    this.previousFocusEl = null;
  },

  formatRelativeTime: function(timestamp, nowMs) {
    if (!timestamp || !Number.isFinite(timestamp)) return 'not synced yet';
    var now = typeof nowMs === 'number' ? nowMs : Date.now();
    var elapsedSec = Math.max(0, Math.floor((now - timestamp) / 1000));
    if (elapsedSec < 15) return 'just now';
    if (elapsedSec < 60) return elapsedSec + 's ago';
    if (elapsedSec < 3600) return Math.floor(elapsedSec / 60) + 'm ago';
    if (elapsedSec < 86400) return Math.floor(elapsedSec / 3600) + 'h ago';
    return Math.floor(elapsedSec / 86400) + 'd ago';
  },

  getOfflineFreshnessState: function(options) {
    var opts = options || {};
    var online = typeof opts.online === 'boolean'
      ? opts.online
      : (typeof navigator !== 'undefined' ? navigator.onLine !== false : true);
    var syncedAt = opts.lastSyncedAt !== undefined ? opts.lastSyncedAt : this.lastSyncedAt;
    var nowMs = opts.nowMs !== undefined ? opts.nowMs : Date.now();
    var syncLabel = syncedAt ? ('Saved ' + this.formatRelativeTime(syncedAt, nowMs)) : 'Local IndexedDB ready';

    return {
      online: online,
      icon: online ? 'cloud_done' : 'cloud_off',
      symbol: online ? '\u25CF' : '\u25CB',
      statusLabel: online ? 'Online · Local-first' : 'Offline · Local-first',
      freshnessLabel: syncLabel
    };
  },

  formatStorageSummary: function(info) {
    var safeInfo = info || {};
    var usage = Number.isFinite(safeInfo.usage) && safeInfo.usage > 0 ? safeInfo.usage : 0;
    var quota = Number.isFinite(safeInfo.quota) && safeInfo.quota > 0 ? safeInfo.quota : 0;
    var percent = Number.isFinite(safeInfo.percent)
      ? Math.max(0, Math.min(100, Math.round(safeInfo.percent)))
      : (quota > 0 ? Math.max(0, Math.min(100, Math.round((usage / quota) * 100))) : 0);
    var usedMB = (usage / (1024 * 1024)).toFixed(1);
    var totalMB = (quota / (1024 * 1024)).toFixed(0);
    var severity = percent > 90 ? 'critical' : (percent > 70 ? 'warning' : 'normal');
    return {
      percent: percent,
      usedMB: usedMB,
      totalMB: totalMB,
      severity: severity,
      text: percent + '% (' + usedMB + ' MB / ' + totalMB + ' MB)'
    };
  },

  ensureFreshnessBanner: function() {
    if (!this.el || typeof document === 'undefined') return null;
    var existing = document.getElementById('file-manager-freshness-banner');
    if (existing) return existing;

    var host = this.el.querySelector('.file-manager-content') ||
      this.el.querySelector('.modal-body') ||
      this.el.querySelector('.file-manager-header') ||
      this.el.firstElementChild;
    if (!host) return null;

    var banner = document.createElement('div');
    banner.id = 'file-manager-freshness-banner';
    banner.setAttribute('role', 'status');
    banner.setAttribute('aria-live', 'polite');
    banner.style.cssText =
      'display:flex;align-items:center;justify-content:space-between;gap:8px;flex-wrap:wrap;' +
      'padding:6px 10px;margin:0 0 8px 0;border-radius:6px;font-size:12px;' +
      'background:rgba(255,255,255,0.05);border:1px solid rgba(255,255,255,0.12);' +
      'font-variant-numeric:tabular-nums;';
    banner.innerHTML =
      '<span class="fm-freshness-status" style="display:inline-flex;align-items:center;gap:6px;font-weight:600;"></span>' +
      '<span class="fm-freshness-meta" style="opacity:0.8;font-variant-numeric:tabular-nums;"></span>';

    var listEl = document.getElementById('file-list');
    if (listEl && listEl.parentNode) {
      listEl.parentNode.insertBefore(banner, listEl);
    } else {
      host.appendChild(banner);
    }
    return banner;
  },

  updateOfflineFreshnessBanner: function() {
    var banner = this.ensureFreshnessBanner();
    if (!banner) return;
    var state = this.getOfflineFreshnessState();
    var statusEl = banner.querySelector('.fm-freshness-status');
    var metaEl = banner.querySelector('.fm-freshness-meta');
    if (statusEl) {
      statusEl.textContent = state.symbol + ' ' + state.statusLabel;
      statusEl.style.color = state.online ? 'var(--color-success, #4ade80)' : 'var(--color-warning, #f59e0b)';
    }
    if (metaEl) {
      metaEl.textContent = state.freshnessLabel;
    }
  },

  switchCategory: function(category) {
    this.currentCategory = category;

    // Update tab buttons
    document.querySelectorAll('.file-tab').forEach(function(tab) {
      tab.classList.toggle('active', tab.dataset.category === category);
    });

    this.refreshList();
  },

  refreshList: function() {
    var listEl = document.getElementById('file-list');
    if (!listEl) return;

    // Check if filesystem is ready
    if (!FilesystemManager.ensureReady(false)) {
      listEl.innerHTML = '<div class="file-list-empty">Filesystem not ready. Please wait...</div>';
      return;
    }

    var files = [];

    if (this.currentCategory === 'recent') {
      // Get recent files
      var recent = FilesystemManager.getRecentFiles(20);
      files = recent.map(function(r) {
        var info = FilesystemManager.getFileInfo(r.filename);
        return {
          name: r.filename.split('/').pop(),
          path: r.filename,
          size: info ? info.size : 0,
          mtime: r.timestamp ? new Date(r.timestamp) : null,
          isDirectory: false
        };
      });
    } else {
      // Get files from directory
      var dir = this.categoryDirs[this.currentCategory];
      if (dir) {
        files = FilesystemManager.getDirectoryListing(dir);
      }
    }

    // Filter out directories and sort by name
    files = files.filter(f => !f.isDirectory);
    files.sort((a, b) => a.name.localeCompare(b.name));

    if (files.length === 0) {
      listEl.innerHTML = '<div class="file-list-empty">No files found</div>';
      return;
    }

    var self = this;
    var html = files.map(function(file) {
      var icon = self.getFileIcon(file.name);
      var size = self.formatSize(file.size);
      var date = file.mtime ? self.formatDate(file.mtime) : '-';

      return '<div class="file-item" data-path="' + self.escapeHtml(file.path) + '">' +
        '<div class="file-item-name">' +
          '<span class="material-symbols-outlined">' + icon + '</span>' +
          '<span>' + self.escapeHtml(file.name) + '</span>' +
        '</div>' +
        '<div class="file-item-size" style="font-variant-numeric: tabular-nums;">' + size + '</div>' +
        '<div class="file-item-date" style="font-variant-numeric: tabular-nums;">' + date + '</div>' +
        '<div class="file-item-actions">' +
          '<button class="file-action-btn" onclick="fileManager.renameFile(\'' + self.escapeHtml(file.path) + '\')" title="Rename">' +
            '<span class="material-symbols-outlined">edit</span>' +
          '</button>' +
          '<button class="file-action-btn" onclick="fileManager.downloadFile(\'' + self.escapeHtml(file.path) + '\')" title="Download">' +
            '<span class="material-symbols-outlined">download</span>' +
          '</button>' +
          '<button class="file-action-btn danger" onclick="fileManager.deleteFile(\'' + self.escapeHtml(file.path) + '\')" title="Delete">' +
            '<span class="material-symbols-outlined">delete</span>' +
          '</button>' +
        '</div>' +
      '</div>';
    }).join('');

    listEl.innerHTML = html;
  },

  updateStorageInfo: function() {
    var self = this;
    FilesystemManager.getStorageUsage().then(function(info) {
      var bar = document.getElementById('storage-bar');
      var text = document.getElementById('storage-text');
      var summary = self.formatStorageSummary(info);

      if (bar) {
        bar.style.width = summary.percent + '%';
        bar.classList.remove('warning', 'critical');
        if (summary.severity === 'critical') {
          bar.classList.add('critical');
        } else if (summary.severity === 'warning') {
          bar.classList.add('warning');
        }
      }

      if (text) {
        text.style.fontVariantNumeric = 'tabular-nums';
        text.textContent = summary.text;
      }
      self.updateOfflineFreshnessBanner();
    });
  },

  getFileIcon: function(filename) {
    var ext = filename.toLowerCase().match(/\.[^.]+$/);
    ext = ext ? ext[0] : '';
    return this.fileIcons[ext] || this.fileIcons['default'];
  },

  formatSize: function(bytes) {
    if (!bytes) return '0 B';
    var k = 1024;
    var sizes = ['B', 'KB', 'MB', 'GB'];
    var i = Math.floor(Math.log(bytes) / Math.log(k));
    return parseFloat((bytes / Math.pow(k, i)).toFixed(1)) + ' ' + sizes[i];
  },

  formatDate: function(date) {
    if (!date || !(date instanceof Date)) return '-';
    var year = date.getFullYear();
    var month = String(date.getMonth() + 1).padStart(2, '0');
    var day = String(date.getDate()).padStart(2, '0');
    return year + '-' + month + '-' + day;
  },

  escapeHtml: function(text) {
    var div = document.createElement('div');
    div.textContent = text;
    return div.innerHTML.replace(/'/g, "\\'");
  },

  describeDeleteConfirmation: function(path, fileInfo) {
    var filename = (path || '').split('/').pop() || 'this file';
    var extMatch = filename.toLowerCase().match(/\.[^.]+$/);
    var ext = extMatch ? extMatch[0] : '';
    var isCachedAsset = ext === '.sfc' || ext === '.smc' || ext === '.yaze' || ext === '.yproj' || ext === '.srm' || ext === '.sav';
    var sizeText = fileInfo && typeof fileInfo.size === 'number' && fileInfo.size > 0
      ? (' (' + this.formatSize(fileInfo.size) + ')')
      : '';
    var scopeNote = isCachedAsset
      ? 'This removes the cached local copy from browser storage and cannot be undone.'
      : 'This action cannot be undone.';
    return {
      filename: filename,
      isCachedAsset: isCachedAsset,
      message: 'Delete "' + filename + '"' + sizeText + '? ' + scopeNote
    };
  },

  ensureDeleteConfirmDialog: function() {
    var existing = document.getElementById('delete-confirm-dialog');
    if (existing) return existing;
    if (this._fallbackDeleteDialog) return this._fallbackDeleteDialog;
    if (typeof document === 'undefined' || !document.body) return null;

    var overlay = document.createElement('div');
    overlay.id = 'delete-confirm-dialog';
    overlay.setAttribute('role', 'alertdialog');
    overlay.setAttribute('aria-modal', 'true');
    overlay.setAttribute('aria-labelledby', 'delete-confirm-title');
    overlay.setAttribute('aria-describedby', 'delete-confirm-message');
    overlay.style.cssText =
      'display:none;position:fixed;inset:0;z-index:10050;background:rgba(0,0,0,0.65);' +
      'align-items:center;justify-content:center;padding:16px;';
    overlay.innerHTML =
      '<div style="background:#22262e;color:#e6ebf2;border:1px solid #3a414e;border-radius:10px;max-width:420px;width:100%;padding:20px;">' +
        '<h3 id="delete-confirm-title" style="margin:0 0 8px 0;font-size:16px;">Confirm Local File Deletion</h3>' +
        '<p id="delete-confirm-message" style="margin:0 0 16px 0;font-size:14px;line-height:1.5;color:#c3cbd8;"></p>' +
        '<div style="display:flex;justify-content:flex-end;gap:8px;">' +
          '<button type="button" id="delete-cancel-btn" style="min-height:44px;padding:8px 16px;border-radius:6px;border:1px solid #4a5262;background:#2b303a;color:#e6ebf2;cursor:pointer;">Cancel</button>' +
          '<button type="button" id="delete-confirm-btn" style="min-height:44px;padding:8px 16px;border-radius:6px;border:none;background:#dc2626;color:#ffffff;font-weight:600;cursor:pointer;">Delete Permanently</button>' +
        '</div>' +
      '</div>';
    document.body.appendChild(overlay);
    var cancelBtn = overlay.querySelector('#delete-cancel-btn');
    var confirmBtn = overlay.querySelector('#delete-confirm-btn');
    if (cancelBtn) cancelBtn.addEventListener('click', () => this.cancelDelete());
    if (confirmBtn) confirmBtn.addEventListener('click', () => this.confirmDelete());
    overlay.addEventListener('click', (e) => {
      if (e.target === overlay) this.cancelDelete();
    });
    this._fallbackDeleteDialog = overlay;
    return overlay;
  },

  // Delete file with explicit confirmation (prevents premature destructive removal)
  deleteFile: function(path) {
    if (!path) return false;
    this.pendingDeletePath = path;
    var fileInfo = (typeof FilesystemManager !== 'undefined' && typeof FilesystemManager.getFileInfo === 'function')
      ? FilesystemManager.getFileInfo(path)
      : null;
    var details = this.describeDeleteConfirmation(path, fileInfo);
    var dialog = this.ensureDeleteConfirmDialog();
    var msg = document.getElementById('delete-confirm-message');
    if (msg) {
      msg.textContent = details.message;
    }
    if (dialog) {
      dialog.style.display = 'flex';
      var cancelBtn = dialog.querySelector('#delete-cancel-btn') || dialog.querySelector('button');
      if (cancelBtn && typeof cancelBtn.focus === 'function') {
        cancelBtn.focus();
      }
      return true;
    }
    return false;
  },

  confirmDelete: function() {
    var deleted = false;
    if (this.pendingDeletePath) {
      var targetPath = this.pendingDeletePath;
      var success = FilesystemManager.deleteFile(targetPath);
      if (success) {
        deleted = true;
        this.lastSyncedAt = Date.now();
        console.log('File deleted:', targetPath);
      } else {
        if (typeof window !== 'undefined' && window.showYazeToast) {
          window.showYazeToast('Failed to delete file', 'error', 4000);
        } else if (typeof alert === 'function') {
          alert('Failed to delete file');
        }
      }
      this.pendingDeletePath = null;
    }
    var dialog = document.getElementById('delete-confirm-dialog');
    if (dialog) {
      dialog.style.display = 'none';
    }
    this.refreshList();
    this.updateStorageInfo();
    return deleted;
  },

  cancelDelete: function() {
    this.pendingDeletePath = null;
    var dialog = document.getElementById('delete-confirm-dialog');
    if (dialog) {
      dialog.style.display = 'none';
    }
  },

  // Rename file with dialog
  renameFile: function(path) {
    this.pendingRenamePath = path;
    this.setRenameError('');
    var filename = path.split('/').pop();
    var input = document.getElementById('rename-input');
    if (input) {
      input.value = filename;
      input.select();
    }
    document.getElementById('rename-dialog').style.display = 'flex';
    if (input) input.focus();
  },

  setRenameError: function(message) {
    var error = document.getElementById('rename-error');
    var input = document.getElementById('rename-input');
    if (error) error.textContent = message;
    if (input) input.setAttribute('aria-invalid', message ? 'true' : 'false');
  },

  confirmRename: function() {
    if (!this.pendingRenamePath) return;
    var input = document.getElementById('rename-input');
    var newName = input ? input.value.trim() : '';

    if (!newName || newName === '.' || newName === '..' || /[/\\\0]/.test(newName)) {
      this.setRenameError('Enter a filename, not a path.');
      return;
    }

    var oldPath = this.pendingRenamePath;
    var newPath = oldPath.slice(0, oldPath.lastIndexOf('/') + 1) + newName;
    if (oldPath !== newPath) {
      if (FilesystemManager.fileExists(newPath)) {
        this.setRenameError('A file or folder with that name already exists.');
        return;
      }
      if (!FilesystemManager.renameFile(oldPath, newPath)) {
        this.setRenameError('Could not rename this file. Try again or choose another name.');
        return;
      }
    }

    this.cancelRename();
    this.refreshList();
  },

  cancelRename: function() {
    this.pendingRenamePath = null;
    this.setRenameError('');
    document.getElementById('rename-dialog').style.display = 'none';
  },

  // Download file
  downloadFile: function(path) {
    FilesystemManager.downloadFile(path);
  },

  // Handle file upload
  handleUpload: function(file) {
    if (!FilesystemManager.ensureReady()) return;

    var self = this;
    var reader = new FileReader();

    reader.onload = function(e) {
      var data = new Uint8Array(e.target.result);
      var dir = self.categoryDirs[self.currentCategory] || '/.yaze/roms';
      var filename = dir + '/' + file.name;

      try {
        // Ensure directory exists
        try { FS.mkdir(dir); } catch(mkErr) {}

        FS.writeFile(filename, data);
        console.log('Uploaded file:', filename, data.length, 'bytes');

        // Sync to IndexedDB
        FilesystemManager.syncAll();
        self.lastSyncedAt = Date.now();

        self.refreshList();
        self.updateStorageInfo();
      } catch (err) {
        console.error('Upload error:', err);
        alert('Failed to upload file: ' + err.message);
      }
    };

    reader.onerror = function() {
      alert('Failed to read file');
    };

    reader.readAsArrayBuffer(file);
  }
};

// Initialize file manager on load
if (typeof window !== 'undefined') {
  window.fileManager = fileManager;
}
if (typeof document !== 'undefined') {
  document.addEventListener('DOMContentLoaded', function() {
    fileManager.init();
  });
}
