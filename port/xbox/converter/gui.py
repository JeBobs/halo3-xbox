"""The converter's window: choose your Halo 3 for Xbox 360, your console and where the disc goes, then Convert."""

import json
import os
import queue
import subprocess
import sys
import threading
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

import engine
import lanes
import recipes

TITLE = "Halo 3 for the original Xbox - disc converter"
VERSION = "1.16.0"

try:
    from tkinterdnd2 import DND_FILES, TkinterDnD
except ImportError:   # (drag and drop is a nicety: without the library the buttons do the same)
    TkinterDnD = None


def settings_path():
    if sys.platform == "win32":
        base = os.environ.get("APPDATA") or os.path.expanduser("~")
    else:
        base = os.environ.get("XDG_CONFIG_HOME") or os.path.join(os.path.expanduser("~"), ".config")
    return os.path.join(base, "Halo3XboxConverter", "settings.json")


def load_settings():
    try:
        with open(settings_path(), encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


def save_settings(values):
    try:
        os.makedirs(os.path.dirname(settings_path()), exist_ok=True)
        with open(settings_path(), "w", encoding="utf-8") as f:
            json.dump(values, f, indent=1)
    except OSError:
        pass


def open_in_file_manager(path):
    folder = path if os.path.isdir(path) else os.path.dirname(path)
    try:
        if sys.platform == "win32":
            if os.path.isfile(path):
                subprocess.Popen(["explorer", "/select,", os.path.normpath(path)])
            else:
                os.startfile(folder)
        elif sys.platform == "darwin":
            subprocess.Popen(["open", folder])
        else:
            subprocess.Popen(["xdg-open", folder])
    except OSError:
        pass


TONES = {}   # label style -> colour (App._style). sv_ttk's dark theme draws every label in its own colour whatever the
             # style says, so the colour is also put on the label itself


class Label(ttk.Label):
    """ttk.Label that shows its style's colour (TONES) under every theme."""

    def __init__(self, master=None, **options):
        if options.get("style") in TONES and "foreground" not in options:
            options["foreground"] = TONES[options["style"]]
        super().__init__(master, **options)

    def configure(self, cnf=None, **options):
        if "style" in options:
            options["foreground"] = TONES.get(options["style"], "")
        return super().configure(cnf, **options)

    config = configure


AUTOMATIC = "Automatic"


class App:
    def __init__(self, root):
        self.root = root
        self.events = queue.Queue()
        self.converter = None
        self.thread = None
        self.disc = None
        self.saved = load_settings()
        root.title(TITLE)
        root.minsize(720, 560)
        try:
            self.icon = tk.PhotoImage(file=os.path.join(engine.ROOT, "converter", "icon.png"))
            root.iconphoto(True, self.icon)
        except tk.TclError:
            pass
        self._style()

        self.source = tk.StringVar(value=self.saved.get("source", ""))
        self.console = tk.IntVar(value=self.saved.get("console", 128))
        self.cpu = tk.StringVar()
        self.campaign = tk.BooleanVar(value=self.saved.get("campaign", True))
        self.multiplayer = tk.BooleanVar(value=self.saved.get("multiplayer", True))
        self.make_iso = tk.BooleanVar(value=self.saved.get("make_iso", True))
        self.iso = tk.StringVar(value=self.saved.get("iso", ""))
        self.make_folder = tk.BooleanVar(value=self.saved.get("make_folder", False))
        self.folder = tk.StringVar(value=self.saved.get("folder", ""))
        self.work = tk.StringVar(value=self.saved.get("work", ""))
        self.keep_work = tk.BooleanVar(value=self.saved.get("keep_work", True))
        self.at_once = tk.StringVar()
        saved_count = self.saved.get("at_once", 0)
        self.at_once.set(str(saved_count) if saved_count else AUTOMATIC)
        cpu_labels = [label for _, label in recipes.CPU_CHOICES]
        saved_cpu = self.saved.get("cpu", 733)
        self.cpu.set(next((label for mhz, label in recipes.CPU_CHOICES if mhz == saved_cpu), cpu_labels[0]))

        outer = ttk.Frame(root, padding=(18, 14, 18, 14))
        outer.pack(fill="both", expand=True)
        head = ttk.Frame(outer)
        head.pack(fill="x")
        Label(head, text="Halo 3 for the original Xbox", style="Title.TLabel").pack(anchor="w")
        Label(head, text="Turns your own copy of Halo 3 for Xbox 360 into a disc for the original Xbox.",
                  style="Sub.TLabel").pack(anchor="w", pady=(2, 10))

        # 1. the Halo 3 disc
        box = self._section(outer, "1   Your Halo 3 for Xbox 360")
        row = ttk.Frame(box)
        row.pack(fill="x")
        self.source_entry = ttk.Entry(row, textvariable=self.source)
        self.source_entry.pack(side="left", fill="x", expand=True)
        ttk.Button(row, text="Disc image...", command=self.choose_image).pack(side="left", padx=(6, 0))
        ttk.Button(row, text="Folder...", command=self.choose_source_folder).pack(side="left", padx=(6, 0))
        self.source_status = Label(box, text="Choose your Halo 3 disc image (.iso), or drop it on this window.",
                                       style="Hint.TLabel")
        self.source_status.pack(anchor="w", pady=(4, 0))

        # 2. the console
        box = self._section(outer, "2   Your console")
        row = ttk.Frame(box)
        row.pack(fill="x")
        ttk.Radiobutton(row, text="128 MB of memory: campaign and multiplayer", variable=self.console, value=128,
                        command=self.refresh).pack(anchor="w")
        ttk.Radiobutton(row, text="64 MB of memory (as it came from the shop): multiplayer and 7 levels",
                        variable=self.console, value=64, command=self.refresh).pack(anchor="w")
        row = ttk.Frame(box)
        row.pack(fill="x", pady=(6, 0))
        Label(row, text="Processor:").pack(side="left")
        self.cpu_box = ttk.Combobox(row, textvariable=self.cpu, values=cpu_labels, state="readonly", width=28)
        self.cpu_box.pack(side="left", padx=(6, 18))
        self.cpu_box.bind("<<ComboboxSelected>>", lambda e: self.refresh())
        self.campaign_check = ttk.Checkbutton(row, text="Campaign", variable=self.campaign,
                                              command=self.refresh)
        self.campaign_check.pack(side="left")
        ttk.Checkbutton(row, text="Multiplayer (11 maps)", variable=self.multiplayer,
                        command=self.refresh).pack(side="left", padx=(12, 0))

        # 3. where it goes
        box = self._section(outer, "3   Where it goes")
        row = ttk.Frame(box)
        row.pack(fill="x")
        ttk.Checkbutton(row, text="Disc image (.iso): for xemu, or to burn", variable=self.make_iso,
                        command=self.refresh, width=40).pack(side="left")
        self.iso_entry = ttk.Entry(row, textvariable=self.iso)
        self.iso_entry.pack(side="left", fill="x", expand=True)
        ttk.Button(row, text="...", width=3, command=self.choose_iso).pack(side="left", padx=(6, 0))
        row = ttk.Frame(box)
        row.pack(fill="x", pady=(4, 0))
        ttk.Checkbutton(row, text="Folder for the console's hard disk (FTP)", variable=self.make_folder,
                        command=self.refresh, width=40).pack(side="left")
        self.folder_entry = ttk.Entry(row, textvariable=self.folder)
        self.folder_entry.pack(side="left", fill="x", expand=True)
        ttk.Button(row, text="...", width=3, command=self.choose_folder).pack(side="left", padx=(6, 0))
        row = ttk.Frame(box)
        row.pack(fill="x", pady=(4, 0))
        Label(row, text="Work folder:", width=12).pack(side="left")
        self.work_entry = ttk.Entry(row, textvariable=self.work)
        self.work_entry.pack(side="left", fill="x", expand=True)
        ttk.Button(row, text="...", width=3, command=self.choose_work).pack(side="left", padx=(6, 0))
        ttk.Checkbutton(box, text="Keep the converted maps there (making another disc is then much quicker)",
                        variable=self.keep_work).pack(anchor="w", pady=(4, 0))
        row = ttk.Frame(box)
        row.pack(fill="x", pady=(6, 0))
        Label(row, text="Maps at once:").pack(side="left")
        most = max(4, lanes.processors())
        self.at_once_box = ttk.Combobox(row, textvariable=self.at_once, state="readonly", width=12, values=[AUTOMATIC] + [
            str(n) for n in range(1, most + 1) if n <= 8 or n % 4 == 0])
        self.at_once_box.pack(side="left", padx=(6, 10))
        self.at_once_box.bind("<<ComboboxSelected>>", lambda e: self.refresh())
        self.at_once_label = Label(row, text="", style="Hint.TLabel")
        self.at_once_label.pack(side="left")
        self.space_label = Label(box, text="", style="Hint.TLabel")
        self.space_label.pack(anchor="w", pady=(4, 0))

        # the run
        run = ttk.Frame(outer)
        run.pack(fill="x", pady=(12, 0))
        self.progress = ttk.Progressbar(run, maximum=1000)
        self.progress.pack(fill="x")
        self.status = Label(run, text="The whole game takes half an hour on a fast PC, a few hours on a slow "
                                          "one. Your PC can be used meanwhile.", style="Hint.TLabel")
        self.status.pack(anchor="w", pady=(4, 0))
        buttons = ttk.Frame(outer)
        buttons.pack(fill="x", pady=(10, 0))
        self.convert_button = ttk.Button(buttons, text="Convert", style="Accent.TButton", command=self.start)
        self.convert_button.pack(side="right")
        self.stop_button = ttk.Button(buttons, text="Stop", command=self.stop, state="disabled")
        self.stop_button.pack(side="right", padx=(0, 8))
        self.open_button = ttk.Button(buttons, text="Show the result", command=self.show_result, state="disabled")
        self.open_button.pack(side="right", padx=(0, 8))
        self.log_button = ttk.Button(buttons, text="Show the log", command=self.toggle_log)
        self.log_button.pack(side="left")
        Label(buttons, text=f"version {VERSION}", style="Hint.TLabel").pack(side="left", padx=(10, 0))
        self.log_frame = ttk.Frame(outer)
        self.log_text = tk.Text(self.log_frame, height=10, wrap="word", state="disabled", relief="flat",
                                font=("Consolas", 9) if sys.platform == "win32" else ("monospace", 9))
        scroll = ttk.Scrollbar(self.log_frame, command=self.log_text.yview)
        self.log_text.configure(yscrollcommand=scroll.set)
        scroll.pack(side="right", fill="y")
        self.log_text.pack(side="left", fill="both", expand=True)
        self.outputs = []

        for variable in (self.source, self.iso, self.folder, self.work):
            variable.trace_add("write", lambda *a: self.refresh())
        self.source.trace_add("write", lambda *a: self.check_source())
        if TkinterDnD is not None:
            try:
                root.drop_target_register(DND_FILES)
                root.dnd_bind("<<Drop>>", self.dropped)
            except (tk.TclError, AttributeError):
                pass
        root.protocol("WM_DELETE_WINDOW", self.close)
        self.check_source()
        self.refresh()
        root.after(100, self.poll)

    # --- look --------------------------------------------------------------------------------------------

    def _style(self):
        style = ttk.Style(self.root)
        try:
            import sv_ttk
            sv_ttk.set_theme("dark")
            self.dark = True
        except Exception:
            self.dark = False
            if "vista" in style.theme_names():
                style.theme_use("vista")
            elif "clam" in style.theme_names():
                style.theme_use("clam")
        base = ("Segoe UI", 10) if sys.platform == "win32" else ("TkDefaultFont", 10)
        style.configure("Title.TLabel", font=(base[0], 17, "bold"))
        style.configure("Sub.TLabel", font=(base[0], 10))
        style.configure("Section.TLabel", font=(base[0], 11, "bold"))
        TONES["Hint.TLabel"] = "#8a8f98" if self.dark else "#5a5f66"
        TONES["Good.TLabel"] = "#6cc070" if self.dark else "#1d7a2d"
        TONES["Bad.TLabel"] = "#ff7070" if self.dark else "#b3261e"
        for name, colour in TONES.items():
            style.configure(name, foreground=colour)

    def _section(self, parent, title):
        frame = ttk.Frame(parent)
        frame.pack(fill="x", pady=(8, 0))
        Label(frame, text=title, style="Section.TLabel").pack(anchor="w", pady=(0, 4))
        inner = ttk.Frame(frame, padding=(18, 0, 0, 0))
        inner.pack(fill="x")
        return inner

    # --- choices -----------------------------------------------------------------------------------------

    def cpu_mhz(self):
        return next((mhz for mhz, label in recipes.CPU_CHOICES if label == self.cpu.get()), 733)

    def choose_image(self):
        path = filedialog.askopenfilename(title="Your Halo 3 for Xbox 360 disc image",
                                          filetypes=[("Disc images", "*.iso *.ISO"), ("All files", "*.*")])
        if path:
            self.source.set(os.path.normpath(path))

    def choose_source_folder(self):
        path = filedialog.askdirectory(title="A folder with Halo 3's files (default.xex and maps)")
        if path:
            self.source.set(os.path.normpath(path))

    def choose_iso(self):
        path = filedialog.asksaveasfilename(title="Save the disc image as", defaultextension=".iso",
                                            initialfile=os.path.basename(self.iso.get() or "Halo 3 Xbox.iso"),
                                            filetypes=[("Disc images", "*.iso")])
        if path:
            self.iso.set(os.path.normpath(path))
            self.make_iso.set(True)

    def choose_folder(self):
        path = filedialog.askdirectory(title="The folder for the console's hard disk")
        if path:
            self.folder.set(os.path.normpath(path))
            self.make_folder.set(True)

    def choose_work(self):
        path = filedialog.askdirectory(title="The work folder (the converted maps are kept there)")
        if path:
            self.work.set(os.path.normpath(path))

    def dropped(self, event):
        paths = self.root.tk.splitlist(event.data)
        if paths:
            self.source.set(os.path.normpath(paths[0]))

    def check_source(self):
        path = self.source.get().strip().strip('"')
        self.disc = None
        if not path:
            self.source_status.configure(text="Choose your Halo 3 disc image (.iso), or drop it on this window.",
                                         style="Hint.TLabel")
            return
        try:
            disc = engine.disc_source.Disc(path)
            maps = [m for m in recipes.NAMES if disc.has(f"maps/{m}.map")]
            self.disc = disc
            self.source_status.configure(text=f"Halo 3 found ({len(maps)} of its {len(recipes.NAMES)} maps).",
                                         style="Good.TLabel")
            base = os.path.dirname(os.path.abspath(path))
            if not self.iso.get():
                self.iso.set(os.path.join(base, "Halo 3 Xbox.iso"))
            if not self.folder.get():
                self.folder.set(os.path.join(base, "Halo 3 Xbox"))
            if not self.work.get():
                self.work.set(os.path.join(base, "halo3-xbox-work"))
        except Exception as e:
            self.source_status.configure(text=str(e), style="Bad.TLabel")
        self.refresh()

    def job(self):
        return engine.Job(self.source.get().strip().strip('"'), console=self.console.get(), cpu=self.cpu_mhz(),
                          campaign=self.campaign.get(), multiplayer=self.multiplayer.get(),
                          iso=self.iso.get().strip() if self.make_iso.get() else None,
                          folder=self.folder.get().strip() if self.make_folder.get() else None,
                          work=self.work.get().strip() or None, keep_work=self.keep_work.get(),
                          at_once=self.chosen_count() or None)

    def chosen_count(self):
        """The maps at once that were chosen; 0 for automatic."""
        return int(self.at_once.get()) if self.at_once.get().isdigit() else 0

    def refresh(self):
        running = self.thread is not None
        is128 = self.console.get() == 128
        self.cpu_box.configure(state="readonly" if is128 and not running else "disabled")
        self.campaign_check.configure(state="disabled" if running else "normal")
        for entry, on in ((self.iso_entry, self.make_iso.get()), (self.folder_entry, self.make_folder.get())):
            # (the colour as well: sv_ttk draws a disabled entry's text as bright as an enabled one's)
            entry.configure(state="normal" if on else "disabled", foreground="" if on else TONES["Hint.TLabel"])
        self.at_once_box.configure(state="disabled" if running else "readonly")
        problem = self.problem()
        cores = lanes.processors()
        computer = f"This PC has {cores} processor{'s' if cores > 1 else ''}"
        if not running:
            self.at_once_label.configure(text=computer + ".")
        if self.disc is not None and not problem:
            job = self.job()
            count = engine.maps_at_once(job)
            if not running:
                self.at_once_label.configure(text=f"{computer}: " + (
                    (f"up to {count} maps at a time." if count > 1 else "one map at a time.") if not job.at_once else
                    "more at once are faster, but need more memory and disk space."))
            parts = []
            for folder, amount in engine.space_needed(job, self.disc, count).items():
                free = engine.free_bytes(folder)
                where = os.path.splitdrive(os.path.abspath(folder))[0] or folder
                parts.append(f"{amount / 2**30:.1f} GB on {where}" +
                             (f" (has {free / 2**30:.0f} GB)" if free is not None else ""))
            self.space_label.configure(text=f"{len(job.maps())} maps. Needs about " + ", ".join(parts) + ".",
                                       style="Hint.TLabel")
        elif problem:
            self.space_label.configure(text=problem, style="Hint.TLabel")
        self.convert_button.configure(state="disabled" if running or problem else "normal")

    def problem(self):
        if self.disc is None:
            return "Choose your Halo 3 disc first."
        if not self.make_iso.get() and not self.make_folder.get():
            return "Choose a disc image, a hard-disk folder, or both."
        if self.make_iso.get() and not self.iso.get().strip():
            return "Choose where the disc image goes."
        if self.make_folder.get() and not self.folder.get().strip():
            return "Choose where the hard-disk folder goes."
        if not self.campaign.get() and not self.multiplayer.get():
            return "Tick the campaign, multiplayer or both."
        return None

    # --- the run -----------------------------------------------------------------------------------------

    def start(self):
        job = self.job()
        if job.iso and os.path.exists(job.iso):
            if not messagebox.askyesno(TITLE, f"{job.iso} is already there. Replace it?"):
                return
        save_settings({"source": self.source.get(), "console": self.console.get(), "cpu": self.cpu_mhz(),
                       "campaign": self.campaign.get(), "multiplayer": self.multiplayer.get(),
                       "make_iso": self.make_iso.get(), "iso": self.iso.get(), "make_folder": self.make_folder.get(),
                       "folder": self.folder.get(), "work": self.work.get(), "keep_work": self.keep_work.get(),
                       "at_once": self.chosen_count()})
        self.outputs = []
        self.open_button.configure(state="disabled")
        self.progress.configure(value=0)
        self.converter = engine.Converter(job, lambda event, **fields: self.events.put((event, fields)))
        self.thread = threading.Thread(target=self.converter.run, daemon=True)
        self.thread.start()
        self.stop_button.configure(state="normal")
        self.step_text = "Starting"
        self.refresh()

    def stop(self):
        if self.converter is not None:
            self.stop_button.configure(state="disabled")
            self.status.configure(text="Stopping...")
            self.converter.cancel()

    def close(self):
        if self.thread is not None:
            if not messagebox.askyesno(TITLE, "The conversion is still running. Stop it and close?"):
                return
            self.converter.cancel()
            self.thread.join(timeout=15)
        self.root.destroy()

    def poll(self):
        try:
            while True:
                event, fields = self.events.get_nowait()
                self.handle(event, fields)
        except queue.Empty:
            pass
        if self.thread is not None and not self.thread.is_alive() and self.events.empty():
            self.thread = None
            self.converter = None
            self.stop_button.configure(state="disabled")
            self.refresh()
        self.root.after(150, self.poll)

    def handle(self, event, fields):
        if event == "log":
            self.append_log(fields["text"])
        elif event == "step":
            count = fields["count"]
            self.step_text = fields["text"] + (f"  ({fields['index']} of {count} done)" if count else "")
            self.status.configure(text=self.step_text, style="TLabel")
            self.append_log("== " + fields["text"])
        elif event == "progress":
            self.progress.configure(value=int(fields["fraction"] * 1000))
            left = fields["seconds_left"]
            self.status.configure(text=f"{fields['fraction'] * 100:.0f}%, about {engine.format_seconds(left)} left"
                                       f"   -   {self.step_text}", style="TLabel")
        elif event == "done":
            self.outputs = fields["outputs"]
            self.progress.configure(value=1000)
            text = f"Done in {engine.format_seconds(fields['seconds'])}."
            self.status.configure(text=text + " " + "  ".join(self.outputs), style="Good.TLabel")
            self.open_button.configure(state="normal")
            self.append_log(text)
            messagebox.showinfo(TITLE, text + "\n\n" + "\n".join(self.outputs) +
                                "\n\nThe disc image plays in xemu or burns to a DVD; the folder goes to the console's "
                                "hard disk (for example E:\\Games\\Halo 3) by FTP.")
        elif event == "failed":
            self.status.configure(text=fields["message"].splitlines()[0], style="Bad.TLabel")
            self.append_log(fields["message"])
            messagebox.showerror(TITLE, fields["message"])

    def append_log(self, text):
        self.log_text.configure(state="normal")
        self.log_text.insert("end", text.rstrip() + "\n")
        self.log_text.see("end")
        self.log_text.configure(state="disabled")

    def toggle_log(self):
        if self.log_frame.winfo_ismapped():
            self.log_frame.pack_forget()
            self.log_button.configure(text="Show the log")
        else:
            self.log_frame.pack(fill="both", expand=True, pady=(8, 0))
            self.log_button.configure(text="Hide the log")

    def show_result(self):
        if self.outputs:
            open_in_file_manager(self.outputs[0])


def make_root():
    global TkinterDnD
    if TkinterDnD is not None:
        try:
            return TkinterDnD.Tk()
        except Exception:      # (tkdnd's library did not load: no drag and drop)
            TkinterDnD = None
    return tk.Tk()


def selftest(out_path, source=None):
    """(converter_main.py --selftest) The window built but never shown, a disc checked, the result written."""
    lines = []
    try:
        root = make_root()
        root.withdraw()
        app = App(root)
        lines.append(f"window: ok (drag and drop {'on' if TkinterDnD is not None else 'off'}, "
                     f"theme {'sv_ttk' if app.dark else ttk.Style(root).theme_use()})")
        if source:
            app.source.set(source)
            root.update()
            lines.append("source: " + app.source_status.cget("text"))
            lines.append("space: " + app.space_label.cget("text"))
            lines.append("maps at once: " + app.at_once_label.cget("text"))
        root.destroy()
    except Exception:
        import traceback
        lines.append(traceback.format_exc())
    with open(out_path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")


def main():
    if sys.platform == "win32":
        try:
            import ctypes
            ctypes.windll.shcore.SetProcessDpiAwareness(1)
        except Exception:
            pass
    root = make_root()
    App(root)
    root.mainloop()
