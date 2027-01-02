"""The launcher is opened only by the player. No browser, updater or background service."""
# SPDX-License-Identifier: GPL-3.0-or-later
from queue import Empty, SimpleQueue
from threading import Thread
from pathlib import Path
from secrets import token_hex
from tempfile import TemporaryDirectory

from .gc_ports import PortPair

from .client import JUMP_BUTTONS, Profile, PROFILES, Unavailable, jump_settings, local_rules, offline_defaults
from .client import control_snapshot, valid_jump_tags

BG, BAR, BOX, WHITE, MUTED = "#080F20", "#0e1e3e", "#152b52", "#f4f9ff", "#b0c5e2"
MINT, SKY, SUN = "#36f2c1", "#62c9ff", "#ffbf62"
NAME = {"legacy": "Smash 4 Legacy", "vanilla": "Vanilla Smash 4"}
COPY = {
    "legacy": "Legacy saves and outfits  /  Melee movement and Legacy TE menus still in development",
    "vanilla": "Stock Wii U gameplay and presentation  /  No Legacy assists  /  Independent saves and settings",
}


JUMP_SCOPES = ("Stock", "After nair", "All aerials")

LANDING = {
    "Stock": None,
    "Auto · all aerials": "all",
    "Saved tags · all aerials": "tags",
    "Nair · auto / auto": "auto,auto",
    "Nair · manual / auto": "manual,auto",
    "Nair · auto / manual": "auto,manual",
    "Nair · manual / manual": "manual,manual",
}


def button_label(pair):
    first, second = pair.upper().split(",")
    return f"P1 {first} · P2 {second}"


JUMP_CHOICES = {button_label(pair): pair for pair in JUMP_BUTTONS}


def offline_controls(mode, settings=None):
    defaults = offline_defaults(mode)
    saved = settings or {}
    return ("Auto · all aerials" if defaults.get("auto_landing") else "Stock",
            mode == "legacy" and not saved.get("stock_buffer", False),
            saved.get("jump_windows", defaults.get("jump_windows")) if mode == "legacy" else None)


