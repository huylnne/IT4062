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
# Thư mục gốc để lưu file tải về khi ô "Dl dir" để trống -- có thể trỏ
# sang ổ khác (vd /mnt/d/...) qua biến môi trường DEMO_WORKDIR, tránh
# ghi đè lên ổ C/ổ hệ thống khi test file lớn.
DL_ROOT = os.environ.get("DEMO_WORKDIR", REPO_ROOT)
TRACKER_BIN = os.path.join(REPO_ROOT, "bin", "tracker")
PEER_BIN = os.path.join(REPO_ROOT, "bin", "peer")

LOCK = threading.Lock()
PROCS = {}  # id -> ProcHandle


class ProcHandle:
    def __init__(self, kind, label, popen, spec):
        self.id = uuid.uuid4().hex[:8]
        self.kind = kind  # "tracker" | "peer"
        self.label = label
        self.popen = popen
        self.spec = spec  # đủ thông tin để spawn lại y hệt khi restart
        self.lines = []  # list of str
        self.closed = False
        self.lock = threading.Lock()
        self.thread = None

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


def build_cmd(spec):
    if spec["kind"] == "tracker":
        return [TRACKER_BIN, "--port", str(spec["port"])]
    cmd = [PEER_BIN, "--tracker", spec["tracker_addr"], "--user", spec["user"], "--dl", spec["dl"]]
    if spec.get("streams"):
        cmd += ["--streams", str(spec["streams"])]
    if spec.get("key"):
        cmd += ["--key", spec["key"]]
    if spec.get("extra_args"):
        cmd += shlex.split(spec["extra_args"])
    return cmd


def _spawn(spec):
    return subprocess.Popen(
        build_cmd(spec), stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, bufsize=1, cwd=REPO_ROOT,
    )


def start_tracker(port):
    spec = {"kind": "tracker", "port": port}
    handle = ProcHandle("tracker", f"tracker:{port}", _spawn(spec), spec)
    with LOCK:
        PROCS[handle.id] = handle
    handle.thread = threading.Thread(target=reader_thread, args=(handle,), daemon=True)
    handle.thread.start()
    return handle


def start_peer(tracker_addr, user, dl, streams, key, extra_args):
    spec = {
        "kind": "peer", "tracker_addr": tracker_addr, "user": user, "dl": dl,
        "streams": streams, "key": key, "extra_args": extra_args,
    }
    handle = ProcHandle("peer", f"peer:{user}", _spawn(spec), spec)
    with LOCK:
        PROCS[handle.id] = handle
    handle.thread = threading.Thread(target=reader_thread, args=(handle,), daemon=True)
    handle.thread.start()
    return handle


def restart_handle(handle):
    """Kill tiến trình cũ và spawn lại y hệt tham số ban đầu, TÁI SỬ DỤNG
    cùng 1 handle/id -- để panel trên UI không bị nhân đôi."""
    try:
        handle.popen.kill()
    except OSError:
        pass
    try:
        handle.popen.wait(timeout=3)
    except Exception:
        pass
    if handle.thread:
        handle.thread.join(timeout=3)
    with handle.lock:
        handle.lines = []
    handle.popen = _spawn(handle.spec)
    handle.closed = False
    handle.thread = threading.Thread(target=reader_thread, args=(handle,), daemon=True)
    handle.thread.start()


