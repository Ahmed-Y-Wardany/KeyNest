#!/usr/bin/env python3
"""KeyNest device simulator - lets you test the Manager app without the hardware.

Run:   python keynest_sim.py            (starts locked, like a real device)
Then in the Manager choose "Simulator (127.0.0.1:5555)" and click Connect.
Type commands here:  unlock 123456 | lock | show | allow | deny | quit
A "reveal" request (Edit / Export in the app) waits for you to type allow or deny,
like pressing the button on the real device.
"""
import argparse
import json
import socket
import threading
import time

HOST, PORT = "127.0.0.1", 5555
MAX_ITEMS = 64
LIMITS = {"name": 31, "user": 127, "email": 63, "pass": 127, "url": 127, "notes": 255}

lock = threading.Lock()
state = {
    "locked": True, "pin": "123456", "fails": 0, "until": 0, "wipe": 0, "last": time.monotonic(), "asking": False,
    "items": [
        {"name": "Gmail",  "user": "user.alpha01", "pass": "demo-pass-1"},
        {"name": "GitHub", "user": "bluefalcon77", "pass": "demo-pass-2"},
        {"name": "Bank",   "user": "banking_hero", "pass": "demo-pass-3"},
    ],
}


def valid(req, need_pass):
    name, user, pw = req.get("name"), req.get("user", ""), req.get("pass")
    if not isinstance(name, str) or not 1 <= len(name.encode()) <= LIMITS["name"]:
        return False
    if not isinstance(user, str) or len(user.encode()) > LIMITS["user"]:
        return False
    email = req.get("email", "")
    if not isinstance(email, str) or len(email.encode()) > LIMITS["email"]:
        return False
    if any(not isinstance(req.get(k, ""), str) or len(req.get(k, "").encode()) > LIMITS[k] for k in ("url", "notes")):
        return False
    if pw is None:
        return not need_pass
    return isinstance(pw, str) and len(pw.encode()) <= LIMITS["pass"]


def handle(req):
    rid, cmd = req.get("id"), req.get("cmd")

    def ok(**kw):
        return {"id": rid, "ok": True, **kw}

    def err(code):
        return {"id": rid, "ok": False, "err": code}

    with lock:
        items = state["items"]
        if not state["locked"] and time.monotonic()-state["last"] > 180:
            state["locked"] = True
        if cmd == "hello":
            return ok(device="KeyNest", fw="sim-v1.0.0", locked=state["locked"],
                      **({} if state["locked"] else {"count":len(items), "max":MAX_ITEMS}))
        if cmd == "settime":
            return ok()
        if state["locked"]:
            return err("locked")

        if state["asking"]:
            return err("denied")
        state["last"] = time.monotonic()
        if cmd == "list":
            return ok(items=[{"i": i, "name": it["name"], "user": it["user"], "email": it.get("email", ""), "url": it.get("url", ""), "notes": it.get("notes", "")}
                             for i, it in enumerate(items)])
        if cmd == "add":
            if len(items) >= MAX_ITEMS:
                return err("full")
            if not valid(req, need_pass=True):
                return err("bad_args")
            items.append({"name": req["name"], "user": req.get("user", ""), "email": req.get("email", ""), "pass": req["pass"], "url": req.get("url", ""), "notes": req.get("notes", "")})
            return ok()
        if cmd == "update":
            i = req.get("i")
            if type(i) is not int or not 0 <= i < len(items):
                return err("bad_index")
            if not valid(req, need_pass=False):
                return err("bad_args")
            items[i]["name"] = req["name"]
            items[i]["user"] = req.get("user", "")
            items[i]["email"] = req.get("email", "")
            items[i].update(url=req.get("url", ""), notes=req.get("notes", ""))
            if "pass" in req:
                items[i]["pass"] = req["pass"]
            return ok()
        if cmd in ("reveal", "export"):      # per-request approval, like the button prompt on the device
            i = req.get("i")
            if cmd == "reveal" and (type(i) is not int or not 0 <= i < len(items)):
                return err("bad_index")
            if state["asking"]:
                return err("denied")
            state["answer"] = None
            state["asking"] = True
            print(f"  >>> Approve {'ALL passwords' if cmd == 'export' else items[i]['name']}? Type allow | deny (20 s timeout)")
            lock.release()
            try:
                end = time.time() + 20
                while state["answer"] is None and not state["locked"] and time.time() < end:
                    time.sleep(0.05)
            finally:
                lock.acquire()
                state["asking"] = False
            if state["answer"] != "allow" or state["locked"]:
                return err("denied")
            return ok(items=[{"i": j, "pass": it["pass"]} for j, it in enumerate(items) if cmd == "export" or j == i])
        if cmd == "health":
            return ok(items=[{"i": i, "missing": not it["pass"], "weak": len(it["pass"]) < 12, "reused": bool(it["pass"]) and any(j != i and other["pass"] == it["pass"] for j, other in enumerate(items)), "duplicate": any(j != i and (it["name"].lower(), it["user"], it.get("email", "")) == (other["name"].lower(), other["user"], other.get("email", "")) for j, other in enumerate(items))} for i, it in enumerate(items)])
        if cmd == "delete":
            i = req.get("i")
            if type(i) is not int or not 0 <= i < len(items):
                return err("bad_index")
            del items[i]
            return ok()
        return err("unknown_cmd")


