"""KeyNest Manager - CustomTkinter, 5-colour palette shared with the device."""
import io
import secrets
import string
import tkinter as tk
from tkinter import filedialog, messagebox

import customtkinter as ctk
import pyzipper
import serial

from keynest_link import SIM_URL, Device, DeviceError, list_ports

# ---- palette: dark base, 3 blues, green, red (+ white text) ----
BG, PANEL, HOVER, SELECT = ("#F5F7FA", "#151B26"), ("#E6EBF2", "#202A38"), ("#D5DFEA", "#2D3B4C"), ("#C8D9E8", "#34495E")
BLUE1, BLUE2, BLUE3 = "#3A5370", "#4D7BA4", ("#3A5370", "#AABED2")
GREEN, RED, WHITE = "#2F8565", "#BE4B53", ("#151B26", "#F5F7FA")
FONT = "Segoe UI"
SIM_LABEL = "Simulator (127.0.0.1:5555)"
POLL_MS = 1500

ctk.set_appearance_mode("dark")


def generate_password(length, symbols=True):
    pool = string.ascii_letters + string.digits + ("!@#$%^&*()-_=+?" if symbols else "")
    while True:
        pw = "".join(secrets.choice(pool) for _ in range(length))
        if any(c.islower() for c in pw) and any(c.isupper() for c in pw) and any(c.isdigit() for c in pw):
            if not symbols or any(c in "!@#$%^&*()-_=+?" for c in pw):
                return pw


def strength(pw):
    """Return (score 0-4, label, colour)."""
    if not pw:
        return 0, "", BLUE1
    classes = sum(any(f(c) for c in pw) for f in
                  (str.islower, str.isupper, str.isdigit, lambda c: not c.isalnum()))
    score = 0
    score += len(pw) >= 8
    score += len(pw) >= 12
    score += classes >= 3
    score += len(pw) >= 16 and classes >= 3
    if len(set(pw)) <= 3:
        score = min(score, 1)
    return score, ["Too weak", "Weak", "Okay", "Good", "Strong"][score], \
        [RED, RED, BLUE3, GREEN, GREEN][score]


