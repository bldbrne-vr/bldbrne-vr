# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: LicenseRef-GPTL-1.0
# Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
# Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
# LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
# changes under the same licence, and release any model trained on this file as it requires.
"""Event-driven X11/XWayland surface for the shared launcher layouts."""
import ctypes as C
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager, nullcontext
from datetime import datetime
import fcntl
import json
import os
from pathlib import Path
from queue import Empty, SimpleQueue
import subprocess
import time
from threading import Event
import tkinter as tk

import perf_scan


@contextmanager
def stopped(data):
    with (data / "play.lock").open("a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise ValueError("Close the game or other Perf Scan first.") from None
        yield


def vr_software_ready():
    """False: asking OpenXR now would start SteamVR by itself. The launcher only joins it."""
    config = Path(os.environ.get("XDG_CONFIG_HOME") or Path.home()/".config")
    chosen = os.environ.get("XR_RUNTIME_JSON")
    for place in ([chosen] if chosen else [config/"openxr/1/active_runtime.json",
                  "/etc/xdg/openxr/1/active_runtime.json", "/etc/openxr/1/active_runtime.json"]):
        try: runtime = json.loads(Path(place).read_text())["runtime"]
        except (OSError,ValueError,KeyError,TypeError): continue
        if not runtime.get("VALVE_runtime_is_steamvr") and "vrclient" not in str(runtime.get("library_path")):
            return True
        for name in Path("/proc").glob("[0-9]*/comm"):
            try:
                if name.read_text().strip()=="vrserver": return True
            except OSError: pass
        return False
    return True


class NativePages:
    # Jobs that need the headset for themselves, or the whole graphics card.
    HEADSET_JOBS = ("detecting", "scanning", "verifying")

    def __init__(self, root, host, values, store_profile, actions, ui_scale, dialogs, first_graphics=None):
        self.dialogs = dialogs
        self.ui_scale = ui_scale
        self.root, self.host = root, host
        self.values, self.store_profile, self.actions = values, store_profile, actions
        self.ini = host.DATA/"user/vr.ini"
        self.frame = tk.Frame(root, background="#101014", takefocus=True)
        self.frame.place(x=0, y=0, relwidth=1, relheight=1)
        root.update_idletasks()
        self.lib = C.CDLL(str(host.PACKAGE/"libbbvr-ui.so"))
        for name, result, args in (
                ("open",C.c_void_p,[C.c_ulong,C.c_char_p,C.c_char_p]),
                ("draft",C.c_char_p,[C.c_void_p]),("discard",None,[C.c_void_p]),("state",C.c_bool,[C.c_void_p,C.c_char_p]),
                ("frame",C.c_char_p,[C.c_void_p,C.c_int,C.c_int]),
                ("cursor",C.c_char_p,[]),
                ("input",None,[C.c_int,C.c_int,C.c_int,C.c_char_p,C.c_char_p]),
                ("panel",C.c_bool,[C.c_void_p,C.c_int]),("panel_idle",C.c_bool,[C.c_void_p]),
                ("close",None,[C.c_void_p])):
            fn = getattr(self.lib,"bbui_"+name)
            fn.restype,fn.argtypes = result,args
        fonts = {}
        for key, pattern in (("sans","Segoe UI, sans-serif"), ("serif","Georgia,Liberation Serif,DejaVu Serif,serif"),
                             ("italic","Georgia,Liberation Serif,DejaVu Serif,serif:slant=italic")):
            try:
                fonts[key] = subprocess.check_output(["fc-match","-f","%{file}",pattern],text=True)
            except (OSError, subprocess.SubprocessError):
                pass
        fonts["scale"] = ui_scale
        self.handle = self.lib.bbui_open(self.frame.winfo_id(),bytes(host.PACKAGE),json.dumps(fonts).encode())
        if not self.handle:
            raise ValueError("Could not create the launcher’s OpenGL window. Check X11/XWayland and your OpenGL driver.")
        get_clip=C.CFUNCTYPE(C.c_void_p,C.c_void_p)
        set_clip=C.CFUNCTYPE(None,C.c_void_p,C.c_char_p)
        def get_text(_):
            try: text=root.clipboard_get()
            except tk.TclError: text=""
            self.clip_buffer=C.create_string_buffer(text.encode())
            return C.addressof(self.clip_buffer)
        def set_text(_,data):
            root.clipboard_clear()
            root.clipboard_append(data.decode(errors="replace"))
        self.clip_callbacks=(get_clip(get_text),set_clip(set_text))
        self.lib.bbui_clipboard.argtypes=[get_clip,set_clip]
        self.lib.bbui_clipboard.restype=None
        self.lib.bbui_clipboard(*self.clip_callbacks)
        self.pending = None
        self.cursor = ""
        self.idle_queued = False
        self.extra = 0
        self.panel_on = False
        self.tool = None
        self.cancel = Event()
        self.messages = SimpleQueue()
        self.worker = ThreadPoolExecutor(max_workers=1)
        self.job = None
        self.closing = False
        self.state = dict(hardware=host.hardware({"action":"hardware"}), detected=None,
                          detecting=False, scanning=False, verifying=False, progress="", history=[],
                          measurements=[], recommendation="", can_apply=False, applied=False,
                          version=host.read(host.PACKAGE/"VERSION","dev").strip(),
                          scan_files=(host.PACKAGE/"benchmark/home").is_dir() and
                                     (host.PACKAGE/"benchmark/libbenchmark_xr.so").is_file())
        if first_graphics is not None:
            self.state["first_graphics"] = first_graphics
        self.files = []
        dialogs.changed = self.sync
        self.refresh()
        self.bind()
        self.frame.focus_set()
        self.root.protocol("WM_DELETE_WINDOW",self.close)
        self.draw_later()
        self.root.after(3000,self.watch_panel)

    def refresh(self, selected=None):
        self.state["ini"] = self.host.read(self.ini,"")
        self.state["known"] = None
        try:
            h = json.loads((self.host.DATA/"user/log/headset.json").read_text())
            w,hgt = max(h["width"]),max(h["height"])
            mw,mh = h.get("max_width",8192), h.get("max_height",8192)
            if all(type(n) is int for n in (w,hgt,mw,mh)) and 0<w<=16384 and 0<hgt<=16384 and 64<=mw<=8192 and 64<=mh<=8192:
                self.state["known"] = dict(name=str(h.get("system","Headset")),width=w,height=hgt,max_width=mw,max_height=mh)
        except (OSError, ValueError, KeyError, TypeError):
            pass
        if selected is None and self.files:
            selected = self.files[self.state["report_index"]]
        self.files = perf_scan.reports(self.host.DATA/"benchmarks")
        self.state["history"] = [self.report_label(folder) for folder in self.files]
        self.report(self.files.index(selected) if selected in self.files else 0)
        self.sync()

    @staticmethod
    def report_label(folder):
        try:
            file = folder/"summary.json"
            label = datetime.fromtimestamp(file.stat().st_mtime).strftime("%d %b %Y  %H:%M:%S")
            if not file.is_symlink() and file.stat().st_size <= 65536:
                summary = json.loads(file.read_text())
                hz = summary.get("target_hz")
                if type(hz) is int and 30 <= hz <= 240:
                    label += f"   /   {hz} FPS"
                if summary.get("cancelled") is True:
                    label += "   /   Cancelled"
            return label
        except (OSError, ValueError, AttributeError, OverflowError):
            return folder.name

    def report(self,index):
        self.state.update(report_index=index,report_data=None,recommendation="",applied=False)
        if not self.files: return
        try:
            summary,hw,rows=perf_scan.report_data(self.files[index])
            choice=perf_scan.suggestion(summary,hw,rows)
            self.state["report_data"]=dict(folder=str(self.files[index]),rows=rows,
                picture=hw.get("identity",{}).get("picture",[]),hz=summary["target_hz"],
                chosen=choice["id"] if choice else None,cancelled=bool(summary.get("cancelled")),
                time_limited=summary.get("time_limited",False))
            if choice: self.state["applied"]=self.preview(choice,summary["target_hz"])["in_use"]
        except (OSError,ValueError,TypeError,KeyError,AttributeError) as exc:
            self.state.update(report_data=None,recommendation=str(exc))

    def preview(self,choice,hz):
        opt=self.values()
        return self.host.prepare(dict(action="scan-preview",ini=self.state["ini"],graphics=choice["graphics"],
            native=choice["native"],focus=choice["focus"],hz=hz, before_hz=opt["hz"],before_stereo=opt["stereo"]))

    def sync(self):
        if not self.handle:
            return
        opts,inspection,status,running,verified,dlc_found=self.actions["state"]()
        self.state.update(options=opts,inspection=inspection,status=status or "Ready when you are.",
                          verified=verified,running=running,dlc_found=dlc_found,
                          dialog=self.dialogs.state(),tool=self.tool)
        if not self.lib.bbui_state(self.handle,json.dumps(self.state).encode()):
            raise ValueError("Could not read the current launcher settings.")
        self.state.pop("first_graphics", None)
        self.state.pop("report_data",None)
        self.state.pop("mod_result",None)
        self.update_panel()
        self.draw_later()

    def show_tool(self, tool):
        """Save backups or textures over the page; None closes it."""
        self.tool = tool
        self.sync()

    def update_panel(self):
        # One place decides. A panel that ended by itself (the VR software not started yet, or
        # closed) is tried again every few seconds (watch_panel).
        want = (bool(self.state["options"].get("headset_panel")) and not self.state["running"]
                and not self.closing and not any(self.state[job] for job in self.HEADSET_JOBS)
                and vr_software_ready())
        if not self.handle or want == self.panel_on:
            return
        if not self.lib.bbui_panel(self.handle,int(want)):
            self.root.after(50,self.update_panel)
            return
        self.panel_on = want

    def watch_panel(self):
        if not self.handle or self.closing: return
        if self.panel_on and self.lib.bbui_panel_idle(self.handle): self.panel_on = False
        self.update_panel()
        self.root.after(3000,self.watch_panel)

    BUSY = ("The headset is still in use by the launcher. Untick \"Show in headset\" and try again.")

    def when_headset_free(self, then, failed, until=None):
        if not self.handle: return
        until = until or time.monotonic()+20
        if self.lib.bbui_panel_idle(self.handle):
            then()
        elif time.monotonic()>until:
            failed(self.BUSY)
        else:
            self.root.after(30,lambda:self.when_headset_free(then,failed,until))

    def wait_headset_free(self):
        """For worker threads."""
        until = time.monotonic()+20
        while not self.lib.bbui_panel_idle(self.handle):
            if time.monotonic()>until:
                raise ValueError(self.BUSY)
            time.sleep(.03)

    def bind(self):
        def send(kind,a=0,b=0,key="",text=""):
            if not self.handle: return
            self.lib.bbui_input(kind,a,b,key.encode(),text.encode())
            self.draw_later()
        f=self.frame
        f.bind("<Motion>",lambda e:send(0,e.x,e.y))
        f.bind("<Leave>",lambda e:send(5))
        for n,i in ((1,0),(2,2),(3,1)):
            def button(e,index,pressed):
                if pressed: f.focus_set()
                send(0,e.x,e.y); send(1,index,pressed)
            f.bind(f"<ButtonPress-{n}>",lambda e,j=i:button(e,j,1))
            f.bind(f"<ButtonRelease-{n}>",lambda e,j=i:button(e,j,0))
        f.bind("<Button-4>",lambda e:send(2,0,1))
        f.bind("<Button-5>",lambda e:send(2,0,-1))
        def key(e,pressed):
            text=e.char if pressed and e.char.isprintable() and not (e.state & 4) else ""
            send(3,pressed,0,e.keysym.lower() if len(e.keysym)==1 else e.keysym,text)
            return "break"
        f.bind("<KeyPress>",lambda e:key(e,1)); f.bind("<KeyRelease>",lambda e:key(e,0))
        f.bind("<FocusIn>",lambda e:send(4,1)); f.bind("<FocusOut>",lambda e:send(4,0))
        for event in ("<Configure>","<Expose>","<Map>"):
            f.bind(event,lambda e:self.draw_later())

    def draw_later(self):
        if not self.handle:
            return
        self.extra = 3
        if self.idle_queued:
            return
        # An input event can arrive while a delayed tooltip repaint is pending.
        # Draw at the next idle opportunity and coalesce this batch of input.
        if self.pending is not None:
            self.root.after_cancel(self.pending)
        self.idle_queued = True
        self.pending = self.root.after_idle(self.draw)

    def draw(self):
        self.pending = None
        self.idle_queued = False
        if not self.handle or self.closing: return
        result=self.lib.bbui_frame(self.handle,max(1,self.frame.winfo_width()),max(1,self.frame.winfo_height()))
        if result is None:
            raise ValueError("Could not draw the native launcher.")
        cursor = self.lib.bbui_cursor().decode()
        if cursor != self.cursor:
            self.frame.configure(cursor=cursor)
            self.cursor = cursor
        for action in json.loads(result):
            try:
                self.dispatch(action["action"],action["data"])
            except (OSError,ValueError,subprocess.SubprocessError,KeyError) as exc:
                self.dialogs.showerror("Bldbrne-VR",str(exc),parent=self.root)
                self.refresh()
        if not self.handle: return  # an action closed the window
        if not self.lib.bbui_panel_idle(self.handle):
            self.extra=3  # and a few more once it has closed, for its last words
            if self.pending is None: self.pending=self.root.after(14,self.draw)
        if self.extra and self.pending is None:
            self.extra-=1
            self.pending=self.root.after(18 if self.extra else 210,self.draw)

    def dispatch(self,action,data):
        if action=="dialog":
            self.dialogs.answer(data["id"],data["answer"])
        elif action=="tool-close":
            self.show_tool(None)
        elif action in ("saves-restore","textures-run"):
            self.actions[action](data)
        elif action=="profile":
            with stopped(self.host.DATA): self.store_profile(data)
            self.sync()
        elif action=="save-graphics":
            with stopped(self.host.DATA):
                ini=self.host.read(self.ini,"")
                if ini!=data["original"]:
                    raise ValueError("Settings changed elsewhere. Reload before saving.")
                updated=ini
                if data["graphics_changed"]:
                    f=data["fields"]
                    updated=self.host.prepare(dict(action="graphics",ini=ini,fields=f))
                if data["edits"]: updated=self.host.prepare(dict(action="edit",ini=updated,values=data["edits"]))
                self.host.save(self.ini,updated)
            self.lib.bbui_discard(self.handle); self.refresh()
            if data.get("launch"): self.actions["launch"](bypass_mods=data.get("bypass_mods", False))
        elif action=="play-without-mods":
            self.actions["launch"](bypass_mods=True)
        elif action in ("import-ini","reset-ini"):
            if action=="import-ini":
                if data: raise ValueError("Save or reload your edits before importing.")
                path=self.dialogs.askopenfilename(filetypes=[("VR settings","*.ini")])
                if not path: return
                with open(path,encoding="utf-8") as source: incoming=source.read(4*1024*1024+1)
                if len(incoming)>4*1024*1024 or "\0" in incoming: raise ValueError("Choose a text vr.ini file.")
            else:
                if not self.dialogs.askyesno("Restore defaults?","Reset all VR settings, including calibration? A backup will be kept.",careful=True): return
                incoming=""
            with stopped(self.host.DATA):
                current=self.host.read(self.ini,"")
                if current!=self.state["ini"]: raise ValueError("Settings changed elsewhere. Reload before continuing.")
                if current!=incoming and current:
                    from tempfile import NamedTemporaryFile
                    with NamedTemporaryFile(mode="w",encoding="utf-8",prefix="vr.ini.",suffix=".bak",dir=self.ini.parent,delete=False) as backup:
                        backup.write(current)
                self.host.save(self.ini,incoming)
            self.lib.bbui_discard(self.handle); self.refresh()
        elif action=="reload":
            if not data or self.dialogs.askyesno("Discard changes?",
                    "Discard all unsaved VR settings and reload from disk?", careful=True):
                self.lib.bbui_discard(self.handle); self.refresh()
        elif action=="open-report":
            self.actions["open_folder"](self.files[self.state["report_index"]])
        elif action=="redraw-after":
            # An already queued frame will also clear the expired confirmation.
            def redraw_once():
                if self.handle and not self.closing and self.pending is None:
                    self.draw()
            self.root.after(data, redraw_once)
        elif action=="refresh": self.refresh()
        elif action=="report": self.report(data); self.sync()
        elif action=="cancel": self.cancel.set()
        elif action=="detect": self.detect()
        elif action=="scan": self.scan(data)
        elif action=="apply": self.apply()
        elif action=="mod": self.mod(data)
        elif action=="browse": self.actions["browse"](data)
        else: self.actions[action]()

    def mod(self, request):
        if self.job is not None:
            return
        action=request["action"]
        game=self.values()["game"]
        if action=="import":
            path=self.dialogs.askopenfilename(filetypes=[("Mod archives",("*.zip","*.7z","*.ZIP","*.7Z"))])
            if not path:
                return
            request=dict(request,zip=path)
        def work():
            with (nullcontext() if action in ("list","review") else stopped(self.host.DATA)):
                return self.host.prepare(dict(request, game=str(Path(game).expanduser().resolve()), details=True))
        def done(result):
            if "packages" in result and game == self.values()["game"]:
                self.state["enabled_mods"] = sum(bool(p["enabled"]) for p in result["packages"])
            self.state["mod_result"]=dict(result, game=game)
            self.state["mod_note"]="" if "zip" in result else {"import":"Imported and disabled. Review the files before enabling.",
                "select-zip":"Imported and disabled. Review the files before enabling.",
                "remove":"Removed the imported copy. Your archive was kept.",
                "apply-order":"Mod priorities saved for the next launch.", "toggle":"Mod library updated."}.get(action,"")
        self.state["mod_note"]={"list":"Reading the mod library…","review":"Checking files…",
            "apply-order":"Applying mod priorities…","import":"Checking archive…","select-zip":"Importing game files…","toggle":"Checking and updating files…","remove":"Removing the imported copy…"}[action]
        self.async_job("modding",work,done)

    def async_job(self,flag,work,done):
        if self.job is not None: return
        self.cancel.clear()
        self.state[flag]=True
        started=time.monotonic()
        def ready():
            if flag in self.HEADSET_JOBS: self.wait_headset_free()
            return work()
        self.job=self.worker.submit(ready)
        self.sync()
        def poll():
            try:
                while True: self.state["progress"]=self.messages.get_nowait()
            except Empty: pass
            if flag=="scanning": self.state["elapsed"]=int(time.monotonic()-started)
            if not self.job.done():
                self.sync(); self.root.after(300,poll); return
            task,self.job=self.job,None
            self.state[flag]=False
            try:
                result=task.result()
                if not self.closing: done(result)
            except Exception as exc:
                self.state["mod_note" if flag=="modding" else "progress"]=str(exc)
            self.sync()
        self.root.after(100,poll)

    def detect(self):
        def work():
            h = self.host.headset()
            perf_scan.check_headset(h)
            return h, self.host.hardware({"action":"hardware"}, h)
        def done(result):
            h, hardware = result
            self.state.update(detected=h,hardware=hardware,progress="")
        if self.job is None: self.state.update(detected=None,progress="Detecting headset…")
        self.async_job("detecting",work,done)

    def scan(self,config):
        if self.job is not None: return
        opts=dict(self.values(),hz=config["hz"])
        h=self.state["detected"]
        def work():
            with stopped(self.host.DATA):
                current=self.host.headset()
                if not perf_scan.same_setup({"headset":current},{"headset":h}):
                    raise ValueError("Headset or refresh rate changed. Detect it again before running the scan.")
                return perf_scan.run(self.host.PACKAGE,self.host.DATA,opts,current,self.host.prepare,
                                     self.cancel.is_set,self.messages.put,config["thorough"])
        def done(result):
            self.state["progress"]="Scan cancelled." if self.cancel.is_set() else "Scan complete."
            self.refresh(selected=result[0])
        self.state["progress"]="Preparing benchmark…"
        self.async_job("scanning",work,done)

    def apply(self):
        if self.job is not None: return
        summary,hw,rows=perf_scan.report_data(self.files[self.state["report_index"]])
        choice=perf_scan.suggestion(summary,hw,rows)
        if not choice: raise ValueError("This report has no confirmed recommendation.")
        hz=summary["target_hz"]; values=self.values(); original=self.host.read(self.ini,"")
        saved_profile=self.host.read(self.host.DATA/"launcher.json","")
        row=next(r for r in rows if r.get("id")==choice["id"])
        warning=("Only one usable run. " if row.get("provisional") else "")+("Limited headroom. " if row.get("near_target") else "")
        if not self.dialogs.askyesno("Apply Perf Scan?",f"{warning}Use {choice['label']} at {hz} FPS?"): return
        def work():
            h=self.host.headset()
            identity = perf_scan.identity(self.host.PACKAGE, self.host.DATA, values, h,
                                          self.host.hardware(dict(action="hardware"), h), original,
                                          self.host.prepare)
            return perf_scan.same_setup(identity,hw["identity"])
        def done(matches):
            if not matches: raise ValueError("GPU, headset, game or graphics settings changed. Run a new scan.")
            with stopped(self.host.DATA):
                if self.values()!=values or self.host.read(self.host.DATA/"launcher.json","")!=saved_profile: raise ValueError("Launcher settings changed. Reopen the report.")
                self.actions["apply_result"](values,choice,hz,original)
            self.refresh(); self.state["progress"]="Settings applied."
        self.state["progress"]="Verifying hardware and headset…"
        self.async_job("verifying",work,done)

    def close(self):
        if self.closing or not self.handle:
            return
        if self.dialogs.active:  # its answer comes first
            self.dialogs.cancel()
            return
        raw = self.lib.bbui_draft(self.handle)
        if raw is None:
            self.dialogs.showerror("VR settings","Could not read your unsaved settings.")
            return
        draft = json.loads(raw)
        if draft is not None:
            choice = self.dialogs.askyesnocancel("Unsaved VR settings",
                "Save your VR settings before closing?")
            if choice is None:
                return
            if choice:
                try:
                    self.dispatch("save-graphics",draft)
                except (OSError, ValueError, subprocess.SubprocessError) as exc:
                    self.dialogs.showerror("Save settings",str(exc))
                    return
        self.closing=True
        self.dialogs.closed=True
        self.update_panel()
        self.close_by=time.monotonic()+5
        if self.job:
            self.cancel.set()
            self.state["progress"]="Stopping the current task…"
            self.sync()
        self.finish_close()

    def finish_close(self):
        if self.job is not None or (not self.lib.bbui_panel_idle(self.handle)
                                    and time.monotonic()<self.close_by):
            self.root.after(150 if self.job is not None else 30,self.finish_close)
            return
        self.worker.shutdown(wait=False)
        if self.pending is not None: self.root.after_cancel(self.pending)
        if not self.lib.bbui_panel_idle(self.handle):
            # The VR software does not answer. Everything is saved: do not wait for it.
            self.root.withdraw()
            self.root.update_idletasks()
            os._exit(0)
        self.lib.bbui_close(self.handle); self.handle=None
        self.root.destroy()
