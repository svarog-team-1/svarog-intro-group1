"""
Live MPU6050 dashboard — x-axis driven by the STM32's 24-bit msClock.

STM32 payload (15 B / 120 data bits, Hamming(128,120) → 16 B on the wire):
    [0:3]   msClock, 24-bit LE unsigned  →  mpu.timestamp
    [3:15]  6 × int16_t LE  (ax, ay, az, gx, gy, gz)

Usage:
    python dashboard.py                              # ESP at ws://192.168.4.1:400
    python dashboard.py --esp ws://x.x.x.x:400 --port 8000
    python dashboard.py --log data.csv               # also write samples to CSV
    python dashboard.py --ts-unit s                  # if the STM32 switches units

Open http://127.0.0.1:8000 in a browser.

CSV (one row per accepted sample; header only written if file is new):
    t_s,ts_raw,status,ax_g,ay_g,az_g,gx_dps,gy_dps,gz_dps
"""
import argparse
import asyncio
import json
import time
from collections import Counter, deque
from pathlib import Path

from aiohttp import WSMsgType, web

from client_api import ESP32_socket_link, Mode


# ---------------------------------------------------------------------------
# Tunables
# ---------------------------------------------------------------------------
WINDOW_SEC  = 5.0
PUSH_HZ     = 30
MAX_SAMPLES = 6000

ACCEL_LSB = 16384.0    # ±2 g
GYRO_LSB  = 131.0      # ±250 °/s

ESP_URL    = "ws://192.168.4.1:400"
HOST, PORT = "127.0.0.1", 8000
TS_UNIT    = "ms"


# ---------------------------------------------------------------------------
# Shared state
# ---------------------------------------------------------------------------
samples: deque = deque(maxlen=MAX_SAMPLES)
counts: Counter = Counter()
clients: set[web.WebSocketResponse] = set()
client_last: dict[web.WebSocketResponse, int] = {}
total = 0
session = 0
esp_connected = False
LOGGER: "CsvLogger | None" = None


# ---------------------------------------------------------------------------
# ts_raw → seconds since first sample of this session
# ---------------------------------------------------------------------------
class TsNormalizer:
    SCALE = {"s": 1.0, "ms": 1e-3, "us": 1e-6}

    def __init__(self, unit: str) -> None:
        self.scale = self.SCALE[unit]
        self._t0_s = None

    def reset(self) -> None:
        self._t0_s = None

    def normalize(self, raw: int) -> float:
        total_s = raw * self.scale
        if self._t0_s is None:
            self._t0_s = total_s
        return total_s - self._t0_s


# ---------------------------------------------------------------------------
# Optional CSV logger
# ---------------------------------------------------------------------------
class CsvLogger:
    HEADER = "t_s,ts_raw,status,ax_g,ay_g,az_g,gx_dps,gy_dps,gz_dps\n"

    def __init__(self, path: Path) -> None:
        self.path = path
        new_file = (not path.exists()) or path.stat().st_size == 0
        self._fh = path.open("a", buffering=1 << 16)
        if new_file:
            self._fh.write(self.HEADER)
        self._last_flush = time.monotonic()
        self._rows = 0

    def write(self, t, ts_raw, status, ax, ay, az, gx, gy, gz) -> None:
        self._fh.write(
            f"{t:.6f},{int(ts_raw)},{status},"
            f"{ax:.6f},{ay:.6f},{az:.6f},"
            f"{gx:.6f},{gy:.6f},{gz:.6f}\n"
        )
        self._rows += 1
        now = time.monotonic()
        if now - self._last_flush >= 1.0:
            self._fh.flush()
            self._last_flush = now

    def close(self) -> None:
        if self._fh is not None:
            self._fh.flush()
            self._fh.close()
            self._fh = None
            print(f"[log] wrote {self._rows} rows to {self.path}")


# ---------------------------------------------------------------------------
# Producer
# ---------------------------------------------------------------------------
async def feed() -> None:
    global total, session, esp_connected
    while True:
        normalizer = TsNormalizer(TS_UNIT)
        try:
            async with ESP32_socket_link(ESP_URL, Mode.STREAM) as link:
                print(f"[feed] connected to {ESP_URL}  (ts unit: {TS_UNIT})")
                esp_connected = True
                session += 1
                normalizer.reset()

                async for mpu in link.stream():
                    status = mpu.CHECKSUM.name
                    counts[status] += 1
                    if status == "CORRUPT":
                        continue

                    t = normalizer.normalize(mpu.timestamp)

                    samples.append((
                        t,
                        mpu.ax, mpu.ay, mpu.az,
                        mpu.gx, mpu.gy, mpu.gz,
                    ))

                    if LOGGER is not None:
                        LOGGER.write(
                            t, mpu.timestamp, status,
                            mpu.ax / ACCEL_LSB, mpu.ay / ACCEL_LSB, mpu.az / ACCEL_LSB,
                            mpu.gx / GYRO_LSB,  mpu.gy / GYRO_LSB,  mpu.gz / GYRO_LSB,
                        )

                    total += 1
        except Exception as e:
            print(f"[feed] error: {e!r}")
        finally:
            esp_connected = False
        await asyncio.sleep(1.0)