class ItemDialog(ctk.CTkToplevel):
    def __init__(self, parent, title, name="", user="", email="", password="", editing=False, url="", notes=""):
        super().__init__(parent)
        self.result = None
        self.title(title)
        self.configure(fg_color=BG)
        self.resizable(False, False)
        self.transient(parent)
        body = ctk.CTkFrame(self, fg_color=PANEL, corner_radius=14)
        body.pack(padx=18, pady=18)
        ctk.CTkLabel(body, text=title, font=(FONT, 18, "bold"), text_color=WHITE).grid(
            row=0, column=0, columnspan=2, sticky="w", padx=20, pady=(18, 10))

        self.e = {}
        for r, (key, label, val) in enumerate((("name", "Name", name), ("user", "Username", user),
                                               ("email", "Email", email), ("url", "Website", url), ("notes", "Notes", notes)), start=1):
            ctk.CTkLabel(body, text=label, text_color=BLUE3, font=(FONT, 12)).grid(
                row=r, column=0, sticky="w", padx=(20, 10), pady=6)
            ent = ctk.CTkEntry(body, width=300, fg_color=BG, border_color=BLUE1, text_color=WHITE)
            ent.grid(row=r, column=1, padx=(0, 20), pady=6)
            ent.insert(0, val)
            self.e[key] = ent
        ctk.CTkLabel(body, text="Password", text_color=BLUE3, font=(FONT, 12)).grid(
            row=6, column=0, sticky="w", padx=(20, 10), pady=6)
        prow = ctk.CTkFrame(body, fg_color="transparent")
        prow.grid(row=6, column=1, sticky="w", pady=6)
        self.v_pw = tk.StringVar()
        self.v_pw.trace_add("write", lambda *_: self._meter())
        self.pw = ctk.CTkEntry(prow, width=232, show="•", fg_color=BG, border_color=BLUE1,
                               text_color=WHITE, textvariable=self.v_pw,
                               placeholder_text="")
        self.pw.pack(side="left")
        self.btn_show = ctk.CTkButton(prow, text="Show", width=60, fg_color=BLUE1, hover_color=BLUE2,
                                      command=self._toggle)
        self.btn_show.pack(side="left", padx=(8, 0))

        mrow = ctk.CTkFrame(body, fg_color="transparent")
        mrow.grid(row=7, column=1, sticky="we", pady=(0, 4))
        self.bar = ctk.CTkProgressBar(mrow, width=220, height=6, progress_color=BLUE1, fg_color=BG)
        self.bar.set(0)
        self.bar.pack(side="left")
        self.lbl_str = ctk.CTkLabel(mrow, text="", font=(FONT, 11, "bold"), text_color=BLUE3)
        self.lbl_str.pack(side="left", padx=10)
        self.v_pw.set(password)

        grow = ctk.CTkFrame(body, fg_color="transparent")
        grow.grid(row=8, column=1, sticky="w", pady=6)
        self.length = ctk.CTkSlider(grow, from_=8, to=48, number_of_steps=40, width=100,
                                    progress_color=BLUE2, button_color=BLUE3, button_hover_color=WHITE,
                                    command=lambda v: self.lbl_len.configure(text=str(int(v))))
        self.length.set(20)
        self.length.pack(side="left")
        self.lbl_len = ctk.CTkLabel(grow, text="20", width=26, text_color=WHITE)
        self.lbl_len.pack(side="left")
        self.sym = ctk.CTkCheckBox(grow, text="Symbols", width=20, text_color=WHITE, fg_color=BLUE2,
                                   hover_color=BLUE1, border_color=BLUE1)
        self.sym.select()
        self.sym.pack(side="left", padx=8)
        ctk.CTkButton(grow, text="Generate", width=80, fg_color=BLUE2, hover_color=BLUE3,
                      text_color=BG, command=self._gen).pack(side="left")

        brow = ctk.CTkFrame(body, fg_color="transparent")
        brow.grid(row=9, column=0, columnspan=2, sticky="e", padx=20, pady=(14, 18))
        ctk.CTkButton(brow, text="Cancel", width=90, fg_color="transparent", border_width=1,
                      border_color=BLUE1, text_color=BLUE3, hover_color=HOVER,
                      command=self.destroy).pack(side="left", padx=8)
        ctk.CTkButton(brow, text="Save", width=90, fg_color=BLUE2, hover_color=BLUE3,
                      text_color=BG, command=self._save).pack(side="left")
        self.editing = editing
        self.after(80, lambda: (self.grab_set(), self.e["name"].focus_set()))
        self.bind("<Escape>", lambda e: self.destroy())
        self.wait_window(self)

    def _toggle(self):
        shown = self.pw.cget("show") == ""
        self.pw.configure(show="•" if shown else "")
        self.btn_show.configure(text="Show" if shown else "Hide")

    def _meter(self):
        s, label, col = strength(self.v_pw.get())
        self.bar.set(s / 4)
        self.bar.configure(progress_color=col)
        self.lbl_str.configure(text=label, text_color=col)

    def _gen(self):
        self.v_pw.set(generate_password(int(self.length.get()), bool(self.sym.get())))
        self.pw.configure(show="")
        self.btn_show.configure(text="Hide")

    def _save(self):
        r = {k: v.get().strip() for k, v in self.e.items()}
        r["pass"] = self.v_pw.get()
        if not r["name"]:
            return messagebox.showwarning("KeyNest", "Name is required.", parent=self)
        if not r["user"] and not r["email"]:
            return messagebox.showwarning("KeyNest", "Enter a username, an email, or both.", parent=self)
        self.result = r
        self.destroy()


