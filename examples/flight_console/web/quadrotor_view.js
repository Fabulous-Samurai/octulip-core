const MAX_TRAIL = 80;

function readPalette() {
  const cs = getComputedStyle(document.documentElement);
  return {
    bg: cs.getPropertyValue("--bg-panel").trim(),
    well: cs.getPropertyValue("--bg-well").trim(),
    grid: cs.getPropertyValue("--grid-line").trim(),
    axis: cs.getPropertyValue("--grid-axis").trim(),
    ink: cs.getPropertyValue("--ink").trim(),
    inkSoft: cs.getPropertyValue("--ink-soft").trim(),
    inkMuted: cs.getPropertyValue("--ink-muted").trim(),
    oct: cs.getPropertyValue("--trace-oct").trim(),
    octSoft: cs.getPropertyValue("--status-normal-soft").trim(),
    ghost: cs.getPropertyValue("--trace-ghost").trim(),
    serious: cs.getPropertyValue("--status-serious").trim(),
    critical: cs.getPropertyValue("--status-critical").trim(),
  };
}

function projectIso(x, y, z, cx, cy, scale) {
  const px = cx + (x - y) * 0.866 * scale;
  const py = cy + (x + y) * 0.42 * scale - z * 0.9 * scale;
  return [px, py];
}

function rotatePoint(lx, ly, lz, roll, pitch, yaw) {
  const cr = Math.cos(roll), sr = Math.sin(roll);
  const cp = Math.cos(pitch), sp = Math.sin(pitch);
  const cy = Math.cos(yaw), sy = Math.sin(yaw);

  const y1 = ly * cr - lz * sr;
  const z1 = ly * sr + lz * cr;
  const x2 = lx * cp + z1 * sp;
  const z2 = -lx * sp + z1 * cp;
  const x3 = x2 * cy - y1 * sy;
  const y3 = x2 * sy + y1 * cy;
  return [x3, y3, z2];
}

function fmtSignedDeg(rad) {
  const deg = (rad * 180) / Math.PI;
  const sign = deg >= 0 ? "+" : "";
  return `${sign}${deg.toFixed(1)}°`;
}