# ---------------------------------------------------------------------------
# Consumer
# ---------------------------------------------------------------------------
async def broadcaster() -> None:
    while True:
        await asyncio.sleep(1.0 / PUSH_HZ)
        if not clients:
            continue

        now       = samples[-1][0] if samples else 0.0
        first_idx = total - len(samples)
        base      = list(samples)
        snap      = dict(counts)

        for ws in list(clients):
            if ws.closed:
                continue
            last = client_last.get(ws, total)
            if last < first_idx:
                last = first_idx
            chunk = base[last - first_idx:]
            client_last[ws] = total

            payload = {
                "session": session,
                "now": now,
                "samples": chunk,
                "counts": snap,
                "esp_connected": esp_connected,
            }
            try:
                await ws.send_str(json.dumps(payload))
            except Exception:
                pass


# ---------------------------------------------------------------------------
# HTTP / WebSocket handlers
# ---------------------------------------------------------------------------
async def index(request: web.Request) -> web.Response:
    return web.Response(text=HTML, content_type="text/html")


STATIC_DIR = Path(__file__).parent

async def static_file(request: web.Request) -> web.Response:
    name = request.match_info["name"]
    path = STATIC_DIR / name
    if not path.is_file():
        raise web.HTTPNotFound()
    return web.FileResponse(path)


async def ws_handler(request: web.Request) -> web.WebSocketResponse:
    ws = web.WebSocketResponse(heartbeat=30)
    await ws.prepare(request)
    clients.add(ws)
    client_last[ws] = total - len(samples)
    try:
        async for msg in ws:
            if msg.type == WSMsgType.ERROR:
                break
    finally:
        clients.discard(ws)
        client_last.pop(ws, None)
    return ws


async def main() -> None:
    app = web.Application()
    app.router.add_get("/", index)
    app.router.add_get("/ws", ws_handler)
    app.router.add_get("/static/{name}", static_file)

    runner = web.AppRunner(app)
    await runner.setup()
    site = web.TCPSite(runner, HOST, PORT)
    await site.start()
    print(f"Dashboard → http://{HOST}:{PORT}   (ESP target: {ESP_URL})")
    if LOGGER is not None:
        print(f"Logging to {LOGGER.path}")

    try:
        await asyncio.gather(feed(), broadcaster())
    finally:
        await runner.cleanup()


