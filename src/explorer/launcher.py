"""Optional desktop input window, embedded in svlens and run with python3 -I."""

import codecs
import os
import shlex
import subprocess
import sys
from pathlib import Path
from queue import Empty, Queue
from threading import Thread

EXAMPLE = "svlens all --top top -F sources.f --conn-format html --cdc-format html -o reports"


def command(binary, mode, inputs, top, output, sgdc, extended, rtl_context=False):
    if not any(flag != "-I" for flag, _ in inputs):
        raise ValueError("Add RTL files or a filelist.")
    if not top.strip():
        raise ValueError("Enter the top module name.")
    if not output.strip():
        raise ValueError("Choose an output folder.")
    args = [binary, mode, "--gui", "--top", top.strip(), "-o", output]
    if rtl_context:
        args.append("--rtl-context")
    args += ["--conn-format", "html", "--cdc-format", "html"] if mode == "all" else ["--format", "html"]
    if mode != "conn":
        prefix = "--cdc-" if mode == "all" else "--"
        if sgdc:
            if not Path(sgdc).is_file():
                raise ValueError(f"Cannot find SGDC file {sgdc}")
            args += [prefix + "sgdc", sgdc]
        if extended:
            args.append(prefix + "extended-checks")
    for flag, name in inputs:
        path = Path(name)
        if not (path.is_dir() if flag == "-I" else path.is_file()):
            raise ValueError(f"Cannot find {name}")
        if flag:
            args.append(flag)
        args.append(str(path.absolute()))
    return args


def status(code):
    if code == 0:
        return True, "Complete"
    if 0 < code < 255:
        return True, f"Complete with findings  ·  Exit {code}"
    return False, f"Analysis failed  ·  Exit {code}"


def start(args, events):
    child = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, shell=False)

    def read_log():
        # Only the main thread can update Tk. Keep memory bounded on large runs.
        decoder = codecs.getincrementaldecoder("utf-8")("replace")
        assert child.stdout is not None
        with child.stdout as stream:
            while block := os.read(stream.fileno(), 32768):
                events.put(decoder.decode(block))
            if tail := decoder.decode(b"", final=True):
                events.put(tail)
        events.put(child.wait())

    Thread(target=read_log, daemon=True).start()
    return child


