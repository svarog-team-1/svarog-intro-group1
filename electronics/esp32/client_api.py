import asyncio
from enum import Enum
from typing import Self
from collections import deque
from websockets import ClientConnection
from hamming_decode import CODE_BYTES, Checksum, unpack_packet
import websockets


class Mode(Enum):
    BUF_WRITE = 0
    STREAM = 1


class TelemetryData:
    def __init__(self, ms_clock: int, telemetry: tuple[int, int, int], CHECKSUM: Checksum):
        self.CHECKSUM = CHECKSUM
        if CHECKSUM != Checksum.CORRUPT:
            self.timestamp = ms_clock
            self.ch0 = telemetry[0]
            self.ch1 = telemetry[1]
            self.ch2 = telemetry[2]
            self.telemetry = telemetry

    def __getattribute__(self, name):
        if (
            object.__getattribute__(self, "CHECKSUM") == Checksum.CORRUPT
            and name != "CHECKSUM"
        ):
            raise AttributeError("Attempting to read corrupt data!")
        return object.__getattribute__(self, name)


class ESP32_socket_link:
    PACKET_SIZE = CODE_BYTES  # 10 bytes per packet (100 bytes per 10-packet WebSocket batch)

    def __init__(self, url: str, MODE: Mode = Mode.BUF_WRITE) -> None:
        self.url: str = url
        self._ws: ClientConnection | None = None

        self._MODE: Mode = MODE
        self._buffer: deque[TelemetryData] | None = None
        if self._MODE == Mode.BUF_WRITE:
            self._buffer = deque(maxlen=100000)

        self._rx_task: asyncio.Task | None = None

    async def __aenter__(self) -> Self:
        self._ws = await websockets.connect(self.url)
        if self._MODE == Mode.BUF_WRITE:
            self._rx_task = asyncio.create_task(self._receive())
        return self

    async def __aexit__(self, exc_type, exc, exc_tb) -> None:
        if self._rx_task is not None:
            self._rx_task.cancel()
            try:
                await self._rx_task
            except asyncio.CancelledError:
                pass
            self._rx_task = None

        if exc_type is not None:
            print(f"ERROR: Connection failed with exception: {exc}")
            print(f"Trace: {exc_tb}")

        if self._ws is not None:
            await self._ws.close()
            self._ws = None

    async def _receive(self) -> None:
        assert self._ws is not None
        if self._MODE != Mode.BUF_WRITE:
            raise RuntimeError(
                f"ERROR: Incorrect access mode, use {Mode.BUF_WRITE.name} instead of {self._MODE.name}"
            )
        try:
            assert self._buffer is not None
            async for msg in self._ws:
                if isinstance(msg, bytes):
                    for offset in range(0, len(msg), self.PACKET_SIZE):
                        if offset + self.PACKET_SIZE > len(msg):
                            print(
                                f"partial packet at offset {offset}, frame len {len(msg)}"
                            )
                            break
                        chunk = msg[offset : offset + self.PACKET_SIZE]
                        self._buffer.append(self.unpack_telemetry(chunk))
                elif isinstance(msg, str):
                    print(msg)
        except websockets.ConnectionClosed:
            pass

    async def stream(self):
        assert self._ws is not None
        if self._MODE != Mode.STREAM:
            raise RuntimeError(
                f"ERROR: Incorrect access mode, use {Mode.STREAM.name} instead of {self._MODE.name}"
            )
        async for msg in self._ws:
            if isinstance(msg, bytes):
                for offset in range(0, len(msg), self.PACKET_SIZE):
                    if offset + self.PACKET_SIZE > len(msg):
                        print(
                            f"partial packet at offset {offset}, frame len {len(msg)}"
                        )
                        break
                    chunk = msg[offset : offset + self.PACKET_SIZE]
                    yield self.unpack_telemetry(chunk)
            elif isinstance(msg, str):
                print(msg)

    def unpack_telemetry(self, packet_bytes: bytes) -> TelemetryData:
        status, ms_clock, telemetry = unpack_packet(packet_bytes)
        if status == Checksum.CORRUPT:
            return TelemetryData(0, (0, 0, 0), Checksum.CORRUPT)
        return TelemetryData(ms_clock, telemetry, status)

    async def issue_command(self, cmd: str) -> bool:
        if self._ws is None:
            return False
        try:
            await self._ws.send(cmd)
            return True
        except websockets.ConnectionClosed:
            return False

    def read_data(self) -> list[TelemetryData]:
        if self._MODE != Mode.BUF_WRITE:
            raise RuntimeError(
                f"ERROR: Incorrect access mode, use {Mode.BUF_WRITE.name} instead of {self._MODE.name}"
            )
        assert self._buffer is not None
        batch = list(self._buffer)
        self._buffer.clear()

        return batch
