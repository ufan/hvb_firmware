# PSB Scientific Instrument CSS Design Tokens

Reference palette, typography, and trace tokens for `host/web/` (`psb-desktop` and `psb-gateway`). Supports both **Oscilloscope Dark** (dim detector/laser lab) and **Daylight Lab Light** (bright bench / projector / paper export) via CSS `color-scheme: light dark` and `light-dark()`.

```css
:root {
  color-scheme: light dark;

  /* Typography — zero external CDN dependency */
  --font-sans: ui-sans-serif, system-ui, -apple-system, "Segoe UI", Roboto, sans-serif;
  --font-mono: ui-monospace, "JetBrains Mono", "SFMono-Regular", Menlo, Consolas, monospace;

  /* Surface elevation (hairline border architecture, no heavy shadows) */
  --bg-canvas:       light-dark(#f3f5f9, #080c14);
  --bg-panel:        light-dark(#ffffff, #0f1623);
  --bg-panel-subtle: light-dark(#f8fafc, #131c2e);
  --bg-panel-hover:  light-dark(#eef2f7, #19243a);
  --bg-input:        light-dark(#ffffff, #0b101b);

  /* Hairline borders */
  --border-subtle:   light-dark(#e2e8f0, #1e293b);
  --border-strong:   light-dark(#cbd5e1, #334155);
  --border-focus:    light-dark(#0284c7, #38bdf8);

  /* Text hierarchy */
  --ink-primary:     light-dark(#0f172a, #f1f5f9);
  --ink-secondary:   light-dark(#475569, #94a3b8);
  --ink-muted:       light-dark(#64748b, #64748b);

  /* Semantic hardware status (ALWAYS pair with icon + uppercase label) */
  --state-off-fg:    light-dark(#475569, #94a3b8);
  --state-off-bg:    light-dark(#f1f5f9, #1e293b);

  --state-ok-fg:     light-dark(#047857, #34d399);
  --state-ok-bg:     light-dark(#ecfdf5, #064e3b66);

  --state-hv-fg:     light-dark(#c2410c, #fb923c); /* Energized HV warning amber/orange */
  --state-hv-bg:     light-dark(#fff7ed, #7c2d1259);

  --state-ramp-fg:   light-dark(#0369a1, #38bdf8);
  --state-ramp-bg:   light-dark(#f0f9ff, #0c4a6e59);

  --state-stale-fg:  light-dark(#a16207, #facc15);
  --state-stale-bg:  light-dark(#fefce8, #713f1259);

  --state-fault-fg:  light-dark(#be123c, #fb7185);
  --state-fault-bg:  light-dark(#fff1f2, #88133766);

  /* Colorblind-safe (Okabe-Ito tuned) uPlot telemetry & histogram traces */
  --trace-v-meas:    light-dark(#0284c7, #38bdf8); /* Sky Cyan — Measured Voltage */
  --trace-v-band:    light-dark(#0284c722, #38bdf824);
  --trace-v-target:  light-dark(#64748b, #94a3b8); /* Dashed Slate — Target Voltage */

  --trace-i-meas:    light-dark(#7c3aed, #c084fc); /* Violet — Measured Current */
  --trace-i-band:    light-dark(#7c3aed22, #c084fc29);

  --trace-env-temp:  light-dark(#d97706, #fbbf24); /* Amber — Temperature (°C) */
  --trace-env-rh:    light-dark(#0d9488, #2dd4bf); /* Teal — Humidity (%RH) */
  --trace-env-hpa:   light-dark(#4f46e5, #818cf8); /* Indigo — Pressure (hPa) */

  --chart-grid:      light-dark(#e2e8f0, #1e293b99);
  --chart-axis:      light-dark(#475569, #94a3b8);

  /* Spacing & radius (4px grid, crisp instrument corners) */
  --radius-sm: 4px;
  --radius-md: 6px;
  --radius-lg: 8px;
}

/* Mandatory telemetry numeric discipline */
.telemetry-num {
  font-family: var(--font-mono);
  font-variant-numeric: tabular-nums lining-nums;
  text-align: right;
  white-space: nowrap;
}
```

## Explicit Theme Override Hook
Allow operator override (`data-theme="dark"` | `"light"` | `"system"`) alongside OS default:
```css
:root[data-theme="dark"]  { color-scheme: dark; }
:root[data-theme="light"] { color-scheme: light; }
```
