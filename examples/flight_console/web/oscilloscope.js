const DEADLINE_NS = 1_000_000;
const MAX_BUFFER = 240;

function readPalette() {
  const cs = getComputedStyle(document.documentElement);
  return {
    bg: cs.getPropertyValue("--bg-panel").trim(),
    grid: cs.getPropertyValue("--grid-line").trim(),
    axis: cs.getPropertyValue("--grid-axis").trim(),
    inkMuted: cs.getPropertyValue("--ink-muted").trim(),
    oct: cs.getPropertyValue("--trace-oct").trim(),
    octSoft: cs.getPropertyValue("--status-normal-soft").trim(),
    ghost: cs.getPropertyValue("--trace-ghost").trim(),
    serious: cs.getPropertyValue("--status-serious").trim(),
    critical: cs.getPropertyValue("--status-critical").trim(),
  };
}

export class LatencyOscilloscope {
  constructor(canvas) {
    this.canvas = canvas;
    this.ctx = canvas.getContext("2d");
    this.oct = [];
    this.ghost = [];
    this.shield = [];
    this.useLog = true;
    this.windowSize = 240;
    this.linked = false;
    this.w = 0;
    this.h = 0;
    this.resize();
  }

  setLinked(linked) {
    const next = Boolean(linked);
    if (this.linked !== next) {
      this.linked = next;
      this.render();
    }
  }

  setLogScale(useLog) {
    this.useLog = Boolean(useLog);
    this.render();
  }

  setWindow(size) {
    const n = Number(size);
    if (n === 60 || n === 120 || n === 240) {
      this.windowSize = n;
      this.render();
    }
  }

  sampleCount() {
    return Math.min(this.oct.length, this.windowSize);
  }

  resize() {
    const rect = this.canvas.parentElement.getBoundingClientRect();
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    this.w = Math.max(160, Math.floor(rect.width));
    this.h = Math.max(120, Math.floor(rect.height));
    this.canvas.width = Math.floor(this.w * dpr);
    this.canvas.height = Math.floor(this.h * dpr);
    this.ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    this.render();
  }

  pushSample(octNs, ghostNs, shieldActive) {
    this.oct.push(Math.max(10, Number(octNs) || 0));
    this.ghost.push(Math.max(10, Number(ghostNs) || 0));
    this.shield.push(Boolean(shieldActive));
    if (this.oct.length > MAX_BUFFER) {
      this.oct.shift();
      this.ghost.shift();
      this.shield.shift();
    }
    this.render();
  }

  mapY(ns, padTop, plotH, maxLin) {
    if (this.useLog) {
      const minLog = Math.log10(100);
      const maxLog = Math.log10(2_500_000);
      const clamped = Math.max(100, Math.min(2_500_000, ns));
      const t = (Math.log10(clamped) - minLog) / (maxLog - minLog);
      return padTop + plotH * (1 - t);
    }
    const t = Math.max(0, Math.min(1, ns / maxLin));
    return padTop + plotH * (1 - t);
  }

