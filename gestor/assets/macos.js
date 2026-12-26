/* macOS parts of the manager page (ADR 0009): Steam Workshop downloads, the settings sidebar
 * with instant saves, the per-app rule picker. The page loads this file after
 * `app.js`, which calls in through `mac(name, ...)` and shares its state
 * and helpers through `window.__frameApp`. */
(function () {
  "use strict";

  if (document.documentElement.dataset.platform !== "macos") return;
  const {
    state, t, post, showToast, switchView, renderAll, renderAppRules, renderSettingsTab,
    renderWorkshopInspector, renderWorkshopGuideBanner, collectSettingsPayload, formatBytes,
  } = window.__frameApp;
  state.runningApps = [];

  // macOS: an instant switch could not be applied or saved. Only that switch goes back, so other
  // settings not yet saved with "Save & Apply" are kept.
  window.__frameToggleFailed = function (setting, value, message) {
    const id = setting === "globalHotkeys" ? "set-global-hotkeys" : "set-close-tray";
    const el = document.getElementById(id);
    if (el) el.checked = Boolean(value);
    if (state.settings) {
      state.settings[setting === "globalHotkeys" ? "globalHotkeysEnabled" : setting] = Boolean(value);
    }
    if (message) showToast("error", message);
  };

  // Says next to each shortcut when another application has it: one bit each, in the order of the page.
  window.__frameReceiveHotkeys = function (taken) {
    document.querySelectorAll(".hotkey-row").forEach((row, i) => {
      row.querySelector(".hotkey-taken").hidden = !(taken & (1 << i));
    });
  };

  window.__frameReceiveReport = function (text) {
    document.getElementById("report-body").hidden = false;
    document.getElementById("report-text").value = text;
    document.getElementById("report-text").scrollIntoView({ block: "nearest" });
  };

  // `navigator.clipboard` is missing in pages of an application's own scheme.
  function copyReport() {
    const box = document.getElementById("report-text");
    box.focus();
    box.select();
    return document.execCommand("copy");
  }

  document.getElementById("btn-report").addEventListener("click", () => post({ cmd: "prepareReport" }));
  document.getElementById("report-copy").addEventListener("click", () => {
    if (copyReport()) showToast("info", t("report.copied"));
  });
  document.getElementById("report-github").addEventListener("click", () => {
    copyReport();
    // The report goes through the clipboard: it can be too long for an address.
    const body = "**What happened?**\n\n\n**What did you expect?**\n\n\n**Report** (it is already copied: paste it between the lines)\n```\n\n```\n";
    post({ cmd: "openExternalUrl", url: `https://github.com/ismaelosuna7824/sanguina/issues/new?body=${encodeURIComponent(body)}` });
  });

  window.__frameReceiveUpdate = function (update) {
    state.update = update;
    renderUpdate();
  };

  function renderUpdate() {
    if (!state.update) return;
    const update = state.update;
    const byId = (id) => document.getElementById(id);
    const { phase, offer, error } = update;
    const working = phase === "working" || phase === "restarting";
    const busy = working || phase === "checking";
    const notice = byId("btn-update");
    notice.hidden = !offer;
    if (offer) {
      byId("btn-update-version").textContent = offer.version;
      notice.title = t("update.available", { version: offer.version });
      notice.setAttribute("aria-label", notice.title);
    }

    let title = t("update.title");
    if (phase === "checking") title = t("update.checking");
    else if (offer) title = t("update.available", { version: offer.version });
    else if (phase === "newest") title = t("update.newest");
    if (byId("update-title").textContent !== title) byId("update-title").textContent = title;
    byId("update-desc").textContent = offer ? t("update.size", { size: formatBytes(offer.size) }) : "";

    byId("update-install").hidden = !offer || busy;
    byId("update-check").hidden = busy;
    byId("update-cancel").hidden = phase !== "working" && phase !== "checking";

    byId("update-progress").hidden = !working;
    if (working) {
      const stages = {
        downloading: "update.stageDownloading",
        verifying: "update.stageVerifying",
        unpacking: "update.stageUnpacking",
      };
      const loading = update.stage === "downloading";
      byId("update-stage").textContent = t(phase === "restarting" ? "update.stageRestarting" : stages[update.stage] || "common.connecting");
      byId("update-amount").textContent = loading ? `${formatBytes(update.done)} / ${formatBytes(update.total)}` : "";
      const part = loading && update.total ? update.done / update.total : update.stage === "connecting" ? 0 : 1;
      byId("update-fill").style.width = `${Math.min(100, Math.round(part * 100))}%`;
    }
    byId("update-error").hidden = !error;
    byId("update-error").textContent = error || "";
    byId("update-news").hidden = !offer;
    // The notes come from the network: they are text, never markup.
    byId("update-notes").textContent = offer ? offer.notes : "";
  }

  [
    ["update-install", "installUpdate"],
    ["update-check", "checkUpdate"],
    ["update-cancel", "cancelUpdate"],
    ["update-page", "openReleasePage"],
  ].forEach(([id, cmd]) => document.getElementById(id).addEventListener("click", () => post({ cmd })));
  document.getElementById("btn-update").addEventListener("click", () => {
    state.settingsTab = "about";
    switchView("settings");
    renderSettingsTab();
  });

  window.__frameReceiveLockScreen = function (lock) {
    state.lock = lock;
    renderLockScreen();
  };

  const LOCK_STATUS = {
    aerial: "lock.phase.aerial",
    music: "lock.phase.music",
    nothing: "lock.phase.nothing",
    recording: "lock.phase.recording",
    failed: "lock.phase.failed",
    cancelled: "lock.phase.cancelled",
    on: "lock.phase.on",
    still: "lock.phase.still",
    placing: "lock.phase.placing",
    power: "lock.phase.power",
    waiting: "lock.phase.waiting",
  };

  function renderLockScreen() {
    if (!state.lock) return;
    const byId = (id) => document.getElementById(id);
    const { enabled, phase, title, percent, reason, error, note, usedBytes, recordings, canClear, limitMb } = state.lock;
    byId("lock-enabled").checked = enabled;
    byId("lock-note").hidden = !note;
    byId("lock-note").textContent = note || "";

    const status = phase === "off" || !LOCK_STATUS[phase] ? "" : t(LOCK_STATUS[phase], { title });
    byId("lock-status-row").hidden = !enabled;
    // Only a change is announced to screen readers.
    if (byId("lock-status").textContent !== status) byId("lock-status").textContent = status;
    byId("lock-reason").hidden = !reason;
    byId("lock-reason").textContent = reason || "";
    byId("lock-aerials").hidden = phase !== "aerial";
    byId("lock-now").hidden = !["waiting", "power", "failed", "cancelled"].includes(phase);
    byId("lock-now").textContent = t(phase === "failed" ? "common.retry" : "lock.now");
    byId("lock-cancel").hidden = phase !== "recording";

    const progress = byId("lock-progress");
    progress.hidden = phase !== "recording";
    progress.setAttribute("aria-valuenow", String(percent));
    byId("lock-fill").style.width = `${percent}%`;
    byId("lock-error").hidden = !error;
    byId("lock-error").textContent = error || "";

    byId("lock-space").hidden = !enabled && !recordings;
    byId("lock-used").textContent = t("lock.used", { size: usedBytes ? formatBytes(usedBytes) : "0 MB", count: recordings });
    byId("lock-clear").hidden = !canClear;
    byId("lock-limit").value = String(limitMb);
  }

  document.getElementById("lock-enabled").addEventListener("change", (e) => post({ cmd: "setLockScreen", enabled: e.target.checked }));
  document.getElementById("lock-limit").addEventListener("change", (e) => post({ cmd: "setLockScreenLimit", megabytes: Number(e.target.value) }));
  [
    ["lock-now", "recordLockScreen"],
    ["lock-cancel", "cancelLockScreen"],
    ["lock-clear", "clearLockScreen"],
    ["lock-aerials", "openWallpaperSettings"],
  ].forEach(([id, cmd]) => document.getElementById(id).addEventListener("click", () => post({ cmd })));

  window.__frameReceiveSteam = function (steam) {
    const prev = state.steam;
    state.steam = steam;
    if (steam.lastItem && (!prev || prev.lastItem !== steam.lastItem)) state.steamBarDismissed = false;
    renderSteamBar();
    renderSteamSettings();
    renderSteamQr();
    renderWorkshopGuideBanner();
    if (state.discoverSource === "workshop") renderWorkshopInspector();
  };

  function steamReady() {
    const s = state.steam;
    return Boolean(s && s.user && s.owned !== false);
  }

  function steamJobText(s) {
    if (!s || !s.job) return "";
    if (s.job === "signIn") return t("steam.job.signIn");
    if (s.installing) return t("steam.bar.installing");
    if (s.job === "weFiles") return t("steam.job.weFiles");
    return t("steam.job.item", { id: s.job.slice("workshop:".length) });
  }

  // Fills a `.ws-dl-fill` bar and its percent label; no progress yet shows a moving bar.
  function paintSteamProgress(fill, pctEl, s) {
    const pct = s && typeof s.progress === "number" ? s.progress : 0;
    fill.classList.toggle("is-indeterminate", pct <= 0);
    fill.style.width = `${pct}%`;
    pctEl.textContent = pct > 0 ? `${Math.floor(pct)}%` : "";
  }

  // Draws the QR code DepotDownloader prints as text: one line per module row and "██" (two
  // characters) per dark module, spaces for light ones.
  function drawSteamQr(lines) {
    const canvas = document.getElementById("steam-qr-canvas");
    const ctx = canvas.getContext("2d");
    ctx.fillStyle = "#fff";
    ctx.fillRect(0, 0, canvas.width, canvas.height);
    if (!lines.length) return;
    const cols = Math.ceil(Math.max(...lines.map((l) => [...l].length)) / 2);
    const rows = lines.length;
    const cell = Math.max(1, Math.floor(Math.min(canvas.width / cols, canvas.height / rows)));
    const ox = Math.floor((canvas.width - cols * cell) / 2);
    const oy = Math.floor((canvas.height - rows * cell) / 2);
    ctx.fillStyle = "#000";
    lines.forEach((line, r) => {
      const chars = [...line];
      for (let c = 0; c < cols; c += 1) {
        if (chars[c * 2] === "█") ctx.fillRect(ox + c * cell, oy + r * cell, cell, cell);
      }
    });
  }

  function renderSteamQr() {
    const modal = document.getElementById("steam-qr-modal");
    if (!modal) return;
    const s = state.steam;
    const signingIn = Boolean(s && s.job === "signIn");
    modal.hidden = !signingIn;
    if (!signingIn) return;
    const qr = s.qr || [];
    document.getElementById("steam-qr-canvas").hidden = qr.length === 0;
    const wait = document.getElementById("steam-qr-wait");
    wait.hidden = qr.length > 0;
    wait.textContent = s.installing
      ? t("steam.qrInstalling")
      : t("steam.qrWait");
    drawSteamQr(qr);
  }

  function steamItemTitle(id) {
    const ws = state.workshop.items.find((i) => i.id === id);
    const local = state.library.find((w) => w.id === id);
    return (local && local.title) || (ws && ws.title) || id;
  }

  function renderSteamBar() {
    const bar = document.getElementById("steam-job-bar");
    if (!bar) return;
    const s = state.steam;
    const running = Boolean(s && s.job && s.job !== "signIn");
    const done = Boolean(!running && s && s.lastItem && !state.steamBarDismissed);
    bar.hidden = !running && !done;
    if (bar.hidden) return;
    const text = document.getElementById("steam-bar-text");
    const fill = document.getElementById("steam-bar-fill");
    const pctEl = document.getElementById("steam-bar-pct");
    document.getElementById("steam-bar-track").hidden = !running;
    document.getElementById("steam-bar-cancel").hidden = !running;
    document.getElementById("steam-bar-show").hidden = running;
    document.getElementById("steam-bar-close").hidden = running;
    if (running) {
      const id = s.job.startsWith("workshop:") ? s.job.slice("workshop:".length) : null;
      text.textContent = id && !s.installing
        ? t("steam.bar.item", { title: steamItemTitle(id) })
        : steamJobText(s);
      paintSteamProgress(fill, pctEl, s);
    } else {
      text.textContent = t("steam.bar.done", { title: steamItemTitle(s.lastItem) });
      pctEl.textContent = "";
    }
  }

  function showSteamItem(id) {
    const local = state.library.find((w) => w.id === id);
    switchView("installed");
    if (local) {
      state.selectedKey = local.key;
      renderAll();
    }
  }

  function renderSteamSettings() {
    const card = document.getElementById("steam-card");
    if (!card) return;
    card.hidden = false;
    const s = state.steam;
    if (!s) return;
    const status = document.getElementById("steam-status");
    if (!s.user) {
      status.textContent = t("steam.status.signedOut");
    } else if (s.owned === false) {
      status.textContent = t("steam.status.notOwned", { user: s.user });
    } else {
      status.textContent = t("steam.status.ready", { user: s.user });
    }
    const busy = Boolean(s.job);
    const signIn = document.getElementById("steam-signin");
    signIn.hidden = Boolean(s.user);
    signIn.disabled = busy;
    document.getElementById("steam-buy").hidden = s.owned !== false;
    document.getElementById("steam-signout").hidden = !s.user;
    document.getElementById("steam-we-row").hidden = !steamReady();
    const weBtn = document.getElementById("steam-we-download");
    weBtn.disabled = busy;
    weBtn.textContent = s.weFiles
      ? t("steam.weUpdate")
      : t("steam.weDownload");
    const jobRow = document.getElementById("steam-job-row");
    jobRow.hidden = !busy || s.job === "signIn";
    if (!jobRow.hidden) {
      document.getElementById("steam-job").textContent = steamJobText(s);
      paintSteamProgress(document.getElementById("steam-job-fill"), document.getElementById("steam-job-pct"), s);
    }
  }

  function renderMacWorkshopActions(item) {
    const subBtn = document.getElementById("ws-btn-subscribe");
    const dlBtn = document.getElementById("ws-btn-steam-downloads");
    const hint = document.getElementById("ws-insp-hint");
    const box = document.getElementById("ws-dl-progress");
    const s = state.steam;
    const running = Boolean(s && s.job === `workshop:${item.id}`);
    if (dlBtn) dlBtn.hidden = true;
    box.hidden = !running;
    if (item.installed) return;
    if (s && s.owned === false) {
      subBtn.disabled = false;
      subBtn.textContent = t("steam.buy");
      hint.textContent = t("steam.hintNotOwned");
      return;
    }
    subBtn.disabled = running || Boolean(s && s.job);
    subBtn.textContent = running
      ? t("common.downloading")
      : (s && s.user ? t("steam.download") : t("steam.signInDownload"));
    if (running) {
      document.getElementById("ws-dl-stage").textContent = steamJobText(s);
      paintSteamProgress(document.getElementById("ws-dl-fill"), document.getElementById("ws-dl-pct"), s);
      document.getElementById("ws-dl-bytes").textContent = t("steam.viaSteam");
      hint.textContent = t("steam.hintRunning");
    } else if (!s || !s.user) {
      hint.textContent = t("steam.hintSignIn");
    } else if (item.wallpaperType === "Scene" && !s.weFiles) {
      hint.textContent = t("steam.hintScene");
    } else {
      hint.textContent = t("steam.hintDownload");
    }
  }

  // macOS: a sidebar with eight sections. The cards keep their IDs and are moved, so
  // `renderSettings` and every listener work as on Windows.
  const MAC_SETTINGS_SECTIONS = [
    ["general", "mac.settings.section.general", [
      ["settings.group.language", ["#set-language"]],
      ["settings.group.windowStartup", ["#set-start-windows", "#set-close-tray", "@wizard"]],
    ]],
    ["display", "mac.settings.section.display", [
      ["settings.group.display", ["#set-default-monitor", "#set-single-decode", "#set-hide-icons"]],
      ["lock.group", ["#lock-enabled"]],
      ["settings.group.graphics", ["#quality-presets", "#set-fps", "#set-battery-fps", "#set-render-scale", "#set-particle-density"]],
      ["@advanced", ["#set-bloom", "#set-shadow-quality", "#set-reflections", "#set-ssao"]],
    ]],
    ["pause", "mac.settings.section.pauseAudio", [
      ["settings.group.pausePower", ["#set-pause-hidden", "#set-pause-free-mem", "#set-pause-fs", "#set-pause-max", "#set-pause-bat", "#set-pause-battery"]],
      ["settings.group.audio", ["#set-volume", "#set-muted", "#set-mute-other-audio", "#set-listen"]],
    ]],
    ["rules", "mac.settings.section.appRules", [
      [null, ["#app-rules-list"]],
    ]],
    ["playlists", "mac.settings.section.playlists", [
      ["settings.group.playlists", ["#playlists-list", "#per-display-playlists-card"]],
      ["settings.group.autoCycle", ["#set-playlist-interval", "#set-playlist-fav", "#set-playlist-shuffle"]],
    ]],
    ["shortcuts", "mac.settings.section.shortcuts", [
      [null, ["#set-global-hotkeys", ".hotkey-legend-card"]],
    ]],
    ["library", "mac.settings.section.library", [
      [null, ["#steam-card", "#set-we-assets", "#dir-list", "#hidden-wallpapers-card"]],
    ]],
    ["about", "mac.settings.section.about", [
      [null, ["#about-version", "#update-card", "#set-check-updates", "#set-prereleases", "#btn-report", "#btn-open-logs", "#credits-card", "@config"]],
    ]],
  ];

  function macTextEl(tag, className, key) {
    const el = document.createElement(tag);
    if (className) el.className = className;
    el.dataset.i18n = key;
    return el;
  }

  /** A settings row built on macOS for a control that lives in the page head on Windows. */
  function macSettingRow(key, control, desc) {
    const card = document.createElement("div");
    card.className = "win-setting-card";
    const lead = document.createElement("div");
    lead.className = "setting-lead";
    const text = document.createElement("div");
    text.appendChild(macTextEl("div", "setting-title", key));
    if (desc) {
      const d = document.createElement("div");
      d.className = "setting-desc";
      d.appendChild(desc);
      text.appendChild(d);
    }
    lead.appendChild(text);
    card.append(lead, control);
    return card;
  }

  function macSettingsCard(ref) {
    if (ref === "@wizard") {
      return macSettingRow("mac.settings.setupWizard", document.getElementById("btn-run-wizard"));
    }
    if (ref === "@config") {
      return macSettingRow("mac.settings.configFile", document.getElementById("btn-open-config-dir"),
        document.getElementById("settings-config-path"));
    }
    const el = document.querySelector(ref);
    return el && (el.closest(".win-setting-card") || el);
  }

  function setupMacSettingsLayout() {
    const subnav = document.getElementById("settings-subnav");
    if (!subnav) return;
    const layout = document.createElement("div");
    layout.className = "mac-settings";
    const nav = document.createElement("nav");
    nav.className = "mac-settings-nav";
    nav.id = "mac-settings-nav";
    nav.setAttribute("role", "tablist");
    nav.setAttribute("aria-orientation", "vertical");
    nav.dataset.i18nAriaLabel = "settings.categoriesAria";
    const panes = document.createElement("div");
    panes.className = "mac-settings-panes";
    for (const [id, key, groups] of MAC_SETTINGS_SECTIONS) {
      const tab = macTextEl("button", "mac-settings-tab", key);
      tab.type = "button";
      tab.id = `mac-settings-tab-${id}`;
      tab.dataset.macSection = id;
      tab.setAttribute("role", "tab");
      tab.setAttribute("aria-controls", `mac-settings-pane-${id}`);
      nav.appendChild(tab);

      const pane = document.createElement("section");
      pane.className = "mac-settings-pane";
      pane.id = `mac-settings-pane-${id}`;
      pane.dataset.macPane = id;
      pane.setAttribute("role", "tabpanel");
      pane.setAttribute("aria-labelledby", tab.id);
      pane.appendChild(macTextEl("h2", "mac-settings-title", key));
      for (const [labelKey, refs] of groups) {
        const stack = document.createElement("div");
        stack.className = "settings-stack";
        for (const ref of refs) {
          const card = macSettingsCard(ref);
          if (card) stack.appendChild(card);
        }
        if (labelKey === "@advanced") {
          const details = document.createElement("details");
          details.className = "mac-settings-advanced";
          details.appendChild(macTextEl("summary", "settings-group-label", "mac.settings.advanced"));
          details.appendChild(stack);
          pane.appendChild(details);
          continue;
        }
        if (labelKey) pane.appendChild(macTextEl("div", "settings-group-label", labelKey));
        pane.appendChild(stack);
      }
      panes.appendChild(pane);
    }
    layout.append(nav, panes);
    subnav.after(layout);

    nav.addEventListener("click", (e) => {
      const tab = e.target.closest("[data-mac-section]");
      if (!tab) return;
      state.settingsTab = tab.dataset.macSection;
      renderSettingsTab();
    });
    nav.addEventListener("keydown", (e) => {
      const keys = { ArrowDown: 1, ArrowUp: -1, Home: -Infinity, End: Infinity };
      if (!(e.key in keys)) return;
      e.preventDefault();
      const ids = MAC_SETTINGS_SECTIONS.map(([id]) => id);
      const at = ids.indexOf(state.settingsTab);
      const step = keys[e.key];
      const next = Number.isFinite(step)
        ? (at + step + ids.length) % ids.length
        : (step < 0 ? 0 : ids.length - 1);
      state.settingsTab = ids[next];
      renderSettingsTab();
      document.getElementById(`mac-settings-tab-${ids[next]}`).focus();
    });
    state.settingsTab = "general";
  }

  // macOS: rules name bundle IDs, picked from the running apps or typed in.
  function setupMacAppPicker(input) {
    // The placeholder is set in `renderMacAppPicker`, so the Windows one is not restored.
    delete input.dataset.i18nPlaceholder;
    const row = document.createElement("div");
    row.className = "rule-add-row";
    row.id = "app-rule-picker";
    const sel = document.createElement("select");
    sel.id = "app-rule-running";
    sel.className = "win-select";
    sel.addEventListener("change", () => {
      if (sel.value) input.value = sel.value;
      input.focus();
    });
    const refresh = document.createElement("button");
    refresh.type = "button";
    refresh.id = "btn-refresh-running-apps";
    refresh.className = "win-btn";
    refresh.addEventListener("click", () => post({ cmd: "listRunningApps" }));
    row.append(sel, refresh);
    const addRow = input.closest(".rule-add-row");
    addRow.parentNode.insertBefore(row, addRow);
    renderMacAppPicker();
    post({ cmd: "listRunningApps" });
  }

  function renderMacAppPicker() {
    const sel = document.getElementById("app-rule-running");
    if (!sel) return;
    const label = t("mac.appRules.pick");
    sel.setAttribute("aria-label", label);
    const refresh = document.getElementById("btn-refresh-running-apps");
    if (refresh) refresh.textContent = t("mac.appRules.refresh");
    const input = document.getElementById("app-rule-exe");
    if (input) input.placeholder = t("mac.appRules.placeholder");
    const apps = state.runningApps || [];
    const prev = sel.value;
    sel.innerHTML = "";
    const first = document.createElement("option");
    first.value = "";
    first.textContent = label;
    sel.appendChild(first);
    apps.forEach((app) => {
      const opt = document.createElement("option");
      opt.value = app.bundleId;
      opt.textContent = `${app.name} (${app.bundleId})`;
      sel.appendChild(opt);
    });
    sel.value = apps.some((app) => app.bundleId === prev) ? prev : "";
  }

  function runningAppName(bundleId) {
    const id = String(bundleId || "").toLowerCase();
    const app = (state.runningApps || []).find((a) => String(a.bundleId).toLowerCase() === id);
    return app ? app.name : "";
  }

  window.__frameReceiveRunningApps = function (apps) {
    state.runningApps = Array.isArray(apps) ? apps : [];
    renderAppRules();
  };

  // macOS applies each change at once. These have their own commands and are left out.
  const MAC_OWN_COMMAND_FIELDS = ["start_with_windows", "close_to_tray", "global_hotkeys_enabled"];
  const MAC_OWN_COMMAND_IDS = ["set-start-windows", "set-close-tray", "set-global-hotkeys", "set-active-playlist"];
  let macAutoSaveTimer = 0;

  function scheduleMacAutoSave(delayMs = 150) {
    if (!state.settings) return;
    clearTimeout(macAutoSaveTimer);
    macAutoSaveTimer = setTimeout(() => {
      const payload = collectSettingsPayload();
      for (const field of MAC_OWN_COMMAND_FIELDS) delete payload[field];
      // As with Save & Apply: the form shows what the backend keeps after sanitizing.
      state.shownSettings = {};
      post({ cmd: "saveSettings", ...payload, auto: true });
    }, delayMs);
  }

  function wireMacAutoSave() {
    const view = document.getElementById("view-settings");
    view.addEventListener("change", (e) => {
      const id = e.target && e.target.id;
      if (!id || !id.startsWith("set-") || MAC_OWN_COMMAND_IDS.includes(id)) return;
      scheduleMacAutoSave(id === "set-volume" ? 300 : 150);
    });
    // The slider saves once it rests, not on every step.
    view.addEventListener("input", (e) => {
      if (e.target && e.target.id === "set-volume") scheduleMacAutoSave(300);
    });
    view.addEventListener("click", (e) => {
      if (e.target.closest("#quality-presets .win-seg, #fps-presets .win-seg, #set-render-scale .win-seg, #set-particle-density .win-seg")) {
        scheduleMacAutoSave();
      }
    });
  }

  // Called by `app.js` through `mac(name, ...)`.
  window.__frameMac = {
    renderUpdate() {
      renderUpdate();
      renderLockScreen();
    },
    workshopEmptyHint: () => t("mac.workshop.emptyHint"),
    renderWorkshopGuide(text) {
      text.textContent = t("steam.guide");
      return true;
    },
    showWorkshopIdInput(isWs) {
      document.getElementById("ws-id-wrap").hidden = !isWs;
      document.getElementById("ws-id-download").hidden = !isWs;
    },
    renderWorkshopActions: renderMacWorkshopActions,
    workshopPrimaryAction(item) {
      if (state.steam && state.steam.owned === false) {
        post({ cmd: "openExternalUrl", url: state.steam.storeUrl });
      } else {
        post({ cmd: "workshopDownload", id_or_link: item.id });
      }
      return true;
    },
    setupSettingsLayout: setupMacSettingsLayout,
    renderSettingsTab() {
      if (!document.getElementById("mac-settings-nav")) return false;
      const ids = MAC_SETTINGS_SECTIONS.map(([id]) => id);
      if (!ids.includes(state.settingsTab)) state.settingsTab = "general";
      document.querySelectorAll("#mac-settings-nav [data-mac-section]").forEach((tab) => {
        const active = tab.dataset.macSection === state.settingsTab;
        tab.classList.toggle("is-active", active);
        tab.setAttribute("aria-selected", active ? "true" : "false");
        tab.tabIndex = active ? 0 : -1;
      });
      document.querySelectorAll(".mac-settings-pane").forEach((pane) => {
        pane.hidden = pane.dataset.macPane !== state.settingsTab;
      });
      return true;
    },
    renderAppPicker: renderMacAppPicker,
    decorateRule(main, rule) {
      const appName = runningAppName(rule.exe_name);
      if (appName) {
        const name = document.createElement("span");
        name.className = "rule-app-name";
        name.textContent = appName;
        main.appendChild(name);
      }
    },
    normalizeRuleExe(exe) {
      const picker = document.getElementById("app-rule-running");
      if (picker) picker.value = "";
      // A bundle ID, stored lowercased like `normalize_exe_name` does.
      return exe.toLowerCase();
    },
    scheduleAutoSave: () => scheduleMacAutoSave(),
    settingsOpened() {
      post({ cmd: "listRunningApps" });
    },
    setupAppPicker: setupMacAppPicker,
    wireAutoSave: wireMacAutoSave,
    wireWorkshop() {
      const idInput = document.getElementById("ws-id-input");
      const downloadById = () => {
        const value = idInput.value.trim();
        if (value) post({ cmd: "workshopDownload", id_or_link: value });
      };
      document.getElementById("ws-id-download").addEventListener("click", downloadById);
      idInput.addEventListener("keydown", (e) => {
        if (e.key === "Enter") downloadById();
      });
      document.getElementById("steam-signin").addEventListener("click", () => post({ cmd: "steamSignIn" }));
      document.getElementById("steam-signout").addEventListener("click", () => post({ cmd: "steamSignOut" }));
      document.getElementById("steam-buy").addEventListener("click", () => {
        if (state.steam) post({ cmd: "openExternalUrl", url: state.steam.storeUrl });
      });
      document.getElementById("steam-we-download").addEventListener("click", () => post({ cmd: "weFilesDownload" }));
      document.getElementById("steam-cancel").addEventListener("click", () => post({ cmd: "steamCancel" }));
      document.getElementById("steam-qr-close").addEventListener("click", () => post({ cmd: "steamCancel" }));
      document.getElementById("steam-bar-cancel").addEventListener("click", () => post({ cmd: "steamCancel" }));
      document.getElementById("steam-bar-show").addEventListener("click", () => {
        if (state.steam && state.steam.lastItem) showSteamItem(state.steam.lastItem);
        state.steamBarDismissed = true;
        renderSteamBar();
      });
      document.getElementById("steam-bar-close").addEventListener("click", () => {
        state.steamBarDismissed = true;
        renderSteamBar();
      });
      const onWorkshop = state.discoverSource === "workshop";
      document.getElementById("ws-id-wrap").hidden = !onWorkshop;
      document.getElementById("ws-id-download").hidden = !onWorkshop;
      renderSteamSettings();
      post({ cmd: "steamStatus" });
    },
    wireToggles() {
      // macOS saves these switches with their own commands; the auto-save leaves them out.
      [
        ["set-close-tray", "closeToTray"],
        ["set-global-hotkeys", "globalHotkeys"],
      ].forEach(([id, setting]) => {
        const el = document.getElementById(id);
        if (!el) return;
        el.addEventListener("change", () => {
          const value = Boolean(el.checked);
          if (state.settings) {
            state.settings[setting === "globalHotkeys" ? "globalHotkeysEnabled" : setting] = value;
          }
          post({ cmd: "setToggle", setting, value });
        });
      });
    },
  };
})();
