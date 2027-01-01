import { QuadrotorViewport } from "./quadrotor_view.js";
import { LatencyOscilloscope } from "./oscilloscope.js";

const DEADLINE_NS = 1_000_000;
const MAX_LOG_ROWS = 140;

const NF_INT = new Intl.NumberFormat("en-US");
const NF_DEC1 = new Intl.NumberFormat("en-US", { minimumFractionDigits: 1, maximumFractionDigits: 1 });
const NF_DEC2 = new Intl.NumberFormat("en-US", { minimumFractionDigits: 2, maximumFractionDigits: 2 });
const TIME_FMT = new Intl.DateTimeFormat("en-GB", {
  hour: "2-digit",
  minute: "2-digit",
  second: "2-digit",
  fractionalSecondDigits: 3,
});

const SAMPLE_FLAGS = [
  [1, "EPOCH_START"],
  [2, "EPOCH_END"],
  [4, "SHIELD_ACTIVE"],
  [8, "MISSION_DONE"],
  [16, "CRASH_MARKER"],
];

const SVG_NS = "http://www.w3.org/2000/svg";
const STATUS_ICON_ID = {
  normal: "#ico-st-normal",
  standby: "#ico-st-standby",
  caution: "#ico-st-caution",
  serious: "#ico-st-serious",
  critical: "#ico-st-critical",
  off: "#ico-st-off",
};

const LEVEL_SHORT = {
  NORMAL: "NORM",
  STANDBY: "STBY",
  CAUTION: "CAUT",
  SERIOUS: "SER",
  CRITICAL: "CRIT",
  OFF: "OFF",
};

function fmtDuration(ns) {
  const v = Number(ns);
  if (!Number.isFinite(v) || v < 0) return "—";
  if (v >= 1_000_000) return `${NF_DEC2.format(v / 1_000_000)} ms`;
  if (v >= 1_000) return `${NF_DEC1.format(v / 1_000)} µs`;
  return `${NF_INT.format(Math.round(v))} ns`;
}

function fmtElapsed(ms) {
  const total = Math.max(0, Math.floor(ms));
  const h = Math.floor(total / 3_600_000);
  const m = Math.floor((total % 3_600_000) / 60_000);
  const s = Math.floor((total % 60_000) / 1000);
  const rem = total % 1000;
  return `T+${String(h).padStart(2, "0")}:${String(m).padStart(2, "0")}:${String(s).padStart(2, "0")}.${String(rem).padStart(3, "0")}`;
}

function decodeFlags(mask) {
  const m = Number(mask) || 0;
  if (m === 0) return "NONE (0x0)";
  const parts = [];
  for (const [bit, label] of SAMPLE_FLAGS) {
    if ((m & bit) !== 0) parts.push(label);
  }
  const hex = `0x${m.toString(16)}`;
  return parts.length > 0 ? `${parts.join(" | ")} (${hex})` : hex;
}

function setStatusIcon(useEl, status) {
  const href = STATUS_ICON_ID[status] || STATUS_ICON_ID.off;
  if (useEl) useEl.setAttribute("href", href);
}

function setTreeNodeStatus(wrapEl, status) {
  if (!wrapEl) return;
  wrapEl.dataset.status = status;
  const useEl = wrapEl.querySelector("use");
  setStatusIcon(useEl, status);
}

function createStatusIconSvg(status) {
  const svg = document.createElementNS(SVG_NS, "svg");
  svg.setAttribute("class", "st-ico");
  svg.setAttribute("aria-hidden", "true");
  const use = document.createElementNS(SVG_NS, "use");
  use.setAttribute("href", STATUS_ICON_ID[status] || STATUS_ICON_ID.off);
  svg.appendChild(use);
  return svg;
}

