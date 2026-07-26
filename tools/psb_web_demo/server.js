'use strict';

const http = require('http');
const childProcess = require('child_process');

const HOST = process.env.HOST || '127.0.0.1';
const PORT = Number(process.env.PORT || '8080');
const PSBCTL = process.env.PSBCTL || 'psbctl';
const PSB_SOCKET = process.env.PSB_SOCKET || '/run/psb/psb-svc.sock';
const COMMAND_TIMEOUT_MS = Number(process.env.PSB_WEB_TIMEOUT_MS || '5000');

function runPsbctl(args) {
  return new Promise((resolve) => {
    const fullArgs = ['--socket', PSB_SOCKET].concat(args);
    childProcess.execFile(
      PSBCTL,
      fullArgs,
      {
        timeout: COMMAND_TIMEOUT_MS,
        maxBuffer: 256 * 1024
      },
      (error, stdout, stderr) => {
        resolve({
          ok: !error,
          command: [PSBCTL].concat(fullArgs).join(' '),
          exitCode: error && typeof error.code === 'number' ? error.code : 0,
          stdout: stdout.trim(),
          stderr: stderr.trim(),
          error: error ? error.message : ''
        });
      }
    );
  });
}

async function jsonCommandResponse(subcommand) {
  const command = await runPsbctl(['--json', subcommand]);
  let data = null;
  let parseError = '';
  if (command.stdout) {
    try {
      data = JSON.parse(command.stdout);
    } catch (error) {
      parseError = error.message;
    }
  }
  return {
    ok: command.ok && !parseError,
    command: command.command,
    exitCode: command.exitCode,
    data: data,
    raw: command.stdout,
    stderr: command.stderr,
    error: parseError || command.error
  };
}

async function summaryResponse() {
  const health = await jsonCommandResponse('health');
  const topology = await jsonCommandResponse('topology');
  const status = await jsonCommandResponse('status');
  const events = await recentEventsResponse(status, 20);
  return {
    ok: health.ok && topology.ok && status.ok && events.ok,
    generatedAt: new Date().toISOString(),
    socket: PSB_SOCKET,
    health: health,
    topology: topology,
    status: status,
    events: events
  };
}

async function recentEventsResponse(statusResponse, limit) {
    const status = statusResponse && statusResponse.data ? statusResponse.data : {};
    const oldest = typeof status.oldestEventSequence === 'number' ? status.oldestEventSequence : 0;
    const latest = typeof status.eventSequence === 'number' ? status.eventSequence : 0;
    const requestedAfter = latest > limit ? latest - limit : 0;
    const after = Math.max(oldest > 0 ? oldest - 1 : 0, requestedAfter);
    return runJsonCommand(['--json', 'events', '--after', String(after), '--limit', String(limit), '--timeout-ms', '300']);
}

async function runJsonCommand(args) {
  const command = await runPsbctl(args);
  let data = null;
  let parseError = '';
  if (command.stdout) {
    try {
      data = JSON.parse(command.stdout);
    } catch (error) {
      parseError = error.message;
    }
  }
  return {
    ok: command.ok && !parseError,
    command: command.command,
    exitCode: command.exitCode,
    data: data,
    raw: command.stdout,
    stderr: command.stderr,
    error: parseError || command.error
  };
}

function sendJson(res, status, body) {
  const payload = JSON.stringify(body, null, 2);
  res.writeHead(status, {
    'content-type': 'application/json; charset=utf-8',
    'cache-control': 'no-store',
    'access-control-allow-origin': '*'
  });
  res.end(payload);
}

function sendHtml(res) {
  res.writeHead(200, {
    'content-type': 'text/html; charset=utf-8',
    'cache-control': 'no-store'
  });
  res.end(INDEX_HTML);
}