class ExportPasswordDialog(ctk.CTkToplevel):
    """Collect and confirm a password for an encrypted export archive."""
    def __init__(self, parent):
        super().__init__(parent)
        self.result = None
        self.title("Protect export")
        self.configure(fg_color=BG)
        self.resizable(False, False)
        self.transient(parent)

        body = ctk.CTkFrame(self, fg_color=PANEL, corner_radius=14)
        body.pack(padx=18, pady=18, fill="both", expand=True)
        ctk.CTkLabel(body, text="Protect your export", font=(FONT, 18, "bold"),
                     text_color=WHITE).pack(anchor="w", padx=20, pady=(18, 6))
        ctk.CTkLabel(body, text="Use a unique passphrase of at least 14 characters.\n"
                     "You will need it to open the ZIP file.", text_color=BLUE3,
                     justify="left").pack(anchor="w", padx=20, pady=(0, 12))

        self.password = ctk.CTkEntry(body, width=320, show="•", placeholder_text="Archive password")
        self.password.pack(padx=20, pady=6)
        self.confirm = ctk.CTkEntry(body, width=320, show="•", placeholder_text="Confirm password")
        self.confirm.pack(padx=20, pady=6)
        self.error = ctk.CTkLabel(body, text="", text_color=RED, font=(FONT, 11))
        self.error.pack(anchor="w", padx=20, pady=(2, 4))

        buttons = ctk.CTkFrame(body, fg_color="transparent")
        buttons.pack(fill="x", padx=20, pady=(8, 18))
        ctk.CTkButton(buttons, text="Cancel", fg_color="transparent", border_width=1,
                      border_color=BLUE1, hover_color=HOVER, command=self.destroy).pack(side="right")
        ctk.CTkButton(buttons, text="Create encrypted ZIP", fg_color=BLUE2,
                      hover_color=BLUE3, text_color=BG, command=self._submit).pack(side="right", padx=8)

        self.bind("<Return>", lambda _event: self._submit())
        self.protocol("WM_DELETE_WINDOW", self.destroy)
        self.grab_set()
        self.password.focus_set()

    def _submit(self):
        password = self.password.get()
        confirmation = self.confirm.get()
        if len(password) < 14:
            self.error.configure(text="Use at least 14 characters.")
        elif password != confirmation:
            self.error.configure(text="The passwords do not match.")
        else:
            self.result = password
            self.destroy()