def serve_client(conn):
    try:
        _serve_client(conn)
    finally:
        with lock:
            state["locked"] = True
            state["answer"] = "deny"

def _serve_client(conn):
    with conn:
        reader = conn.makefile("rb")
        for line in reader:
            line = line.strip()
            if not line:
                continue
            req = {}
            try:
                req = json.loads(line.decode("utf-8"))
                resp = handle(req)
            except (ValueError, AttributeError):
                resp = {"id": None, "ok": False, "err": "bad_args"}
            if isinstance(req,dict) and req.get("cmd") not in ("hello",):
                print(f"  {req.get('cmd')} -> {'ok' if resp.get('ok') else resp.get('err')}")
            try:
                conn.sendall((json.dumps(resp) + "\n").encode("ascii"))
            except OSError:
                return


def console():
    while True:
        try:
            cmd = input().strip().lower()
        except EOFError:
            return
        if cmd in ("allow", "deny"):
            if state["asking"]:
                state["answer"] = cmd
            continue
        with lock:
            if cmd.startswith("unlock "):
                if time.monotonic() < state["until"]:
                    print("Retry delay active")
                elif cmd.split()[1] == state["pin"]:
                    state.update(locked=False, fails=0, last=time.monotonic())
                    print("device UNLOCKED")
                else:
                    state["fails"] += 1
                    f = state["fails"]
                    state["until"] = time.monotonic() + (0 if f < 3 else 5 if f == 3 else 30 if f == 4 else 300 if f == 5 else 900)
                    if state["wipe"] and f >= state["wipe"]:
                        state["items"].clear(); state.update(locked=True, fails=0, wipe=0)
                    print("Wrong PIN")
            elif cmd in ("wipe 0", "wipe 5", "wipe 10", "wipe 15") and not state["locked"]:
                state["wipe"] = int(cmd.split()[1])
            elif cmd == "lock":
                state["locked"] = True
                print("device LOCKED")
            elif cmd == "show" and not state["locked"]:
                for i, it in enumerate(state["items"]):
                    print(f"  [{i}] {it['name']} | {it['user']}")
            elif cmd in ("quit", "exit"):
                print("bye")
                import os
                os._exit(0)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--unlocked", action="store_true", help="start already unlocked")
    args = ap.parse_args()
    state["locked"] = not args.unlocked
    state["last"] = time.monotonic()

    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((HOST, PORT))
    srv.listen(1)
    print(f"KeyNest simulator listening on {HOST}:{PORT}")
    print("State:", "LOCKED" if state["locked"] else "UNLOCKED",
          "- commands: unlock 123456 | lock | wipe 0/5/10/15 | show | quit")

    threading.Thread(target=console, daemon=True).start()
    while True:
        conn, _ = srv.accept()
        serve_client(conn)


if __name__ == "__main__":
    main()
