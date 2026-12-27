"""Edit the desktop's saved acoustic transfer schedules."""
import tkinter as tk
from tkinter import messagebox, ttk

from protocol import DEFAULT_PRESETS, Preset


class PresetEditor:
    def __init__(self, parent, presets, selected, save_preset, remove_preset):
        self.presets = presets
        self.save_preset = save_preset
        self.remove_preset = remove_preset
        self.window = tk.Toplevel(parent)
        self.window.withdraw()
        self.window.title("Edit acoustic presets")
        self.window.configure(background=ttk.Style(self.window).lookup("TFrame","background"))
        if parent.winfo_viewable():
            self.window.transient(parent)
        self.window.resizable(False, False)
        self.window.bind("<Escape>", lambda _: self.window.destroy())

        self.selected = tk.StringVar(self.window)
        self.name = tk.StringVar(self.window)
        self.short = tk.StringVar(self.window)
        self.data = tk.StringVar(self.window)
        self.gap = tk.StringVar(self.window)
        self.repair = tk.BooleanVar(self.window)
        self.error = tk.StringVar(self.window)
        self.original = None

        body = ttk.Frame(self.window, padding=18)
        body.grid()
        self.choices = ttk.Combobox(body, textvariable=self.selected, values=list(presets),
                                    width=28, state="readonly")
        self.choices.grid(row=0, column=0, sticky="ew", padx=(0, 8))
        self.choices.bind("<<ComboboxSelected>>", lambda _: self.load(self.selected.get()))
        ttk.Button(body, text="Duplicate…", command=self.duplicate).grid(row=0, column=1, sticky="e")

        form = ttk.Frame(body, padding=(0, 14, 0, 0))
        form.grid(row=1, columnspan=2, sticky="ew")
        form.columnconfigure(1, weight=1)
        self.name_entry = ttk.Entry(form, textvariable=self.name, width=28)
        for row, label, widget in (
            (0, "Name", self.name_entry),
            (1, "Short transfer copies", ttk.Spinbox(form, textvariable=self.short, from_=1, to=5, width=8)),
            (2, "Copies per data chunk", ttk.Spinbox(form, textvariable=self.data, from_=1, to=3, width=8)),
            (3, "Extra frame gap (ms)", ttk.Spinbox(form, textvariable=self.gap, from_=0, to=5000,
                                                  increment=50, width=8)),
        ):
            ttk.Label(form, text=label).grid(row=row, column=0, sticky="w", padx=(0, 20), pady=4)
            widget.grid(row=row, column=1, sticky="ew" if row == 0 else "w", pady=4)
        ttk.Checkbutton(form, text="Repair packets",
                        variable=self.repair).grid(row=4, columnspan=2, sticky="w", pady=7)
        ttk.Label(form, textvariable=self.error, style="Error.TLabel", wraplength=385).grid(
            row=5, columnspan=2, sticky="w")

        buttons = ttk.Frame(body)
        buttons.grid(row=2, columnspan=2, sticky="ew", pady=(12, 0))
        self.reset = ttk.Button(buttons, text="Reset defaults", command=self.reset_form)
        self.reset.pack(side="left")
        self.remove = ttk.Button(buttons, text="Remove", command=self.delete)
        self.remove.pack(side="left", padx=4)
        ttk.Button(buttons, text="Cancel", command=self.window.destroy).pack(side="right")
        ttk.Button(buttons, text="Save and use", command=self.save, style="Primary.TButton").pack(side="right", padx=6)
        self.load(selected)
        parent.update_idletasks()
        self.window.update_idletasks()
        x = parent.winfo_rootx() + (parent.winfo_width() - self.window.winfo_reqwidth()) // 2
        y = parent.winfo_rooty() + (parent.winfo_height() - self.window.winfo_reqheight()) // 2
        self.window.geometry(f"+{x}+{y}")
        self.window.deiconify()

    def fill(self, preset):
        self.name.set(preset.name)
        self.mode = preset.mode
        self.short.set(str(preset.short_copies))
        self.data.set(str(preset.data_copies))
        self.gap.set(str(preset.gap_ms))
        self.repair.set(preset.repair)
        self.error.set("")

    def load(self, name):
        self.original = name
        self.selected.set(name)
        self.fill(self.presets[name])
        self.enable_fields()

    def enable_fields(self):
        builtin = self.original in DEFAULT_PRESETS
        self.name_entry.configure(state="readonly" if builtin else "normal")
        self.reset.configure(state="normal" if builtin else "disabled")
        self.remove.configure(state="normal" if self.original and not builtin else "disabled")

    def reset_form(self):
        self.fill(DEFAULT_PRESETS[self.original])

    def duplicate(self):
        if self.original is not None:
            self.original = None
            self.selected.set("")
            self.enable_fields()
            self.name.set("")
            self.error.set("")
            self.name_entry.focus_set()

    def save(self):
        name = self.name.get().strip()
        if name != self.original and any(name.casefold() == key.casefold() for key in self.presets):
            self.error.set("A preset with that name already exists.")
            return
        try:
            short, data, gap = (int(value.get()) for value in (self.short, self.data, self.gap))
        except ValueError:
            self.error.set("Enter whole numbers for copies and the frame gap.")
            return
        try:
            preset = Preset(name, self.mode, short, data, self.repair.get(), gap)
        except ValueError as exc:
            self.error.set(str(exc))
            return
        self.save_preset(self.original, preset)
        self.window.destroy()

    def delete(self):
        if messagebox.askyesno("Remove preset", f'Remove “{self.original}”?', parent=self.window):
            self.remove_preset(self.original)
            self.window.destroy()
