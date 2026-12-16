#!/usr/bin/env python3
"""Giao diện web tiện dụng để test tracker/peer, thay cho việc gõ tay
nhiều terminal. Chỉ dùng thư viện chuẩn Python (không cần cài gì thêm).

Chạy:
    python3 tools/testui/server.py
rồi mở http://127.0.0.1:8765

Mỗi tiến trình (tracker hoặc 1 peer) được quản lý như 1 "proc": spawn qua
subprocess, log stdout/stderr được gom vào bộ nhớ (có số thứ tự), lệnh gõ
vào ô input được ghi thẳng vào stdin của tiến trình đó -- y hệt việc gõ
tay vào terminal.
"""
import http.server
import json
import os
import shlex
import socketserver
import subprocess
import sys
import threading
import time
import uuid

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TRACKER_BIN = os.path.join(REPO_ROOT, "bin", "tracker")
PEER_BIN = os.path.join(REPO_ROOT, "bin", "peer")

LOCK = threading.Lock()
PROCS = {}  # id -> ProcHandle


class ProcHandle:
    def __init__(self, kind, label, popen):
        self.id = uuid.uuid4().hex[:8]
        self.kind = kind  # "tracker" | "peer"
        self.label = label
        self.popen = popen
        self.lines = []  # list of str
        self.closed = False
        self.lock = threading.Lock()

    def append(self, line):
        with self.lock:
            self.lines.append(line)

    def since(self, idx):
        with self.lock:
            return self.lines[idx:], len(self.lines)


def reader_thread(handle):
    f = handle.popen.stdout
    for raw in iter(f.readline, ""):
        handle.append(raw.rstrip("\n"))
    handle.closed = True
    handle.append("[process exited]")


def start_tracker(port):
    cmd = [TRACKER_BIN, "--port", str(port)]
    popen = subprocess.Popen(
        cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, bufsize=1,
        cwd=REPO_ROOT,
    )
    handle = ProcHandle("tracker", f"tracker:{port}", popen)
    with LOCK:
        PROCS[handle.id] = handle
    threading.Thread(target=reader_thread, args=(handle,), daemon=True).start()
    return handle


def start_peer(tracker_addr, user, dl, streams, key, extra_args):
    cmd = [PEER_BIN, "--tracker", tracker_addr, "--user", user, "--dl", dl]
    if streams:
        cmd += ["--streams", str(streams)]
    if key:
        cmd += ["--key", key]
    if extra_args:
        cmd += shlex.split(extra_args)
    popen = subprocess.Popen(
        cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, bufsize=1,
        cwd=REPO_ROOT,
    )
    handle = ProcHandle("peer", f"peer:{user}", popen)
    with LOCK:
        PROCS[handle.id] = handle
    threading.Thread(target=reader_thread, args=(handle,), daemon=True).start()
    return handle


