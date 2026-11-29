// ============================================================
// GitForge 前端逻辑（Vue 3 全局构建）
// ============================================================

// ---------- 与 C++ 后端的消息桥 ----------
(function () {
  const pending = {};
  let nextId = 1;

  window.git = {
    call(method, params) {
      return new Promise((resolve, reject) => {
        const id = nextId++;
        pending[id] = { resolve, reject };
        window.chrome.webview.postMessage({ id, method, params: params || {} });
        // 超时保护
        setTimeout(() => {
          if (pending[id]) {
            delete pending[id];
            reject(new Error('请求超时'));
          }
        }, 120000);
      });
    }
  };

  window.chrome.webview.addEventListener('message', (e) => {
    let data;
    try { data = typeof e.data === 'string' ? JSON.parse(e.data) : e.data; } catch { return; }
    if (data && data.id !== undefined && pending[data.id]) {
      const p = pending[data.id];
      delete pending[data.id];
      const r = data.result || {};
      if (r.ok === false) p.reject(new Error(r.error || '操作失败'));
      else p.resolve(r);
    }
  });
})();

function escapeHtml(s) {
  return s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
}

function renderDiff(patch) {
  if (!patch) return '<span class="ln-ctx">无差异</span>';
  const lines = patch.split('\n');
  const out = [];
  for (const raw of lines) {
    const line = raw;
    let cls = 'ln-ctx';
    if (line.startsWith('diff --git') || line.startsWith('index ') || line.startsWith('---') || line.startsWith('+++') || line.startsWith('From ') || line.startsWith('Subject:') || line.startsWith('---')) {
      cls = 'ln-meta';
    } else if (line.startsWith('@@')) {
      cls = 'ln-hunk';
    } else if (line.startsWith('+')) {
      cls = 'ln-add';
    } else if (line.startsWith('-')) {
      cls = 'ln-del';
    }
    out.push('<span class="' + cls + '">' + escapeHtml(line) + '</span>');
  }
  return out.join('\n');
}

const { createApp } = Vue;