const el = {
  html: document.documentElement,
  metaTheme: document.getElementById("meta-theme-color"),
  announcer: document.getElementById("sr-announcer"),
  c2Body: document.getElementById("c2-body"),
  treeToggle: document.getElementById("tree-toggle"),
  connBadge: document.getElementById("conn-badge"),
  connIco: document.getElementById("conn-ico-use"),
  connLabel: document.getElementById("conn-label"),
  topClock: document.getElementById("top-clock"),
  topTick: document.getElementById("top-tick"),
  pauseBtn: document.getElementById("pause-btn"),
  pauseLabel: document.getElementById("pause-label"),
  themeLightBtn: document.getElementById("theme-light-btn"),
  themeDarkBtn: document.getElementById("theme-dark-btn"),
  drawerToggle: document.getElementById("drawer-toggle"),
  pmReadyBadge: document.getElementById("pm-ready-badge"),
  backdrop: document.getElementById("drawer-backdrop"),
  drawer: document.getElementById("postmortem-drawer"),
  pmClose: document.getElementById("pm-close-btn"),
  pmRefresh: document.getElementById("pm-refresh-btn"),
  pmStatusBadge: document.getElementById("pm-status-badge"),
  pmIco: document.getElementById("pm-ico-use"),
  pmStatusText: document.getElementById("pm-status-text"),
  pmEmpty: document.getElementById("pm-empty"),
  pmDetails: document.getElementById("pm-details"),
  pmFnv: document.getElementById("pm-fnv"),
  pmCopyFnv: document.getElementById("pm-copy-fnv"),
  pmChunks: document.getElementById("pm-chunks"),
  pmRecords: document.getElementById("pm-records"),
  pmCorrupt: document.getElementById("pm-corrupt"),
  pmRunId: document.getElementById("pm-run-id"),
  scrubRange: document.getElementById("scrubber-range"),
  scrubCount: document.getElementById("scrubber-count"),
  scSeq: document.getElementById("sc-seq"),
  scOffset: document.getElementById("sc-offset"),
  scLat: document.getElementById("sc-lat"),
  scErr: document.getElementById("sc-err"),
  scPos: document.getElementById("sc-pos"),
  scSpeed: document.getElementById("sc-speed"),
  scQ3: document.getElementById("sc-q3"),
  scFlags: document.getElementById("sc-flags"),
  treeP0Val: document.getElementById("tree-p0-val"),
  treeP0St: document.getElementById("tree-p0-st"),
  treeP1St: document.getElementById("tree-p1-st"),
  treeP27St: document.getElementById("tree-p27-st"),
  treeRecPill: document.getElementById("tree-rec-pill"),
  treeShieldPill: document.getElementById("tree-shield-pill"),
  treeDumpPill: document.getElementById("tree-dump-pill"),
  treeGhostVal: document.getElementById("tree-ghost-val"),
  treeGhostSt: document.getElementById("tree-ghost-st"),
  wsFooter: document.getElementById("ws-footer"),
  wsUrlText: document.getElementById("ws-url-text"),
  wsStateText: document.getElementById("ws-state-text"),
  swHeap: document.getElementById("chaos-heap-churn"),
  swIo: document.getElementById("chaos-io-sat"),
  swWind: document.getElementById("chaos-wind"),
  btnSigsegv: document.getElementById("chaos-sigsegv"),
  btnCancelCrash: document.getElementById("chaos-cancel-crash"),
  chaosFeedback: document.getElementById("chaos-feedback"),
  kpiCardOct: document.getElementById("kpi-card-oct"),
  kpiCardBudget: document.getElementById("kpi-card-budget"),
  kpiCardDev: document.getElementById("kpi-card-dev"),
  kpiCardTick: document.getElementById("kpi-card-tick"),
  kpiCardShield: document.getElementById("kpi-card-shield"),
  kpiP50: document.getElementById("kpi-p50"),
  kpiGhostSub: document.getElementById("kpi-ghost-sub"),
  budgetPct: document.getElementById("budget-pct"),
  budgetMode: document.getElementById("budget-mode"),
  budgetBarWrap: document.getElementById("budget-bar-wrap"),
  budgetFill: document.getElementById("budget-fill"),
  budgetUsedSub: document.getElementById("budget-used-sub"),
  hudDeviation: document.getElementById("hud-deviation"),
  hudPos: document.getElementById("hud-pos"),
  hudTick: document.getElementById("hud-tick"),
  kpiJitter: document.getElementById("kpi-jitter"),
  kpiShieldText: document.getElementById("kpi-shield-text"),
  hudOctMissed: document.getElementById("hud-oct-missed"),
  hudGhostMissed: document.getElementById("hud-ghost-missed"),
  attReadout: document.getElementById("att-readout"),
  q3EdgeLabel: document.getElementById("q3-edge-label"),
  scaleLogBtn: document.getElementById("scale-log-btn"),
  scaleLinBtn: document.getElementById("scale-lin-btn"),
  winBtns: Array.from(document.querySelectorAll(".win-btn")),
  kpiP50Foot: document.getElementById("kpi-p50-foot"),
  kpiP99Foot: document.getElementById("kpi-p99-foot"),
  kpiP999Foot: document.getElementById("kpi-p999-foot"),
  kpiMax: document.getElementById("kpi-max"),
  scopeCount: document.getElementById("scope-count"),
  filterChips: Array.from(document.querySelectorAll(".flt-chip")),
  logSearch: document.getElementById("log-search"),
  autoscrollBtn: document.getElementById("autoscroll-btn"),
  logTbody: document.getElementById("log-tbody"),
};