INDEX_HTML = """<!DOCTYPE html>
<html lang="vi">
<head>
<meta charset="utf-8">
<title>BTL test UI</title>
<style>
  body { font-family: ui-monospace, monospace; background:#1e1e1e; color:#ddd; margin:0; }
  header { background:#2d2d2d; padding:10px 16px; display:flex; gap:10px; align-items:center; flex-wrap:wrap; }
  header input, header select { background:#111; color:#ddd; border:1px solid #444; padding:4px 6px; }
  header button { background:#375a7f; color:#fff; border:none; padding:6px 10px; cursor:pointer; border-radius:3px; }
  header button:hover { background:#4a74a0; }
  #board { display:flex; flex-wrap:wrap; gap:10px; padding:10px; }
  .panel { background:#111; border:1px solid #333; border-radius:6px; width:460px; display:flex; flex-direction:column; }
  .panel .title { background:#2d2d2d; padding:6px 10px; font-weight:bold; display:flex; justify-content:space-between; }
  .panel .title .dead { color:#e74c3c; }
  .panel pre { flex:1; height:280px; overflow-y:auto; margin:0; padding:8px; font-size:12px; white-space:pre-wrap; word-break:break-all; }
  .panel .quick { display:flex; flex-wrap:wrap; gap:4px; padding:6px 8px; border-top:1px solid #333; }
  .panel .quick button { background:#333; color:#ddd; border:1px solid #444; padding:3px 6px; font-size:11px; cursor:pointer; border-radius:3px; }
  .panel .quick button:hover { background:#444; }
  .panel .inputrow { display:flex; border-top:1px solid #333; }
  .panel .inputrow input { flex:1; background:#111; color:#0f0; border:none; padding:8px; font-family: inherit; }
  .panel .inputrow button { background:#2ecc71; color:#000; border:none; padding:0 14px; cursor:pointer; }
  .closebtn { background:#772222 !important; }
</style>
</head>
<body>
<header>
  <b>Tracker:</b>
  <input id="t_port" value="9000" size="5">
  <button onclick="startTracker()">Start tracker</button>
  <span style="width:1px;background:#555;align-self:stretch;"></span>
  <b>Peer:</b>
  <input id="p_tracker" value="127.0.0.1:9000" size="14" placeholder="host:port">
  <input id="p_user" value="" size="8" placeholder="user">
  <input id="p_dl" value="" size="10" placeholder="dl dir (auto)">
  <select id="p_streams">
    <option value="0">streams=auto</option>
    <option value="1">1</option><option value="2">2</option>
    <option value="4">4</option><option value="8">8</option>
  </select>
  <input id="p_extra" size="26" placeholder="--fault-drop=3,7 --fault-corrupt=15 ...">
  <button onclick="startPeer()">Start peer</button>
</header>
<div id="board"></div>
<script>
const panels = {}; // id -> {el, pre, nlines, kind}

async function api(path, body) {
  const res = await fetch(path, {method:'POST', headers:{'Content-Type':'application/json'}, body: JSON.stringify(body||{})});
  return res.json();
}

function startTracker() {
  api('/api/start_tracker', {port: document.getElementById('t_port').value})
    .then(r => addPanel(r.id, r.label, 'tracker'));
}

function startPeer() {
  const user = document.getElementById('p_user').value.trim();
  if (!user) { alert('cần nhập user'); return; }
  const dl = document.getElementById('p_dl').value.trim() || ('dl_' + user);
  api('/api/start_peer', {
    tracker: document.getElementById('p_tracker').value,
    user: user, dl: dl,
    streams: document.getElementById('p_streams').value,
    extra: document.getElementById('p_extra').value,
  }).then(r => { if (r.error) { alert(r.error); return; } addPanel(r.id, r.label, 'peer'); });
}

const PEER_QUICK = ['shares','list','status','cancel','quit'];
const PEER_TEMPLATES = {
  'share ...': 'share ',
  'unshare ...': 'unshare ',
  'search ...': 'search ',
  'get OWNER FILE': 'get ',
};

function addPanel(id, label, kind) {
  const board = document.getElementById('board');
  const div = document.createElement('div');
  div.className = 'panel';
  div.id = 'panel_' + id;
  let quickHtml = '';
  if (kind === 'peer') {
    for (const c of PEER_QUICK) quickHtml += `<button onclick="sendCmd('${id}','${c}')">${c}</button>`;
    for (const label2 in PEER_TEMPLATES) {
      quickHtml += `<button onclick="templateCmd('${id}','${PEER_TEMPLATES[label2]}')">${label2}</button>`;
    }
  }
  quickHtml += `<button class="closebtn" onclick="stopProc('${id}')">kill</button>`;
  div.innerHTML = `
    <div class="title"><span>${label}</span><span id="status_${id}"></span></div>
    <pre id="log_${id}"></pre>
    <div class="quick">${quickHtml}</div>
    <div class="inputrow">
      <input id="in_${id}" placeholder="gõ lệnh rồi Enter">
      <button onclick="sendFromInput('${id}')">Send</button>
    </div>`;
  board.appendChild(div);
  panels[id] = {nlines: 0, kind};
  document.getElementById('in_' + id).addEventListener('keydown', e => {
    if (e.key === 'Enter') sendFromInput(id);
  });
  poll(id);
}

function templateCmd(id, prefix) {
  const inp = document.getElementById('in_' + id);
  inp.value = prefix;
  inp.focus();
}

function sendFromInput(id) {
  const inp = document.getElementById('in_' + id);
  const v = inp.value;
  if (!v) return;
  sendCmd(id, v);
  inp.value = '';
}

function sendCmd(id, line) {
  api('/api/cmd', {id, line});
}

function stopProc(id) {
  api('/api/stop', {id});
}

async function poll(id) {
  while (panels[id]) {
    try {
      const r = await api('/api/logs', {id, since: panels[id].nlines});
      const pre = document.getElementById('log_' + id);
      if (pre) {
        const atBottom = pre.scrollTop + pre.clientHeight >= pre.scrollHeight - 10;
        for (const l of r.lines) pre.textContent += l + '\\n';
        if (atBottom) pre.scrollTop = pre.scrollHeight;
        panels[id].nlines = r.total;
        const st = document.getElementById('status_' + id);
        if (st) st.innerHTML = r.alive ? '' : '<span class="dead">[đã thoát]</span>';
      }
    } catch (e) { /* ignore transient errors */ }
    await new Promise(r => setTimeout(r, 300));
  }
}
</script>
</body>
</html>
"""


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass  # im lặng, tránh rác console

    def _json(self, obj, code=200):
        data = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        if self.path == "/" or self.path == "/index.html":
            data = INDEX_HTML.encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        else:
            self.send_response(404)
            self.end_headers()

    def do_POST(self):
        length = int(self.headers.get("Content-Length", 0))
        raw = self.rfile.read(length) if length else b"{}"
        try:
            body = json.loads(raw or b"{}")
        except json.JSONDecodeError:
            body = {}

        if self.path == "/api/start_tracker":
            try:
                port = int(body.get("port", 9000))
            except ValueError:
                return self._json({"error": "port không hợp lệ"}, 400)
            h = start_tracker(port)
            return self._json({"id": h.id, "label": h.label})

        if self.path == "/api/start_peer":
            user = (body.get("user") or "").strip()
            if not user:
                return self._json({"error": "thiếu user"}, 400)
            tracker_addr = body.get("tracker") or "127.0.0.1:9000"
            dl = body.get("dl") or f"dl_{user}"
            streams = body.get("streams") or "0"
            extra = body.get("extra") or ""
            try:
                h = start_peer(tracker_addr, user, dl, streams, None, extra)
            except FileNotFoundError:
                return self._json({"error": f"không tìm thấy {PEER_BIN}, đã `make` chưa?"}, 400)
            return self._json({"id": h.id, "label": h.label})

        if self.path == "/api/cmd":
            pid = body.get("id")
            line = body.get("line", "")
            with LOCK:
                h = PROCS.get(pid)
            if h and not h.closed and h.popen.stdin:
                try:
                    h.popen.stdin.write(line + "\n")
                    h.popen.stdin.flush()
                except (BrokenPipeError, OSError):
                    pass
            return self._json({"ok": True})

        if self.path == "/api/logs":
            pid = body.get("id")
            since = int(body.get("since", 0))
            with LOCK:
                h = PROCS.get(pid)
            if not h:
                return self._json({"lines": [], "total": 0, "alive": False})
            lines, total = h.since(since)
            return self._json({"lines": lines, "total": total, "alive": not h.closed})

        if self.path == "/api/stop":
            pid = body.get("id")
            with LOCK:
                h = PROCS.get(pid)
            if h:
                try:
                    h.popen.kill()
                except OSError:
                    pass
            return self._json({"ok": True})

        self.send_response(404)
        self.end_headers()


def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8765
    if not os.path.exists(TRACKER_BIN) or not os.path.exists(PEER_BIN):
        print(f"Cảnh báo: chưa thấy {TRACKER_BIN} / {PEER_BIN} -- chạy `make` trước.")
    httpd = socketserver.ThreadingTCPServer(("127.0.0.1", port), Handler)
    print(f"Test UI: http://127.0.0.1:{port}")
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        with LOCK:
            for h in PROCS.values():
                try:
                    h.popen.kill()
                except OSError:
                    pass


if __name__ == "__main__":
    main()