def run_action(obj, task, path, args, poll_pads, jump_windows=None, jump_tags=None, *,
               gc_ports=None, gc_check=False, jump_buttons=None, control_tags=None,
               auto_landing=False, dash=None, movement=None, neutral_landing=None, stock_buffer=False, aerial_window=False,
               run_speed=False, walk_speed=False, traction=False, air_drift=False, fall_speed=False, gravity=False,
               jump_momentum=False, tag_landing=False):
    """Use the captured fields for this action. Only Save persists them."""
    if control_tags is not None and (
            task != "local" or obj.mode != "legacy" or gc_check
            or not valid_jump_tags(control_tags) or not all(control_tags)
            or (jump_tags is not None and (not valid_jump_tags(jump_tags)
                                          or tuple(control_tags) != tuple(jump_tags)))):
        raise Unavailable("Use the same two tags in seat order for offline Legacy and turn off controller checks.")
    if tag_landing:
        if task != "local" or control_tags is None or not jump_tags or stock_buffer or not aerial_window:
            raise Unavailable("For saved landing, apply both maps and choose All aerials with matching tag buffers.")
        # The per-seat rule controls the native scope. The standalone
        # all-aerial switch is mutually exclusive with per-seat timing.
        aerial_window = False
    if jump_buttons is not None and task not in ("local", "save"):
        raise Unavailable("Jump button selection applies only to offline Legacy play.")
    if (type(gc_check) is not bool or (gc_check and gc_ports is None) or
            (gc_ports is not None and (task != "local" or not isinstance(gc_ports, PortPair)))):
        raise Unavailable("Select a calibrated pair of GameCube ports for offline play.")
    options = local_rules(obj.mode, dash=dash, movement=movement, neutral_landing=neutral_landing,
                          auto_landing=auto_landing, aerial_window=aerial_window, run_speed=run_speed, walk_speed=walk_speed,
                          traction=traction, air_drift=air_drift, fall_speed=fall_speed, gravity=gravity,
                          jump_momentum=jump_momentum)
    if options and task != "local":
        raise Unavailable("Movement and landing experiments require offline Legacy play.")
    if task == "save":
        source = jump_settings(obj.mode, jump_windows, jump_tags, jump_buttons)
        obj.configure(path, args[0], stock_buffer=stock_buffer, **source)
        return NAME[obj.mode] + " settings saved."
    if task == "connect":
        return obj.connect(*args)
    if task == "session":
        return obj.session(*args, synthetic_pads=poll_pads)
    if task == "local":
        pilot = jump_settings(obj.mode, jump_windows, jump_tags, jump_buttons)
        if control_tags is not None:
            pilot["control_tags"] = tuple(control_tags)
        if aerial_window and (stock_buffer or not pilot):
            raise Unavailable("Choose a pair of windows or tags for all-aerial jumps.")
        if tag_landing:
            pilot["tag_landing"] = True
        pilot.update(options)
        for key in ("dash", "movement"):
            if key in pilot:
                pilot[key] = Path(pilot[key])
        if not path:
            return "Select a WUA or title folder first."
        if gc_ports is None:
            return obj.play_local(Path(path), **pilot)
        # Stage exactly the inspected pair. Replacing the original file while
        # the launcher is open must not change which ports a player selected.
        with TemporaryDirectory(prefix="s4-pads-") as folder:
            pads = Path(folder) / "ports.txt"
            if pads.write_bytes(gc_ports.contents) != len(gc_ports.contents):
                raise Unavailable("Could not prepare both GameCube ports.")
            return obj.play_local(Path(path), gc_pads=pads, gc_check=gc_check, **pilot)
    if task == "boot":
        if not path:
            return "Select a WUA or title folder first."
        return obj.check_player(Path(path)) if getattr(obj, "player_build", None) else obj.boot(Path(path))
    if task == "rollback":
        return obj.rollback()
    raise ValueError("Unknown launcher action")