export class QuadrotorViewport {
  constructor(canvas) {
    this.canvas = canvas;
    this.ctx = canvas.getContext("2d");
    this.oct = null;
    this.ghost = null;
    this.octTrail = [];
    this.ghostTrail = [];
    this.devCm = 0;
    this.shieldActive = false;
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

  resize() {
    const rect = this.canvas.parentElement.getBoundingClientRect();
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    this.w = Math.max(200, Math.floor(rect.width));
    this.h = Math.max(140, Math.floor(rect.height));
    this.canvas.width = Math.floor(this.w * dpr);
    this.canvas.height = Math.floor(this.h * dpr);
    this.ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    this.render();
  }

  pushSample(oct, ghost, devCm, shieldActive) {
    this.oct = {
      x: oct.x || 0,
      y: oct.y || 0,
      z: oct.z || 0,
      roll: oct.roll || 0,
      pitch: oct.pitch || 0,
      yaw: oct.yaw || 0,
    };
    this.ghost = {
      x: ghost.x || 0,
      y: ghost.y || 0,
      z: ghost.z || 0,
      roll: ghost.roll || 0,
      pitch: ghost.pitch || 0,
      yaw: ghost.yaw || 0,
    };
    this.devCm = Number(devCm) || 0;
    this.shieldActive = Boolean(shieldActive);
    this.octTrail.push([this.oct.x, this.oct.y, this.oct.z]);
    this.ghostTrail.push([this.ghost.x, this.ghost.y, this.ghost.z]);
    if (this.octTrail.length > MAX_TRAIL) {
      this.octTrail.shift();
      this.ghostTrail.shift();
    }
    this.render();
  }

  drawPitchLadderDial(p, cx, cy, r) {
    const ctx = this.ctx;
    const roll = this.oct ? this.oct.roll : 0;
    const pitch = this.oct ? this.oct.pitch : 0;
    const yawDeg = this.oct ? (((this.oct.yaw * 180) / Math.PI) % 360 + 360) % 360 : 0;

    // Outer compass ring
    ctx.save();
    ctx.fillStyle = p.well;
    ctx.beginPath();
    ctx.arc(cx, cy, r, 0, Math.PI * 2);
    ctx.fill();

    ctx.strokeStyle = p.axis;
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.arc(cx, cy, r, 0, Math.PI * 2);
    ctx.stroke();

    // Degree tick marks around perimeter
    for (let deg = 0; deg < 360; deg += 10) {
      const rad = (deg * Math.PI) / 180;
      const major = deg % 30 === 0;
      const inner = r - (major ? 6 : 3);
      ctx.strokeStyle = major ? p.inkMuted : p.grid;
      ctx.lineWidth = major ? 1.1 : 0.8;
      ctx.beginPath();
      ctx.moveTo(cx + Math.cos(rad) * inner, cy + Math.sin(rad) * inner);
      ctx.lineTo(cx + Math.cos(rad) * r, cy + Math.sin(rad) * r);
      ctx.stroke();
    }

    // Clip inside dial for moving horizon & pitch ladder
    ctx.save();
    ctx.beginPath();
    ctx.arc(cx, cy, r - 6, 0, Math.PI * 2);
    ctx.clip();

    ctx.translate(cx, cy);
    ctx.rotate(-roll);
    const pitchPx = Math.max(-r * 0.65, Math.min(r * 0.65, ((pitch * 180) / Math.PI) * (r / 32)));

    // Subtle ground tint below horizon
    ctx.fillStyle = p.octSoft;
    ctx.fillRect(-r, pitchPx, r * 2, r * 2);

    // Horizon line
    ctx.strokeStyle = this.linked ? p.oct : p.inkMuted;
    ctx.lineWidth = 1.6;
    ctx.beginPath();
    ctx.moveTo(-r, pitchPx);
    ctx.lineTo(r, pitchPx);
    ctx.stroke();

    // Pitch ladder ticks (-20, -10, +10, +20 deg)
    ctx.font = '8.5px "IBM Plex Mono", ui-monospace, monospace';
    ctx.fillStyle = p.inkMuted;
    ctx.textBaseline = "middle";
    for (const deg of [-20, -10, 10, 20]) {
      const yOff = pitchPx - deg * (r / 32);
      const half = Math.abs(deg) === 20 ? r * 0.22 : r * 0.30;
      ctx.strokeStyle = p.axis;
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(-half, yOff);
      ctx.lineTo(half, yOff);
      ctx.stroke();
      ctx.textAlign = "right";
      ctx.fillText(String(deg), -half - 4, yOff);
      ctx.textAlign = "left";
      ctx.fillText(String(deg), half + 4, yOff);
    }
    ctx.restore();

    // Fixed aircraft boresight reticle
    ctx.strokeStyle = p.ink;
    ctx.lineWidth = 1.8;
    ctx.beginPath();
    ctx.moveTo(cx - r * 0.55, cy);
    ctx.lineTo(cx - 10, cy);
    ctx.moveTo(cx + 10, cy);
    ctx.lineTo(cx + r * 0.55, cy);
    ctx.stroke();

    ctx.beginPath();
    ctx.arc(cx, cy, 4.5, 0, Math.PI * 2);
    ctx.stroke();

    // Top roll pointer triangle
    ctx.fillStyle = this.linked ? p.ink : p.inkMuted;
    ctx.beginPath();
    ctx.moveTo(cx, cy - r + 7);
    ctx.lineTo(cx - 5, cy - r + 15);
    ctx.lineTo(cx + 5, cy - r + 15);
    ctx.closePath();
    ctx.fill();

    // Readouts around dial (top pitch, left/right roll, bottom yaw)
    ctx.font = '10px "IBM Plex Mono", ui-monospace, monospace';
    ctx.fillStyle = p.inkSoft;
    ctx.textAlign = "center";
    ctx.textBaseline = "bottom";
    ctx.fillText(this.linked && this.oct ? fmtSignedDeg(pitch) : "—", cx, cy - r - 6);

    ctx.textBaseline = "top";
    ctx.fillText(this.linked && this.oct ? `${yawDeg.toFixed(1)}°` : "—", cx, cy + r + 6);

    ctx.textAlign = "right";
    ctx.textBaseline = "middle";
    ctx.fillText(this.linked && this.oct ? fmtSignedDeg(roll) : "—", cx - r - 6, cy);

    ctx.textAlign = "left";
    ctx.fillText(this.linked && this.oct ? fmtSignedDeg(roll) : "—", cx + r + 6, cy);

    ctx.restore();
  }

  drawDrone(pose, color, lineWidth, alpha, cx, cy, scale) {
    const ctx = this.ctx;
    ctx.save();
    ctx.globalAlpha = alpha;
    ctx.strokeStyle = color;
    ctx.fillStyle = color;
    ctx.lineWidth = lineWidth;

    const arm = 0.62;
    const rotorR = 0.34;
    const arms = [
      [arm, arm],
      [arm, -arm],
      [-arm, arm],
      [-arm, -arm],
    ];

    const center = projectIso(pose.x, pose.y, pose.z, cx, cy, scale);
    for (const [ax, ay] of arms) {
      const [rx, ry, rz] = rotatePoint(ax, ay, 0, pose.roll, pose.pitch, pose.yaw);
      const tip = projectIso(pose.x + rx, pose.y + ry, pose.z + rz, cx, cy, scale);
      ctx.beginPath();
      ctx.moveTo(center[0], center[1]);
      ctx.lineTo(tip[0], tip[1]);
      ctx.stroke();

      ctx.beginPath();
      for (let s = 0; s <= 18; s += 1) {
        const ang = (s / 18) * Math.PI * 2;
        const [cx2, cy2, cz2] = rotatePoint(
          ax + Math.cos(ang) * rotorR,
          ay + Math.sin(ang) * rotorR,
          0.05,
          pose.roll,
          pose.pitch,
          pose.yaw
        );
        const pt = projectIso(pose.x + cx2, pose.y + cy2, pose.z + cz2, cx, cy, scale);
        if (s === 0) ctx.moveTo(pt[0], pt[1]);
        else ctx.lineTo(pt[0], pt[1]);
      }
      ctx.stroke();
    }

    ctx.beginPath();
    ctx.arc(center[0], center[1], 3.2, 0, Math.PI * 2);
    ctx.fill();
    ctx.restore();
  }

  drawSmoothTrail(trail, color, lineWidth, dashed, alpha, cx, cy, scale) {
    if (trail.length < 2) return;
    const ctx = this.ctx;
    ctx.save();
    ctx.strokeStyle = color;
    ctx.lineWidth = lineWidth;
    ctx.globalAlpha = alpha;
    if (dashed) ctx.setLineDash([4, 3]);
    ctx.beginPath();
    const p0 = projectIso(trail[0][0], trail[0][1], trail[0][2], cx, cy, scale);
    ctx.moveTo(p0[0], p0[1]);
    for (let i = 1; i < trail.length - 1; i += 1) {
      const pi = projectIso(trail[i][0], trail[i][1], trail[i][2], cx, cy, scale);
      const pn = projectIso(trail[i + 1][0], trail[i + 1][1], trail[i + 1][2], cx, cy, scale);
      ctx.quadraticCurveTo(pi[0], pi[1], (pi[0] + pn[0]) * 0.5, (pi[1] + pn[1]) * 0.5);
    }
    const last = projectIso(
      trail[trail.length - 1][0],
      trail[trail.length - 1][1],
      trail[trail.length - 1][2],
      cx,
      cy,
      scale
    );
    ctx.lineTo(last[0], last[1]);
    ctx.stroke();
    ctx.restore();
  }

  render() {
    const ctx = this.ctx;
    const p = readPalette();
    const w = this.w;
    const h = this.h;

    ctx.fillStyle = p.bg;
    ctx.fillRect(0, 0, w, h);

    // Left ~44%: OpenBridge Pitch Ladder & Roll Compass Dial
    const splitX = Math.floor(w * 0.44);
    const dialCx = splitX * 0.50;
    const dialCy = h * 0.52;
    const dialR = Math.max(38, Math.min(splitX * 0.30, h * 0.34));
    ctx.save();
    ctx.beginPath();
    ctx.rect(0, 0, splitX - 1, h);
    ctx.clip();
    this.drawPitchLadderDial(p, dialCx, dialCy, dialR);
    ctx.restore();

    // Subtle vertical divider between dial and 3D view
    ctx.strokeStyle = p.grid;
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.moveTo(splitX, 14);
    ctx.lineTo(splitX, h - 14);
    ctx.stroke();

    // Right ~56%: Isometric 3D CAD Quadrotor & Trajectory (strictly clipped to right half)
    const rightW = w - splitX;
    const cx = splitX + rightW * 0.50;
    const cy = h * 0.68;
    const scale = Math.min(rightW, h) * 0.14;

    ctx.save();
    ctx.beginPath();
    ctx.rect(splitX + 1, 0, Math.max(0, rightW - 1), h);
    ctx.clip();

    // Ground grid
    ctx.strokeStyle = p.grid;
    ctx.lineWidth = 1;
    for (let i = -3; i <= 3; i += 1) {
      const a = projectIso(i, -3, 0, cx, cy, scale);
      const b = projectIso(i, 3, 0, cx, cy, scale);
      ctx.beginPath();
      ctx.moveTo(a[0], a[1]);
      ctx.lineTo(b[0], b[1]);
      ctx.stroke();

      const c = projectIso(-3, i, 0, cx, cy, scale);
      const d = projectIso(3, i, 0, cx, cy, scale);
      ctx.beginPath();
      ctx.moveTo(c[0], c[1]);
      ctx.lineTo(d[0], d[1]);
      ctx.stroke();
    }

    // XYZ axes
    const origin = projectIso(0, 0, 0, cx, cy, scale);
    const axes = [
      [projectIso(2.6, 0, 0, cx, cy, scale), "X"],
      [projectIso(0, 2.6, 0, cx, cy, scale), "Y"],
      [projectIso(0, 0, 2.8, cx, cy, scale), "Z"],
    ];
    ctx.strokeStyle = p.axis;
    ctx.fillStyle = p.inkMuted;
    ctx.font = '10px "IBM Plex Mono", ui-monospace, monospace';
    ctx.textAlign = "center";
    ctx.textBaseline = "middle";
    for (const [end, lbl] of axes) {
      ctx.beginPath();
      ctx.moveTo(origin[0], origin[1]);
      ctx.lineTo(end[0], end[1]);
      ctx.stroke();
      ctx.fillText(lbl, end[0] + (end[0] - origin[0]) * 0.1, end[1] + (end[1] - origin[1]) * 0.1);
    }

    if (!this.linked || !this.oct) {
      ctx.fillStyle = p.inkMuted;
      ctx.textAlign = "center";
      ctx.textBaseline = "middle";
      ctx.font = '10.5px "IBM Plex Mono", ui-monospace, monospace';
      ctx.fillText("NO LINK — AWAITING LIVE POSE", cx, h * 0.44);
      ctx.restore();
      return;
    }

    // Ground drop shadow for Octulip
    const gShadow = projectIso(this.oct.x, this.oct.y, 0, cx, cy, scale);
    const oPt = projectIso(this.oct.x, this.oct.y, this.oct.z, cx, cy, scale);
    ctx.save();
    ctx.strokeStyle = p.axis;
    ctx.setLineDash([3, 3]);
    ctx.beginPath();
    ctx.moveTo(oPt[0], oPt[1]);
    ctx.lineTo(gShadow[0], gShadow[1]);
    ctx.stroke();
    ctx.restore();

    ctx.fillStyle = p.oct;
    ctx.beginPath();
    ctx.arc(gShadow[0], gShadow[1], 2.5, 0, Math.PI * 2);
    ctx.fill();

    // Curved smooth trajectories (Ghost dashed bronze, Octulip solid emerald)
    this.drawSmoothTrail(this.ghostTrail, p.ghost, 1.35, true, 0.85, cx, cy, scale);
    this.drawSmoothTrail(this.octTrail, p.oct, 2.0, false, 0.95, cx, cy, scale);

    // Vehicles
    this.drawDrone(this.ghost, p.ghost, 1.1, 0.55, cx, cy, scale);
    this.drawDrone(this.oct, p.ink, 1.5, 0.95, cx, cy, scale);

    if (this.devCm >= 0.25) {
      const gPt = projectIso(this.ghost.x, this.ghost.y, this.ghost.z, cx, cy, scale);
      ctx.strokeStyle = p.critical;
      ctx.lineWidth = 1.4;
      ctx.beginPath();
      ctx.moveTo(oPt[0], oPt[1]);
      ctx.lineTo(gPt[0], gPt[1]);
      ctx.stroke();
    }

    if (this.shieldActive) {
      ctx.fillStyle = p.serious;
      ctx.font = 'bold 9.5px "IBM Plex Mono", ui-monospace, monospace';
      ctx.textAlign = "left";
      ctx.textBaseline = "top";
      ctx.fillText("▲ COLD SHIELD", splitX + 10, 10);
    }
    ctx.restore();
  }
}