INDEX_HTML = """<!DOCTYPE html>
<html lang="vi">
<head>
<meta charset="utf-8">
<title>BTL — Test UI</title>
<style>
  :root {
    --bg: #0e1117; --panel: #151a23; --panel2: #1b2230; --border: #262e3d;
    --text: #e6e9ef; --muted: #8993a4; --accent: #4f8cff; --accent2: #3a6fd8;
    --green: #35c76a; --red: #ef5c6e; --yellow: #e5b42f; --mono: ui-monospace, "SF Mono", Menlo, Consolas, monospace;
  }
  * { box-sizing: border-box; }
  body {
    font-family: -apple-system, "Segoe UI", Roboto, Helvetica, Arial, sans-serif;
    background: var(--bg); color: var(--text); margin: 0; min-height: 100vh;
  }
  header {
    background: var(--panel); border-bottom: 1px solid var(--border);
    padding: 14px 20px; position: sticky; top: 0; z-index: 10;
  }
  header h1 { font-size: 15px; font-weight: 600; margin: 0 0 10px; color: var(--muted); letter-spacing: .3px; text-transform: uppercase; }
  .forms { display: flex; gap: 28px; flex-wrap: wrap; align-items: flex-end; }
  .formgroup { display: flex; gap: 8px; align-items: flex-end; flex-wrap: wrap; }
  .field { display: flex; flex-direction: column; gap: 3px; }
  .field label { font-size: 10.5px; color: var(--muted); font-weight: 600; text-transform: uppercase; letter-spacing: .3px; }
  input, select {
    background: var(--panel2); color: var(--text); border: 1px solid var(--border);
    padding: 7px 9px; border-radius: 6px; font-size: 13px; font-family: var(--mono);
  }
  input:focus, select:focus { outline: none; border-color: var(--accent); }
  button {
    background: var(--accent); color: #fff; border: none; padding: 8px 16px;
    cursor: pointer; border-radius: 6px; font-size: 13px; font-weight: 600;
    transition: background .12s;
  }
  button:hover { background: var(--accent2); }
  #board { display: grid; grid-template-columns: repeat(auto-fill, minmax(420px, 1fr)); gap: 14px; padding: 16px 20px; }
  .panel {
    background: var(--panel); border: 1px solid var(--border); border-radius: 10px;
    display: flex; flex-direction: column; overflow: hidden; min-width: 0;
    box-shadow: 0 1px 3px rgba(0,0,0,.3);
    height: 440px; /* chiều cao cố định -- log cuộn bên trong, nút/ô lệnh luôn ở đúng vị trí */
  }
  .panel .title {
    background: var(--panel2); padding: 9px 12px; font-weight: 600; font-size: 13px;
    display: flex; justify-content: space-between; align-items: center; border-bottom: 1px solid var(--border);
    flex: 0 0 auto;
  }
  .panel .title .kind-dot { display:inline-block; width:8px; height:8px; border-radius:50%; margin-right:7px; }
  .kind-dot.tracker { background: var(--yellow); }
  .kind-dot.peer { background: var(--accent); }
  .panel .title .dead { color: var(--red); font-size: 11px; font-weight: 600; }
  .panel .title .alive { color: var(--green); font-size: 11px; font-weight: 600; }
  .panel pre {
    flex: 1 1 auto; min-height: 0; overflow-y: auto; margin: 0; padding: 10px 12px;
    font-size: 12px; white-space: pre-wrap; word-break: break-all; font-family: var(--mono);
    line-height: 1.5;
  }
  .panel pre .ln { display: block; }
  .ln-ok { color: var(--green); }
  .ln-err { color: var(--red); }
  .ln-warn { color: var(--yellow); }
  .ln-dim { color: var(--muted); }
  .panel .quick {
    display: flex; flex-wrap: wrap; gap: 5px; padding: 8px 10px; border-top: 1px solid var(--border);
    flex: 0 0 auto; max-height: 72px; overflow-y: auto;
  }
  .panel .quick button {
    background: var(--panel2); color: var(--text); border: 1px solid var(--border);
    padding: 4px 9px; font-size: 11px; font-weight: 500; border-radius: 5px;
  }
  .panel .quick button:hover { background: #242c3b; }
  .panel .inputrow { display: flex; border-top: 1px solid var(--border); flex: 0 0 auto; }
  .panel .inputrow input {
    flex: 1; background: var(--panel); color: var(--green); border: none; border-radius: 0;
    padding: 10px 12px; font-family: var(--mono);
  }
  .panel .inputrow button { border-radius: 0; background: var(--green); color: #06220f; padding: 0 18px; }
  .panel .inputrow button:hover { background: #2aa85a; }
  .closebtn { background: var(--red) !important; color: #2b0608 !important; }
  .closebtn:hover { background: #d9485a !important; }
  .restartbtn { background: var(--yellow) !important; color: #2b2000 !important; }
  .restartbtn:hover { background: #cfa320 !important; }
  .empty-hint { color: var(--muted); padding: 40px 20px; text-align: center; font-size: 13px; grid-column: 1/-1; }
</style>
</head>
<body>
<header>
  <h1>BTL — Test UI</h1>
  <div class="forms">
    <div class="formgroup">
      <div class="field"><label>Tracker port</label><input id="t_port" value="9000" size="6"></div>
      <button onclick="startTracker()">▶ Start tracker</button>
    </div>
    <div class="formgroup">
      <div class="field"><label>Tracker addr</label><input id="p_tracker" value="127.0.0.1:9000" size="15"></div>
      <div class="field"><label>User</label><input id="p_user" size="9" placeholder="alice"></div>
      <div class="field"><label>Dl dir</label><input id="p_dl" size="11" placeholder="auto"></div>
      <div class="field"><label>Streams</label>
        <select id="p_streams">
          <option value="0">auto</option>
          <option value="1">1</option><option value="2">2</option>
          <option value="4">4</option><option value="8">8</option>
        </select>
      </div>
      <div class="field"><label>Extra flags</label><input id="p_extra" size="26" placeholder="--fault-drop=3,7 ..."></div>
      <button onclick="startPeer()">▶ Start peer</button>
    </div>
  </div>
</header>
<div id="board"><div class="empty-hint">Chưa có tiến trình nào — bấm "Start tracker" rồi "Start peer" (đặt user alice/bob) để bắt đầu.</div></div>
<script>
const panels = {}; // id -> {nlines, kind}

async function api(path, body) {
  const res = await fetch(path, {method:'POST', headers:{'Content-Type':'application/json'}, body: JSON.stringify(body||{})});
  return res.json();
}

function clearEmptyHint() {
  const hint = document.querySelector('.empty-hint');
  if (hint) hint.remove();
}

function startTracker() {
  api('/api/start_tracker', {port: document.getElementById('t_port').value})
    .then(r => { if (r.error) { alert(r.error); return; } addPanel(r.id, r.label, 'tracker'); });
}

function startPeer() {
  const user = document.getElementById('p_user').value.trim();
  if (!user) { alert('cần nhập user'); return; }
  const dl = document.getElementById('p_dl').value.trim();  // để trống thì server tự chọn thư mục (DEMO_WORKDIR)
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
  clearEmptyHint();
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
  quickHtml += `<button class="restartbtn" onclick="restartProc('${id}')">⟲ restart</button>`;
  quickHtml += `<button class="closebtn" onclick="stopProc('${id}')">✕ kill</button>`;
  div.innerHTML = `
    <div class="title">
      <span><span class="kind-dot ${kind}"></span>${label}</span>
      <span id="status_${id}" class="alive">● đang chạy</span>
    </div>
    <pre id="log_${id}"></pre>
    <div class="quick">${quickHtml}</div>
    <div class="inputrow">
      <input id="in_${id}" placeholder="gõ lệnh rồi Enter...">
      <button onclick="sendFromInput('${id}')">Gửi</button>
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
  api('/api/stop', {id}).then(() => {
    delete panels[id];  // dừng vòng poll
    const el = document.getElementById('panel_' + id);
    if (el) el.remove();
    const board = document.getElementById('board');
    if (!board.querySelector('.panel')) {
      board.innerHTML = '<div class="empty-hint">Chưa có tiến trình nào — bấm "Start tracker" rồi "Start peer" (đặt user alice/bob) để bắt đầu.</div>';
    }
  });
}

function restartProc(id) {
  api('/api/restart', {id}).then(r => {
    if (r.error) { alert(r.error); return; }
    const pre = document.getElementById('log_' + id);
    if (pre) pre.innerHTML = '';
    if (panels[id]) panels[id].nlines = 0;
    const st = document.getElementById('status_' + id);
    if (st) st.innerHTML = '<span class="alive">● đang chạy</span>';
  });
}

function classifyLine(l) {
  if (/^(DOWNLOADED|SHARED|SHARE_ENTRY|SHARES_END|READY|RECONNECTED|JOINED|OK)\\b/.test(l)) return 'ln-ok';
  if (/^(ERR|FAILED|BAD_COMMAND|BUSY|SOURCE_GONE|SENT_ABORTED)\\b/.test(l) || /\\berror\\b/i.test(l)) return 'ln-err';
  if (/^(PROGRESS|STATS|GET_STARTED|SEND_START|TRACKER_LOST)\\b/.test(l)) return 'ln-warn';
  return '';
}

function escapeHtml(s) {
  return s.replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;');
}

async function poll(id) {
  while (panels[id]) {
    try {
      const r = await api('/api/logs', {id, since: panels[id].nlines});
      const pre = document.getElementById('log_' + id);
      if (pre) {
        const atBottom = pre.scrollTop + pre.clientHeight >= pre.scrollHeight - 10;
        for (const l of r.lines) {
          const cls = classifyLine(l);
          const span = document.createElement('span');
          span.className = 'ln' + (cls ? ' ' + cls : '');
          span.textContent = l;
          pre.appendChild(span);
        }
        if (atBottom) pre.scrollTop = pre.scrollHeight;
        panels[id].nlines = r.total;
        const st = document.getElementById('status_' + id);
        if (st) st.innerHTML = r.alive ? '<span class="alive">● đang chạy</span>' : '<span class="dead">● đã thoát</span>';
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
            dl = body.get("dl") or os.path.join(DL_ROOT, f"dl_{user}")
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

        if self.path == "/api/restart":
            pid = body.get("id")
            with LOCK:
                h = PROCS.get(pid)
            if not h:
                return self._json({"error": "không tìm thấy tiến trình"}, 404)
            restart_handle(h)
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