const quadView = new QuadrotorViewport(document.getElementById("quadrotor-canvas"));
const scope = new LatencyOscilloscope(document.getElementById("scope-canvas"));

let ws = null;
let reconnectTimer = null;
let paused = false;
let autoScroll = true;
let activeFilter = "ALL";
let postmortemSamples = [];
let lastPostmortemSeen = false;
let sigsegvArmed = false;
let disarmTimer = null;
let logEntries = [];
let lastShieldState = null;
let lastOctMissed = 0;
let lastSampleLogTick = 0;
let connectedAtMs = null;

function announce(msg) {
  el.announcer.textContent = "";
  requestAnimationFrame(() => {
    el.announcer.textContent = msg;
  });
}

function getWsUrl() {
  const proto = window.location.protocol === "https:" ? "wss:" : "ws:";
  return `${proto}//${window.location.host}/ws`;
}

function setNoLinkState() {
  connectedAtMs = null;
  el.connBadge.dataset.status = "off";
  setStatusIcon(el.connIco, "off");
  el.connLabel.textContent = "OFF · NO LINK";
  el.topClock.replaceChildren(
    document.createTextNode("T+00:00:00.000 · TICK "),
    el.topTick
  );
  el.topTick.textContent = "—";

  el.wsFooter.dataset.status = "off";
  el.wsUrlText.textContent = getWsUrl();
  el.wsStateText.textContent = "(OFF · NO LINK)";

  setTreeNodeStatus(el.treeP0St, "off");
  el.treeP0Val.textContent = "—";
  setTreeNodeStatus(el.treeP1St, "off");
  setTreeNodeStatus(el.treeP27St, "off");
  el.treeRecPill.dataset.status = "off";
  el.treeRecPill.textContent = "OFF";
  el.treeShieldPill.dataset.status = "off";
  el.treeShieldPill.textContent = "OFF";
  setTreeNodeStatus(el.treeGhostSt, "off");
  el.treeGhostVal.textContent = "—";

  el.kpiCardOct.dataset.status = "off";
  el.kpiCardBudget.dataset.status = "off";
  el.kpiCardDev.dataset.status = "off";
  el.kpiCardTick.dataset.status = "off";
  el.kpiCardShield.dataset.status = "off";

  el.kpiP50.textContent = "—";
  el.kpiGhostSub.textContent = "—";
  el.budgetPct.textContent = "—";
  el.budgetMode.textContent = "NO LINK";
  el.budgetFill.style.width = "0%";
  el.budgetBarWrap.setAttribute("aria-valuenow", "0");
  el.budgetUsedSub.textContent = "— used";
  el.hudDeviation.textContent = "—";
  el.hudPos.textContent = "ΔX — · ΔY — · ΔZ —";
  el.hudTick.textContent = "—";
  el.kpiJitter.textContent = "—";
  el.kpiShieldText.textContent = "—";
  el.hudOctMissed.textContent = "—";
  el.hudGhostMissed.textContent = "—";

  el.kpiP50Foot.textContent = "—";
  el.kpiP99Foot.textContent = "—";
  el.kpiP999Foot.textContent = "—";
  el.kpiMax.textContent = "—";
  el.q3EdgeLabel.textContent = "—";

  const att = el.attReadout.querySelectorAll("strong");
  for (let i = 0; i < Math.min(4, att.length); i += 1) {
    att[i].textContent = "—";
  }

  quadView.setLinked(false);
  scope.setLinked(false);
}

function appendLog(level, subsystem, tick, octNs, ghostNs, message) {
  const entry = {
    tick: tick != null ? NF_INT.format(tick) : "—",
    level,
    subsystem,
    oct: octNs != null ? fmtDuration(octNs) : "—",
    ghost: ghostNs != null ? fmtDuration(ghostNs) : "—",
    message,
    time: TIME_FMT.format(new Date()),
  };
  logEntries.push(entry);
  if (logEntries.length > MAX_LOG_ROWS) {
    logEntries.shift();
  }
  renderLogTable();
}

