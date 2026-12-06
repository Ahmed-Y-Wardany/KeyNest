"""Serial link to a KeyNest device.

Protocol: one JSON object per line (newline-terminated), request/response.
  request : {"id": 7, "cmd": "list"}
  response: {"id": 7, "ok": true, ...}   or   {"id": 7, "ok": false, "err": "locked"}

Passwords return only after approval for a single reveal or explicit bulk export.
"""
import json
import time

import serial
import serial.tools.list_ports

ESPRESSIF_VID = 0x303A          # USB vendor ID of the ESP32-S3 native USB port
BAUD = 115200                   # ignored by native USB CDC, required by pyserial
READ_TIMEOUT = 0.5
CALL_TIMEOUT = 30.0
SIM_URL = "socket://127.0.0.1:5555"

ERRORS = {
    "locked": "The device is locked. Enter your PIN on the KeyNest first.",
    "timeout": "The device did not answer in time.",
    "not_keynest": "This port is not a KeyNest device.",
    "bad_args": "The device rejected the data (check field lengths).",
    "bad_index": "That account no longer exists. Reload the list.",
    "full": "The device storage is full.",
    "unknown_cmd": "The device firmware does not support this command.",
    "storage": "The vault could not safely commit the change. Existing data was retained.",
    "denied": "The action was declined on the device.",
}


class DeviceError(Exception):
    def __init__(self, code):
        super().__init__(ERRORS.get(code, str(code)))
        self.code = code


def list_ports():
    """Return available serial ports; `keynest` is True for Espressif USB ports."""
    ports = []
    for p in sorted(serial.tools.list_ports.comports(), key=lambda x: x.device):
        ports.append({
            "device": p.device,
            "label": f"{p.device} - {p.description}",
            "keynest": p.vid == ESPRESSIF_VID,
        })
    return ports


class Device:
    def __init__(self, port):
        ser = serial.serial_for_url(port, baudrate=BAUD, timeout=READ_TIMEOUT,
                                    do_not_open=True)
        try:
            # Set the control lines before opening so the board is not reset.
            ser.dtr = True
            ser.rts = False
        except (ValueError, OSError, AttributeError):
            pass
        ser.open()
        self.ser = ser
        self._id = 0

    def close(self):
        try:
            self.ser.close()
        except Exception:
            pass

    def call(self, cmd, timeout=CALL_TIMEOUT, **args):
        self._id += 1
        req = {"id": self._id, "cmd": cmd}
        req.update(args)
        self.ser.reset_input_buffer()
        self.ser.write((json.dumps(req, separators=(",", ":"), ensure_ascii=False) + "\n").encode("utf-8"))
        self.ser.flush()

        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            line = self.ser.readline().strip()
            if not line.startswith(b"{"):
                continue                      # timeout, or debug text from the firmware
            try:
                resp = json.loads(line.decode("utf-8"))
            except ValueError:
                continue
            if resp.get("id") != self._id:
                continue
            if not resp.get("ok"):
                raise DeviceError(resp.get("err", "error"))
            return resp
        raise DeviceError("timeout")

    # ----- convenience wrappers -----
    def hello(self):
        return self.call("hello")

    def set_time(self):
        return self.call("settime", epoch=int(time.time()))

    def list_items(self):
        return self.call("list").get("items", [])

    def add(self, name, user, password, email="", url="", notes=""):
        args = {"name": name, "user": user, "pass": password, "url": url, "notes": notes}
        if email:
            args["email"] = email
        return self.call("add", **args)

    def update(self, index, name, user, password=None, email="", url="", notes=""):
        args = {"i": index, "name": name, "user": user, "email": email, "url": url, "notes": notes}
        if password is not None:
            args["pass"] = password       # omitted = keep the current password
        return self.call("update", **args)

    def reveal(self, index):
        return {x["i"]: x["pass"] for x in self.call("reveal", i=index, timeout=25)["items"]}

    def export(self):
        return {x["i"]: x["pass"] for x in self.call("export", timeout=25)["items"]}

    def health(self):
        return self.call("health")["items"]

    def delete(self, index):
        return self.call("delete", i=index)
