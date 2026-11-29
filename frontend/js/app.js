/* GitForge 前端逻辑：原生 JS，无第三方依赖 */

(() => {
  "use strict";

  /* ---------- 与 C++ 后端通信 ---------- */

  const hasBridge = !!(window.chrome && window.chrome.webview);

  const pending = new Map();
  let seq = 0;

  function api(action, payload = {}) {
    return new Promise((resolve, reject) => {
      if (!hasBridge) {
        reject(new Error("当前不在 GitForge 客户端中，无法执行 Git 操作"));
        return;
      }
      const id = ++seq;
      pending.set(id, { resolve, reject });
      window.chrome.webview.postMessage({ id, action, payload });
    });
  }

  if (hasBridge) {
    window.chrome.webview.addEventListener("message", (event) => {
      const msg = event.data;
      if (!msg || typeof msg !== "object") return;
      const entry = pending.get(msg.id);
      if (!entry) return;
      pending.delete(msg.id);
      if (msg.ok) entry.resolve(msg.data);
      else {
        const err = new Error(msg.error || "操作失败");
        err.code = msg.code || "GIT";
        entry.reject(err);
      }
    });
  }

  /* ---------- 状态 ---------- */

  const S = {
    repo: null,           // 当前仓库状态（path/name/branch...）
    status: null,         // repo.status 返回值
    view: "changes",
    selection: null,      // {path, staged}
    branches: [],
    logs: [],
    selectedCommit: null,
    selectedCommitFile: null,
    settings: null,
    recent: [],
  };

  const $ = (id) => document.getElementById(id);

  /* ---------- 工具函数 ---------- */

  function escapeHtml(text) {
    return String(text ?? "")
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;");
  }

  function splitPath(path) {
    const slash = path.lastIndexOf("/");
    return slash < 0 ? ["", path] : [path.slice(0, slash + 1), path.slice(slash + 1)];
  }

  const STATUS_TEXT = {
    new: "新增",
    modified: "修改",
    deleted: "删除",
    renamed: "重命名",
    typechange: "类型变更",
  };

  function relTime(seconds) {
    if (!seconds) return "";
    const now = Math.floor(Date.now() / 1000);
    const delta = Math.max(0, now - seconds);
    if (delta < 60) return "刚刚";
    if (delta < 3600) return `${Math.floor(delta / 60)} 分钟前`;
    if (delta < 86400) return `${Math.floor(delta / 3600)} 小时前`;
    if (delta < 86400 * 30) return `${Math.floor(delta / 86400)} 天前`;
    const d = new Date(seconds * 1000);
    return `${d.getFullYear()}-${String(d.getMonth() + 1).padStart(2, "0")}-${String(d.getDate()).padStart(2, "0")}`;
  }

  let toastTimer = null;
  function toast(message, isError = false) {
    const el = $("toast");
    el.textContent = message;
    el.className = "toast" + (isError ? " is-error" : "");
    el.hidden = false;
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => { el.hidden = true; }, isError ? 6500 : 3200);
  }

  let busyDepth = 0;
  function busy(text) {
    busyDepth += 1;
    $("busy-text").textContent = text || "正在处理…";
    $("busy").hidden = false;
  }
  function idle() {
    busyDepth = Math.max(0, busyDepth - 1);
    if (busyDepth === 0) $("busy").hidden = true;
  }

  function friendlyError(err) {
    const raw = err && err.message ? err.message : "操作失败";
    if (err && err.code === "AUTH") {
      return "认证失败：请在「设置」里检查 GitHub 用户名与 Token，确认该 Token 具有 repo 权限。\n" + raw;
    }
    if (err && err.code === "CONFLICT") {
      return "存在冲突：请在命令行或编辑器中手动解决冲突后重试。\n" + raw;
    }
    if (err && err.code === "NO_SIGNATURE") {
      return "还没配置提交身份：请在「设置」里填写用户名与邮箱。\n" + raw;
    }
    if (err && err.code === "NO_REPO") {
      return "请先打开或克隆一个仓库。";
    }
    return raw;
  }

  /* ---------- 渲染 ---------- */

  function renderRecent() {
    const rail = $("recent-list");
    const welcome = $("welcome-recent-list");
    const items = S.recent || [];

    rail.innerHTML = "";
    welcome.innerHTML = "";
    $("recent-empty").hidden = items.length > 0;
    $("welcome-recent").hidden = items.length === 0;

    for (const item of items) {
      const li = document.createElement("li");
      if (S.status && S.status.path && samePath(item.path, S.status.path)) li.classList.add("is-active");
      li.title = item.path;
      li.innerHTML = `<span class="dot"></span><span class="r-name">${escapeHtml(item.name || item.path)}</span>` +
        (item.exists === false ? '<span class="r-missing">已丢失</span>' : "");
      li.addEventListener("click", () => openRepo(item.path));
      rail.appendChild(li);

      const w = document.createElement("li");
      w.innerHTML = `<span>${escapeHtml(item.name || item.path)}</span><span class="p">${escapeHtml(item.path)}</span>`;
      w.addEventListener("click", () => openRepo(item.path));
      welcome.appendChild(w);
    }
  }

  function samePath(a, b) {
    if (!a || !b) return false;
    const na = a.replace(/[\\/]+$/, "").toLowerCase();
    const nb = b.replace(/[\\/]+$/, "").toLowerCase();
    return na === nb;
  }

  function renderHeader() {
    const hasRepo = !!S.status;
    const repo = S.status || {};

    $("repo-name").textContent = repo.name || "未打开仓库";
    $("branch-name").textContent = repo.branch || (repo.detached ? "游离 HEAD" : "—");
    $("btn-branch").disabled = !hasRepo;
    $("btn-fetch").disabled = !hasRepo;
    $("btn-pull").disabled = !hasRepo;
    $("btn-push").disabled = !hasRepo;
    $("btn-explorer").disabled = !hasRepo;
    $("btn-remote").disabled = !(repo.remoteUrl && /^https?:/i.test(repo.remoteUrl));

    let badge = "";
    const ahead = repo.ahead || 0;
    const behind = repo.behind || 0;
    if (ahead) badge += `↑${ahead}`;
    if (behind) badge += ` ↓${behind}`;
    const sync = $("sync-badge");
    sync.hidden = !badge;
    sync.textContent = badge;

    $("status-path").textContent = repo.path || "尚未打开仓库";
    let right = "";
    if (hasRepo) {
      right = `${repo.branch || "—"}`;
      if (repo.ahead) right += ` · 待推送 ${repo.ahead}`;
      if (repo.behind) right += ` · 待拉取 ${repo.behind}`;
    }
    $("status-right").textContent = right;

    $("btn-commit").textContent = `提交到 ${repo.branch || "—"}`;
  }

  function renderChanges() {
    const status = S.status || { staged: [], unstaged: [] };
    const staged = status.staged || [];
    const unstaged = status.unstaged || [];

    $("change-count").textContent = String(staged.length + unstaged.length);
    $("staged-count").textContent = String(staged.length);
    $("unstaged-count").textContent = String(unstaged.length);

    $("group-staged").hidden = staged.length === 0;
    $("group-unstaged").hidden = unstaged.length === 0;
    $("changes-empty").hidden = staged.length + unstaged.length > 0;

    $("list-staged").innerHTML = staged.map((f) => fileRowHtml(f, true)).join("");
    $("list-unstaged").innerHTML = unstaged.map((f) => fileRowHtml(f, false)).join("");

    const canCommit = staged.length > 0 && $("commit-summary").value.trim().length > 0;
    $("btn-commit").disabled = !canCommit;
    $("btn-stage-all").disabled = unstaged.length === 0;
    $("btn-unstage-all").disabled = staged.length === 0;

    $("commit-hint").textContent = staged.length === 0
      ? "暂存文件后即可提交"
      : `已暂存 ${staged.length} 个文件`;
  }

  function fileRowHtml(file, staged) {
    const [dir, name] = splitPath(file.path);
    const selected = S.selection && S.selection.path === file.path && S.selection.staged === staged;
    const statusText = STATUS_TEXT[file.status] || file.status;
    return `<li class="file-row${selected ? " is-selected" : ""}" data-path="${escapeHtml(file.path)}" data-staged="${staged}">
      <span class="check${staged ? " is-on" : ""}" role="checkbox" aria-checked="${staged ? "true" : "false"}">${staged ? CHECK_SVG : ""}</span>
      <span class="path">${escapeHtml(dir)}<b>${escapeHtml(name)}</b></span>
      <span class="status status-${escapeHtml(file.status)}">${escapeHtml(statusText)}</span>
    </li>`;
  }

  const CHECK_SVG = '<svg viewBox="0 0 10 10" aria-hidden="true"><path d="M1.6 5.2l2.2 2.2L8.6 2.4" fill="none" stroke="currentColor" stroke-width="1.7" stroke-linecap="round"/></svg>';

  function renderAll() {
    renderHeader();
    renderChanges();
    renderRecent();
  }

  /* ---------- 差异渲染 ---------- */

  function renderPatch(patch, binary) {
    const wrap = $("diff");
    wrap.innerHTML = "";

    if (binary) {
      const note = document.createElement("div");
      note.className = "diff-note";
      note.textContent = "这是二进制文件，无法以文本形式预览差异。";
      wrap.appendChild(note);
      return;
    }
    if (!patch || !patch.trim()) {
      const note = document.createElement("div");
      note.className = "diff-note";
      note.textContent = "没有可显示的差异（文件内容相同或为纯模式变更）。";
      wrap.appendChild(note);
      return;
    }

    const lines = patch.replace(/\r\n/g, "\n").split("\n");
    if (lines.length && lines[lines.length - 1] === "") lines.pop();

    let oldLine = 0;
    let newLine = 0;
    let inHunk = false;
    let rendered = 0;
    const frag = document.createDocumentFragment();

    for (const raw of lines) {
      if (rendered > 4000) {
        const note = document.createElement("div");
        note.className = "diff-note";
        note.textContent = "差异内容过长，仅显示前 4000 行。";
        frag.appendChild(note);
        break;
      }

      if (raw.startsWith("\\")) continue;
      if (
        raw.startsWith("diff --git") || raw.startsWith("index ") ||
        raw.startsWith("--- ") || raw.startsWith("+++ ") ||
        raw.startsWith("new file mode") || raw.startsWith("deleted file mode") ||
        raw.startsWith("old mode") || raw.startsWith("new mode") ||
        raw.startsWith("similarity index") || raw.startsWith("rename from") ||
        raw.startsWith("rename to") || raw.startsWith("Binary files")
      ) {
        continue; // 技术性文件头，普通用户不需要看
      }

      if (raw.startsWith("@@")) {
        inHunk = true;
        const m = raw.match(/@@ -(\d+)(?:,\d+)? \+(\d+)(?:,\d+)? @@/);
        if (m) {
          oldLine = parseInt(m[1], 10);
          newLine = parseInt(m[2], 10);
        }
        frag.appendChild(diffLine("hunk", "", raw));
        rendered += 1;
        continue;
      }

      if (!inHunk) continue;

      let cls = "";
      let num = "";
      if (raw.startsWith("+")) {
        cls = "add"; num = String(newLine++);
      } else if (raw.startsWith("-")) {
        cls = "del"; num = String(oldLine++);
      } else {
        cls = ""; num = String(newLine++);
        oldLine += 1;
      }
      const text = raw.length ? raw.slice(1) : "";
      frag.appendChild(diffLine(cls, num, text || " "));
      rendered += 1;
    }

    wrap.appendChild(frag);
  }

  function diffLine(cls, num, text) {
    const div = document.createElement("div");
    div.className = "dline" + (cls ? " " + cls : "");
    div.innerHTML = `<span class="ln">${escapeHtml(num)}</span><span class="txt">${escapeHtml(text) || " "}</span>`;
    return div;
  }

  async function showDiff(file) {
    S.selection = { path: file.path, staged: file.staged };
    renderChanges();
    $("detail-head").hidden = false;
    $("commit-detail").hidden = true;
    $("detail-placeholder").hidden = true;
    $("diff").hidden = false;
    $("btn-close-detail").hidden = false;
    $("detail-file").textContent = file.path;
    $("detail-tag").hidden = !file.staged;
    $("btn-discard").hidden = file.staged;
    $("diff").innerHTML = '<div class="diff-note">正在读取差异…</div>';

    try {
      const data = await api("repo.diff", { path: file.path, staged: !!file.staged });
      if (!S.selection || S.selection.path !== file.path) return;
      renderPatch(data.patch || "", data.binary);
    } catch (err) {
      $("diff").innerHTML = `<div class="diff-note">${escapeHtml(friendlyError(err))}</div>`;
    }
  }

  function clearDetail() {
    S.selection = null;
    $("detail-head").hidden = true;
    $("commit-detail").hidden = true;
    $("diff").hidden = true;
    $("detail-placeholder").hidden = false;
    $("detail-placeholder").querySelector("p").textContent = "选择左侧文件查看差异";
    renderChanges();
  }

  /* ---------- 仓库操作 ---------- */

  async function openRepo(path) {
    busy("正在打开仓库…");
    try {
      S.status = await api("repo.open", { path });
      const data = await api("state.get");
      S.recent = data.recent || [];
      S.settings = data;
      S.view = "changes";
      S.logs = [];
      S.selectedCommit = null;
      $("welcome").hidden = true;
      $("btn-settings").disabled = false;
      setView("changes");
      renderAll();
      clearDetail();
      await loadUserConfigIntoForm();
      toast(`已打开 ${S.status.name}`);
    } catch (err) {
      toast(friendlyError(err), true);
    } finally {
      idle();
    }
  }

  async function refreshStatus() {
    if (!S.status) return;
    try {
      S.status = await api("repo.status");
      renderAll();
      if (S.selection) {
        const all = [...(S.status.staged || []).map((f) => ({ ...f, staged: true })),
                     ...(S.status.unstaged || []).map((f) => ({ ...f, staged: false }))];
        const still = all.find((f) => f.path === S.selection.path && f.staged === S.selection.staged);
        if (!still) clearDetail();
      }
      if (S.view === "history") await loadLogs();
    } catch (err) {
      toast(friendlyError(err), true);
    }
  }

  async function stageFiles(paths) {
    try {
      await api("repo.stage", { paths });
      await refreshStatus();
    } catch (err) {
      toast(friendlyError(err), true);
    }
  }

  async function unstageFiles(paths) {
    try {
      await api("repo.unstage", { paths });
      await refreshStatus();
    } catch (err) {
      toast(friendlyError(err), true);
    }
  }

  async function discardFiles(paths) {
    try {
      await api("repo.discard", { paths });
      toast("已撤销更改");
      await refreshStatus();
      clearDetail();
    } catch (err) {
      toast(friendlyError(err), true);
    }
  }

  /* ---------- 提交 ---------- */

  async function commit() {
    const summary = $("commit-summary").value.trim();
    const body = $("commit-body").value.trim();
    if (!summary) {
      toast("请填写提交摘要", true);
      $("commit-summary").focus();
      return;
    }
    if (!S.status || !(S.status.staged || []).length) {
      toast("请先暂存要提交的文件", true);
      return;
    }
    busy("正在提交…");
    try {
      const result = await api("repo.commit", { summary, body });
      $("commit-summary").value = "";
      $("commit-body").value = "";
      $("commit-body").hidden = true;
      $("btn-toggle-body").textContent = "添加描述";
      toast(`已提交 ${result.hash}：${result.summary}`);
      await refreshStatus();
    } catch (err) {
      toast(friendlyError(err), true);
    } finally {
      idle();
    }
  }

  /* ---------- 分支 ---------- */

  function closeBranchMenu() {
    const menu = $("branch-menu");
    if (menu) menu.remove();
  }

  async function openBranchMenu() {
    closeBranchMenu();
    try {
      const data = await api("repo.branches");
      S.branches = data.list || [];
    } catch (err) {
      toast(friendlyError(err), true);
      return;
    }

    const menu = document.createElement("div");
    menu.className = "branch-menu";
    menu.id = "branch-menu";

    for (const b of S.branches) {
      const item = document.createElement("button");
      item.className = "branch-item" + (b.isHead ? " is-current" : "");
      item.innerHTML = `<span class="b-check">${b.isHead ? "✓" : ""}</span><span class="b-name">${escapeHtml(b.name)}</span>`;
      item.addEventListener("click", async () => {
        closeBranchMenu();
        if (b.isHead) return;
        busy(`正在切换到 ${b.name}…`);
        try {
          await api("repo.checkout", { name: b.name });
          toast(`已切换到分支 ${b.name}`);
          await refreshStatus();
        } catch (err) {
          toast(friendlyError(err), true);
        } finally {
          idle();
        }
      });
      menu.appendChild(item);
    }

    const divider = document.createElement("div");
    divider.className = "branch-divider";
    menu.appendChild(divider);

    const create = document.createElement("button");
    create.className = "branch-item action";
    create.textContent = "＋ 新建分支…";
    create.addEventListener("click", () => {
      closeBranchMenu();
      $("branch-base").textContent = S.status ? S.status.branch : "—";
      $("branch-input").value = "";
      showModal("modal-branch");
      $("branch-input").focus();
    });
    menu.appendChild(create);

    document.body.appendChild(menu);
    const chip = $("btn-branch").getBoundingClientRect();
    menu.style.left = `${Math.min(chip.left, window.innerWidth - 260)}px`;
    menu.style.top = `${chip.bottom + 6}px`;

    setTimeout(() => {
      document.addEventListener("click", function once(e) {
        if (!menu.contains(e.target) && e.target.id !== "btn-branch") {
          closeBranchMenu();
          document.removeEventListener("click", once, true);
        }
      }, true);
    }, 0);
  }

  async function createBranch() {
    const name = $("branch-input").value.trim();
    if (!name) {
      toast("请输入分支名称", true);
      return;
    }
    if (/[\s~^:?*\[\\]|\.\.|^\/|\/$|@\{/.test(name)) {
      toast("分支名包含不合法字符（空格、~ ^ : ? * [ \\ .. 等）", true);
      return;
    }
    busy(`正在创建分支 ${name}…`);
    try {
      await api("repo.createBranch", { name, checkout: true });
      hideModal("modal-branch");
      toast(`已创建并切换到分支 ${name}`);
      await refreshStatus();
    } catch (err) {
      toast(friendlyError(err), true);
    } finally {
      idle();
    }
  }

  /* ---------- 历史 ---------- */

  async function loadLogs() {
    if (!S.status) return;
    try {
      const data = await api("repo.log", { limit: 80, skip: 0 });
      S.logs = data.commits || [];
      renderLogs();
    } catch (err) {
      toast(friendlyError(err), true);
    }
  }

  function renderLogs() {
    $("history-empty").hidden = S.logs.length > 0;
    $("commit-list").innerHTML = S.logs.map((c) => `
      <li class="commit-row${S.selectedCommit === c.hash ? " is-selected" : ""}" data-hash="${escapeHtml(c.hash)}">
        <span class="avatar">${escapeHtml((c.author || "?").slice(0, 1))}</span>
        <span class="meta">
          <span class="subject">${escapeHtml(c.summary || "(无提交信息)")}</span>
          <span class="sub"><span>${escapeHtml(c.author || "")}</span><span>${escapeHtml(relTime(c.time))}</span></span>
        </span>
        <span class="hash">${escapeHtml(c.hash)}</span>
      </li>`).join("");
  }

  async function showCommit(hash) {
    S.selectedCommit = hash;
    S.selectedCommitFile = null;
    renderLogs();
    $("detail-head").hidden = true;
    $("diff").hidden = true;
    $("detail-placeholder").hidden = true;
    $("commit-detail").hidden = false;
    $("commit-detail").innerHTML = '<div class="diff-note">正在读取提交详情…</div>';
    try {
      const c = await api("repo.commitDetail", { hash });
      if (S.selectedCommit !== hash) return;
      const files = c.files || [];
      $("commit-detail").innerHTML = `
        <h2>${escapeHtml(c.summary || "(无提交信息)")}</h2>
        <div class="byline"><span>${escapeHtml(c.author || "")}</span><span>${escapeHtml(relTime(c.time))}</span><span class="hash">${escapeHtml(c.fullHash || c.hash)}</span></div>
        ${c.message && c.message !== c.summary ? `<div class="message">${escapeHtml(c.message)}</div>` : ""}
        <div class="commit-files">
          ${files.map((f, i) => `<div class="commit-file" data-path="${escapeHtml(f.path)}" data-index="${i}">
            <span class="status status-${escapeHtml(f.status)}">${escapeHtml(STATUS_TEXT[f.status] || f.status)}</span>
            <span class="path">${escapeHtml(f.path)}</span>
          </div>`).join("")}
        </div>
        <div class="commit-patch" id="commit-patch"></div>`;
      $("commit-detail").querySelectorAll(".commit-file").forEach((row) => {
        row.addEventListener("click", () => {
          const idx = Number(row.dataset.index);
          const file = files[idx];
          $("commit-detail").querySelectorAll(".commit-file").forEach((r) => r.classList.remove("is-open"));
          row.classList.add("is-open");
          const patchHost = $("commit-patch");
          patchHost.innerHTML = "";
          const holder = document.createElement("div");
          holder.className = "diff";
          holder.appendChild(parsePatch(file.patch || ""));
          patchHost.appendChild(holder);
        });
      });
    } catch (err) {
      $("commit-detail").innerHTML = `<div class="diff-note">${escapeHtml(friendlyError(err))}</div>`;
    }
  }

  function parsePatch(patch) {
    const frag = document.createDocumentFragment();
    const lines = String(patch || "").replace(/\r\n/g, "\n").split("\n");
    let oldLine = 0;
    let newLine = 0;
    let inHunk = false;
    for (const raw of lines) {
      if (raw.startsWith("diff --git") || raw.startsWith("index ") || raw.startsWith("--- ") ||
          raw.startsWith("+++ ") || raw.startsWith("new file mode") || raw.startsWith("deleted file mode") ||
          raw.startsWith("old mode") || raw.startsWith("new mode") || raw.startsWith("similarity index") ||
          raw.startsWith("rename from") || raw.startsWith("rename to")) continue;
      if (raw.startsWith("@@")) {
        inHunk = true;
        const m = raw.match(/@@ -(\d+)(?:,\d+)? \+(\d+)(?:,\d+)? @@/);
        if (m) { oldLine = +m[1]; newLine = +m[2]; }
        frag.appendChild(diffLine("hunk", "", raw));
        continue;
      }
      if (!inHunk) continue;
      let cls = "";
      let num = "";
      if (raw.startsWith("+")) { cls = "add"; num = String(newLine++); }
      else if (raw.startsWith("-")) { cls = "del"; num = String(oldLine++); }
      else { num = String(newLine++); oldLine += 1; }
      frag.appendChild(diffLine(cls, num, raw.length ? raw.slice(1) : " "));
    }
    return frag;
  }

  /* ---------- 视图切换 ---------- */

  function setView(view) {
    S.view = view;
    document.querySelectorAll(".switch-btn").forEach((b) => {
      b.classList.toggle("is-active", b.dataset.view === view);
    });
    $("pane-changes").hidden = view !== "changes";
    $("pane-history").hidden = view !== "history";
    if (view === "history") loadLogs();
    else if (S.selection) showDiff(S.selection);
  }

  /* ---------- 设置 ---------- */

  async function loadUserConfigIntoForm() {
    let name = S.settings?.author?.name || "";
    let email = S.settings?.author?.email || "";
    if (S.status) {
      try {
        const cfg = await api("repo.config.get");
        name = cfg.name || name;
        email = cfg.email || email;
      } catch (_) { /* 忽略 */ }
    }
    $("settings-name").value = name;
    $("settings-email").value = email;
    $("settings-gh-user").value = S.settings?.github?.user || "";
    $("settings-gh-token").value = S.settings?.github?.token || "";
    $("settings-author-hint").textContent = S.status
      ? "保存后会写入当前仓库的 .git/config，只影响这个项目。"
      : "未打开仓库时保存为默认身份，打开仓库后可在仓库内另行保存。";
  }

  async function saveSettings() {
    const name = $("settings-name").value.trim();
    const email = $("settings-email").value.trim();
    const ghUser = $("settings-gh-user").value.trim();
    const ghToken = $("settings-gh-token").value.trim();

    if (email && !/^[^@\s]+@[^@\s]+$/.test(email)) {
      toast("邮箱格式不正确", true);
      return;
    }

    try {
      await api("state.setAuthor", { name, email });
      await api("state.setGithub", { user: ghUser, token: ghToken });
      if (S.status && (name || email)) {
        await api("repo.config.set", { name, email });
      }
      S.settings = await api("state.get");
      hideModal("modal-settings");
      toast("设置已保存");
    } catch (err) {
      toast(friendlyError(err), true);
    }
  }

  /* ---------- 同步 ---------- */

  async function doSync(kind) {
    if (!S.status) return;
    const labels = { fetch: "正在抓取远程更新…", pull: "正在拉取并合并…", push: "正在推送到远程…" };
    busy(labels[kind]);
    try {
      const data = await api(`repo.${kind}`);
      if (kind === "fetch") toast("已抓取远程更新");
      if (kind === "pull") {
        if (data && data.result === "up-to-date") toast("当前已是最新版本");
        else if (data && data.result === "fast-forward") toast("已快进到远程最新提交");
        else if (data && data.result === "merged") toast("已合并远程提交");
        else toast("拉取完成");
      }
      if (kind === "push") toast(`已推送到 ${data.remote}/${data.branch}`);
      await refreshStatus();
    } catch (err) {
      toast(friendlyError(err), true);
    } finally {
      idle();
    }
  }

  /* ---------- 对话框 ---------- */

  function showModal(id) { $(id).hidden = false; }
  function hideModal(id) { $(id).hidden = true; }

  // Fluent 风格确认框，返回 Promise<boolean>
  function confirmDialog(title, message, okText = "确认") {
    return new Promise((resolve) => {
      $("confirm-title").textContent = title;
      $("confirm-text").textContent = message;
      $("confirm-ok").textContent = okText;
      showModal("modal-confirm");
      $("confirm-ok").focus();

      const finish = (value) => {
        hideModal("modal-confirm");
        $("confirm-ok").removeEventListener("click", onOk);
        $("confirm-cancel").removeEventListener("click", onCancel);
        resolve(value);
      };
      const onOk = () => finish(true);
      const onCancel = () => finish(false);
      $("confirm-ok").addEventListener("click", onOk);
      $("confirm-cancel").addEventListener("click", onCancel);
    });
  }

  /* ---------- 事件绑定 ---------- */

  async function chooseOpen() {
    try {
      const data = await api("app.pickFolder", { title: "选择 Git 仓库文件夹" });
      if (data.path) await openRepo(data.path);
    } catch (err) { toast(friendlyError(err), true); }
  }

  async function chooseInit() {
    try {
      const data = await api("app.pickFolder", { title: "选择要初始化为 Git 仓库的文件夹" });
      if (!data.path) return;
      busy("正在初始化仓库…");
      try {
        S.status = await api("repo.init", { path: data.path });
        const st = await api("state.get");
        S.recent = st.recent || [];
        S.settings = st;
        $("welcome").hidden = true;
        setView("changes");
        renderAll();
        await loadUserConfigIntoForm();
        toast(`已初始化仓库 ${S.status.name}`);
      } finally { idle(); }
    } catch (err) { toast(friendlyError(err), true); }
  }

  function openCloneDialog() {
    $("clone-url").value = "";
    $("clone-path").value = "";
    showModal("modal-clone");
    setTimeout(() => $("clone-url").focus(), 30);
  }

  async function startClone() {
    const url = $("clone-url").value.trim();
    const path = $("clone-path").value.trim();
    if (!url) { toast("请输入仓库地址", true); return; }
    if (!path) { toast("请选择保存位置", true); return; }
    hideModal("modal-clone");
    busy("正在克隆仓库，请稍候…（大仓库可能需要几分钟）");
    try {
      S.status = await api("repo.clone", { url, path });
      const st = await api("state.get");
      S.recent = st.recent || [];
      S.settings = st;
      $("welcome").hidden = true;
      setView("changes");
      renderAll();
      clearDetail();
      await loadUserConfigIntoForm();
      toast(`已克隆 ${S.status.name}`);
    } catch (err) {
      toast(friendlyError(err), true);
      showModal("modal-clone");
    } finally {
      idle();
    }
  }

  function wireEvents() {
    // 欢迎页
    $("w-open").addEventListener("click", chooseOpen);
    $("w-clone").addEventListener("click", openCloneDialog);
    $("w-init").addEventListener("click", chooseInit);

    // 左侧栏 / 顶栏
    $("btn-open").addEventListener("click", chooseOpen);
    $("btn-clone").addEventListener("click", openCloneDialog);
    $("btn-init").addEventListener("click", chooseInit);
    $("btn-settings").addEventListener("click", async () => {
      await loadUserConfigIntoForm();
      showModal("modal-settings");
    });
    $("btn-explorer").addEventListener("click", () => {
      if (S.status) api("app.openFolder", { path: S.status.path }).catch((e) => toast(friendlyError(e), true));
    });
    $("btn-remote").addEventListener("click", () => {
      if (S.status && S.status.remoteUrl) {
        api("app.openUrl", { url: S.status.remoteUrl.replace(/\.git$/i, "") }).catch((e) => toast(friendlyError(e), true));
      }
    });

    // 同步
    $("btn-fetch").addEventListener("click", () => doSync("fetch"));
    $("btn-pull").addEventListener("click", () => doSync("pull"));
    $("btn-push").addEventListener("click", () => doSync("push"));

    // 分支
    $("btn-branch").addEventListener("click", openBranchMenu);

    // 视图切换
    document.querySelectorAll(".switch-btn").forEach((btn) => {
      btn.addEventListener("click", () => setView(btn.dataset.view));
    });

    // 文件列表（事件委托）
    $("pane-changes").addEventListener("click", (e) => {
      const check = e.target.closest(".check");
      const row = e.target.closest(".file-row");
      if (!row) return;
      const path = row.dataset.path;
      const staged = row.dataset.staged === "true";
      if (check) {
        e.stopPropagation();
        if (staged) unstageFiles([path]);
        else stageFiles([path]);
        return;
      }
      const file = { path, staged };
      showDiff(file);
    });

    $("btn-stage-all").addEventListener("click", () => {
      const paths = (S.status?.unstaged || []).map((f) => f.path);
      if (paths.length) stageFiles(paths);
    });
    $("btn-unstage-all").addEventListener("click", () => {
      const paths = (S.status?.staged || []).map((f) => f.path);
      if (paths.length) unstageFiles(paths);
    });

    // 提交框
    $("commit-summary").addEventListener("input", renderChanges);
    $("commit-summary").addEventListener("keydown", (e) => {
      if (e.key === "Enter" && (e.ctrlKey || e.metaKey)) { e.preventDefault(); commit(); }
    });
    $("btn-toggle-body").addEventListener("click", () => {
      const area = $("commit-body");
      area.hidden = !area.hidden;
      $("btn-toggle-body").textContent = area.hidden ? "添加描述" : "收起描述";
      if (!area.hidden) area.focus();
    });
    $("btn-commit").addEventListener("click", commit);

    // 详情
    $("btn-discard").addEventListener("click", async () => {
      if (!S.selection) return;
      const ok = await confirmDialog(
        "撤销更改",
        `确认撤销「${S.selection.path}」的所有更改？\n新增的文件会被删除，此操作无法恢复。`,
        "确认撤销"
      );
      if (ok) discardFiles([S.selection.path]);
    });
    $("btn-close-detail").addEventListener("click", clearDetail);

    // 历史
    $("commit-list").addEventListener("click", (e) => {
      const row = e.target.closest(".commit-row");
      if (row) showCommit(row.dataset.hash);
    });

    // 克隆对话框
    $("btn-clone-confirm").addEventListener("click", startClone);
    $("btn-clone-browse").addEventListener("click", async () => {
      try {
        const data = await api("app.pickFolder", { title: "选择克隆保存位置" });
        if (data.path) $("clone-path").value = data.path;
      } catch (err) { toast(friendlyError(err), true); }
    });

    // 分支对话框
    $("btn-branch-confirm").addEventListener("click", createBranch);
    $("branch-input").addEventListener("keydown", (e) => {
      if (e.key === "Enter") createBranch();
    });

    // 设置
    $("btn-settings-save").addEventListener("click", saveSettings);
    $("btn-open-token-page").addEventListener("click", () => {
      api("app.openUrl", { url: "https://github.com/settings/tokens" })
        .catch((e) => toast(friendlyError(e), true));
    });

    // 通用关闭
    document.querySelectorAll("[data-close]").forEach((btn) => {
      btn.addEventListener("click", () => hideModal(btn.closest(".modal").id));
    });
    document.querySelectorAll(".modal").forEach((modal) => {
      modal.addEventListener("mousedown", (e) => {
        if (e.target === modal) hideModal(modal.id);
      });
    });
    document.addEventListener("keydown", (e) => {
      if (e.key === "Escape") {
        if (!$("modal-confirm").hidden) { $("confirm-cancel").click(); return; }
        document.querySelectorAll(".modal").forEach((m) => { if (!m.hidden) hideModal(m.id); });
        closeBranchMenu();
      }
    });

    // 外部改动（编辑器、命令行）后自动刷新，切回窗口时立即同步
    window.addEventListener("focus", () => { if (S.status) refreshStatus(); });
    document.addEventListener("visibilitychange", () => {
      if (!document.hidden && S.status) refreshStatus();
    });
    setInterval(() => {
      const busyVisible = !$("busy").hidden;
      const modalVisible = !!document.querySelector(".modal:not([hidden])");
      if (S.status && !busyVisible && !modalVisible) refreshStatus();
    }, 6000);
  }

  /* ---------- 启动 ---------- */

  async function boot() {
    wireEvents();
    try {
      const data = await api("state.get");
      S.settings = data;
      S.recent = data.recent || [];
      renderRecent();
    } catch (err) {
      if (!hasBridge) toast("请通过 GitForge.exe 启动本程序", true);
    }

    // 启动参数指定的仓库（GitForge.exe D:\path）
    if (hasBridge) {
      try {
        const startup = await api("app.startupRepo");
        if (startup && startup.path) {
          await openRepo(startup.path);
          return;
        }
      } catch (_) { /* 忽略 */ }
    }

    if (!S.status) {
      $("welcome").hidden = false;
    }
  }

  boot();
})();