function renderLogTable() {
  const query = el.logSearch.value.trim().toLowerCase();
  const filtered = logEntries.filter((r) => {
    if (activeFilter !== "ALL" && r.level !== activeFilter) return false;
    if (query && !r.subsystem.toLowerCase().includes(query) && !r.message.toLowerCase().includes(query)) {
      return false;
    }
    return true;
  });

  const frag = document.createDocumentFragment();
  if (filtered.length === 0) {
    const tr = document.createElement("tr");
    tr.className = "empty-row";
    const td = document.createElement("td");
    td.colSpan = 7;
    td.textContent = logEntries.length === 0
      ? "No live telemetry frames received yet — awaiting WebSocket stream…"
      : "No telemetry rows match the current filter.";
    tr.appendChild(td);
    frag.appendChild(tr);
  } else {
    for (let i = filtered.length - 1; i >= 0; i -= 1) {
      const r = filtered[i];
      const stKey = r.level.toLowerCase();
      const tr = document.createElement("tr");
      tr.dataset.status = stKey;

      const tdTick = document.createElement("td");
      tdTick.textContent = r.tick;

      const tdLvl = document.createElement("td");
      const lvlWrap = document.createElement("span");
      lvlWrap.className = "lvl-cell";
      lvlWrap.appendChild(createStatusIconSvg(stKey));
      lvlWrap.appendChild(document.createTextNode(LEVEL_SHORT[r.level] || r.level));
      tdLvl.appendChild(lvlWrap);

      const tdSub = document.createElement("td");
      tdSub.textContent = r.subsystem;
      const tdOct = document.createElement("td");
      tdOct.className = "num";
      tdOct.textContent = r.oct;
      const tdGh = document.createElement("td");
      tdGh.className = "num";
      tdGh.textContent = r.ghost;
      const tdMsg = document.createElement("td");
      tdMsg.className = "msg-col";
      tdMsg.textContent = r.message;
      const tdTime = document.createElement("td");
      tdTime.className = "num";
      tdTime.textContent = r.time;

      tr.append(tdTick, tdLvl, tdSub, tdOct, tdGh, tdMsg, tdTime);
      frag.appendChild(tr);
    }
  }
  el.logTbody.replaceChildren(frag);
  if (autoScroll && el.logTbody.parentElement) {
    el.logTbody.parentElement.scrollTop = 0;
  }
}

function setTheme(theme) {
  el.html.dataset.theme = theme;
  const isLight = theme === "light";
  el.metaTheme.content = isLight ? "#F2F4F7" : "#0D1014";
  el.themeLightBtn.setAttribute("aria-pressed", String(isLight));
  el.themeDarkBtn.setAttribute("aria-pressed", String(!isLight));
  quadView.render();
  scope.render();
}

function setDrawerOpen(open) {
  el.drawer.hidden = !open;
  el.backdrop.hidden = !open;
  el.drawerToggle.setAttribute("aria-expanded", String(open));
  if (open) {
    fetchPostmortem();
    el.pmClose.focus();
  }
}

function togglePause() {
  paused = !paused;
  el.pauseBtn.setAttribute("aria-pressed", String(paused));
  el.pauseLabel.textContent = paused ? "RESUME" : "PAUSE";
  announce(paused ? "Telemetry stream paused" : "Telemetry stream resumed");
}