createApp({
  data() {
    return {
      // 仓库
      repo: false,
      repoPath: '',
      currentBranch: '',
      recent: [],

      // 变更
      tab: 'changes',
      files: [],
      selected: '',
      selectedStaged: false,
      diffPatch: '',
      commitMessage: '',

      // 历史
      commits: [],

      // 分支
      branchList: [],
      newBranchName: '',

      // 远程
      remotes: [],

      // 克隆
      showClone: false,
      cloneUrl: '',
      cloneDest: '',

      // 账号
      ghUser: '',
      ghToken: '',

      busy: false,
      toast: null,
    };
  },

  computed: {
    repoName() {
      return this.basename(this.repoPath);
    },
    stagedFiles() {
      return this.files.filter(f => f.staged);
    },
    unstagedFiles() {
      return this.files.filter(f => !f.staged);
    },
    renderedDiff() {
      return renderDiff(this.diffPatch);
    },
  },

  methods: {
    basename(p) {
      if (!p) return '';
      const parts = p.replace(/[\\/]+$/, '').split(/[\\/]/);
      return parts[parts.length - 1];
    },
    showToast(text, type = 'info') {
      this.toast = { text, type };
      clearTimeout(this._toastTimer);
      this._toastTimer = setTimeout(() => { this.toast = null; }, 3000);
    },
    statusLetter(f) {
      switch (f.status) {
        case 'untracked': return 'U';
        case 'modified': return 'M';
        case 'deleted': return 'D';
        case 'renamed': return 'R';
        default: return 'M';
      }
    },
    statusClass(f) {
      if (f.status === 'untracked') return 'st-added';
      if (f.status === 'deleted') return 'st-deleted';
      return 'st-modified';
    },
    firstLine(msg) {
      if (!msg) return '';
      return msg.split('\n')[0];
    },
    fmtTime(t) {
      if (!t) return '';
      const d = new Date(t * 1000);
      const pad = n => String(n).padStart(2, '0');
      return `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())} ${pad(d.getHours())}:${pad(d.getMinutes())}`;
    },

    // ---------- 初始化 ----------
    async init() {
      try {
        const r = await window.git.call('loadConfig');
        const cfg = r.config || {};
        if (cfg.github) {
          this.ghUser = cfg.github.username || '';
          this.ghToken = cfg.github.token || '';
        }
        this.recent = cfg.recent || [];
        if (this.ghToken) {
          await window.git.call('setCredentials', { username: this.ghUser, token: this.ghToken });
        }
        // 若有上次打开的仓库则自动加载
        if (cfg.lastRepo) {
          this.loadRepo(cfg.lastRepo, true);
        }
      } catch (e) { /* 忽略 */ }
    },

    // ---------- 仓库操作 ----------
    async loadRepo(path, silent) {
      if (!path) return;
      try {
        const r = await window.git.call('openRepo', { path });
        this.repo = true;
        this.repoPath = path;
        this.currentBranch = r.head || '';
        this.files = r.status || [];
        this.remotes = r.remotes || [];
        this.selected = '';
        this.diffPatch = '';
        this.tab = 'changes';
        this.commitMessage = '';

        this.recent = this.recent.filter(x => x !== path);
        this.recent.unshift(path);
        this.recent = this.recent.slice(0, 10);
        await this.persistConfig();

        this.refresh();
      } catch (e) {
        if (!silent) this.showToast(e.message, 'error');
      }
    },

    async refresh() {
      try {
        const [st, br, cb] = await Promise.all([
          window.git.call('status', { path: this.repoPath }),
          window.git.call('branches', { path: this.repoPath }),
          window.git.call('currentBranch', { path: this.repoPath }),
        ]);
        this.files = st.files || [];
        this.branchList = br.branches || [];
        this.currentBranch = cb.branch || this.currentBranch;
      } catch (e) {
        this.showToast(e.message, 'error');
      }
    },

    async persistConfig() {
      const cfg = {
        github: { username: this.ghUser, token: this.ghToken },
        recent: this.recent,
        lastRepo: this.repoPath,
      };
      await window.git.call('saveConfig', { config: cfg });
    },

    async openFolder() {
      const r = await window.git.call('selectFolder');
      if (!r.folder) return;
      this.loadRepo(r.folder);
    },

    async newRepo() {
      const r = await window.git.call('selectFolder');
      if (!r.folder) return;
      try {
        await window.git.call('initRepo', { path: r.folder });
        this.showToast('已初始化仓库', 'success');
        this.loadRepo(r.folder);
      } catch (e) {
        this.showToast(e.message, 'error');
      }
    },

    async pickCloneDest() {
      const r = await window.git.call('selectFolder');
      if (r.folder) this.cloneDest = r.folder;
    },

    async doClone() {
      if (!this.cloneUrl.trim() || !this.cloneDest.trim()) {
        this.showToast('请填写仓库地址和目标目录', 'error');
        return;
      }
      this.busy = true;
      try {
        const dest = this.cloneDest;
        const r = await window.git.call('cloneRepo', { url: this.cloneUrl.trim(), path: dest });
        this.showToast('克隆完成', 'success');
        this.showClone = false;
        this.cloneUrl = '';
        this.loadRepo(dest);
      } catch (e) {
        this.showToast('克隆失败：' + e.message, 'error');
      } finally {
        this.busy = false;
      }
    },

    // ---------- 变更 ----------
    async selectFile(f, staged) {
      this.selected = f.path;
      this.selectedStaged = staged;
      try {
        const r = await window.git.call('diff', { path: this.repoPath, file: f.path, staged });
        this.diffPatch = r.patch || '';
      } catch (e) {
        this.diffPatch = '';
      }
    },

    async toggleStage(f, stage) {
      try {
        await window.git.call('stage', { path: this.repoPath, files: [f.path], stage });
        if (this.selected === f.path) this.diffPatch = '';
        this.refresh();
      } catch (e) {
        this.showToast(e.message, 'error');
      }
    },

    async doCommit() {
      if (!this.commitMessage.trim()) return;
      this.busy = true;
      try {
        await window.git.call('commit', { path: this.repoPath, message: this.commitMessage.trim() });
        this.showToast('提交成功', 'success');
        this.commitMessage = '';
        this.selected = '';
        this.diffPatch = '';
        this.refresh();
      } catch (e) {
        this.showToast('提交失败：' + e.message, 'error');
      } finally {
        this.busy = false;
      }
    },

    // ---------- 历史 ----------
    async switchTab(name) {
      this.tab = name;
      if (name === 'history') {
        const r = await window.git.call('log', { path: this.repoPath, count: 200 });
        this.commits = r.commits || [];
      } else if (name === 'branches') {
        this.refresh();
      } else if (name === 'remote') {
        const r = await window.git.call('remotes', { path: this.repoPath });
        this.remotes = r.remotes || [];
      }
    },

    // ---------- 分支 ----------
    async createBranch() {
      if (!this.newBranchName.trim()) return;
      try {
        await window.git.call('createBranch', { path: this.repoPath, name: this.newBranchName.trim() });
        this.showToast('分支已创建', 'success');
        this.newBranchName = '';
        this.refresh();
      } catch (e) {
        this.showToast(e.message, 'error');
      }
    },

    async checkoutBranch(name) {
      try {
        await window.git.call('checkoutBranch', { path: this.repoPath, name });
        this.showToast('已切换到 ' + name, 'success');
        this.refresh();
        // 重新加载完整状态
        this.loadRepo(this.repoPath, true);
      } catch (e) {
        this.showToast('切换失败：' + e.message, 'error');
      }
    },

    // ---------- 远程 ----------
    async doPush() {
      this.busy = true;
      try {
        await window.git.call('push', { path: this.repoPath });
        this.showToast('推送成功', 'success');
      } catch (e) {
        this.showToast('推送失败：' + e.message, 'error');
      } finally {
        this.busy = false;
      }
    },
    async doPull() {
      this.busy = true;
      try {
        await window.git.call('pull', { path: this.repoPath });
        this.showToast('拉取成功', 'success');
        this.refresh();
      } catch (e) {
        this.showToast('拉取失败：' + e.message, 'error');
      } finally {
        this.busy = false;
      }
    },
    async doFetch() {
      this.busy = true;
      try {
        await window.git.call('fetch', { path: this.repoPath });
        this.showToast('抓取成功', 'success');
      } catch (e) {
        this.showToast('抓取失败：' + e.message, 'error');
      } finally {
        this.busy = false;
      }
    },

    async saveAccount() {
      try {
        await window.git.call('setCredentials', { username: this.ghUser, token: this.ghToken });
        await this.persistConfig();
        this.showToast('账号已保存', 'success');
      } catch (e) {
        this.showToast(e.message, 'error');
      }
    },
  },

  mounted() {
    this.init();
  },
}).mount('#app');