# ---------------------------------------------------------------------------
# Embedded frontend
# ---------------------------------------------------------------------------
HTML = r"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>MPU6050 Live Dashboard</title>
<link rel="stylesheet" href="/static/uPlot.min.css">
<script src="/static/uPlot.iife.min.js"></script>
<style>
  :root {
    --bg: #0d1017; --panel: #161a24; --border: #232838;
    --text: #e6e8ee; --muted: #8b90a0;
    --x: #ff5c6c; --y: #4ade80; --z: #5aa9ff;
    --ok: #4ade80; --warn: #fbbf24; --err: #ff5c6c;
  }
  * { box-sizing: border-box; }
  html, body { height: 100%; }
  body {
    margin: 0;
    font-family: ui-sans-serif, system-ui, -apple-system, "Segoe UI", Roboto, sans-serif;
    background: var(--bg); color: var(--text);
    -webkit-font-smoothing: antialiased;
  }
  header {
    display: flex; align-items: center; gap: 18px; flex-wrap: wrap;
    padding: 14px 22px;
    border-bottom: 1px solid var(--border);
    background: rgba(22, 26, 36, .6);
    position: sticky; top: 0; z-index: 10;
    backdrop-filter: blur(6px);
  }
  header h1 { font-size: 15px; font-weight: 600; margin: 0; letter-spacing: .02em; }
  header .hint { font-size: 12px; color: var(--muted); }
  .status { display: flex; align-items: center; gap: 7px; font-size: 12px; color: var(--muted); margin-left: auto; }
  .dot { width: 9px; height: 9px; border-radius: 50%; background: #444; transition: background .2s, box-shadow .2s; }
  .dot.on  { background: var(--ok);  box-shadow: 0 0 10px var(--ok); }
  .dot.off { background: var(--err); box-shadow: 0 0 10px var(--err); }

  main { padding: 20px; display: grid; gap: 16px; max-width: 1400px; margin: 0 auto; }
  .stats { display: grid; grid-template-columns: repeat(auto-fit, minmax(150px, 1fr)); gap: 12px; }
  .stat { background: var(--panel); border: 1px solid var(--border); border-radius: 10px; padding: 13px 15px; }
  .stat .label {
    font-size: 10.5px; color: var(--muted);
    text-transform: uppercase; letter-spacing: .1em; margin-bottom: 7px;
  }
  .stat .value { font-size: 22px; font-weight: 600; font-variant-numeric: tabular-nums; line-height: 1.1; }
  .stat .value small { font-size: 12px; color: var(--muted); font-weight: 500; margin-left: 3px; }
  .value.ok { color: var(--ok); } .value.warn { color: var(--warn); } .value.err { color: var(--err); }

  .charts { display: grid; gap: 16px; }
  .card { background: var(--panel); border: 1px solid var(--border); border-radius: 10px; padding: 14px 14px 6px; }
  .card h2 {
    font-size: 12px; font-weight: 600; color: var(--muted);
    text-transform: uppercase; letter-spacing: .1em;
    margin: 0 0 10px; display: flex; justify-content: space-between; align-items: baseline;
  }
  .card h2 .unit { font-size: 11px; text-transform: none; letter-spacing: 0; opacity: .7; }
  .chart { width: 100%; }

  .u-legend { font-size: 12px; }
  .u-legend .u-marker { width: 10px; height: 10px; }
  .u-legend th { color: var(--muted); font-weight: 500; }
  .u-legend .u-value { color: var(--text); font-variant-numeric: tabular-nums; }
  .uplot { font-family: inherit; }
</style>
</head>
<body>
<header>
  <h1>MPU6050 · Live</h1>
  <span class="hint">accel ±2 g · gyro ±250 °/s</span>
  <div class="status">
    <span class="dot" id="esp-dot"></span><span id="esp-text">ESP32</span>
    <span class="dot" id="ws-dot"></span><span id="ws-text">Dashboard</span>
  </div>
</header>

<main>
  <section class="stats">
    <div class="stat"><div class="label">Sample rate</div><div class="value" id="rate">0 <small>Hz</small></div></div>
    <div class="stat"><div class="label">Samples</div><div class="value" id="total">0</div></div>
    <div class="stat"><div class="label">Clean</div><div class="value ok" id="clean">0</div></div>
    <div class="stat"><div class="label">Corrected (1-bit)</div><div class="value warn" id="corrected">0</div></div>
    <div class="stat"><div class="label">Dropped (corrupt)</div><div class="value err" id="corrupt">0</div></div>
  </section>

  <section class="charts">
    <div class="card">
      <h2>Acceleration <span class="unit">g</span></h2>
      <div id="accel-chart" class="chart"></div>
    </div>
    <div class="card">
      <h2>Gyroscope <span class="unit">°/s</span></h2>
      <div id="gyro-chart" class="chart"></div>
    </div>
  </section>
</main>

<script>
(() => {
  const WINDOW    = 5.0;
  const ACCEL_LSB = 16384.0;
  const GYRO_LSB  = 131.0;
  const HEIGHT    = 240;

  const accelEl = document.getElementById("accel-chart");
  const gyroEl  = document.getElementById("gyro-chart");

  const axisStyle = {
    stroke: "#8b90a0",
    grid:   { stroke: "#232838", width: 1 },
    ticks:  { stroke: "#232838" },
    font:   "11px ui-sans-serif, system-ui, sans-serif",
  };

  // Axis labels relative to newest sample: "0, -1, -2, ..." seconds ago
  function xValues(u, splits) {
    const arr = u.data[0];
    const tmax = arr.length ? arr[arr.length - 1] : 0;
    return splits.map(t => (t - tmax).toFixed(1));
  }

  function makePlot(el, yLabel) {
    return new uPlot({
      width: Math.max(el.clientWidth, 300),
      height: HEIGHT,
      series: [
        {},
        { label: "X", stroke: "#ff5c6c", width: 1.5, points: { show: false } },
        { label: "Y", stroke: "#4ade80", width: 1.5, points: { show: false } },
        { label: "Z", stroke: "#5aa9ff", width: 1.5, points: { show: false } },
      ],
      axes: [
        { ...axisStyle, label: "time (s)", labelSize: 14, size: 30, values: xValues },
        { ...axisStyle, label: yLabel,     labelSize: 14, size: 46 },
      ],
      legend: { show: true, live: true },
      cursor: { show: true, drag: { x: true, y: true } },
      scales: { x: { time: false } },
    }, [[], [], [], []], el);
  }

  const accelPlot = makePlot(accelEl, "g");
  const gyroPlot  = makePlot(gyroEl,  "°/s");

  function resize() {
    accelPlot.setSize({ width: Math.max(accelEl.clientWidth, 300), height: HEIGHT });
    gyroPlot .setSize({ width: Math.max(gyroEl .clientWidth, 300), height: HEIGHT });
  }
  new ResizeObserver(resize).observe(accelEl);
  new ResizeObserver(resize).observe(gyroEl);

  const accelData = [[], [], [], []];
  const gyroData  = [[], [], [], []];

  function push(arr, t, x, y, z) {
    arr[0].push(t); arr[1].push(x); arr[2].push(y); arr[3].push(z);
  }
  function trim(arr, cutoff) {
    const x = arr[0];
    let i = 0;
    while (i < x.length && x[i] < cutoff) i++;
    if (i > 0) for (let k = 0; k < arr.length; k++) arr[k].splice(0, i);
  }

  const els = {
    rate:      document.getElementById("rate"),
    total:     document.getElementById("total"),
    clean:     document.getElementById("clean"),
    corrected: document.getElementById("corrected"),
    corrupt:   document.getElementById("corrupt"),
    espDot:    document.getElementById("esp-dot"),
    espText:   document.getElementById("esp-text"),
    wsDot:     document.getElementById("ws-dot"),
    wsText:    document.getElementById("ws-text"),
  };

  let lastTotal = null, lastWall = 0;

  function setConn(dot, text, ok, label) {
    dot.classList.toggle("on", ok);
    dot.classList.toggle("off", !ok);
    text.textContent = label;
  }

  function updateStats(msg) {
    const c = msg.counts || {};
    const clean     = c.NO_ERR  || 0;
    const corrected = c.BIT_ERR || 0;
    const corrupt   = c.CORRUPT || 0;
    const sum = clean + corrected + corrupt;

    els.clean.textContent     = clean.toLocaleString();
    els.corrected.textContent = corrected.toLocaleString();
    els.corrupt.textContent   = corrupt.toLocaleString();
    els.total.textContent     = sum.toLocaleString();

    const wall = performance.now() / 1000;
    if (lastTotal !== null && wall > lastWall) {
      const rate = (sum - lastTotal) / (wall - lastWall);
      els.rate.innerHTML = rate.toFixed(0) + " <small>Hz</small>";
    }
    lastTotal = sum; lastWall = wall;

    setConn(els.espDot, els.espText, !!msg.esp_connected,
            msg.esp_connected ? "ESP32 online" : "ESP32 offline");
  }

  let ws = null, reconnectTimer = null, lastSession = null;

  function connect() {
    const proto = location.protocol === "https:" ? "wss" : "ws";
    ws = new WebSocket(`${proto}://${location.host}/ws`);

    ws.onopen = () => {
      setConn(els.wsDot, els.wsText, true, "Dashboard connected");
      if (reconnectTimer) { clearTimeout(reconnectTimer); reconnectTimer = null; }
    };
    ws.onclose = () => {
      setConn(els.wsDot, els.wsText, false, "Dashboard disconnected");
      ws = null;
      if (!reconnectTimer) reconnectTimer = setTimeout(connect, 1500);
    };
    ws.onerror = () => { try { ws.close(); } catch (_) {} };

    ws.onmessage = (ev) => {
      const msg = JSON.parse(ev.data);

      // ESP reconnected → ts clock restarted, clear buffers
      if (msg.session !== lastSession) {
        lastSession = msg.session;
        for (const a of [accelData, gyroData]) for (const b of a) b.length = 0;
      }

      const now    = msg.now ?? 0;
      const cutoff = now - WINDOW;
      let gotNew   = false;

      for (const s of msg.samples) {
        push(accelData, s[0], s[1]/ACCEL_LSB, s[2]/ACCEL_LSB, s[3]/ACCEL_LSB);
        push(gyroData,  s[0], s[4]/GYRO_LSB,  s[5]/GYRO_LSB,  s[6]/GYRO_LSB);
        gotNew = true;
      }

      if (gotNew) {
        trim(accelData, cutoff);
        trim(gyroData,  cutoff);
        accelPlot.setData(accelData);
        gyroPlot .setData(gyroData);
      }

      updateStats(msg);
    };
  }

  connect();
})();
</script>
</body>
</html>
"""


if __name__ == "__main__":
    p = argparse.ArgumentParser(description="MPU6050 live dashboard")
    p.add_argument("--esp",  default="ws://192.168.4.1:400")
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=8000)
    p.add_argument("--ts-unit", choices=["s", "ms", "us"], default="ms",
                   help="unit of msClock in the packet (default: ms)")
    p.add_argument(
        "--log", type=Path, default=None,
        help="write accepted samples to this file as CSV "
             "(extension defaults to .csv if omitted)",
    )
    args = p.parse_args()

    ESP_URL    = args.esp
    HOST, PORT = args.host, args.port
    TS_UNIT    = args.ts_unit

    if args.log is not None:
        log_path = args.log if args.log.suffix else args.log.with_suffix(".csv")
        LOGGER = CsvLogger(log_path)

    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
    finally:
        if LOGGER is not None:
            LOGGER.close()