async function route(req, res) {
  const requestPath = req.url || '/';
  const pathname = requestPath.split('?')[0];
  const query = parseQuery(requestPath);
  if (req.method === 'OPTIONS') {
    res.writeHead(204, {
      'access-control-allow-origin': '*',
      'access-control-allow-methods': 'GET, OPTIONS',
      'access-control-allow-headers': 'content-type'
    });
    res.end();
    return;
  }
  if (req.method !== 'GET') {
    sendJson(res, 405, { ok: false, error: 'method not allowed' });
    return;
  }

  try {
    if (pathname === '/' || pathname === '/index.html') {
      sendHtml(res);
      return;
    }
    if (pathname === '/api/health') {
      sendJson(res, 200, await jsonCommandResponse('health'));
      return;
    }
    if (pathname === '/api/topology') {
      sendJson(res, 200, await jsonCommandResponse('topology'));
      return;
    }
    if (pathname === '/api/status') {
      sendJson(res, 200, await jsonCommandResponse('status'));
      return;
    }
    if (pathname === '/api/events') {
      const limit = query.limit || '50';
      if (query.after != null) {
        sendJson(res, 200, await runJsonCommand(['--json', 'events', '--after', query.after, '--limit', limit, '--timeout-ms', '300']));
      } else {
        const status = await jsonCommandResponse('status');
        sendJson(res, 200, await recentEventsResponse(status, Number(limit)));
      }
      return;
    }
    if (pathname === '/api/summary') {
      sendJson(res, 200, await summaryResponse());
      return;
    }
    sendJson(res, 404, { ok: false, error: 'not found' });
  } catch (error) {
    sendJson(res, 500, { ok: false, error: error.message });
  }
}

function parseQuery(path) {
  const result = {};
  const index = path.indexOf('?');
  if (index < 0) {
    return result;
  }
  path.slice(index + 1).split('&').forEach((part) => {
    if (!part) {
      return;
    }
    const pieces = part.split('=');
    const key = decodeURIComponent(pieces[0] || '');
    const value = decodeURIComponent(pieces.slice(1).join('=') || '');
    result[key] = value;
  });
  return result;
}

