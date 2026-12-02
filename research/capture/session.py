"""Shared capture session for the 27c6:521d (APP 10034 + zero-key PSK).

Wraps the RE'd run_driver setup (reset -> TLS-PSK via openssl s_server ->
config upload -> FDT mode) and exposes frame grabs in the two scan modes.

Frame geometry: 7680 B -> 5120 px, 64 COLUMNS x 80 ROWS (row stride 64), with
a 1-px dead border. Upstream's 80x64 label is wrong (it shears the image).

Non-destructive: volatile sensor registers + config upload only.
"""

import os
import select
import socket
import struct
import subprocess
import sys
import time

import usb.util
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "_upstream" / "goodix-fp-dump"))

import goodix  # noqa: E402
import tool  # noqa: E402
import driver_52xd as d  # noqa: E402
import whitebox_psk as wb  # noqa: E402

PRODUCT = 0x521D
ROWS, COLS = 80, 64
TLS = goodix.FLAGS_TRANSPORT_LAYER_SECURITY_DATA
FDT_BASE = bytes.fromhex("8d8d868697978f8f9b9b929296968c8c")
SAT = 4095


def _dac(vals, hi):
    return b"".join(struct.pack("<H", (0x100 if hi else 0) | v) for v in vals)


CLEAR_DAC = _dac([0x27, 0x21, 0x27, 0x23], True)
CLEAR_MODE = (b"\x0a", b"\x01\x03" + CLEAR_DAC)
FINGER_MODE = (b"\x05", b"\x45\x03" + _dac([0xA7, 0xA1, 0xA7, 0xA3], False))


def _retry(device, fn, tries=5):
    """Run fn, draining stale replies (left by an interrupted run) on failure."""
    last = None
    for _ in range(tries):
        try:
            return fn()
        except Exception as exc:  # noqa: BLE001 - protocol desync, retry
            last = exc
            device.empty_buffer()
            device.nop()
            time.sleep(0.3)
    raise SystemError(f"device not responding cleanly: {last!r}")