  render() {
    const ctx = this.ctx;
    const p = readPalette();
    const w = this.w;
    const h = this.h;
    const padL = 50;
    const padR = 14;
    const padT = 18;
    const padB = 16;
    const plotW = Math.max(40, w - padL - padR);
    const plotH = Math.max(40, h - padT - padB);

    ctx.fillStyle = p.bg;
    ctx.fillRect(0, 0, w, h);

    const start = Math.max(0, this.oct.length - this.windowSize);
    const octView = this.oct.slice(start);
    const ghostView = this.ghost.slice(start);
    const shieldView = this.shield.slice(start);

    const maxLin = Math.max(DEADLINE_NS * 1.15, ...octView, ...ghostView, 50_000);

    // Subtle 2px top shield indicator bar flush against upper border
    if (shieldView.length > 0) {
      const stepX = plotW / Math.max(1, this.windowSize - 1);
      ctx.fillStyle = p.serious;
      for (let i = 0; i < shieldView.length; i += 1) {
        if (!shieldView[i]) continue;
        const x = padL + i * stepX;
        ctx.fillRect(x, 0, Math.max(1.5, stepX + 0.5), 2);
      }
    }

    // Horizontal grid & Y labels
    ctx.font = '9.5px "IBM Plex Mono", ui-monospace, monospace';
    ctx.textAlign = "right";
    ctx.textBaseline = "middle";
    const ticks = this.useLog
      ? [
          [100, "100 ns"],
          [1_000, "1 µs"],
          [10_000, "10 µs"],
          [100_000, "100 µs"],
          [1_000_000, "1.0 ms"],
        ]
      : [0, 0.5, 1].map((f) => {
          const ns = maxLin * f;
          const lbl = ns === 0 ? "0.0 ms" : ns >= 1_000_000 ? `${(ns / 1_000_000).toFixed(1)} ms` : `${Math.round(ns / 1_000)} µs`;
          return [ns, lbl];
        });

    for (const [val, lbl] of ticks) {
      const y = this.mapY(val, padT, plotH, maxLin);
      ctx.strokeStyle = p.grid;
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(padL, y);
      ctx.lineTo(padL + plotW, y);
      ctx.stroke();
      ctx.fillStyle = p.inkMuted;
      ctx.fillText(lbl, padL - 8, y);
    }

    // Critical 1.0 ms Deadline Line
    const yDead = this.mapY(DEADLINE_NS, padT, plotH, maxLin);
    if (yDead >= padT - 2 && yDead <= padT + plotH) {
      ctx.save();
      ctx.strokeStyle = p.critical;
      ctx.lineWidth = 1.2;
      ctx.setLineDash([4, 3]);
      ctx.beginPath();
      ctx.moveTo(padL, yDead);
      ctx.lineTo(padL + plotW, yDead);
      ctx.stroke();
      ctx.restore();

      ctx.fillStyle = p.critical;
      ctx.font = 'bold 9px "IBM Plex Mono", ui-monospace, monospace';
      ctx.textAlign = "right";
      ctx.textBaseline = "bottom";
      ctx.fillText("1.0 ms CRITICAL DEADLINE (1000 µs)", padL + plotW, yDead - 4);
    }

    const n = octView.length;
    if (!this.linked && n === 0) {
      ctx.fillStyle = p.inkMuted;
      ctx.textAlign = "center";
      ctx.textBaseline = "middle";
      ctx.font = '10.5px "IBM Plex Mono", ui-monospace, monospace';
      ctx.fillText("NO LINK — AWAITING LIVE WS STREAM", padL + plotW / 2, padT + plotH / 2);
      return;
    }

    if (n >= 2) {
      const stepX = plotW / Math.max(1, this.windowSize - 1);

      // Octulip subtle area fill
      const grad = ctx.createLinearGradient(0, padT, 0, padT + plotH);
      grad.addColorStop(0, p.octSoft);
      grad.addColorStop(1, "rgba(0,0,0,0)");
      ctx.fillStyle = grad;
      ctx.beginPath();
      ctx.moveTo(padL, padT + plotH);
      for (let i = 0; i < n; i += 1) {
        const x = padL + i * stepX;
        const y = this.mapY(octView[i], padT, plotH, maxLin);
        ctx.lineTo(x, y);
      }
      ctx.lineTo(padL + (n - 1) * stepX, padT + plotH);
      ctx.closePath();
      ctx.fill();

      // Ghost Baseline dashed bronze trace
      ctx.save();
      ctx.strokeStyle = p.ghost;
      ctx.lineWidth = 1.25;
      ctx.setLineDash([4, 3]);
      ctx.beginPath();
      for (let i = 0; i < n; i += 1) {
        const x = padL + i * stepX;
        const y = this.mapY(ghostView[i], padT, plotH, maxLin);
        if (i === 0) ctx.moveTo(x, y);
        else ctx.lineTo(x, y);
      }
      ctx.stroke();
      ctx.restore();

      // Octulip solid emerald trace
      ctx.strokeStyle = p.oct;
      ctx.lineWidth = 1.7;
      ctx.beginPath();
      for (let i = 0; i < n; i += 1) {
        const x = padL + i * stepX;
        const y = this.mapY(octView[i], padT, plotH, maxLin);
        if (i === 0) ctx.moveTo(x, y);
        else ctx.lineTo(x, y);
      }
      ctx.stroke();

      // Anomaly dots on deadline exceedance
      ctx.fillStyle = p.critical;
      for (let i = 0; i < n; i += 1) {
        if (octView[i] > DEADLINE_NS) {
          const x = padL + i * stepX;
          const y = this.mapY(octView[i], padT, plotH, maxLin);
          ctx.beginPath();
          ctx.arc(x, y, 2.8, 0, Math.PI * 2);
          ctx.fill();
        }
      }
    }
  }
}