class App(ctk.CTk):
    def __init__(self):
        super().__init__(fg_color=BG)
        self.title("KeyNest Manager")
        self.geometry("860x720")
        self.minsize(760, 600)
        self.dev = None
        self.items, self.max_items = [], 0
        self.locked, self.manual_disc = None, False
        self.port_map, self.sel = {}, None
        self.sort_asc = True
        self.v_search = tk.StringVar()
        self.v_search.trace_add("write", lambda *_: self.render())
        self._toast_job = None
        self._build()
        self.protocol("WM_DELETE_WINDOW", self._quit)
        self.after(200, self.tick)

    # ---------- layout ----------
    def _build(self):
        head = ctk.CTkFrame(self, fg_color="transparent")
        head.pack(fill="x", padx=24, pady=(18, 8))
        ctk.CTkLabel(head, text="KeyNest", font=(FONT, 26, "bold"), text_color=BLUE3).pack(side="left")
        ctk.CTkLabel(head, text="Manager", font=(FONT, 13), text_color=BLUE2).pack(
            side="left", padx=(8, 0), pady=(10, 0))
        self.chip = ctk.CTkLabel(head, text="", font=(FONT, 12, "bold"), corner_radius=14,
                                 fg_color=PANEL, padx=14, height=30)
        self.chip.pack(side="right")
        ctk.CTkButton(head, text="Light / Dark", width=100, command=lambda: self.toggle_theme(line)).pack(side="right", padx=8)

        line = tk.Canvas(self, height=3, bg=BG[1], highlightthickness=0)
        line.pack(fill="x", padx=24, pady=(0, 14))
        line.bind("<Configure>", lambda e: self._gradient(line))

        top = ctk.CTkFrame(self, fg_color="transparent")
        top.pack(fill="x", padx=24, pady=(0, 12))
        self.cb = ctk.CTkComboBox(top, state="readonly", values=[SIM_LABEL], fg_color=PANEL,
                                  border_color=BLUE1, button_color=BLUE1, button_hover_color=BLUE2,
                                  dropdown_fg_color=PANEL, text_color=WHITE, height=34)
        self.cb.pack(side="left", fill="x", expand=True)
        self.btn_connect = ctk.CTkButton(top, text="Connect", width=110, height=34, fg_color=BLUE2,
                                         hover_color=BLUE3, text_color=BG, command=self.on_connect_click)
        self.btn_connect.pack(side="left", padx=(10, 0))

        # single summary card
        card = ctk.CTkFrame(self, fg_color=PANEL, corner_radius=14)
        card.pack(fill="x", padx=24, pady=(0, 12))
        self.lbl_count = ctk.CTkLabel(card, text="–", font=(FONT, 30, "bold"), text_color=WHITE)
        self.lbl_count.grid(row=0, column=0, sticky="w", padx=(20, 6), pady=(14, 0))
        self.lbl_of = ctk.CTkLabel(card, text="accounts", font=(FONT, 13), text_color=BLUE3)
        self.lbl_of.grid(row=0, column=1, sticky="sw", pady=(0, 4))
        self.lbl_free = ctk.CTkLabel(card, text="", font=(FONT, 12), text_color=BLUE3)
        self.lbl_free.grid(row=0, column=2, sticky="e", padx=20)
        card.columnconfigure(2, weight=1)
        self.bar = ctk.CTkProgressBar(card, height=8, progress_color=BLUE2, fg_color=BG)
        self.bar.set(0)
        self.bar.grid(row=1, column=0, columnspan=3, sticky="we", padx=20, pady=(8, 16))

        srow = ctk.CTkFrame(self, fg_color="transparent")
        srow.pack(fill="x", padx=24, pady=(0, 8))
        self.e_search = ctk.CTkEntry(srow, height=34, fg_color=PANEL,
                                     border_color=BLUE1, text_color=WHITE,
                                     placeholder_text="Search by name, username or email")
        self.e_search.pack(side="left", fill="x", expand=True)
        self.e_search.bind("<KeyRelease>", lambda e: (self.v_search.set(self.e_search.get())))
        self.btn_sort = ctk.CTkButton(srow, text="Name A→Z", width=100, height=34, fg_color=PANEL,
                                      border_width=1, border_color=BLUE1, hover_color=HOVER,
                                      text_color=BLUE3, command=self.toggle_sort)
        self.btn_sort.pack(side="left", padx=(10, 0))

        # bottom bar first so it never gets squeezed out
        bottom = ctk.CTkFrame(self, fg_color="transparent")
        bottom.pack(side="bottom", fill="x", padx=24, pady=(8, 16))
        self.btn_add = ctk.CTkButton(bottom, text="+  Add account", height=36, fg_color=BLUE2,
                                     hover_color=BLUE3, text_color=BG, command=self.on_add)
        self.btn_add.pack(side="left")
        self.btn_export = ctk.CTkButton(bottom, text="Export list", height=36, fg_color="transparent",
                                        border_width=1, border_color=BLUE1, text_color=BLUE3,
                                        hover_color=HOVER, command=self.on_export)
        self.btn_export.pack(side="left", padx=8)
        self.btn_reload = ctk.CTkButton(bottom, text="Reload", height=36, width=80, fg_color="transparent",
                                        border_width=1, border_color=BLUE1, text_color=BLUE3,
                                        hover_color=HOVER, command=self.reload)
        self.btn_reload.pack(side="left")
        self.btn_health = ctk.CTkButton(bottom, text="Health", width=75, command=self.on_health)
        self.btn_health.pack(side="left", padx=8)
        self.toast = ctk.CTkLabel(bottom, text="", font=(FONT, 12), text_color=GREEN)
        self.toast.pack(side="right")

        self.list = ctk.CTkScrollableFrame(self, fg_color=BG, corner_radius=0)
        self.list.pack(fill="both", expand=True, padx=18, pady=0)
        self.empty = ctk.CTkLabel(self.list, text="", font=(FONT, 14), text_color=BLUE3, justify="center")
        self.set_conn("off")
        self.render()

    def toggle_theme(self, line):
        ctk.set_appearance_mode("Light" if ctk.get_appearance_mode() == "Dark" else "Dark")
        self._gradient(line)

    def _gradient(self, c):
        c.delete("all")
        w = max(c.winfo_width(), 2)
        stops = [BLUE1, BLUE2, BLUE3[0 if ctk.get_appearance_mode() == "Light" else 1]]
        c.configure(bg=BG[0 if ctk.get_appearance_mode() == "Light" else 1])
        rgb = [tuple(int(s[i:i + 2], 16) for i in (1, 3, 5)) for s in stops]
        for x in range(w):
            t = x / (w - 1) * 2
            a = min(int(t), 1)
            f = t - a
            col = tuple(int(rgb[a][k] + (rgb[a + 1][k] - rgb[a][k]) * f) for k in range(3))
            c.create_line(x, 0, x, 3, fill="#%02x%02x%02x" % col)

    # ---------- state ----------
    def set_conn(self, kind):
        text, col = {"off": ("●  Not connected", BLUE3), "locked": ("●  Locked", BLUE2),
                     "open": ("●  Unlocked", GREEN), "err": ("●  Connection lost", RED)}[kind]
        self.chip.configure(text=text, text_color=col)

    def say(self, text, color=GREEN, ms=3500):
        self.toast.configure(text=text, text_color=color)
        if self._toast_job:
            self.after_cancel(self._toast_job)
        self._toast_job = self.after(ms, lambda: self.toast.configure(text=""))

    def set_controls(self, on):
        for b in (self.btn_add, self.btn_export, self.btn_reload, self.btn_health):
            b.configure(state="normal" if on else "disabled")

    def toggle_sort(self):
        self.sort_asc = not self.sort_asc
        self.btn_sort.configure(text="Name A→Z" if self.sort_asc else "Name Z→A")
        self.render()

    # ---------- list ----------
    def visible_items(self):
        q = self.v_search.get().strip().lower()
        rows = [it for it in self.items if not q or q in (
            it["name"] + " " + it["user"] + " " + it.get("email", "")).lower()]
        return sorted(rows, key=lambda it: it["name"].lower(), reverse=not self.sort_asc)

    def render(self):
        for w in self.list.winfo_children():
            if w is not self.empty:
                w.destroy()
        self.empty.pack_forget()
        rows = self.visible_items()
        if not rows:
            if self.dev is None:
                msg = "Plug in your KeyNest, or choose the Simulator,\nthen press Connect."
            elif self.locked is not False:
                msg = "🔒  The device is locked.\nEnter your PIN on the KeyNest."
            elif self.items:
                msg = "No account matches your search."
            else:
                msg = "No accounts yet.\nPress “Add account” to store your first one."
            self.empty.configure(text=msg)
            self.empty.pack(pady=70)
            return
        for it in rows:
            self._row(it)
        self._update_card()

    def _row(self, it):
        selected = self.sel == it["i"]
        row = ctk.CTkFrame(self.list, fg_color=SELECT if selected else PANEL, corner_radius=12, height=58)
        row.pack(fill="x", padx=6, pady=3)
        row.pack_propagate(False)
        txt = ctk.CTkFrame(row, fg_color="transparent")
        txt.pack(side="left", fill="y", pady=8, padx=(16, 0))
        n = ctk.CTkLabel(txt, text=it["name"], font=(FONT, 14, "bold"), text_color=WHITE, anchor="w")
        n.pack(anchor="w")
        sub = "  ·  ".join(x for x in (it["user"], it.get("email", "")) if x)
        s = ctk.CTkLabel(txt, text=sub, font=(FONT, 11), text_color=BLUE3, anchor="w")
        s.pack(anchor="w")

        if selected:
            act = ctk.CTkFrame(row, fg_color="transparent")
            act.pack(side="right", padx=10)
            for label, cmd, fg, hv in (("Copy", lambda: self.on_copy(it, "user"), BLUE2, BLUE3),
                                       ("Edit", lambda: self.on_edit(it), BLUE1, BLUE2),
                                       ("Delete", lambda: self.on_delete(it), RED, "#D18A90")):
                if label == "Copy" and not it["user"] and it.get("email"):
                    cmd = lambda: self.on_copy(it, "email")
                ctk.CTkButton(act, text=label, width=64, height=30, fg_color=fg, hover_color=hv,
                              text_color=BG if fg != BLUE1 else WHITE, command=cmd).pack(side="left", padx=3)
            if it["user"] and it.get("email"):
                ctk.CTkButton(act, text="Copy email", width=84, height=30, fg_color="transparent",
                              border_width=1, border_color=BLUE2, text_color=BLUE3, hover_color=HOVER,
                              command=lambda: self.on_copy(it, "email")).pack(side="left", padx=3, before=act.winfo_children()[0])

        def pick(_e=None, i=it["i"]):
            self.sel = None if self.sel == i else i
            self.render()
        for w in (row, txt, n, s):
            w.bind("<Button-1>", pick)
        if not selected:
            for w in (row, txt, n, s):
                w.bind("<Enter>", lambda e, r=row: r.configure(fg_color=HOVER))
                w.bind("<Leave>", lambda e, r=row: r.configure(fg_color=PANEL))

    def _update_card(self):
        n = len(self.items)
        if self.dev is None or self.locked is not False:
            self.lbl_count.configure(text="–")
            self.lbl_of.configure(text="accounts")
            self.lbl_free.configure(text="")
            self.bar.set(0)
            return
        mx = self.max_items or 0
        self.lbl_count.configure(text=str(n))
        self.lbl_of.configure(text=f"of {mx} accounts" if mx else "accounts")
        self.lbl_free.configure(text=f"{mx - n} slots free" if mx else "")
        self.bar.set(n / mx if mx else 0)
        self.bar.configure(progress_color=RED if mx and n / mx > 0.9 else BLUE2)

    # ---------- connection ----------
    def refresh_ports(self):
        ports = list_ports()
        self.port_map = {p["label"]: p["device"] for p in ports}
        self.port_map[SIM_LABEL] = SIM_URL
        labels = list(self.port_map)
        self.cb.configure(values=labels)
        if self.cb.get() not in labels:
            self.cb.set(next((p["label"] for p in ports if p["keynest"]), labels[0]))
        return ports

    def tick(self):
        try:
            if self.dev:
                self.poll()
            else:
                self.maybe_autoconnect(self.refresh_ports())
        finally:
            self.after(POLL_MS, self.tick)

    def maybe_autoconnect(self, ports):
        cands = [p for p in ports if p["keynest"]]
        if not cands:
            self.manual_disc = False
            return
        if self.manual_disc:
            return
        self.cb.set(cands[0]["label"])
        self.connect(cands[0]["device"], auto=True)

    def on_connect_click(self):
        if self.dev:
            self.disconnect(manual=True)
        elif self.port_map.get(self.cb.get()):
            self.connect(self.port_map[self.cb.get()])

    def connect(self, device, auto=False):
        dev = None
        try:
            dev = Device(device)
            info = dev.hello()
            if info.get("device") != "KeyNest":
                raise DeviceError("not_keynest")
            try:
                dev.set_time()
            except DeviceError:
                pass
        except (DeviceError, serial.SerialException, OSError) as e:
            if dev:
                dev.close()
            if auto:
                self.manual_disc = True
            else:
                messagebox.showerror("KeyNest", f"Could not connect:\n{e}")
            self.say(f"Could not connect: {e}", RED, 6000)
            return
        self.dev, self.locked = dev, None
        self.max_items = info.get("max", 0)
        self.btn_connect.configure(text="Disconnect")
        self.apply_status(info)

    def disconnect(self, lost=False, manual=False):
        if self.dev:
            self.dev.close()
        self.dev, self.items, self.locked, self.sel = None, [], None, None
        self.set_controls(False)
        self.btn_connect.configure(text="Connect")
        self.manual_disc = manual or self.manual_disc
        self.set_conn("err" if lost else "off")
        self.render()
        self._update_card()

    def poll(self):
        try:
            info = self.dev.hello()
        except (DeviceError, serial.SerialException, OSError):
            return self.disconnect(lost=True)
        self.apply_status(info)

    def apply_status(self, info):
        if info.get("locked", True):
            if self.locked is not True:
                self.locked, self.items, self.sel = True, [], None
                self.set_controls(False)
                self.render()
            self.max_items = 0
            self.set_conn("locked")
        elif self.locked is not False:
            self.locked = False
            self.max_items = info.get("max", 0)
            self.set_controls(True)
            self.set_conn("open")
            self.reload()
        self._update_card()

    # ---------- actions ----------
    def run(self, fn, *a, **k):
        try:
            return True, fn(*a, **k)
        except DeviceError as e:
            if e.code == "locked":
                self.locked = None
            messagebox.showerror("KeyNest", str(e))
        except (serial.SerialException, OSError):
            self.disconnect(lost=True)
        return False, None

    def reload(self):
        if not self.dev:
            return
        ok, items = self.run(self.dev.list_items)
        if ok:
            self.items = items
            if self.sel not in [x["i"] for x in items]:
                self.sel = None
            self.render()

    def on_health(self):
        ok, flags = self.run(self.dev.health)
        if ok:
            names = {it["i"]: it["name"] for it in self.items}
            lines = [f"{names.get(x['i'], x['i'])}: " + ", ".join(k for k in ("weak", "missing", "reused", "duplicate") if x[k]) for x in flags if any(x[k] for k in ("weak", "missing", "reused", "duplicate"))]
            messagebox.showinfo("Password health", "\n".join(lines) or "No issues detected by local checks.")

    def on_add(self):
        if self.max_items and len(self.items) >= self.max_items:
            return messagebox.showinfo("KeyNest", "The device storage is full.")
        d = ItemDialog(self, "Add account")
        if d.result and self.dev and self.locked is False:
            r = d.result
            ok, _ = self.run(self.dev.add, r["name"], r["user"], r["pass"], r["email"], r["url"], r["notes"])
            if ok:
                self.reload()
                self.say(f"Added “{r['name']}”.")

    def get_passwords(self, index=None):
        """Per-request: the device asks for a button press every single time."""
        self.say("Look at your KeyNest and confirm to allow this…", BLUE3, 30000)
        self.update_idletasks()
        try:
            return self.dev.export() if index is None else self.dev.reveal(index)
        except DeviceError as e:
            if e.code == "denied":
                self.say("Declined on the device. Nothing was shared.", RED, 5000)
            elif e.code == "timeout":
                self.say("No answer from the device. Nothing was shared.", RED, 5000)
            else:
                self.say("")
                if e.code == "locked":
                    self.locked = None
                messagebox.showerror("KeyNest", str(e))
        except (serial.SerialException, OSError):
            self.disconnect(lost=True)
        return None

    def on_edit(self, it):
        pws = self.get_passwords(it["i"])
        if pws is None:
            return
        d = ItemDialog(self, "Edit account", it["name"], it["user"], it.get("email", ""),
                       password=pws.get(it["i"], ""), editing=True, url=it.get("url", ""), notes=it.get("notes", ""))
        if d.result and self.dev and self.locked is False:
            r = d.result
            ok, _ = self.run(self.dev.update, it["i"], r["name"], r["user"], r["pass"], r["email"], r["url"], r["notes"])
            if ok:
                self.reload()
                self.say(f"Saved “{r['name']}”.")

    def on_copy(self, it, field):
        self.clipboard_clear()
        self.clipboard_append(it.get(field, ""))
        self.say(f"Copied the {field} of “{it['name']}”.", BLUE3)

    def on_delete(self, it):
        if messagebox.askyesno("Delete account", f"Delete “{it['name']}” from the device?\n"
                               "This cannot be undone.", default="no"):
            ok, _ = self.run(self.dev.delete, it["i"])
            if ok:
                self.sel = None
                self.reload()
                self.say(f"Deleted “{it['name']}”.", BLUE3)

    def on_export(self):
        if not self.items:
            return self.say("Nothing to export.", BLUE3)

        path = filedialog.asksaveasfilename(
            defaultextension=".zip",
            initialfile="Accounts.zip",
            filetypes=[("Encrypted ZIP archive", "*.zip")],
        )
        if not path:
            return
        if not path.lower().endswith(".zip"):
            path += ".zip"

        dialog = ExportPasswordDialog(self)
        self.wait_window(dialog)
        archive_password = dialog.result
        dialog.result = None
        if archive_password is None:
            return

        # Request the passwords only after the user has chosen a destination
        # and supplied an archive password. The device still requires approval.
        pws = self.get_passwords()
        if pws is None:
            return

        rows = sorted(self.items, key=lambda it: it["name"].lower())
        bar = "_" * 45
        text_buffer = io.StringIO()
        text_buffer.write(f"          ACCOUNTS - (Total: {len(rows)})\n")
        for n, it in enumerate(rows, 1):
            text_buffer.write(f"{bar}\n\n{n:>3}.  {it['name']}\n\n")
            text_buffer.write(f"    Username : {it['user'] or '-'}\n")
            text_buffer.write(f"    Email    : {it.get('email') or '-'}\n")
            text_buffer.write(f"    Website  : {it.get('url', '')}\n")
            text_buffer.write(f"    Notes    : {it.get('notes', '')}\n")
            text_buffer.write(f"    Password : {pws.get(it['i'], '')}\n")

        try:
            archive_buffer = io.BytesIO()
            with pyzipper.AESZipFile(
                archive_buffer,
                mode="w",
                compression=pyzipper.ZIP_DEFLATED,
            ) as archive:
                archive.setpassword(archive_password.encode("utf-8"))
                archive.setencryption(pyzipper.WZ_AES, nbits=256)
                archive.writestr("Accounts.txt", text_buffer.getvalue().encode("utf-8"))

            with open(path, "wb") as output_file:
                output_file.write(archive_buffer.getvalue())
        except (OSError, RuntimeError, ValueError) as e:
            return messagebox.showerror("KeyNest", f"Could not create the encrypted export:\n{e}")
        finally:
            text_buffer.close()
            archive_password = None
            pws = None

        self.say(f"Exported {len(rows)} accounts to an encrypted ZIP file.", GREEN, 6000)

    def _quit(self):
        if self.dev:
            self.dev.close()
        self.destroy()


if __name__ == "__main__":
    App().mainloop()