const INDEX_HTML = `<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>PSB Service Demo</title>
  <style>
    :root {
      color-scheme: light;
      font-family: Inter, ui-sans-serif, system-ui, -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif;
      background: #f5f7fa;
      color: #18202a;
    }
    body {
      margin: 0;
    }
    header {
      display: flex;
      align-items: center;
      justify-content: space-between;
      gap: 16px;
      padding: 16px 24px;
      background: #152238;
      color: #f8fbff;
      border-bottom: 4px solid #2aa876;
    }
    h1 {
      margin: 0;
      font-size: 20px;
      font-weight: 700;
      letter-spacing: 0;
    }
    main {
      max-width: 1160px;
      margin: 0 auto;
      padding: 20px 24px 32px;
    }
    button {
      border: 1px solid #7f8da3;
      background: #ffffff;
      color: #18202a;
      border-radius: 6px;
      padding: 8px 12px;
      font-weight: 600;
      cursor: pointer;
    }
    button:hover {
      background: #edf3fa;
    }
    .meta {
      color: #d6e2f1;
      font-size: 13px;
    }
    .grid {
      display: grid;
      grid-template-columns: repeat(3, minmax(0, 1fr));
      gap: 14px;
      margin-bottom: 16px;
    }
    .panel {
      background: #ffffff;
      border: 1px solid #d3dbe6;
      border-radius: 8px;
      padding: 14px;
      box-shadow: 0 1px 2px rgba(25, 36, 52, 0.05);
    }
    .panel h2 {
      margin: 0 0 10px;
      font-size: 15px;
    }
    .metric {
      font-size: 28px;
      font-weight: 760;
      line-height: 1.1;
    }
    .label {
      margin-top: 4px;
      color: #526174;
      font-size: 13px;
    }
    .ok {
      color: #147a52;
    }
    .bad {
      color: #b42318;
    }
    .muted {
      color: #697789;
    }
    .table-wrap {
      overflow-x: auto;
    }
    table {
      width: 100%;
      border-collapse: collapse;
      font-size: 14px;
      min-width: 720px;
    }
    th, td {
      text-align: left;
      border-bottom: 1px solid #e2e8f0;
      padding: 8px 6px;
      vertical-align: top;
    }
    th {
      color: #526174;
      font-weight: 700;
    }
    pre {
      margin: 0;
      white-space: pre-wrap;
      word-break: break-word;
      background: #101828;
      color: #e8eef8;
      padding: 12px;
      border-radius: 8px;
      overflow: auto;
      min-height: 96px;
    }
    .stack {
      display: grid;
      gap: 14px;
    }
    .compact {
      font-variant-numeric: tabular-nums;
      white-space: nowrap;
    }
    .flags {
      color: #2c3a4d;
      font-size: 13px;
    }
    @media (max-width: 860px) {
      header {
        align-items: flex-start;
        flex-direction: column;
      }
      .grid {
        grid-template-columns: 1fr;
      }
    }
  </style>
</head>
<body>
  <header>
    <div>
      <h1>PSB Service Demo</h1>
      <div class="meta" id="meta">Waiting for service data</div>
    </div>
    <button type="button" id="refresh">Refresh</button>
  </header>
  <main class="stack">
    <section class="grid">
      <div class="panel">
        <h2>Service</h2>
        <div class="metric" id="serviceState">--</div>
        <div class="label">health status</div>
      </div>
      <div class="panel">
        <h2>Boards</h2>
        <div class="metric" id="boards">--/--</div>
        <div class="label">online / configured</div>
      </div>
      <div class="panel">
        <h2>Topology</h2>
        <div class="metric" id="revision">--</div>
        <div class="label">revision</div>
      </div>
    </section>
    <section class="panel">
      <h2>Boards</h2>
      <div class="table-wrap">
        <table>
          <thead>
            <tr><th>Board</th><th>State</th><th>Port</th><th>Slave</th><th>Proto</th><th>Variant</th><th>HW</th><th>FW</th><th>Error</th></tr>
          </thead>
          <tbody id="boardRows">
            <tr><td colspan="9">No data</td></tr>
          </tbody>
        </table>
      </div>
    </section>
    <section class="panel">
      <h2>Board System</h2>
      <div class="table-wrap">
        <table>
          <thead>
            <tr><th>Board</th><th>Mode</th><th>Channels</th><th>Active Mask</th><th>Uptime</th><th>Temp</th><th>Humidity</th><th>I Exp</th><th>System Caps</th><th>Status</th><th>Fault</th></tr>
          </thead>
          <tbody id="boardSystemRows">
            <tr><td colspan="11">No data</td></tr>
          </tbody>
        </table>
      </div>
    </section>
    <section class="panel">
      <h2>Channels</h2>
      <div class="table-wrap">
        <table>
          <thead>
            <tr><th>Board</th><th>Ch</th><th>Name</th><th>Online</th><th>V Raw</th><th>I Raw</th><th>Target Raw</th><th>Status</th><th>Capability</th></tr>
          </thead>
          <tbody id="channelRows">
            <tr><td colspan="9">No data</td></tr>
          </tbody>
        </table>
      </div>
    </section>
    <section class="panel">
      <h2>Groups</h2>
      <div class="table-wrap">
        <table>
          <thead>
            <tr><th>Group</th><th>Alias</th><th>Backing</th><th>Online</th><th>V Raw</th><th>I Raw</th><th>Target Raw</th><th>Status</th></tr>
          </thead>
          <tbody id="groupRows">
            <tr><td colspan="8">No data</td></tr>
          </tbody>
        </table>
      </div>
    </section>
    <section class="panel">
      <h2>Recent Events</h2>
      <div class="table-wrap">
        <table>
          <thead>
            <tr><th>Seq</th><th>Kind</th><th>Source</th><th>Text</th></tr>
          </thead>
          <tbody id="eventRows">
            <tr><td colspan="4">No data</td></tr>
          </tbody>
        </table>
      </div>
    </section>
    <section class="panel">
      <h2>Topology</h2>
      <div class="table-wrap">
        <table>
          <thead>
            <tr><th>Board</th><th>Bus</th><th>Port</th><th>Baud</th><th>Slave</th><th>Channel Names</th></tr>
          </thead>
          <tbody id="topologyRows">
            <tr><td colspan="6">No data</td></tr>
          </tbody>
        </table>
      </div>
    </section>
    <section class="panel">
      <h2>Raw Summary</h2>
      <pre id="raw">No data</pre>
    </section>
  </main>
  <script>
    function setText(id, value) {
      document.getElementById(id).textContent = value;
    }

    function escapeHtml(value) {
      return String(value)
        .replace(/&/g, '&amp;')
        .replace(/</g, '&lt;')
        .replace(/>/g, '&gt;')
        .replace(/"/g, '&quot;')
        .replace(/'/g, '&#039;');
    }

    function renderRows(id, rows, emptyText) {
      document.getElementById(id).innerHTML = rows.length ? rows.join('') : emptyText;
    }

    function renderFlags(names, raw) {
      const list = names && names.length ? names.join(', ') : 'none';
      const rawText = raw == null ? '--' : '0x' + Number(raw).toString(16).padStart(4, '0');
      return list + ' (' + rawText + ')';
    }

    function formatUptime(seconds) {
      if (seconds == null) {
        return '--';
      }
      let remaining = Number(seconds);
      if (!Number.isFinite(remaining) || remaining < 0) {
        return '--';
      }
      remaining = Math.floor(remaining);
      const days = Math.floor(remaining / 86400);
      remaining %= 86400;
      const hours = Math.floor(remaining / 3600);
      remaining %= 3600;
      const minutes = Math.floor(remaining / 60);
      const secs = remaining % 60;
      const parts = [];
      if (days) {
        parts.push(days + 'd');
      }
      if (hours || days) {
        parts.push(hours + 'h');
      }
      if (minutes || hours || days) {
        parts.push(minutes + 'm');
      }
      parts.push(secs + 's');
      return parts.join(' ');
    }

    function scaledTenths(raw, suffix) {
      if (raw == null) {
        return '--';
      }
      const value = Number(raw);
      if (!Number.isFinite(value)) {
        return '--';
      }
      return (value / 10).toFixed(1) + suffix + ' (' + value + ')';
    }

    async function refresh() {
      setText('meta', 'Refreshing');
      const response = await fetch('/api/summary', { cache: 'no-store' });
      const data = await response.json();
      const health = data.health && data.health.data ? data.health.data : {};
      const status = data.status && data.status.data ? data.status.data : { boards: [] };
      const topology = data.topology && data.topology.data ? data.topology.data : { boards: [] };
      const events = data.events && data.events.data ? data.events.data : { events: [] };

      setText('serviceState', health.status || '--');
      document.getElementById('serviceState').className = 'metric ' + (data.ok ? 'ok' : 'bad');
      setText('boards', (health.onlineBoardCount == null ? '--' : health.onlineBoardCount) + '/' + (health.boardCount == null ? '--' : health.boardCount));
      setText('revision', health.topologyRevision == null ? '--' : health.topologyRevision);
      const daemonVersion = health.daemonVersion ? ' · psb-svc ' + health.daemonVersion : '';
      const apiVersion = health.serviceApiVersion ? ' · API ' + health.serviceApiVersion : '';
      setText('meta', 'Socket ' + data.socket + daemonVersion + apiVersion + ' · ' + data.generatedAt);

      renderRows('boardRows', (status.boards || []).map(function(board) {
        const protocol = board.protocol ? board.protocol.major + '.' + board.protocol.minor : '--';
        return '<tr><td>' + escapeHtml(board.boardId) + '</td><td class="' + (board.state === 'online' ? 'ok' : 'bad') + '">' + escapeHtml(board.state) + '</td><td>' + escapeHtml(board.port) + '</td><td class="compact">' + escapeHtml(board.slaveId) + '</td><td class="compact">' + escapeHtml(protocol) + '</td><td class="compact">' + escapeHtml(board.variantId) + '</td><td class="compact">' + escapeHtml(board.hwRevision) + '</td><td class="compact">' + escapeHtml(board.firmwareVersion) + '</td><td>' + escapeHtml(board.lastError || '') + '</td></tr>';
      }), '<tr><td colspan="9">No boards</td></tr>');

      renderRows('boardSystemRows', (status.boards || []).map(function(board) {
        return '<tr><td>' + escapeHtml(board.boardId) + '</td><td>' + escapeHtml(board.activeOperatingMode || '--') + '</td><td class="compact">' + escapeHtml(board.supportedChannels == null ? '--' : board.supportedChannels) + '</td><td class="compact">' + escapeHtml(board.activeChannelMask == null ? '--' : '0x' + Number(board.activeChannelMask).toString(16).padStart(4, '0')) + '</td><td class="compact">' + escapeHtml(formatUptime(board.uptimeSeconds)) + '</td><td class="compact">' + escapeHtml(scaledTenths(board.boardTemperatureRaw, ' C')) + '</td><td class="compact">' + escapeHtml(scaledTenths(board.boardHumidityRaw, ' %RH')) + '</td><td class="compact">' + escapeHtml(board.currentUnitExponent == null ? '--' : board.currentUnitExponent) + '</td><td class="flags">' + escapeHtml(renderFlags(board.systemCapabilityNames, board.systemCapabilityFlags)) + '</td><td class="compact">' + escapeHtml(board.systemStatusFlags == null ? '--' : '0x' + Number(board.systemStatusFlags).toString(16).padStart(4, '0')) + '</td><td class="compact">' + escapeHtml(board.faultCauseFlags == null ? '--' : '0x' + Number(board.faultCauseFlags).toString(16).padStart(4, '0')) + '</td></tr>';
      }), '<tr><td colspan="11">No board system telemetry</td></tr>');

      const channelRows = [];
      (status.boards || []).forEach(function(board) {
        (board.channels || []).forEach(function(channel) {
          channelRows.push('<tr><td>' + escapeHtml(board.boardId) + '</td><td class="compact">' + escapeHtml(channel.channelIndex) + '</td><td>' + escapeHtml(channel.name) + '</td><td class="' + (channel.online ? 'ok' : 'bad') + '">' + escapeHtml(channel.online) + '</td><td class="compact">' + escapeHtml(channel.measuredVoltageRaw) + '</td><td class="compact">' + escapeHtml(channel.measuredCurrentRaw) + '</td><td class="compact">' + escapeHtml(channel.targetVoltageRaw) + '</td><td class="flags">' + escapeHtml(renderFlags(channel.statusNames, channel.statusFlags)) + '</td><td class="flags">' + escapeHtml(renderFlags(channel.capabilityNames, channel.capabilityFlags)) + '</td></tr>');
        });
      });
      renderRows('channelRows', channelRows, '<tr><td colspan="9">No channels reported</td></tr>');

      const groupRows = [];
      (status.groups || []).forEach(function(group) {
        (group.channels || []).forEach(function(channel) {
          const projected = channel.projectedChannel || {};
          groupRows.push('<tr><td>' + escapeHtml(group.groupId) + '</td><td>' + escapeHtml(channel.alias) + '</td><td>' + escapeHtml(channel.boardId + '/' + channel.channelIndex) + '</td><td class="' + (channel.backingOnline ? 'ok' : 'bad') + '">' + escapeHtml(channel.backingOnline) + '</td><td class="compact">' + escapeHtml(projected.measuredVoltageRaw == null ? '--' : projected.measuredVoltageRaw) + '</td><td class="compact">' + escapeHtml(projected.measuredCurrentRaw == null ? '--' : projected.measuredCurrentRaw) + '</td><td class="compact">' + escapeHtml(projected.targetVoltageRaw == null ? '--' : projected.targetVoltageRaw) + '</td><td class="flags">' + escapeHtml(renderFlags(projected.statusNames, projected.statusFlags)) + '</td></tr>');
        });
      });
      renderRows('groupRows', groupRows, '<tr><td colspan="8">No groups configured</td></tr>');

      renderRows('eventRows', (events.events || []).slice().reverse().map(function(event) {
        return '<tr><td class="compact">' + escapeHtml(event.sequence) + '</td><td>' + escapeHtml(event.kind) + '</td><td>' + escapeHtml(event.source) + '</td><td>' + escapeHtml(event.text) + '</td></tr>';
      }), '<tr><td colspan="4">No recent events</td></tr>');

      renderRows('topologyRows', (topology.boards || []).map(function(board) {
        return '<tr><td>' + escapeHtml(board.boardId) + '</td><td>' + escapeHtml(board.busName) + '</td><td>' + escapeHtml(board.port) + '</td><td class="compact">' + escapeHtml(board.baudRate) + '</td><td class="compact">' + escapeHtml(board.slaveId) + '</td><td>' + escapeHtml((board.channelNames || []).join(', ')) + '</td></tr>';
      }), '<tr><td colspan="6">No topology boards</td></tr>');

      setText('raw', JSON.stringify(data, null, 2));
    }

    document.getElementById('refresh').addEventListener('click', function() {
      refresh().catch(function(error) {
        setText('meta', 'Refresh failed: ' + error.message);
      });
    });

    refresh().catch(function(error) {
      setText('meta', 'Refresh failed: ' + error.message);
    });
    setInterval(function() {
      refresh().catch(function(error) {
        setText('meta', 'Refresh failed: ' + error.message);
      });
    }, 3000);
  </script>
</body>
</html>`;

const server = http.createServer((req, res) => {
  route(req, res);
});

server.listen(PORT, HOST, () => {
  console.log('psb-web-demo listening on http://' + HOST + ':' + PORT);
  console.log('psbctl=' + PSBCTL);
  console.log('socket=' + PSB_SOCKET);
});