def open_launcher(initial):
    import tkinter as tk
    from tkinter import filedialog, messagebox
    root = tk.Tk()
    build = initial.player_build
    root.title("Smash 4 Legacy   /   Launcher" + ("   /   " + build if build else ""))
    root.configure(bg=BG)
    root.geometry("830x756")
    root.minsize(760, 726)
    root.option_add("*Font", "{Segoe UI} 10")
    mode = tk.StringVar(value=initial.mode)
    game = tk.StringVar()
    local = tk.StringVar()
    peer = tk.StringVar()
    slot = tk.IntVar(value=0)
    synthetic = tk.BooleanVar(value=False)
    jump_scope = tk.StringVar(value="Stock")
    jump_choice = tk.StringVar(value=button_label("x,x"))
    landing = tk.StringVar(value="Stock")
    startup = tk.BooleanVar(value=False)
    run_toggle = tk.BooleanVar(value=False)
    walk_toggle = tk.BooleanVar(value=False)
    grip_toggle = tk.BooleanVar(value=False)
    drift_toggle = tk.BooleanVar(value=False)
    fall_toggle = tk.BooleanVar(value=False)
    gravity_toggle = tk.BooleanVar(value=False)
    momentum_toggle = tk.BooleanVar(value=False)
    dash_path = None
    ports = None
    check_ports = False
    control_tags = None
    map_action_visible = False
    last_check = ""
    jump = [tk.StringVar(value="0"), tk.StringVar(value="0")]
    use_tags = tk.BooleanVar(value=False)
    tags = [tk.StringVar(), tk.StringVar()]
    invite = tk.StringVar()
    status = tk.StringVar()
    events = SimpleQueue()
    actions = []
    running = False

    def label(parent, txt, color=WHITE, size=10, bold=False, **kw):
        return tk.Label(parent, text=txt, bg=parent.cget("bg"), fg=color,
                        font=("Segoe UI", size, "bold" if bold else "normal"), **kw)

    def button(parent, txt, command, *, bg=BOX, fg=WHITE, **kw):
        btn = tk.Button(parent, text=txt, command=command, bg=bg, fg=fg,
                        activeforeground=BG, activebackground=SKY, padx=14, pady=7,
                        relief="flat", bd=0, cursor="hand2", font=("Segoe UI", 10, "bold"), **kw)
        actions.append(btn)
        return btn

    def row(parent, bg=None, **kw):
        box = tk.Frame(parent, bg=bg or parent.cget("bg"))
        box.pack(fill="x", **kw)
        return box

    def field(parent, var, width=24, **kw):
        return tk.Entry(parent, textvariable=var, width=width, bg=BG, fg=WHITE, relief="flat",
                        insertbackground=WHITE, selectbackground="#17558b", highlightthickness=1,
                        highlightbackground="#315281", highlightcolor=SKY, font=("Consolas", 11), **kw)

    def selected():
        return Profile(mode.get(), initial.storage, build)

    def show_source():
        if (use_tags.get() and control_tags is not None
                and tuple(v.get() for v in tags) != control_tags):
            use_tags.set(False)
            status.set("Clear maps first, select both buffer tags, then apply maps for those tags.")
            return
        manual.pack_forget()
        named.pack_forget()
        (named if use_tags.get() else manual).pack(side="left", fill="x", expand=True)

    def select_dash(path):
        nonlocal dash_path
        dash_path = Path(path) if path else None
        dash_button.config(text="Clear · " + dash_path.name[:15] if dash_path else "Movement file…")
        if not dash_path:
            for field in (startup, run_toggle, walk_toggle, grip_toggle, drift_toggle, fall_toggle, gravity_toggle,
                          momentum_toggle):
                field.set(False)
            movement_menu.pack_forget()
        elif not movement_menu.winfo_manager():
            movement_menu.pack(side="right", padx=6)

    def browse_dash():
        if dash_path:
            select_dash(None)
            return
        path = filedialog.askopenfilename(parent=root, title="Choose a prepared Legacy parameter file",
                                          filetypes=[("Prepared parameters", "*.txt"), ("All files", "*")])
        if path:
            select_dash(path)

    def controller_label():
        if ports is None:
            pad_menu.config(text="Button maps ▾" if control_tags else "Controllers ▾", fg=MINT if control_tags else SKY)
        else:
            p1, p2 = ports.ports
            tag = "Check" if check_ports else "Maps" if control_tags else "Play"
            pad_menu.config(text=f"GC {p1} + {p2} · {tag} ▾", fg=MINT)

    def edit_maps():
        if running or mode.get() != "legacy":
            return
        buffers = tuple(v.get() for v in tags) if use_tags.get() else None
        if check_ports:
            status.set("Turn off GameCube checks before choosing saved button maps.")
            return
        if buffers and not control_tags and (not valid_jump_tags(buffers) or not all(buffers)):
            status.set("Enter both saved buffer tags first, or turn off Use tag buffers.")
            return
        dialog = tk.Toplevel(root)
        dialog.title("Saved button maps")
        dialog.transient(root)
        dialog.configure(bg=BAR)
        panel = tk.Frame(dialog, bg=BAR)
        panel.pack(fill="both", expand=True, padx=20, pady=18)
        label(panel, "Offline Legacy", MINT, 13, True).pack(anchor="w")
        label(panel, "For saved buffers, use the same tags in the same order.\n"
                     "Switching profiles or closing the launcher clears this choice.",
              MUTED, justify="left").pack(anchor="w", pady=(4, 10))
        names = [tk.StringVar(value=name) for name in (control_tags or buffers or ("", ""))]
        entries = []
        for i, name in enumerate(names, 1):
            line = row(panel, pady=4)
            label(line, f"P{i} tag", WHITE, 10, True).pack(side="left", padx=(0, 10))
            entry = field(line, name, exportselection=False)
            entry.pack(side="left", fill="x", expand=True, ipady=5)
            entries.append(entry)
        issue = tk.StringVar()
        label(panel, "", SUN, textvariable=issue, wraplength=370, justify="left").pack(anchor="w", pady=6)

        def dismiss():
            for name in names:
                name.set("")
            dialog.destroy()

        def commit(pair):
            nonlocal control_tags
            control_tags = pair
            controller_label()
            status.set("Both saved button maps selected for offline Legacy." if pair else "Saved button maps cleared.")
            dismiss()

        def apply_maps():
            pair = tuple(name.get() for name in names)
            if not valid_jump_tags(pair) or not all(pair):
                issue.set("Enter two different saved tags. The name rules is reserved.")
                return
            if buffers and pair != buffers:
                issue.set("Match both buffer tags in seat order, or turn off Use tag buffers.")
                return
            try:
                # Preview validity only. The worker resolves both files again at launch.
                control_snapshot(selected().directory, pair)
            except Unavailable as exc:
                issue.set(str(exc))
                return
            except OSError:
                issue.set("Could not read saved controls. Check the Legacy profile.")
                return
            commit(pair)

        line = row(panel)
        for text, action in (("Apply maps", apply_maps), ("Cancel", dismiss), ("Clear maps", lambda: commit(None))):
            primary = action is apply_maps
            tk.Button(line, text=text, command=action, bg=MINT if primary else BOX, fg=BG if primary else WHITE,
                      activebackground=SKY, activeforeground=BG, relief="flat", padx=10, pady=6).pack(
                          side="left" if text == "Clear maps" else "right", padx=3)
        dialog.protocol("WM_DELETE_WINDOW", dismiss)
        dialog.bind("<Escape>", lambda event: dismiss())
        dialog.bind("<Return>", lambda event: apply_maps())
        dialog.wait_visibility()
        dialog.grab_set()
        entries[0].focus_set()

    def set_ports(pair=None, check=False):
        nonlocal ports, check_ports, last_check, control_tags
        ports, check_ports, last_check = pair, check, ""
        port_options.entryconfigure("View last check…", state="disabled")
        if pair is None:
            control_tags = None
            status.set("Default offline controls selected.")
        else:
            p1, p2 = pair.ports
            status.set(f"Offline GameCube · P1 on port {p1} · P2 on port {p2}. "
                       + ("View totals from the GC menu after play." if check else "Input check off."))
        controller_label()

    def browse_ports(check):
        if check and control_tags:
            status.set("Clear saved button maps in Controllers before a GameCube check.")
            return
        path = filedialog.askopenfilename(parent=root, title="Choose two calibrated GameCube ports",
                                          filetypes=[("Calibration", "*.txt"), ("All files", "*")])
        if path:
            try:
                pair = PortPair.read(Path(path))
            except (OSError, ValueError):
                status.set("Could not load both ports. Check the calibration file. Controls unchanged.")
                return
            set_ports(pair, check)

    def choose(which):
        nonlocal map_action_visible
        if running:
            return
        mode.set(which)
        if which == "legacy" and not map_action_visible:
            port_options.add_command(label="Saved button maps…", command=edit_maps)
        elif which != "legacy" and map_action_visible:
            port_options.delete("Saved button maps…")
        map_action_visible = which == "legacy"
        set_ports()
        for name, btn in choices.items():
            btn.config(bg=(MINT if name == "legacy" else SKY) if name == which else BOX,
                       fg=BG if name == which else WHITE, text=("✓   " if name == which else "") + NAME[name])
        caption.config(text=COPY[which])
        jump_scope.set("Stock")
        jump_choice.set(button_label("x,x"))
        landing.set("Stock")
        select_dash(None)
        use_tags.set(False)
        for value, name in zip(jump, tags):
            value.set("0")
            name.set("")
        show_source()
        if which == "legacy":
            options.pack(fill="x", before=card)
        else:
            options.pack_forget()
        for val in (peer, invite):
            val.set("")
        slot.set(0)
        synthetic.set(False)
        game.set("")
        local.set("51420")
        try:
            values = selected().settings()
            choice, enabled, windows = offline_controls(which, values)
            jump_scope.set("After nair" if enabled else "Stock")
            jump_choice.set(button_label(values.get("jump_buttons", "x,x")))
            landing.set(choice)
            game.set(values.get("game", ""))
            local.set(str(values.get("port", 51420)))
            for value, saved in zip(jump, (windows or "0,0").split(",")):
                value.set(saved)
            if "jump_tags" in values:
                use_tags.set(True)
                for name, saved in zip(tags, values["jump_tags"]):
                    name.set(saved)
                show_source()
            status.set(NAME[which] + " selected. Only peers using the same mode can connect.")
        except (OSError, Unavailable) as exc:
            status.set(str(exc))

    def finish():
        nonlocal running, last_check
        try:
            message, checked = events.get_nowait()
        except Empty:
            root.after(180, finish)
            return
        running = False
        for btn in actions:
            btn.config(state="normal")
        if checked:
            last_check = message
            port_options.entryconfigure("View last check…", state="normal")
            status.set("GameCube report ready. Choose View last check from the GC menu.")
        else:
            status.set(message)

    def start(task):
        nonlocal running, last_check
        if running:
            return
        # Read all Tk variables on the UI thread. A pending check uses one profile.
        obj, path = selected(), game.get().strip()
        args = (local.get(), peer.get(), slot.get(), invite.get())
        poll_pads = synthetic.get()
        local_ports = ports if task == "local" else None
        maps = control_tags if task == "local" and obj.mode == "legacy" else None
        checking = local_ports is not None and check_ports
        if checking:
            last_check = ""
            port_options.entryconfigure("View last check…", state="disabled")
        scope = jump_scope.get() if obj.mode == "legacy" else "Stock"
        read_pilot = obj.mode == "legacy" and (task == "save" or (task == "local" and scope != "Stock"))
        stock_buffer = obj.mode == "legacy" and task == "save" and scope == "Stock"
        aerial_window = task == "local" and scope == "All aerials"
        windows = ",".join(v.get() for v in jump) if read_pilot and not use_tags.get() else None
        names = tuple(v.get() for v in tags) if read_pilot and use_tags.get() else None
        # Preserve the original settings and command when both seats use X.
        pair = JUMP_CHOICES[jump_choice.get()] if read_pilot else "x,x"
        buttons = None if pair == "x,x" else pair
        choice = LANDING[landing.get()] if task == "local" and obj.mode == "legacy" else None
        automatic = choice == "all"
        tagged = choice == "tags"
        neutral = None if automatic or tagged else choice
        dash = dash_path if task == "local" and obj.mode == "legacy" else None
        movement = dash if dash and startup.get() else None
        run_speed = bool(dash and run_toggle.get())
        walk_speed = bool(dash and walk_toggle.get())
        traction = bool(dash and grip_toggle.get())
        air_drift = bool(dash and drift_toggle.get())
        fall_speed = bool(dash and fall_toggle.get())
        gravity = bool(dash and gravity_toggle.get())
        jump_momentum = bool(dash and momentum_toggle.get())

        def worker():
            try:
                answer = run_action(obj, task, path, args, poll_pads, windows, names,
                                    control_tags=maps, tag_landing=tagged,
                                    gc_ports=local_ports, gc_check=checking, jump_buttons=buttons,
                                    auto_landing=automatic, dash=None if movement else dash,
                                    movement=movement, neutral_landing=neutral, stock_buffer=stock_buffer,
                                    aerial_window=aerial_window,
                                    run_speed=run_speed, walk_speed=walk_speed, traction=traction,
                                    air_drift=air_drift, fall_speed=fall_speed, gravity=gravity,
                                    jump_momentum=jump_momentum)
            except Exception as exc:
                # Always return control to the UI, including on path resolution
                # errors in the worker. No background access to Tk widgets.
                answer = str(exc) or type(exc).__name__
                events.put((answer, False))
            else:
                events.put((answer, checking and bool(path)))
        for btn in actions:
            btn.config(state="disabled")
        running = True
        pilots = []
        if maps:
            pilots.append("saved button maps")
        if local_ports is not None:
            p1, p2 = local_ports.ports
            pilots.append(f"GameCube P1 = {p1}, P2 = {p2}" + (" · check on" if checking else ""))
        if automatic:
            pilots.append("experimental auto landing")
        if tagged:
            pilots.append("all-aerial timing from both tags")
        if neutral:
            pilots.append("neutral air P1,P2 = " + neutral)
        if dash:
            pilots.append("dash + jump timing" if movement else "initial dash")
            if run_speed:
                pilots.append("run acceleration and speed")
            if walk_speed:
                pilots.append("walk acceleration and speed")
            if traction:
                pilots.append("ground friction")
            if air_drift:
                pilots.append("air drift")
            if fall_speed:
                pilots.append("terminal and fast-fall speeds")
            if jump_momentum:
                pilots.append("horizontal jump momentum")
            if gravity:
                pilots.append("gravity and jump heights")
        if aerial_window:
            pilots.append("all aerials")
        if task == "local" and read_pilot:
            pilots.append("jump filter " + button_label(pair))
        if names:
            pilots.append("loading tag buffers")
        elif windows:
            pilots.append(f"jump windows P1,P2 = {windows}")
        preview = "Offline · " + (" · ".join(pilots) if pilots else "stock rules")
        status.set(NAME[obj.mode] + "    /    " + {"connect": "Waiting for the other player…", "boot": "Checking native startup…",
                                                 "session": "Synchronizing synthetic inputs and testing a rematch…",
                                                 "local": preview,
                                                 "save": "Saving…", "rollback": "Testing two local peers…"}[task])
        Thread(target=worker, daemon=False).start()
        root.after(180, finish)

    def browse(folder):
        path = (filedialog.askdirectory(parent=root, title="Extracted US game folder") if folder else
                filedialog.askopenfilename(parent=root, title="Select your game", filetypes=[("Wii U archive", "*.wua")]))
        if path:
            game.set(path)

    def close():
        if running:
            status.set("A check is running. Close the launcher once it finishes.")
        else:
            root.destroy()

    top = row(root, BAR)
    label(top, "///  SMASH 4", WHITE, 17, True).pack(side="left", padx=(24, 4), pady=11)
    label(top, "LEGACY", MINT, 17, True).pack(side="left")
    label(top, "DEVELOPMENT BUILD", SUN, 9, True).pack(side="right", padx=22)
    content = tk.Frame(root, bg=BG)
    content.pack(fill="both", expand=True, padx=24, pady=12)
    line = row(content)
    label(line, "Choose your game", WHITE, 17, True).pack(side="left")
    label(line, ("Player · " + (build if len(build) <= 18 else build[:16] + "…")) if build else "Legacy is the default", MINT, 10, True).pack(side="right")
    tabs = row(content, pady=8)
    choices = {}
    for index, key in enumerate(PROFILES):
        tabs.columnconfigure(index, weight=1, uniform="game")
        btn = button(tabs, NAME[key], lambda key=key: choose(key))
        btn.config(font=("Segoe UI", 14, "bold"), pady=10)
        btn.grid(row=0, column=index, sticky="ew", padx=(0, 5) if index == 0 else (5, 0))
        choices[key] = btn
    caption = label(content, "", MUTED, 10, wraplength=710, justify="left")
    caption.pack(anchor="w", pady=(0, 9))
    title = row(content)
    label(title, "Game files", WHITE, 13, True).pack(side="left")
    label(title, "One folder per profile for settings and saves", MUTED, 9).pack(side="right")
    pad_menu = tk.Menubutton(title, text="Controllers ▾", bg=BOX, fg=SKY, activebackground=BAR,
                             activeforeground=WHITE, padx=8, pady=2)
    port_options = tk.Menu(pad_menu, tearoff=False, bg=BOX, fg=WHITE, activebackground=MINT, activeforeground=BG)
    port_options.add_command(label="Default controls", command=set_ports)
    port_options.add_command(label="GameCube · choose ports…", command=lambda: browse_ports(False))
    port_options.add_command(label="GameCube · choose ports and check…", command=lambda: browse_ports(True))
    port_options.add_separator()
    port_options.add_command(label="View last check…", state="disabled",
                             command=lambda: messagebox.showinfo("GameCube controller check", last_check, parent=root))
    pad_menu.configure(menu=port_options)
    pad_menu.pack(side="left", padx=12)
    actions.append(pad_menu)
    line = row(content, pady=7)
    field(line, game).pack(side="left", fill="x", expand=True, ipady=7, padx=(0, 8))
    button(line, "Folder", lambda: browse(True)).pack(side="left")
    button(line, "WUA", lambda: browse(False)).pack(side="left", padx=6)
    button(line, "Save", lambda: start("save")).pack(side="left")
    button(line, "Play offline", lambda: start("local"), bg=MINT, fg=BG).pack(side="left", padx=(8, 0))
    options = tk.Frame(content, bg=BG)
    auto_row = row(options)
    label(auto_row, "Landing · P1 / P2", SUN, 9).pack(side="left", padx=(0, 6))
    landing_select = tk.OptionMenu(auto_row, landing, *LANDING)
    landing_select.config(bg=BOX, fg=WHITE, activebackground=BAR, activeforeground=SUN,
                          highlightthickness=0, relief="flat", anchor="w", width=22)
    landing_select["menu"].config(bg=BOX, fg=WHITE, activebackground=MINT, activeforeground=BG)
    landing_select.pack(side="left")
    actions.append(landing_select)
    movement_menu = tk.Menubutton(auto_row, text="Movement options ▾", bg=BOX, fg=SUN,
                                  activebackground=BAR, activeforeground=WHITE, padx=8, pady=4)
    choices_menu = tk.Menu(movement_menu, tearoff=False, bg=BOX, fg=WHITE,
                           activebackground=MINT, activeforeground=BG)
    movement_menu.configure(menu=choices_menu)
    for name, state in (("Jump timing", startup), ("Run speed", run_toggle),
                        ("Walk speed", walk_toggle), ("Traction", grip_toggle),
                        ("Air drift", drift_toggle), ("Fall speeds", fall_toggle),
                        ("Gravity and jump heights", gravity_toggle), ("Jump momentum", momentum_toggle)):
        choices_menu.add_checkbutton(label=name, variable=state)
    actions.append(movement_menu)
    dash_button = button(auto_row, "Movement file…", browse_dash, fg=SUN)
    dash_button.config(padx=8, pady=3)
    dash_button.pack(side="right")
    jumps = row(options)
    label(jumps, "Jump", MINT, 9).pack(side="left", padx=(0, 4))
    scope_select = tk.OptionMenu(jumps, jump_scope, *JUMP_SCOPES)
    scope_select.config(bg=BOX, fg=WHITE, activebackground=BAR, activeforeground=MINT,
                        highlightthickness=0, relief="flat", anchor="w", width=11)
    scope_select["menu"].config(bg=BOX, fg=WHITE, activebackground=MINT, activeforeground=BG)
    scope_select.pack(side="left")
    actions.append(scope_select)
    button_select = tk.OptionMenu(jumps, jump_choice, *JUMP_CHOICES, command=lambda choice: status.set(
        f"{choice}   Each button must already jump in-game. The timing filter leaves bindings unchanged."))
    button_select.config(bg=BOX, fg=WHITE, activebackground=BAR, activeforeground=MINT,
                         highlightthickness=0, relief="flat", anchor="w")
    button_select["menu"].config(bg=BOX, fg=WHITE, activebackground=MINT, activeforeground=BG)
    button_select.pack(side="left")
    actions.append(button_select)
    source = tk.Checkbutton(jumps, text="Use tag buffers", variable=use_tags, command=show_source,
                            bg=BG, fg=WHITE, activebackground=BG, activeforeground=MINT, selectcolor=BOX)
    source.pack(side="left", padx=(8, 0))
    actions.append(source)
    manual, named = tk.Frame(jumps, bg=BG), tk.Frame(jumps, bg=BG)
    for i, value in enumerate(jump, 1):
        label(manual, f"P{i}", WHITE, 10, True).pack(side="left", padx=(8, 3))
        control = tk.Spinbox(manual, from_=0, to=10, textvariable=value, width=3,
                             bg=BOX, fg=WHITE, buttonbackground=SKY, insertbackground=WHITE)
        control.pack(side="left")
        actions.append(control)
        label(named, f"P{i}", WHITE, 10, True).pack(side="left", padx=(8, 3))
        tag = field(named, tags[i - 1], width=4)
        tag.pack(side="left", fill="x", expand=True)
        actions.append(tag)
    label(manual, "Early ticks", MUTED, 9).pack(side="left", padx=8)
    label(named, "Blank = guest", MUTED, 9).pack(side="left", padx=(5, 0))
    card = row(content, BAR, pady=9)
    panel = tk.Frame(card, bg=BAR)
    panel.pack(fill="x", padx=15, pady=11)
    line = row(panel)
    label(line, "Direct Connect", WHITE, 15, True).pack(side="left")
    label(line, "ROLLBACK  /  SIMULATION", SKY, 9, True).pack(side="right")
    label(panel, "Choose opposite slots and share a private invite. Both players must choose the same test.",
          MUTED, 10, wraplength=680, justify="left").pack(anchor="w", pady=(1, 5))
    line = row(panel)
    for n in (0, 1):
        opt = tk.Radiobutton(line, text="P"+str(n+1), variable=slot, value=n, fg=WHITE, bg=BAR,
                             activebackground=BAR, activeforeground=MINT, selectcolor=BG)
        opt.pack(side="left")
        actions.append(opt)
    label(line, "Local port", MUTED).pack(side="left", padx=(12, 5))
    field(line, local, width=7).pack(side="left", ipady=6)
    label(line, "Peer IPv4:port", MUTED).pack(side="left", padx=(12, 5))
    field(line, peer).pack(side="left", fill="x", expand=True, ipady=6)
    line = row(panel, pady=8)
    field(line, invite).pack(side="left", fill="x", expand=True, ipady=7, padx=(0, 7))
    button(line, "New invite", lambda: invite.set(token_hex(32))).pack(side="left")
    button(line, "Check peer", lambda: start("connect"), bg=MINT, fg=BG).pack(side="left", padx=(7, 0))
    line = row(panel)
    button(line, "Test local rollback", lambda: start("rollback")).pack(side="left")
    button(line, "Check player" if build else "Check native boot", lambda: start("boot")).pack(side="left", padx=8)
    button(line, "Run peer simulation", lambda: start("session"), bg=SKY, fg=BG).pack(side="right")
    poll = tk.Checkbutton(line, text="Poll synthetic pads", variable=synthetic, fg=WHITE, bg=BAR,
                          activebackground=BAR, activeforeground=MINT, selectcolor=BG)
    poll.pack(side="right", padx=8)
    actions.append(poll)
    label(content, "Offline profiles have separate saves. Peer tests simulate inputs.", SUN, 10, True,
          anchor="w").pack(fill="x", pady=(4, 2))
    label(content, "", MINT, 10, textvariable=status, wraplength=686, justify="left", anchor="w").pack(fill="x")
    root.protocol("WM_DELETE_WINDOW", close)
    choose(initial.mode)
    root.mainloop()