class Session:
    def __init__(self, server_log=subprocess.DEVNULL, trace_file=None):
        self.trace_file = trace_file  # s_server -msg protocol trace (diagnostics)
        self.server_log = server_log  # file for s_server's stderr (diagnostics)
        self.last_image_head = None
        self.flight_chunks = []
        self.device = d.init_device(PRODUCT)
        fw = _retry(self.device, self.device.firmware_version)
        self.psk = wb.load_psk()
        if fw != "GFUSB_GM168SEC_APP_10034" or not wb.check_psk(self.device, self.psk):
            raise SystemExit(f"REFUSING: need APP 10034 + the sensor's key "
                             f"(got {fw!r}; key file {wb.key_file()})")
        self.firmware = fw
        self.tls_server = None
        self.tls_client = None

    def __enter__(self):
        dev = self.device
        self.tls_server = subprocess.Popen(
            ["openssl", "s_server", "-nocert", "-psk", self.psk.hex(),
             "-port", "4433", "-quiet"]
            + (["-msg", "-msgfile", self.trace_file] if self.trace_file else []),
            # stdin must be a pipe we hold open: s_server closes the TLS
            # session (close_notify) on stdin EOF, e.g. when run with
            # </dev/null: that race was the intermittent "no plaintext".
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.server_log)
        time.sleep(0.5)
        if not dev.reset(True, False, 20)[0]:
            raise ValueError("Reset failed")
        dev.read_sensor_register(0x0000, 4)
        self.otp = bytes(dev.read_otp())
        self.tls_client = socket.socket()
        self.tls_client.connect(("localhost", 4433))
        self._handshake()
        if not dev.upload_config_mcu(d.DEVICE_CONFIG):
            raise ValueError("config upload failed")
        dev.set_drv_state()
        dev.mcu_get_pov_image()
        mode = b"\x0d\x01" + CLEAR_DAC
        dev.mcu_switch_to_fdt_mode(mode + FDT_BASE + b"\x00", False)
        dev.mcu_switch_to_fdt_mode(mode + FDT_BASE + b"\x01", True)
        return self

    # --- TLS handshake shuttle -------------------------------------------
    # Upstream tool.connect_device forwards each server flight with a single
    # recv(1024), which is only correct if TCP delivers the flight in one
    # read. Defensive: forward only complete flights (parsed by record).
    # (Not the cause of the observed intermittent failures: that was the
    # s_server stdin EOF; flight_chunks has always been [1, 1] so far.)

    def _recv_records(self, done, timeout=3.0):
        """Read whole TLS records from the server until done(records)."""
        sock, buf, recs = self.tls_client, b"", []
        chunks = 0
        sock.settimeout(timeout)
        try:
            while not done(recs):
                while len(buf) < 5 or len(buf) < 5 + struct.unpack(">H", buf[3:5])[0]:
                    chunk = sock.recv(65536)
                    chunks += 1
                    if not chunk:
                        raise EOFError("TLS server closed during handshake")
                    buf += chunk
                n = 5 + struct.unpack(">H", buf[3:5])[0]
                recs.append(buf[:n])
                buf = buf[n:]
            if buf:
                raise ValueError(f"unexpected trailing TLS bytes: {buf[:16].hex()}")
        finally:
            sock.settimeout(None)
        self.flight_chunks.append(chunks)  # >1 = TCP split a flight
        return b"".join(recs)

    @staticmethod
    def _has_server_hello_done(recs):
        for r in recs:
            body = r[5:]
            if r[0] != 0x16:
                continue
            i = 0
            while i + 4 <= len(body):
                if body[i] == 0x0E:  # ServerHelloDone
                    return True
                i += 4 + int.from_bytes(body[i + 1:i + 4], "big")
        return False

    @staticmethod
    def _has_ccs_and_finished(recs):
        types = [r[0] for r in recs]
        return 0x14 in types and 0x16 in types[types.index(0x14) + 1:]

    def _handshake(self):
        dev, sock = self.device, self.tls_client
        TLSF = goodix.FLAGS_TRANSPORT_LAYER_SECURITY
        sock.sendall(dev.request_tls_connection())                 # ClientHello
        flight = self._recv_records(self._has_server_hello_done)  # ServerHello..Done
        dev.protocol.write(goodix.encode_message_pack(flight, TLSF))
        for _ in range(3):  # ClientKeyExchange, ChangeCipherSpec, Finished
            sock.sendall(goodix.check_message_pack(dev.protocol.read(), TLSF))
        flight = self._recv_records(self._has_ccs_and_finished)   # CCS + Finished
        dev.protocol.write(goodix.encode_message_pack(flight, TLSF))
        time.sleep(0.01)  # upstream: avoids a USB timeout on the next command

    def __exit__(self, *exc):
        if self.tls_client:
            self.tls_client.close()
        if self.tls_server:
            self.tls_server.terminate()
            self.tls_server.wait(timeout=5)
        # release the claimed USB interface so a new Session can open it
        usb.util.dispose_resources(self.device.protocol.device)
        return False

    def _read_plain(self, n, timeout=3.0):
        """Read n decrypted bytes from s_server, failing instead of blocking."""
        fd = self.tls_server.stdout.fileno()
        buf = b""
        deadline = time.monotonic() + timeout
        while len(buf) < n:
            left = deadline - time.monotonic()
            if left <= 0 or not select.select([fd], [], [], left)[0]:
                raise TimeoutError(f"image read timed out ({len(buf)}/{n} bytes)")
            chunk = os.read(fd, n - len(buf))
            if not chunk:
                raise EOFError("TLS server closed")
            buf += chunk
        return buf

    def grab(self, mode=FINGER_MODE):
        """One raw frame as a flat list of 5120 12-bit values (row stride 64)."""
        reg, header = mode
        dev = self.device
        dev.write_sensor_register(0x022C, reg + b"\x03")
        msg = dev.mcu_get_image(header, TLS)
        self.last_image_head = bytes(msg[:16])
        self.tls_client.sendall(msg[9:])
        frame = tool.decode_image(self._read_plain(7684)[:-4])
        dev.write_sensor_register(0x022C, reg + b"\x02")
        return frame


def active(frame):
    """Active-area pixels (drop the 1-px dead border)."""
    return [frame[r * COLS + c] for r in range(1, ROWS - 1) for c in range(1, COLS - 1)]


def sat_fraction(frame):
    a = active(frame)
    return sum(1 for v in a if v >= SAT) / len(a)
