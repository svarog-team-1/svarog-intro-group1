"""
Live STM32 Telemetry Dashboard — x-axis driven by the STM32's 24-bit msClock.

STM32 -> ESP32 -> PC payload (9 B / 72 data bits, SECDED Hamming(80,72) -> 10 B on the wire):
    [0:3]   msClock, 24-bit LE unsigned  ->  pkt.timestamp
    [3:9]   3 x int16_t LE               ->  pkt.ch0, pkt.ch1, pkt.ch2
    [9]     8-bit SECDED Hamming code

Usage:
    python dashboard.py                              # ESP at ws://192.168.4.1:400
    python dashboard.py --esp ws://x.x.x.x:400 --port 8000
    python dashboard.py --log data.csv               # also write samples to CSV
    python dashboard.py --ts-unit s                  # if the STM32 switches units

Open http://127.0.0.1:8000 in a browser.

CSV (one row per accepted sample; header only written if file is new):
    t_s,ts_raw,status,ch0,ch1,ch2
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
# ts_raw -> seconds since first sample of this session (handles 24-bit wrap)
# ---------------------------------------------------------------------------
class TsNormalizer:
    SCALE = {"s": 1.0, "ms": 1e-3, "us": 1e-6}
    WRAP_24BIT = 1 << 24  # 16,777,216 (~4.66 hours in ms)

    def __init__(self, unit: str) -> None:
        self.scale = self.SCALE[unit]
        self._t0_s: float | None = None
        self._last_raw: int | None = None
        self._wraps: int = 0

    def reset(self) -> None:
        self._t0_s = None
        self._last_raw = None
        self._wraps = 0

    def normalize(self, raw: int) -> float:
        if (
            self._last_raw is not None
            and raw < self._last_raw
            and (self._last_raw - raw) > (self.WRAP_24BIT // 2)
        ):
            self._wraps += 1
        self._last_raw = raw

        unwrapped = raw + (self._wraps * self.WRAP_24BIT)
        total_s = unwrapped * self.scale
        if self._t0_s is None:
            self._t0_s = total_s
        return total_s - self._t0_s


# ---------------------------------------------------------------------------
# Optional CSV logger
# ---------------------------------------------------------------------------
class CsvLogger:
    HEADER = "t_s,ts_raw,status,ch0,ch1,ch2\n"

    def __init__(self, path: Path) -> None:
        self.path = path
        new_file = (not path.exists()) or path.stat().st_size == 0
        self._fh = path.open("a", buffering=1 << 16)
        if new_file:
            self._fh.write(self.HEADER)
        self._last_flush = time.monotonic()
        self._rows = 0

    def write(self, t: float, ts_raw: int, status: str, ch0: int, ch1: int, ch2: int) -> None:
        self._fh.write(f"{t:.6f},{int(ts_raw)},{status},{int(ch0)},{int(ch1)},{int(ch2)}\n")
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

                async for pkt in link.stream():
                    status = pkt.CHECKSUM.name
                    counts[status] += 1
                    if status == "CORRUPT":
                        continue

                    t = normalizer.normalize(pkt.timestamp)

                    samples.append((
                        t,
                        pkt.ch0,
                        pkt.ch1,
                        pkt.ch2,
                    ))

                    if LOGGER is not None:
                        LOGGER.write(
                            t, pkt.timestamp, status,
                            pkt.ch0, pkt.ch1, pkt.ch2,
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
    print(f"Dashboard -> http://{HOST}:{PORT}   (ESP target: {ESP_URL})")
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
<title>STM32 Live Telemetry Dashboard</title>
<link rel="stylesheet" href="/static/uPlot.min.css">
<script src="/static/uPlot.iife.min.js"></script>
<style>
  body {
    margin: 0;
    padding: 16px 24px;
    background: #111317;
    color: #e6e8ec;
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, monospace;
  }
  header {
    display: flex;
    flex-wrap: wrap;
    justify-content: space-between;
    align-items: center;
    margin-bottom: 16px;
    padding-bottom: 12px;
    border-bottom: 1px solid #262a33;
    gap: 12px;
  }
  h1 {
    margin: 0;
    font-size: 18px;
    font-weight: 600;
  }
  .stats {
    display: flex;
    gap: 16px;
    font-size: 13px;
  }
  .badge {
    padding: 4px 10px;
    border-radius: 6px;
    background: #1c2028;
    border: 1px solid #2e3440;
  }
  .ok { color: #4ade80; }
  .warn { color: #facc15; }
  .err { color: #f87171; }
  #chart-wrap {
    background: #181b20;
    border: 1px solid #262a33;
    border-radius: 8px;
    padding: 12px;
  }
  .uplot { color: #e6e8ec; }
</style>
</head>
<body>
<header>
  <h1>STM32 Live Telemetry</h1>
  <div class="stats">
    <span class="badge" id="conn-status">ESP32: Connecting...</span>
    <span class="badge ok" id="cnt-ok">NO_ERR: 0</span>
    <span class="badge warn" id="cnt-bit">BIT_ERR (Fixed): 0</span>
    <span class="badge err" id="cnt-bad">CORRUPT (Dropped): 0</span>
  </div>
</header>

<div id="chart-wrap">
  <div id="chart"></div>
</div>

<script>
const WINDOW_SEC = """ + str(WINDOW_SEC) + r""";
const MAX_POINTS = """ + str(MAX_SAMPLES) + r""";

// uPlot expects 4 parallel arrays: [t[], ch0[], ch1[], ch2[]]
let data = [[], [], [], []];
let lastSession = -1;

function getSize() {
  const wrap = document.getElementById("chart-wrap");
  return {
    width: Math.max(400, wrap.clientWidth - 24),
    height: Math.max(320, window.innerHeight - 160),
  };
}

const opts = {
  ...getSize(),
  scales: {
    x: { time: false },
  },
  axes: [
    { stroke: "#9ca3af", grid: { stroke: "#262a33" }, label: "Time (s)" },
    { stroke: "#9ca3af", grid: { stroke: "#262a33" }, label: "int16_t Value" },
  ],
  series: [
    { label: "Time (s)" },
    { label: "Channel 0 (Pitch)", stroke: "#38bdf8", width: 2 },
    { label: "Channel 1 (Yaw)",   stroke: "#4ade80", width: 2 },
    { label: "Channel 2 (Roll)",  stroke: "#f472b6", width: 2 },
  ],
};

const plot = new uPlot(opts, data, document.getElementById("chart"));

window.addEventListener("resize", () => {
  plot.setSize(getSize());
});

function connect() {
  const proto = location.protocol === "https:" ? "wss:" : "ws:";
  const ws = new WebSocket(`${proto}//${location.host}/ws`);

  ws.onmessage = (ev) => {
    const msg = JSON.parse(ev.data);

    if (msg.session !== lastSession) {
      lastSession = msg.session;
      data = [[], [], [], []];
    }

    const connEl = document.getElementById("conn-status");
    connEl.textContent = msg.esp_connected ? "ESP32: Connected" : "ESP32: Disconnected";
    connEl.className = "badge " + (msg.esp_connected ? "ok" : "err");

    const c = msg.counts || {};
    document.getElementById("cnt-ok").textContent  = `NO_ERR: ${c.NO_ERR || 0}`;
    document.getElementById("cnt-bit").textContent = `BIT_ERR (Fixed): ${c.BIT_ERR || 0}`;
    document.getElementById("cnt-bad").textContent = `CORRUPT (Dropped): ${c.CORRUPT || 0}`;

    if (msg.samples && msg.samples.length > 0) {
      for (const s of msg.samples) {
        data[0].push(s[0]);
        data[1].push(s[1]);
        data[2].push(s[2]);
        data[3].push(s[3]);
      }

      const latestT = data[0][data[0].length - 1];
      const minT = latestT - WINDOW_SEC;

      while (data[0].length > 0 && (data[0][0] < minT || data[0].length > MAX_POINTS)) {
        data[0].shift();
        data[1].shift();
        data[2].shift();
        data[3].shift();
      }

      plot.setData(data);
    }
  };

  ws.onclose = () => {
    setTimeout(connect, 1000);
  };
}

connect();
</script>
</body>
</html>
"""

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Live STM32 Telemetry Dashboard")
    parser.add_argument("--esp", default=ESP_URL, help="ESP32 WebSocket URL")
    parser.add_argument("--host", default=HOST, help="Dashboard bind host")
    parser.add_argument("--port", type=int, default=PORT, help="Dashboard bind port")
    parser.add_argument("--ts-unit", choices=["s", "ms", "us"], default=TS_UNIT, help="STM32 timestamp unit")
    parser.add_argument("--log", type=Path, default=None, help="Optional CSV output file path")
    args = parser.parse_args()

    ESP_URL = args.esp
    HOST = args.host
    PORT = args.port
    TS_UNIT = args.ts_unit
    if args.log is not None:
        LOGGER = CsvLogger(args.log)

    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        print("\nShutting down...")
    finally:
        if LOGGER is not None:
            LOGGER.close()