function updateUI(snap) {
  const oct = snap.octulip || {};
  const gh = snap.ghost || {};
  const chaos = snap.chaos || {};

  const tick = Number(snap.tick);
  const octLat = Number(oct.latency_ns);
  const ghLat = Number(gh.latency_ns);
  const devCm = Number(snap.deviation_cm) || 0;
  const octMiss = Number(oct.missed_deadlines) || 0;
  const ghMiss = Number(gh.missed_deadlines) || 0;
  const shieldActive = Boolean(oct.shield_active);

  if (paused) {
    el.connBadge.dataset.status = "standby";
    setStatusIcon(el.connIco, "standby");
    el.connLabel.textContent = "STANDBY · PAUSED";
    const readyPaused = Boolean(snap.postmortem_ready);
    el.pmReadyBadge.hidden = !readyPaused;
    el.treeDumpPill.dataset.status = readyPaused ? "normal" : "off";
    el.treeDumpPill.textContent = readyPaused ? "READY" : "IDLE";
    return;
  }

  // Operational status badge
  let overallSt = "normal";
  let overallText = "NORMAL 1 kHz";
  if (octMiss > lastOctMissed || Boolean(chaos.crash_in_flight)) {
    overallSt = "critical";
    overallText = chaos.crash_in_flight ? "CRITICAL · FAULT" : "CRITICAL · MISS";
  } else if (shieldActive) {
    overallSt = "serious";
    overallText = "SERIOUS · SHIELD";
  }
  el.connBadge.dataset.status = overallSt;
  setStatusIcon(el.connIco, overallSt);
  el.connLabel.textContent = overallText;

  // Live top clock
  const elapsedMs = connectedAtMs != null ? (performance.now() - connectedAtMs) : 0;
  el.topTick.textContent = NF_INT.format(tick || 0);
  el.topClock.replaceChildren(
    document.createTextNode(`${fmtElapsed(elapsedMs)} · TICK `),
    el.topTick
  );

  // Sidebar tree sync
  const activePool = Number.isFinite(tick) ? (tick % 8) : 0;
  const supSt = octMiss > 0 ? "caution" : "normal";
  setTreeNodeStatus(el.treeP0St, supSt);
  el.treeP0Val.textContent = fmtDuration(oct.p50_ns);
  setTreeNodeStatus(el.treeP1St, supSt);
  setTreeNodeStatus(el.treeP27St, supSt);

  el.treeRecPill.dataset.status = "normal";
  el.treeRecPill.textContent = "ACTIVE";

  const shieldSt = shieldActive ? "serious" : "normal";
  el.treeShieldPill.dataset.status = shieldSt;
  el.treeShieldPill.textContent = shieldActive ? "ACTIVE" : "OK";

  const ready = Boolean(snap.postmortem_ready);
  el.treeDumpPill.dataset.status = ready ? "normal" : "off";
  el.treeDumpPill.textContent = ready ? "READY" : "IDLE";

  setTreeNodeStatus(el.treeGhostSt, ghMiss > 0 ? "serious" : "normal");
  el.treeGhostVal.textContent = fmtDuration(ghLat);

  el.q3EdgeLabel.textContent = Number.isFinite(tick) ? `0x${(tick & 7).toString(16)}` : "—";

  // Unified 5-Cell KPI Bar
  el.kpiCardOct.dataset.status = octMiss > 0 ? "caution" : "normal";
  el.kpiCardDev.dataset.status = devCm >= 2.0 ? "caution" : "normal";
  el.kpiCardTick.dataset.status = "normal";
  el.kpiCardShield.dataset.status = shieldSt;

  el.kpiP50.textContent = fmtDuration(oct.p50_ns);
  el.kpiGhostSub.textContent = fmtDuration(ghLat);

  if (Number.isFinite(octLat) && octLat >= 0) {
    const usedRatio = octLat / DEADLINE_NS;
    const freePct = Math.max(0, (1 - usedRatio) * 100);
    const usedPct = Math.max(0, usedRatio * 100);
    const fillPct = Math.max(0, Math.min(100, freePct));
    el.budgetFill.style.width = `${fillPct.toFixed(1)}%`;
    el.budgetBarWrap.setAttribute("aria-valuenow", String(Math.round(fillPct)));

    if (usedRatio > 1) {
      el.kpiCardBudget.dataset.status = "critical";
      el.budgetPct.textContent = "OVER";
      el.budgetMode.textContent = "EXCEEDED";
      el.budgetUsedSub.textContent = `${NF_DEC1.format(usedPct)}% used`;
    } else {
      const bSt = freePct < 20 ? "serious" : freePct < 60 ? "caution" : "normal";
      el.kpiCardBudget.dataset.status = bSt;
      el.budgetPct.textContent = `${NF_DEC1.format(freePct)}%`;
      el.budgetMode.textContent = "FREE";
      el.budgetUsedSub.textContent = `${NF_DEC2.format(usedPct)}% used`;
    }
  }

  el.hudDeviation.textContent = `${NF_DEC2.format(devCm)} cm`;
  el.hudPos.textContent = `ΔX ${NF_DEC2.format(oct.x ?? 0)} · ΔY ${NF_DEC2.format(oct.y ?? 0)} · ΔZ ${NF_DEC2.format(oct.z ?? 0)}`;
  el.hudTick.textContent = NF_INT.format(tick || 0);
  el.kpiJitter.textContent = fmtDuration(oct.jitter_ns);
  el.kpiShieldText.textContent = shieldActive ? "ENGAGED" : "ACTIVE";
  el.hudOctMissed.textContent = NF_INT.format(octMiss);
  el.hudGhostMissed.textContent = NF_INT.format(ghMiss);

  el.kpiP50Foot.textContent = fmtDuration(oct.p50_ns);
  el.kpiP99Foot.textContent = fmtDuration(oct.p99_ns);
  el.kpiP999Foot.textContent = fmtDuration(oct.p999_ns);
  el.kpiMax.textContent = fmtDuration(oct.max_ns);

  // Attitude footer (P / R / Y / ALT)
  const att = el.attReadout.querySelectorAll("strong");
  if (att.length >= 4) {
    const pDeg = ((oct.pitch || 0) * 180) / Math.PI;
    const rDeg = ((oct.roll || 0) * 180) / Math.PI;
    const yDeg = (((oct.yaw || 0) * 180) / Math.PI) % 360;
    att[0].textContent = `${pDeg >= 0 ? "+" : ""}${NF_DEC1.format(pDeg)}°`;
    att[1].textContent = `${rDeg >= 0 ? "+" : ""}${NF_DEC1.format(rDeg)}°`;
    att[2].textContent = `${NF_DEC1.format((yDeg + 360) % 360)}°`;
    att[3].textContent = `${NF_DEC2.format(oct.z ?? 0)} m`;
  }

  // Chaos switchboard sync
  el.swHeap.setAttribute("aria-checked", String(Boolean(chaos.heap_churn)));
  el.swIo.setAttribute("aria-checked", String(Boolean(chaos.io_saturation)));
  el.swWind.setAttribute("aria-checked", String(Boolean(chaos.wind_impulse)));

  const inFlight = Boolean(chaos.crash_in_flight);
  el.btnSigsegv.disabled = inFlight;
  if (inFlight) {
    el.btnSigsegv.textContent = "WAIT…";
  } else if (!sigsegvArmed) {
    el.btnSigsegv.textContent = "ARM";
  }

  // Canvases
  quadView.setLinked(true);
  scope.setLinked(true);
  quadView.pushSample(oct, gh, devCm, shieldActive);
  scope.pushSample(octLat, ghLat, shieldActive);
  el.scopeCount.textContent = `${scope.sampleCount()} samples`;

  // Event & Telemetry Log rows
  if (lastShieldState !== null && lastShieldState !== shieldActive) {
    appendLog(
      shieldActive ? "SERIOUS" : "NORMAL",
      "Cold.Shield",
      tick,
      octLat,
      ghLat,
      shieldActive ? "Shield reserve engaged under burst" : "Shield reserve drained to nominal"
    );
  } else if (octMiss > lastOctMissed) {
    appendLog("CRITICAL", "Hot.Loop", tick, octLat, ghLat, "Control deadline exceeded (>1.0 ms)");
  } else if (tick - lastSampleLogTick >= 1000 || lastSampleLogTick === 0) {
    lastSampleLogTick = tick;
    const lvl = devCm >= 2.0 ? "CAUTION" : "NORMAL";
    appendLog(
      lvl,
      `SpscTulip.P${activePool}`,
      tick,
      octLat,
      ghLat,
      devCm >= 2.0 ? "Cross-track drift observed" : "Nominal 1 kHz cycle completion"
    );
  }
  lastShieldState = shieldActive;
  lastOctMissed = octMiss;

  el.pmReadyBadge.hidden = !ready;
  if (ready && !lastPostmortemSeen) {
    lastPostmortemSeen = true;
    appendLog("CRITICAL", "Worker.Crash", tick, null, null, "Isolated SIGSEGV dump recorded OK");
    announce("Post-mortem black-box dump verified and ready.");
    setDrawerOpen(true);
  }
}

