(() => {
  "use strict";

  const YT_HOST_RE = /^https:\/\/(?:(?:www|m|music)\.)?(?:youtube\.com|youtu\.be|youtube-nocookie\.com)\//i;

  const ytState = {
    checkedTools: false,
    tools: {
      ytdlpInstalled: false,
      ytdlpVersion: null,
      ytdlpPath: null,
      ffmpegInstalled: false,
    },
    probing: false,
    downloading: false,
    preview: null,
  };

  function post(payload) {
    if (window.ipc && typeof window.ipc.postMessage === "function") {
      window.ipc.postMessage(JSON.stringify(payload));
    }
  }

  function el(id) {
    return document.getElementById(id);
  }

  const t = window.__frameT;

  function formatDuration(secs) {
    if (!Number.isFinite(secs) || secs <= 0) return "";
    const total = Math.floor(secs);
    const h = Math.floor(total / 3600);
    const m = Math.floor((total % 3600) / 60);
    const s = total % 60;
    const pad = (n) => String(n).padStart(2, "0");
    return h > 0 ? `${h}:${pad(m)}:${pad(s)}` : `${m}:${pad(s)}`;
  }

  function formatBytes(bytes) {
    if (!bytes || bytes <= 0) return "";
    const mb = bytes / (1024 * 1024);
    if (mb >= 1024) return `${window.__frameNum(mb / 1024, 2)} GB`;
    if (mb >= 1) return `${window.__frameNum(mb, 1)} MB`;
    return `${window.__frameNum(bytes / 1024)} KB`;
  }

  function setError(message) {
    const box = el("yt-error-box");
    if (!box) return;
    if (!message) {
      box.textContent = "";
      box.hidden = true;
    } else {
      box.textContent = message;
      box.hidden = false;
    }
  }

  function updateAudioNote() {
    const note = el("yt-audio-note");
    const chk = el("yt-include-audio");
    if (!note || !chk) return;
    note.hidden = !(chk.checked && !ytState.tools.ffmpegInstalled);
  }

  function updateDownloadButton() {
    const dlBtn = el("yt-btn-download");
    const cancelBtn = el("yt-btn-cancel");
    const applyChk = el("yt-apply-after");
    const probeBtn = el("yt-btn-probe");
    if (!dlBtn) return;

    const isLive = Boolean(ytState.preview && ytState.preview.isLive);
    const hasPreview = Boolean(ytState.preview);
    const busy = ytState.downloading || ytState.probing;

    const canDownload =
      ytState.tools.ytdlpInstalled &&
      hasPreview &&
      !isLive &&
      !busy;

    dlBtn.disabled = !canDownload;
    dlBtn.textContent =
      applyChk && applyChk.checked
        ? t("yt.downloadApply")
        : t("yt.downloadSave");

    if (cancelBtn) cancelBtn.hidden = !ytState.downloading;
    if (probeBtn) probeBtn.disabled = busy;
  }

  function renderToolStatus(status) {
    ytState.checkedTools = true;
    ytState.tools = Object.assign(
      {
        ytdlpInstalled: false,
        ytdlpVersion: null,
        ytdlpPath: null,
        ffmpegInstalled: false,
        },
      status || {}
    );

    const banner = el("yt-tool-banner");
    const title = el("yt-tool-title");
    const detail = el("yt-tool-detail");
    const missingActions = el("yt-missing-actions");
    if (!banner || !title || !detail || !missingActions) return;

    banner.classList.remove("is-checking", "is-ok", "is-warn");
    if (ytState.tools.ytdlpInstalled) {
      banner.classList.add("is-ok");
      const ver = ytState.tools.ytdlpVersion ? ` v${ytState.tools.ytdlpVersion}` : "";
      title.textContent = t("yt.toolDetected", { version: ver });
      const ffText = ytState.tools.ffmpegInstalled
        ? t("yt.ffmpegFound")
        : t("yt.ffmpegMissing");
      detail.textContent = ffText;
      missingActions.hidden = true;
    } else {
      banner.classList.add("is-warn");
      title.textContent = t("yt.toolMissingTitle");
      detail.textContent = t("yt.toolMissingDetail");
      missingActions.hidden = false;
    }

    updateAudioNote();
    updateDownloadButton();
  }

  function renderPreview(preview) {
    ytState.preview = preview || null;
    const card = el("yt-preview-card");
    if (!card) return;
    if (!preview) {
      card.hidden = true;
      updateDownloadButton();
      return;
    }

    card.hidden = false;
    const thumb = el("yt-thumb");
    if (thumb) {
      thumb.src = preview.thumbnailUrl || "";
      thumb.alt = preview.title || t("yt.thumbnailAlt");
    }

    el("yt-preview-title").textContent = preview.title || preview.videoId;

    const chanEl = el("yt-preview-channel");
    if (preview.channel) {
      chanEl.textContent = preview.channel;
      chanEl.hidden = false;
    } else {
      chanEl.hidden = true;
    }

    const resEl = el("yt-preview-res");
    if (preview.maxHeight > 0) {
      resEl.textContent = t("yt.upToRes", { height: preview.maxHeight });
      resEl.hidden = false;
    } else {
      resEl.hidden = true;
    }

    el("yt-preview-existing").hidden = !preview.hasExisting;
    el("yt-preview-live").hidden = !preview.isLive;
    el("yt-live-note").hidden = !preview.isLive;
    const durBadge = el("yt-duration-badge");
    if (preview.isLive) {
      durBadge.textContent = t("yt.live");
      durBadge.hidden = false;
    } else if (preview.durationSecs > 0) {
      durBadge.textContent = formatDuration(preview.durationSecs);
      durBadge.hidden = false;
    } else {
      durBadge.hidden = true;
    }

    updateAudioNote();
    updateDownloadButton();
  }

  function triggerProbe() {
    if (ytState.probing || ytState.downloading) return;
    const input = el("yt-url-input");
    const url = input ? input.value.trim() : "";
    if (!url) {
      setError(t("yt.errorEmptyUrl"));
      return;
    }
    setError("");
    ytState.probing = true;
    const probeBtn = el("yt-btn-probe");
    if (probeBtn) probeBtn.textContent = t("yt.fetching");
    updateDownloadButton();
    post({ cmd: "probeYouTubeUrl", url });
  }

  function triggerDownload() {
    if (!ytState.preview || ytState.downloading || ytState.preview.isLive) return;
    const quality = el("yt-quality").value || "1080p";
    const includeAudio = Boolean(el("yt-include-audio").checked);
    const apply = Boolean(el("yt-apply-after").checked);

    setError("");
    ytState.downloading = true;
    const card = el("yt-progress-card");
    if (card) card.hidden = false;
    el("yt-prog-stage").textContent = t("yt.starting");
    el("yt-prog-pct").textContent = "0%";
    el("yt-prog-fill").style.width = "0%";
    el("yt-prog-meta").textContent = t("yt.launchingYtdlp");
    updateDownloadButton();

    post({
      cmd: "downloadYouTubeWallpaper",
      url: ytState.preview.canonicalUrl,
      quality,
      include_audio: includeAudio,
      apply,
    });
  }

  window.__frameYouTubeTabOpened = function () {
    if (!ytState.checkedTools) {
      post({ cmd: "checkYtdlp" });
    }
  };

  window.__frameYouTubeStatus = function (status) {
    renderToolStatus(status);
  };

  window.__frameYouTubePreview = function (payload) {
    ytState.probing = false;
    const probeBtn = el("yt-btn-probe");
    if (probeBtn) probeBtn.textContent = t("yt.fetchPreview");

    if (payload && payload.ok && payload.preview) {
      setError("");
      renderPreview(payload.preview);
    } else {
      renderPreview(null);
      setError((payload && payload.error) || t("yt.errorFetchPreview"));
    }
    updateDownloadButton();
  };

  window.__frameYouTubeProgress = function (prog) {
    if (!prog) return;
    if (!ytState.downloading) {
      ytState.downloading = true;
      updateDownloadButton();
    }
    const card = el("yt-progress-card");
    if (card) card.hidden = false;
    const pct = Math.max(0, Math.min(100, Number(prog.percent) || 0));
    el("yt-prog-stage").textContent = prog.message || prog.stage || t("common.downloading");
    el("yt-prog-pct").textContent = `${pct}%`;
    el("yt-prog-fill").style.width = `${pct}%`;

    const bits = [];
    const dl = formatBytes(prog.downloadedBytes);
    const tot = formatBytes(prog.totalBytes);
    if (dl && tot) bits.push(`${dl} / ${tot}`);
    else if (dl) bits.push(dl);
    if (prog.speed) bits.push(prog.speed);
    if (prog.eta) bits.push(t("yt.eta", { eta: prog.eta }));
    el("yt-prog-meta").textContent = bits.join(" · ") || t("yt.working");
    if (typeof window.__frameRecordDownloadProgress === "function") {
      window.__frameRecordDownloadProgress(prog.downloadedBytes || 0, prog.speed || "", prog.message || "");
    }
  };

  window.__frameYouTubeDone = function (outcome) {
    ytState.downloading = false;
    if (typeof window.__frameRecordDownloadDone === "function") {
      window.__frameRecordDownloadDone();
    }
    const card = el("yt-progress-card");
    if (card) card.hidden = true;
    if (outcome && outcome.ok) {
      setError("");
      if (ytState.preview && ytState.preview.videoId === outcome.videoId) {
        ytState.preview.hasExisting = true;
        el("yt-preview-existing").hidden = false;
      }
    } else if (outcome && outcome.error) {
      setError(outcome.error);
    }
    updateDownloadButton();
  };

  function wireYouTubeEvents() {
    const recheck = el("yt-btn-recheck");
    if (recheck) {
      recheck.addEventListener("click", () => {
        const banner = el("yt-tool-banner");
        if (banner) {
          banner.classList.remove("is-ok", "is-warn");
          banner.classList.add("is-checking");
        }
        el("yt-tool-title").textContent = t("yt.checkingTools");
        el("yt-tool-detail").textContent = t("yt.checkingToolsDetail");
        post({ cmd: "checkYtdlp" });
      });
    }

    const copyBtn = el("yt-btn-copy-cmd");
    if (copyBtn) {
      copyBtn.addEventListener("click", () => {
        const cmd = "brew install yt-dlp";
        if (navigator.clipboard && typeof navigator.clipboard.writeText === "function") {
          navigator.clipboard.writeText(cmd).then(() => {
            copyBtn.textContent = t("yt.copied");
            setTimeout(() => {
              copyBtn.textContent = t("yt.copyCommand");
            }, 1500);
          }).catch(() => {});
        }
      });
    }

    const openReleasesBtn = el("yt-btn-open-ytdlp-releases");
    if (openReleasesBtn) {
      openReleasesBtn.addEventListener("click", () => {
        post({
          cmd: "openExternalUrl",
          url: "https://github.com/yt-dlp/yt-dlp/releases/latest",
        });
      });
    }

    const probeBtn = el("yt-btn-probe");
    if (probeBtn) probeBtn.addEventListener("click", triggerProbe);

    const urlInput = el("yt-url-input");
    if (urlInput) {
      urlInput.addEventListener("keydown", (e) => {
        if (e.key === "Enter") {
          e.preventDefault();
          triggerProbe();
        }
      });
      urlInput.addEventListener("paste", () => {
        setTimeout(() => {
          const val = urlInput.value.trim();
          if (YT_HOST_RE.test(val) && !ytState.probing && !ytState.downloading) {
            triggerProbe();
          }
        }, 20);
      });
    }

    const includeAudio = el("yt-include-audio");
    if (includeAudio) includeAudio.addEventListener("change", updateAudioNote);

    const applyAfter = el("yt-apply-after");
    if (applyAfter) applyAfter.addEventListener("change", updateDownloadButton);

    const dlBtn = el("yt-btn-download");
    if (dlBtn) dlBtn.addEventListener("click", triggerDownload);

    const cancelBtn = el("yt-btn-cancel");
    if (cancelBtn) {
      cancelBtn.addEventListener("click", () => {
        el("yt-prog-stage").textContent = t("yt.cancelling");
        post({ cmd: "cancelYouTubeTask" });
      });
    }
  }

  window.__frameYouTubeLanguageChanged = function () {
    if (ytState.checkedTools) {
      renderToolStatus(ytState.tools);
    }
    if (ytState.preview) {
      renderPreview(ytState.preview);
    }
    updateDownloadButton();
    const probeBtn = el("yt-btn-probe");
    if (probeBtn) {
      probeBtn.textContent = ytState.probing
        ? t("yt.fetching")
        : t("yt.fetchPreview");
    }
  };

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", wireYouTubeEvents);
  } else {
    wireYouTubeEvents();
  }
})();
