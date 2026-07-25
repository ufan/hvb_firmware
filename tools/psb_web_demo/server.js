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

function parseHealth(text) {
  const result = {};
  text.split(/\r?\n/).forEach((line) => {
    let match = line.match(/^status:\s*(.+)$/);
    if (match) result.status = match[1];
    match = line.match(/^boards:\s*(\d+)\/(\d+)\s+online$/);
    if (match) {
      result.onlineBoards = Number(match[1]);
      result.boardCount = Number(match[2]);
    }
    match = line.match(/^topology_revision:\s*(\d+)$/);
    if (match) result.topologyRevision = Number(match[1]);
    match = line.match(/^event_sequence:\s*(\d+)$/);
    if (match) result.eventSequence = Number(match[1]);
  });
  return result;
}

function parseTopology(text) {
  const result = {
    revision: null,
    boards: [],
    groups: []
  };
  text.split(/\r?\n/).forEach((line) => {
    let match = line.match(/^topology revision\s+(\d+)$/);
    if (match) result.revision = Number(match[1]);
    match = line.match(/^board\s+(\S+)\s+(.+)\s+slave=(\d+)$/);
    if (match) {
      result.boards.push({
        id: match[1],
        port: match[2],
        slaveId: Number(match[3])
      });
    }
    match = line.match(/^group\s+(.+)$/);
    if (match) result.groups.push({ id: match[1] });
  });
  return result;
}

function parseStatus(text) {
  const result = {
    eventSequence: null,
    boards: []
  };
  text.split(/\r?\n/).forEach((line) => {
    let match = line.match(/^event_sequence:\s*(\d+)$/);
    if (match) result.eventSequence = Number(match[1]);
    match = line.match(/^board\s+(\S+)\s+state=(\d+)\s+error='(.*)'$/);
    if (match) {
      result.boards.push({
        id: match[1],
        state: Number(match[2]),
        stateName: boardStateName(Number(match[2])),
        error: match[3]
      });
    }
  });
  return result;
}

function boardStateName(state) {
  switch (state) {
    case 0:
      return 'idle';
    case 1:
      return 'connecting';
    case 2:
      return 'offline';
    case 3:
      return 'online';
    case 4:
      return 'stopped';
    default:
      return 'state ' + state;
  }
}

async function commandResponse(args, parser) {
  const command = await runPsbctl(args);
  return {
    ok: command.ok,
    command: command.command,
    exitCode: command.exitCode,
    data: parser(command.stdout),
    raw: command.stdout,
    stderr: command.stderr,
    error: command.error
  };
}

async function summaryResponse() {
  const health = await commandResponse(['health'], parseHealth);
  const topology = await commandResponse(['topology'], parseTopology);
  const status = await commandResponse(['status'], parseStatus);
  return {
    ok: health.ok && topology.ok && status.ok,
    generatedAt: new Date().toISOString(),
    socket: PSB_SOCKET,
    health: health,
    topology: topology,
    status: status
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
  const pathname = (req.url || '/').split('?')[0];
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
      sendJson(res, 200, await commandResponse(['health'], parseHealth));
      return;
    }
    if (pathname === '/api/topology') {
      sendJson(res, 200, await commandResponse(['topology'], parseTopology));
      return;
    }
    if (pathname === '/api/status') {
      sendJson(res, 200, await commandResponse(['status'], parseStatus));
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
    table {
      width: 100%;
      border-collapse: collapse;
      font-size: 14px;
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
      <h2>Board Status</h2>
      <table>
        <thead>
          <tr><th>Board</th><th>State</th><th>Error</th></tr>
        </thead>
        <tbody id="boardRows">
          <tr><td colspan="3">No data</td></tr>
        </tbody>
      </table>
    </section>
    <section class="panel">
      <h2>Topology</h2>
      <table>
        <thead>
          <tr><th>Board</th><th>Port</th><th>Slave</th></tr>
        </thead>
        <tbody id="topologyRows">
          <tr><td colspan="3">No data</td></tr>
        </tbody>
      </table>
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

    async function refresh() {
      setText('meta', 'Refreshing');
      const response = await fetch('/api/summary', { cache: 'no-store' });
      const data = await response.json();
      const health = data.health && data.health.data ? data.health.data : {};
      const status = data.status && data.status.data ? data.status.data : { boards: [] };
      const topology = data.topology && data.topology.data ? data.topology.data : { boards: [] };

      setText('serviceState', health.status || '--');
      document.getElementById('serviceState').className = 'metric ' + (data.ok ? 'ok' : 'bad');
      setText('boards', (health.onlineBoards == null ? '--' : health.onlineBoards) + '/' + (health.boardCount == null ? '--' : health.boardCount));
      setText('revision', health.topologyRevision == null ? '--' : health.topologyRevision);
      setText('meta', 'Socket ' + data.socket + ' · ' + data.generatedAt);

      renderRows('boardRows', (status.boards || []).map(function(board) {
        return '<tr><td>' + escapeHtml(board.id) + '</td><td>' + escapeHtml(board.stateName) + '</td><td>' + escapeHtml(board.error || '') + '</td></tr>';
      }), '<tr><td colspan="3">No boards</td></tr>');

      renderRows('topologyRows', (topology.boards || []).map(function(board) {
        return '<tr><td>' + escapeHtml(board.id) + '</td><td>' + escapeHtml(board.port) + '</td><td>' + escapeHtml(board.slaveId) + '</td></tr>';
      }), '<tr><td colspan="3">No topology boards</td></tr>');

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