function renderScrubSample(idx) {
  const s = postmortemSamples[idx];
  if (!s) return;
  const baseTs = postmortemSamples[0]?.t_ns ?? postmortemSamples[0]?.timestamp_ns ?? 0;
  const curTs = s.t_ns ?? s.timestamp_ns ?? 0;
  const offsetUs = (curTs - baseTs) / 1000;
  el.scSeq.textContent = NF_INT.format(s.seq ?? s.sequence_id ?? idx);
  el.scOffset.textContent = `+${NF_DEC1.format(offsetUs)} µs`;
  el.scLat.textContent = fmtDuration(s.latency_ns ?? 0);
  el.scErr.textContent = `${NF_DEC2.format(s.cross_track_cm ?? 0)} cm`;
  el.scPos.textContent = `${NF_DEC2.format(s.pos_x ?? 0)}, ${NF_DEC2.format(s.pos_y ?? 0)}, ${NF_DEC2.format(s.pos_z ?? 0)}`;
  el.scSpeed.textContent = NF_DEC2.format(s.speed_mps ?? 0);
  el.scQ3.textContent = `0x${(s.q3_edge_mask ?? 0).toString(16)}`;
  el.scFlags.textContent = decodeFlags(s.flags ?? 0);
}

async function fetchPostmortem() {
  try {
    const res = await fetch("/api/postmortem");
    if (!res.ok) return;
    const data = await res.json();
    const raw = String(data.status || "NONE").toUpperCase();
    let st = "off";
    if (raw === "OK" || raw === "PASS") st = "normal";
    else if (raw === "TRUNCATED") st = "serious";
    else if (raw !== "NONE") st = "critical";

    el.pmStatusBadge.dataset.status = st;
    setStatusIcon(el.pmIco, st);
    el.pmStatusText.textContent = raw;

    if (raw === "NONE") {
      el.pmEmpty.hidden = false;
      el.pmDetails.hidden = true;
      return;
    }
    el.pmEmpty.hidden = true;
    el.pmDetails.hidden = false;
    el.pmFnv.textContent = data.fnv1a64_hex || "—";
    el.pmChunks.textContent = `${data.valid_chunks ?? 0} / ${data.total_chunks ?? 0}`;
    el.pmRecords.textContent = `${data.valid_records ?? 0} / ${data.bad_records ?? 0}`;
    el.pmCorrupt.textContent = String(data.corrupt_chunks ?? 0);
    el.pmRunId.textContent = data.run_id || "flight_dump";
    postmortemSamples = Array.isArray(data.samples) ? data.samples : [];
    el.scrubCount.textContent = `${postmortemSamples.length} samples`;
    const maxIdx = Math.max(0, postmortemSamples.length - 1);
    el.scrubRange.max = String(maxIdx);
    el.scrubRange.value = String(maxIdx);
    renderScrubSample(maxIdx);
  } catch {
    el.chaosFeedback.textContent = "Post-mortem fetch failed";
  }
}