def window(root, binary):
    import tkinter as tk
    from tkinter import filedialog

    base, field, line = "#111b28", "#0c131d", "#314052"
    ink, muted, accent, error = "#e4edf6", "#a8bbd0", "#63dfc2", "#ff8379"
    root.title("svlens  /  New analysis")
    root.configure(bg=base, padx=22, pady=18)
    root.columnconfigure(1, weight=1)
    root.rowconfigure(3, weight=1)
    root.rowconfigure(9, weight=2)
    mode = tk.StringVar(root, "all")
    extended = tk.BooleanVar(root)
    rtl_context = tk.BooleanVar(root)
    inputs = []
    events = Queue(maxsize=8)
    child = None

    def row(index):
        frame = tk.Frame(root, bg=base)
        frame.grid(row=index, column=0, columnspan=3, sticky="ew", pady=6)
        return frame

    def button(parent, name, action, primary=False):
        return tk.Button(parent, text=name, command=action, padx=12, pady=5, relief="flat",
                         bg=accent if primary else "#213247", fg=field if primary else ink,
                         activebackground="#98eddc", activeforeground=field, highlightthickness=0)

    def entry(index, name, picker=None):
        tk.Label(root, text=name, bg=base, fg=muted).grid(row=index, column=0, sticky="w", padx=(0, 14))
        box = tk.Entry(root, bg=field, fg=ink, disabledbackground=base, insertbackground=ink, relief="flat",
                       highlightthickness=1, highlightbackground=line, highlightcolor=accent)
        box.grid(row=index, column=1, sticky="ew", ipady=6, pady=4)

        def browse(dialog):
            path = dialog(parent=root, title=name)
            if path:
                box.delete(0, "end")
                box.insert(0, path)
                box.xview_moveto(1)

        choose = None
        if picker:
            choose = button(root, "Browse", lambda: browse(picker))
            choose.grid(row=index, column=2, padx=(10, 0), sticky="ew")
        return box, choose

    def add(flag):
        if flag == "-I":
            paths = [filedialog.askdirectory(parent=root, title="Include folder", mustexist=True)]
        else:
            pattern = ("Filelists", "*.f *.flist") if flag else ("RTL files", "*.sv *.v *.svh *.vh")
            paths = filedialog.askopenfilenames(parent=root, title=pattern[0], filetypes=[pattern, ("All files", "*")])
        for path in paths:
            if path and (flag, path) not in inputs:
                inputs.append((flag, path))
                files.insert("end", f"  {flag or 'RTL':<4} {path}")
                files.see("end")

    def remove():
        for index in reversed(files.curselection()):
            inputs.pop(index)
            files.delete(index)

    def update_mode():
        state = "disabled" if mode.get() == "conn" else "normal"
        assert choose_sgdc is not None
        for control in (sgdc, choose_sgdc, checks):
            control.configure(state=state)

    def write(text, clear=False):
        log.configure(state="normal")
        if clear:
            log.delete("1.0", "end")
        log.insert("end", text)
        log.delete("1.0", "end - 100000 chars")
        log.see("end")
        log.configure(state="disabled")

    def poll():
        nonlocal child
        try:
            for _ in range(events.maxsize):
                value = events.get_nowait()
                if isinstance(value, int):
                    child = None
                    ok, message = status(value)
                    state_label.configure(text=message, fg=accent if ok else error)
                    run.configure(state="normal", text="Run again")
                    return
                write(value)
        except Empty:
            pass
        root.after(40, poll)

    def launch():
        nonlocal child
        if child is not None:
            return
        try:
            args = command(binary, mode.get(), inputs, top.get(), output.get(), sgdc.get(), extended.get(),
                           rtl_context=rtl_context.get())
            child = start(args, events)
        except (ValueError, OSError) as exc:
            state_label.configure(text="Cannot start analysis", fg=error)
            write(f"{exc}\n\nCLI example\n{EXAMPLE}", clear=True)
            return
        write(shlex.join(args) + "\n\n", clear=True)
        state_label.configure(text="Running analysis…", fg=accent)
        run.configure(state="disabled", text="Running…")
        poll()

    def close():
        if child is not None:
            child.terminate()
        root.destroy()

    header = row(0)
    tk.Label(header, text="svlens", bg=base, fg=accent, font=("Helvetica", 17, "bold")).pack(side="left")
    tk.Label(header, text="  /  New analysis", bg=base, fg=ink, font=("Helvetica", 14)).pack(side="left")
    analysis = row(1)
    choice = {"bg": base, "fg": ink, "selectcolor": "#204a51", "activebackground": line, "activeforeground": ink,
              "highlightthickness": 0, "padx": 8, "pady": 5}
    for key, name in (("all", "All"), ("conn", "Connectivity"), ("cdc", "CDC")):
        tk.Radiobutton(analysis, choice, text=name, variable=mode, value=key, command=update_mode).pack(side="left")
    checks = tk.Checkbutton(analysis, choice, text="Extended CDC checks", variable=extended)
    checks.pack(side="right")
    actions = row(2)
    for flag, label in (("", "Add RTL"), ("-F", "Filelist  -F"), ("-I", "Include  -I")):
        button(actions, label, lambda f=flag: add(f)).pack(side="left", padx=(0, 8))
    button(actions, "Remove selected", remove).pack(side="right")
    file_area = tk.Frame(root, bg=base)
    file_area.grid(row=3, column=0, columnspan=3, sticky="nsew", pady=(0, 10))
    files = tk.Listbox(file_area, selectmode="extended", height=5, width=85, font="TkFixedFont", exportselection=False,
                       bg=field, fg=ink, selectbackground="#204a51", relief="flat", highlightbackground=line)
    scroll = tk.Scrollbar(file_area, orient="horizontal", command=files.xview)
    files.configure(xscrollcommand=scroll.set)
    scroll.pack(side="bottom", fill="x")
    files.pack(fill="both", expand=True)
    top, _ = entry(4, "Top module")
    sgdc, choose_sgdc = entry(5, "CDC SGDC (optional)", filedialog.askopenfilename)
    output, _ = entry(6, "Output folder", filedialog.askdirectory)
    output.insert(0, "reports")
    context = row(7)
    tk.Checkbutton(context, choice, text="Include RTL excerpts in HTML", variable=rtl_context).pack(side="left")
    tk.Label(context, text="Review source before sharing reports.", bg=base, fg=muted).pack(side="left")
    footer = row(8)
    state_label = tk.Label(footer, text="Ready", bg=base, fg=muted)
    state_label.pack(side="left")
    run = button(footer, "Run analysis", launch, primary=True)
    run.pack(side="right")
    log = tk.Text(root, width=60, height=7, bg=field, fg=muted, wrap="char", padx=10, pady=8, relief="flat")
    log.grid(row=9, column=0, columnspan=3, sticky="nsew")
    write("Add source files in compile order and enter the top module.\nReports open in your browser.")
    root.protocol("WM_DELETE_WINDOW", close)
    # At high DPI the sharing warning needs more room. Only the file list and
    # log can shrink, so limit their combined height loss to one list.
    root.update_idletasks()
    controls = max(group.winfo_reqwidth() for group in (analysis, actions, context))
    root.minsize(max(660, controls + 2 * int(root["padx"])),
                 max(500, root.winfo_reqheight() - file_area.winfo_reqheight()))


def main():
    try:
        import tkinter as tk
    except ImportError as exc:
        print(f"svlens --gui requires Python with tkinter ({exc}).\nTry {EXAMPLE}", file=sys.stderr)
        return 255
    try:
        root = tk.Tk()
    except tk.TclError as exc:
        print(f"svlens --gui cannot open a window ({exc}).\nTry {EXAMPLE}", file=sys.stderr)
        return 255
    window(root, sys.argv[1])
    root.mainloop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