async function sendChaos(target, enabled) {
  try {
    const res = await fetch("/api/chaos", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ target, enabled }),
    });
    const out = await res.json().catch(() => ({}));
    if (!res.ok && out.status === "busy") {
      el.chaosFeedback.textContent = "Crash worker already running";
      return;
    }
    if (res.ok) {
      if (target === "inject_sigsegv") {
        el.chaosFeedback.textContent = "Dump captured & verified";
        appendLog("CRITICAL", "Chaos.SIGSEGV", null, null, null, "Isolated crash worker completed dump");
        await fetchPostmortem();
        setDrawerOpen(true);
      } else {
        el.chaosFeedback.textContent = `${target}: ${enabled ? "ON" : "OFF"}`;
        appendLog(enabled ? "CAUTION" : "NORMAL", "Chaos.Trigger", null, null, null, `${target} set ${enabled ? "ON" : "OFF"}`);
      }
    } else {
      el.chaosFeedback.textContent = `${target}: HTTP ${res.status}`;
    }
  } catch {
    el.chaosFeedback.textContent = `${target}: network error`;
  }
}

function disarmSigsegv() {
  sigsegvArmed = false;
  if (disarmTimer) {
    clearTimeout(disarmTimer);
    disarmTimer = null;
  }
  el.btnSigsegv.dataset.armed = "false";
  el.btnSigsegv.textContent = "ARM";
  el.btnCancelCrash.hidden = true;
}

function connectWS() {
  if (reconnectTimer) {
    clearTimeout(reconnectTimer);
    reconnectTimer = null;
  }
  const url = getWsUrl();
  el.wsUrlText.textContent = url;
  ws = new WebSocket(url);

  ws.addEventListener("open", () => {
    connectedAtMs = performance.now();
    el.connBadge.dataset.status = "standby";
    setStatusIcon(el.connIco, "standby");
    el.connLabel.textContent = "STANDBY · SYNC";
    el.wsFooter.dataset.status = "normal";
    el.wsStateText.textContent = "(CONNECTED)";
    appendLog("STANDBY", "Link.WS", null, null, null, "WebSocket connected — awaiting first frame");
    announce("Connected to Octulip Flight-Test Console");
  });

  ws.addEventListener("message", (evt) => {
    try {
      const snap = JSON.parse(evt.data);
      updateUI(snap);
    } catch {
      // Ignore malformed frame safely.
    }
  });

  ws.addEventListener("close", () => {
    setNoLinkState();
    appendLog("OFF", "Link.WS", null, null, null, "Connection lost — retrying…");
    reconnectTimer = setTimeout(connectWS, 1000);
  });

  ws.addEventListener("error", () => {
    ws?.close();
  });
}

// Event bindings
el.treeToggle.addEventListener("click", () => {
  const collapsed = el.c2Body.classList.toggle("tree-collapsed");
  el.treeToggle.setAttribute("aria-expanded", String(!collapsed));
  setTimeout(() => {
    quadView.resize();
    scope.resize();
  }, 160);
});

el.themeLightBtn.addEventListener("click", () => setTheme("light"));
el.themeDarkBtn.addEventListener("click", () => setTheme("dark"));
el.pauseBtn.addEventListener("click", togglePause);
el.drawerToggle.addEventListener("click", () => setDrawerOpen(el.drawer.hidden));
el.pmClose.addEventListener("click", () => setDrawerOpen(false));
el.backdrop.addEventListener("click", () => setDrawerOpen(false));
el.pmRefresh.addEventListener("click", fetchPostmortem);

el.pmCopyFnv.addEventListener("click", async () => {
  try {
    await navigator.clipboard.writeText(el.pmFnv.textContent || "");
    el.pmCopyFnv.textContent = "Copied";
    setTimeout(() => { el.pmCopyFnv.textContent = "Copy"; }, 1200);
  } catch {
    el.pmCopyFnv.textContent = "Failed";
  }
});

el.scrubRange.addEventListener("input", () => {
  renderScrubSample(Number(el.scrubRange.value) || 0);
});

el.scaleLogBtn.addEventListener("click", () => {
  scope.setLogScale(true);
  el.scaleLogBtn.setAttribute("aria-pressed", "true");
  el.scaleLinBtn.setAttribute("aria-pressed", "false");
});

el.scaleLinBtn.addEventListener("click", () => {
  scope.setLogScale(false);
  el.scaleLogBtn.setAttribute("aria-pressed", "false");
  el.scaleLinBtn.setAttribute("aria-pressed", "true");
});

for (const btn of el.winBtns) {
  btn.addEventListener("click", () => {
    const win = Number(btn.dataset.window) || 240;
    scope.setWindow(win);
    for (const b of el.winBtns) b.setAttribute("aria-pressed", String(b === btn));
    el.scopeCount.textContent = `${scope.sampleCount()} samples`;
  });
}

for (const chip of el.filterChips) {
  chip.addEventListener("click", () => {
    activeFilter = chip.dataset.filter || "ALL";
    for (const c of el.filterChips) {
      const on = c === chip;
      c.classList.toggle("active", on);
      c.setAttribute("aria-pressed", String(on));
    }
    renderLogTable();
  });
}

el.logSearch.addEventListener("input", renderLogTable);

el.autoscrollBtn.addEventListener("click", () => {
  autoScroll = !autoScroll;
  el.autoscrollBtn.setAttribute("aria-pressed", String(autoScroll));
  el.autoscrollBtn.textContent = autoScroll ? "auto-scroll" : "paused-scroll";
});

for (const sw of [el.swHeap, el.swIo, el.swWind]) {
  sw.addEventListener("click", () => {
    const next = sw.getAttribute("aria-checked") !== "true";
    sw.setAttribute("aria-checked", String(next));
    sendChaos(sw.dataset.target, next);
  });
}

el.btnSigsegv.addEventListener("click", () => {
  if (!sigsegvArmed) {
    sigsegvArmed = true;
    el.btnSigsegv.dataset.armed = "true";
    el.btnSigsegv.textContent = "CONFIRM";
    el.btnCancelCrash.hidden = false;
    el.chaosFeedback.textContent = "Armed — click CONFIRM to fault worker";
    disarmTimer = setTimeout(disarmSigsegv, 6000);
    return;
  }
  disarmSigsegv();
  el.chaosFeedback.textContent = "Spawning crash worker…";
  sendChaos("inject_sigsegv", true);
});

el.btnCancelCrash.addEventListener("click", () => {
  disarmSigsegv();
  el.chaosFeedback.textContent = "SIGSEGV disarmed";
});

document.addEventListener("keydown", (evt) => {
  if (evt.key === "Escape" && !el.drawer.hidden) {
    setDrawerOpen(false);
    return;
  }
  if (evt.key === " " && evt.target === document.body) {
    evt.preventDefault();
    togglePause();
  }
});

window.addEventListener("resize", () => {
  quadView.resize();
  scope.resize();
});

// Start strictly in OFF / NO LINK state (zero dummy/zombie numbers)
setNoLinkState();
connectWS();
fetchPostmortem();
