"""Windows desktop application for the underwater acoustic link."""
from dataclasses import replace
from datetime import datetime
import os
from pathlib import Path
import queue
import sys
import threading
import time
import tkinter as tk
from tkinter import filedialog, ttk
import warnings

from PIL import Image, ImageOps, ImageTk

import hangman
import protocol
import round_display
from preset_editor import PresetEditor
from transport import (
    LibraryStore, Job, Port, PRESETS, SessionLog, repair_plan, send, send_photo_with_repair, usb_ports,
)


LOCAL = Path(os.environ.get("LOCALAPPDATA",str(Path.home()))) / "Underwater Acoustic Communication System"
PANEL = "#1a1e1f"
SURFACE = "#24292a"
SCREEN_EDGE = "#3a4443"
TEXT = "#edf0ec"
SUBTLE = "#a6b0ab"
ACCENT = "#b8ddc2"
ACCENT_INK = "#1a2a21"
PREVIEW_DIAMETER = 220
LIBRARY_PAGE_SIZE = 4
LIBRARY_TILE_SIZE = 76
IDLE_CONNECTION = "Disconnected"


def hover_help(widget,message):
    tip=None

    def show(event):
        nonlocal tip
        if tip is not None:
            return
        tip=tk.Toplevel(widget)
        tip.overrideredirect(True)
        tip.attributes("-topmost",True)
        tip.geometry(f"+{widget.winfo_rootx()}+{widget.winfo_rooty()+widget.winfo_height()+4}")
        tk.Label(tip,text=message,justify="left",bg="#f1f0e8",fg="#222825",
                 padx=9,pady=6,relief="solid",borderwidth=1,font=("Segoe UI",9)).pack()

    def hide(event):
        nonlocal tip
        if tip is not None:
            tip.destroy()
            tip=None

    for event in ("<Enter>","<FocusIn>"):
        widget.bind(event,show,add="+")
    for event in ("<Leave>","<FocusOut>","<Destroy>"):
        widget.bind(event,hide,add="+")


class MessageEditor(tk.Text):
    """Validate a proposed edit before Tk adds it to the message or undo stack."""
    def __init__(self,parent,on_limit,**options):
        super().__init__(parent,**options)
        self.on_limit=on_limit
        self.widget_command=f"{self._w}:text"
        self.tk.call("rename",self._w,self.widget_command)
        self.tk.createcommand(self._w,self.dispatch)
        self.bind("<<Paste>>",self.paste)
        self.bind("<KeyPress>",self.replace_selected_key)

    def dispatch(self,operation,*args):
        if operation in ("insert","replace"):
            stop=2 if operation=="replace" else 1
            if len(args)>stop:
                parts=list(args)
                for i in range(stop,len(parts),2):
                    parts[i]=parts[i].replace("\r\n","\n").replace("\r","\n").replace("\t"," ")
                start=parts[0]
                if self.tk.call(self.widget_command,"compare",start,">","end-1c"):
                    start="end-1c"
                before=self.tk.call(self.widget_command,"get","1.0",start)
                after=self.tk.call(self.widget_command,"get",parts[stop-1],"end-1c")
                proposed=before+"".join(parts[stop::2])+after
                max_chars=(round_display.TEXT_COLUMNS+1)*round_display.TEXT_ROWS-1
                if len(proposed)>max_chars or len(round_display.text_lines(proposed))>round_display.TEXT_ROWS:
                    self.on_limit()
                    return ""
                args=parts
        return self.tk.call(self.widget_command,operation,*args)

    def paste(self,event):
        try:
            value=self.clipboard_get()
        except tk.TclError:
            return "break"
        selection=self.tag_ranges("sel")
        if selection:
            self.replace(*selection,value)
        else:
            self.insert("insert",value)
        return "break"

    def replace_selected_key(self,event):
        selection=self.tag_ranges("sel")
        if selection and (event.char.isprintable() or event.keysym in ("Return","KP_Enter")):
            value="\n" if event.keysym in ("Return","KP_Enter") else event.char
            self.replace(*selection,value)
            return "break"

    def destroy(self):
        self.tk.deletecommand(self._w)
        super().destroy()


class App:
    def __init__(self,root):
        self.root = root
        root.title("Underwater Acoustic Communication System")
        root.geometry("660x540")
        root.minsize(640,520)
        self.events = queue.Queue()
        self.store = LibraryStore(LOCAL/"history.sqlite")
        self.presets = self.store.load_presets()
        self.preset_editor = None
        self.log = SessionLog(lambda m:self.events.put(("error",m)))
        self.tx = self.rx = None
        self.source = self.last = None
        self.source_label = ""
        self.worker = None
        self.cancelable = False
        self.abort = threading.Event()
        self.after_prep = None
        self.prepared = {}
        self.image_refs = {}
        self.library_items = []
        self.library_page=0
        self.effect_phase = 0
        self.hangman_round = None
        self.log_file = None
        self.started_maintenance = 0
        self.verified_maintenance = 0
        self.closing = False
        self._variables()
        self._layout()
        self.refresh_ports()
        self.refresh_library()
        root.after(80,self.poll)
        root.after(round_display.EFFECT_FRAME_MS,self.animate_library)
        root.protocol("WM_DELETE_WINDOW",self.close)

    def _variables(self):
        V = tk.StringVar
        self.tx_port, self.rx_port = V(),V()
        saved_preset = self.store.setting("preset")
        self.preset = V(value=saved_preset if saved_preset in self.presets else PRESETS[0])
        self.connection = V(value=IDLE_CONNECTION)
        self.status = V()
        self.stats = V()
        mode = self.store.setting("photo_mode")
        quality = self.store.setting("photo_quality")
        self.choice = V(value=mode if mode in (round_display.QUICK,round_display.FULL) else round_display.QUICK)
        self.quality = V(value=quality if quality in round_display.QUALITIES else "Smaller file")
        self.photo_info = V()
        self.log_on = tk.BooleanVar()
        self.log_folder = V(value=self.store.setting("logs") or str(LOCAL/"logs"))
        self.progress = tk.DoubleVar()
        self.library_selection=tk.IntVar(value=-1)
        self.hangman_word = V()
        self.hangman_note = V()

    def _layout(self):
        self.root.columnconfigure(0,weight=1)
        self.root.rowconfigure(2,weight=1)
        style=ttk.Style(self.root)
        style.theme_use("clam")
        self.root.configure(bg=PANEL)
        style.configure(".",font=("Segoe UI",10),background=PANEL,foreground=TEXT)
        style.configure("TButton",padding=(9,4),background=SURFACE,bordercolor=SCREEN_EDGE,
                        lightcolor=SURFACE,darkcolor=SURFACE,focuscolor=ACCENT)
        style.map("TButton",background=[("active","#303a38")],foreground=[("disabled","#87928d")])
        style.configure("HangmanLetter.TButton",padding=(4,3))
        style.configure("Primary.TButton",font=("Segoe UI",10,"bold"),background=ACCENT,
                        foreground=ACCENT_INK,bordercolor=ACCENT,lightcolor=ACCENT,darkcolor=ACCENT)
        style.map("Primary.TButton",background=[("disabled",SURFACE),("active","#d0ecd6")],
                  foreground=[("disabled","#87928d")],bordercolor=[("disabled",SCREEN_EDGE)],
                  lightcolor=[("disabled",SURFACE)],darkcolor=[("disabled",SURFACE)])
        style.configure("TCombobox",padding=(4,3),background=SURFACE,fieldbackground=SURFACE,
                        bordercolor=SCREEN_EDGE,lightcolor=SURFACE,darkcolor=SURFACE,arrowcolor=SUBTLE)
        style.map("TCombobox",background=[("readonly",SURFACE)],fieldbackground=[("readonly",SURFACE)],
                  selectbackground=[("readonly",SURFACE)],selectforeground=[("readonly",TEXT)],
                  foreground=[("readonly",TEXT)],bordercolor=[("focus",ACCENT)])
        style.configure("TEntry",fieldbackground=SURFACE,bordercolor=SCREEN_EDGE,insertcolor=TEXT,
                        lightcolor=SURFACE,darkcolor=SURFACE)
        style.configure("TSpinbox",fieldbackground=SURFACE,background=SURFACE,bordercolor=SCREEN_EDGE,
                        lightcolor=SURFACE,darkcolor=SURFACE,insertcolor=TEXT,arrowcolor=SUBTLE)
        style.configure("TNotebook",background=PANEL,borderwidth=1,bordercolor=SCREEN_EDGE,
                        lightcolor=SCREEN_EDGE,darkcolor=SCREEN_EDGE,tabmargins=(0,0,0,0))
        style.configure("TNotebook.Tab",background=PANEL,foreground=SUBTLE,padding=(17,6),
                        bordercolor=SCREEN_EDGE,lightcolor=PANEL,darkcolor=PANEL,focuscolor=ACCENT)
        style.map("TNotebook.Tab",padding=[("selected",(17,6)),("!selected",(17,6))],
                  expand=[("selected",(0,0,0,0)),("!selected",(0,0,0,0))],
                  background=[("selected",SURFACE),("active","#2e3735")],
                  foreground=[("selected",ACCENT),("active",TEXT)])
        style.layout("Tile.TRadiobutton",style.layout("Toolbutton"))
        style.configure("Tile.TRadiobutton",padding=0,borderwidth=0,relief="flat",
                        background=PANEL,bordercolor=PANEL,lightcolor=PANEL,darkcolor=PANEL,
                        focuscolor=ACCENT,anchor="center")
        style.map("Tile.TRadiobutton",relief=[("selected","flat"),("!selected","flat")])
        style.layout("Log.Vertical.TScrollbar",[
            ("Vertical.Scrollbar.trough",{"sticky":"ns","children":[
                ("Vertical.Scrollbar.thumb",{"expand":True,"sticky":"nswe"})]})])
        style.configure("Log.Vertical.TScrollbar",background="#52605b",troughcolor=SURFACE,
                        arrowsize=7,borderwidth=0,gripcount=0,lightcolor="#52605b",darkcolor="#52605b")
        style.map("Log.Vertical.TScrollbar",background=[("active","#72817a")])
        style.configure("Horizontal.TProgressbar",background=ACCENT,troughcolor=SURFACE,
                        lightcolor=ACCENT,darkcolor=ACCENT)
        style.configure("Heading.TLabel",font=("Segoe UI",17,"bold"))
        style.configure("Preview.TLabel",font=("Segoe UI",10,"bold"))
        style.configure("Muted.TLabel",foreground=SUBTLE)
        style.configure("Error.TLabel",foreground="#f3a59c")
        style.configure("Card.TFrame",padding=8)
        style.configure("CardTitle.TLabel",font=("Segoe UI",10,"bold"))
        self.root.option_add("*TCombobox*Listbox.background",SURFACE)
        self.root.option_add("*TCombobox*Listbox.foreground",TEXT)
        self.root.option_add("*TCombobox*Listbox.selectBackground","#364741")

        top = ttk.Frame(self.root,padding=(14,8,14,4))
        top.grid(sticky="ew")
        ttk.Label(top,text="Underwater Acoustic Communication System",style="Heading.TLabel").pack(anchor="w")
        ports = ttk.Frame(top)
        ports.pack(fill="x",pady=(6,0))
        ttk.Label(ports,text="Transmitter").pack(side="left")
        self.tx_list = ttk.Combobox(ports,textvariable=self.tx_port,width=8,state="readonly")
        self.tx_list.pack(side="left",padx=(5,12))
        ttk.Label(ports,text="Receiver").pack(side="left")
        receiver_help=ttk.Label(ports,text="?",style="Preview.TLabel",cursor="hand2",takefocus=True)
        receiver_help.pack(side="left",padx=(4,0))
        hover_help(receiver_help,"Receiver USB is optional.")
        self.rx_list = ttk.Combobox(ports,textvariable=self.rx_port,width=8,state="readonly")
        self.rx_list.pack(side="left",padx=(5,10))
        self.connect_button = ttk.Button(ports,text="Connect",command=self.connect)
        self.connect_button.pack(side="right")
        self.refresh_button = ttk.Button(ports,text="Refresh ports",command=self.refresh_ports)
        self.refresh_button.pack(side="right",padx=(0,7))
        ttk.Label(self.root,textvariable=self.connection,padding=(14,1),
                  style="Muted.TLabel").grid(sticky="ew")

        self.tabs = ttk.Notebook(self.root)
        self.tabs.grid(sticky="nsew",padx=14,pady=6)
        self.image_tab = ttk.Frame(self.tabs,padding=10)
        self.text_tab = ttk.Frame(self.tabs,padding=10)
        self.library_tab = ttk.Frame(self.tabs,padding=10)
        self.hangman_tab = ttk.Frame(self.tabs,padding=10)
        self.diagnostics = ttk.Frame(self.tabs,padding=10)
        for page,label in ((self.image_tab,"Photo"),(self.text_tab,"Text"),
                           (self.library_tab,"Library"),(self.hangman_tab,"Hangman"),
                           (self.diagnostics,"Setup")):
            self.tabs.add(page,text=label)
        self.tabs.enable_traversal()
        self._image_layout()
        self._text_layout()
        self._library_layout()
        self._hangman_layout()
        self._diagnostics_layout()

        self.footer = ttk.Frame(self.root,padding=(14,2,14,8))
        self.footer.grid(row=3,column=0,sticky="ew")
        row = ttk.Frame(self.footer)
        row.pack(fill="x")
        row.columnconfigure(0,weight=1)
        ttk.Label(row,textvariable=self.status,wraplength=365).grid(row=0,column=0,sticky="w")
        self.send_button = ttk.Button(row,text="Send photo",command=self.start_send,
                                      style="Primary.TButton",width=13)
        self.send_button.grid(row=0,column=1,padx=(7,0))
        self.stop_button = ttk.Button(row,text="Stop",command=self.stop,width=7)
        self.stop_button.grid(row=0,column=2,padx=(7,0))
        row.rowconfigure(0,minsize=self.send_button.winfo_reqheight())
        self.progress_bar=ttk.Progressbar(self.footer,maximum=1,variable=self.progress)
        self.status.trace_add("write",self.sync_footer)
        self.tabs.bind("<<NotebookTabChanged>>",self.sync_actions)
        self.hangman_word.trace_add("write",lambda *_:self.sync_actions())
        self.root.bind("<KeyPress>",self.hangman_key,add="+")
        self.sync_actions()

    def _image_layout(self):
        self.image_tab.columnconfigure((0,1),weight=1,uniform="workspace")
        controls = ttk.Frame(self.image_tab,padding=(13,10,14,0))
        controls.grid(row=0,column=0,sticky="new")
        ttk.Button(controls,text="Open image…",command=self.open_image).pack(anchor="w")
        self.filename = ttk.Label(controls,wraplength=206,style="Muted.TLabel")
        self.photo_mode_label=ttk.Label(controls,text="Mode")
        self.photo_mode_label.pack(anchor="w",pady=(10,0))
        ttk.Combobox(controls,textvariable=self.choice,values=(round_display.QUICK,round_display.FULL),
                     width=17,state="readonly").pack(anchor="w",pady=(4,0))
        self.quality_controls = ttk.Frame(controls)
        ttk.Label(self.quality_controls,text="Compression").pack(anchor="w")
        ttk.Combobox(self.quality_controls,textvariable=self.quality,values=list(round_display.QUALITIES),
                     width=17,state="readonly").pack(anchor="w",pady=(4,0))
        self.photo_details = ttk.Label(controls,textvariable=self.photo_info,style="Muted.TLabel",
                                       justify="left",wraplength=206)
        self.photo_details.pack(anchor="w",pady=(12,0))
        if self.choice.get()==round_display.FULL:
            self.quality_controls.pack(anchor="w",pady=(10,0),before=self.photo_details)
        self.choice.trace_add("write",lambda *_:self.photo_mode_changed())
        self.quality.trace_add("write",lambda *_:self.photo_settings_changed())

        self.preview_column(self.image_tab,"photo")
        self.set_preview("photo",None)

    def preview_column(self,page,name):
        page.rowconfigure(0,weight=1)
        preview = ttk.Frame(page,padding=(4,0,8,0))
        preview.grid(row=0,column=1,sticky="nsew")
        preview.rowconfigure((0,2),weight=1,uniform="preview-margin")
        preview.columnconfigure(0,weight=1)
        ttk.Label(preview,text="Preview",style="Preview.TLabel").grid(row=0,column=0,sticky="s",pady=(0,5))
        self.image_refs[name+" widget"] = tk.Label(preview,bg=PANEL,borderwidth=0)
        self.image_refs[name+" widget"].grid(row=1,column=0)

    def photo_mode_changed(self):
        if self.choice.get() == round_display.FULL:
            self.quality_controls.pack(anchor="w",pady=(10,0),before=self.photo_details)
        else:
            self.quality_controls.pack_forget()
        self.photo_settings_changed()

    def photo_settings_changed(self):
        self.store.setting("photo_mode",self.choice.get())
        self.store.setting("photo_quality",self.quality.get())
        self.schedule_preview()

    def _text_layout(self):
        self.text_tab.columnconfigure((0,1),weight=1,uniform="workspace")
        editor = ttk.Frame(self.text_tab,padding=(4,10,8,0))
        editor.grid(row=0,column=0,sticky="new")
        ttk.Label(editor,text="Message",style="Preview.TLabel").pack()
        self.text_info = tk.StringVar()
        self.text = MessageEditor(
            editor,self.text_limit,height=round_display.TEXT_ROWS,width=round_display.TEXT_COLUMNS,
            wrap="char",font=("Consolas",12),bg=SURFACE,fg=TEXT,
            insertbackground=TEXT,padx=28,pady=12,relief="flat",undo=True,
            highlightthickness=1,highlightbackground=SCREEN_EDGE,highlightcolor=ACCENT)
        self.text.tag_configure("centered",justify="center")
        self.text.pack(pady=(7,6))
        ttk.Label(editor,textvariable=self.text_info,style="Muted.TLabel",
                  justify="center",wraplength=204).pack()
        self.text.bind("<<Modified>>",self.text_changed)

        self.preview_column(self.text_tab,"text")
        self.update_text()

    def text_changed(self,event):
        if self.text.edit_modified():
            self.text.edit_modified(False)
            self.update_text()
            self.sync_actions()

    def text_limit(self):
        self.text_info.set("Screen full. Shorten the message to add more.")

    def _library_layout(self):
        self.library_tab.columnconfigure((0,1),weight=1,uniform="workspace")
        controls=ttk.Frame(self.library_tab,padding=(12,10,12,0))
        controls.grid(row=0,column=0,sticky="new")
        self.library_grid=ttk.Frame(controls)
        self.library_grid.pack(anchor="center",pady=(0,6))
        self.library_grid.columnconfigure((0,1),minsize=107,uniform="tile")
        self.library_pager=ttk.Frame(controls)
        self.library_previous=ttk.Button(self.library_pager,text="Previous",command=lambda:self.change_library_page(-1))
        self.library_previous.pack(side="left")
        self.library_next=ttk.Button(self.library_pager,text="Next",command=lambda:self.change_library_page(1))
        self.library_next.pack(side="right")
        self.library_page_info=tk.StringVar()
        ttk.Label(self.library_pager,textvariable=self.library_page_info,style="Muted.TLabel").pack()
        self.library_info=tk.StringVar()
        self.library_details=ttk.Label(controls,textvariable=self.library_info,style="Muted.TLabel",
                                       justify="left",wraplength=206)
        self.library_details.pack(anchor="w",pady=(1,6))
        self.preview_column(self.library_tab,"library")
        lcd=self.image_refs["library widget"]
        lcd.configure(cursor="hand2",takefocus=True)
        lcd.bind("<Button-1>",self.library_changed)
        lcd.bind("<Return>",self.library_changed)
        self.set_preview("library",None)

    def selected_item(self):
        i=self.library_selection.get()
        if 0<=i<len(self.library_items):
            return self.library_items[i]
        return None

    def refresh_library(self):
        current=self.selected_item()
        preset=self.presets[self.preset.get()]
        self.library_items=[]
        for ident,name in protocol.EFFECT_NAMES.items():
            code=bytes((ident,))
            self.library_items.append(Job(0,name,protocol.EFFECT,0,0,0,0,code,code,preset))
        selected=0
        for i,item in enumerate(self.library_items):
            if current and item.encoded==current.encoded:
                selected=i
        self.library_selection.set(selected)
        self.library_page=selected//LIBRARY_PAGE_SIZE
        self.render_library_grid()
        self.library_changed()

    def render_library_grid(self):
        for tile in self.library_grid.winfo_children():
            tile.destroy()
        first=self.library_page*LIBRARY_PAGE_SIZE
        thumbs=[]
        for cell,item in enumerate(self.library_items[first:first+LIBRARY_PAGE_SIZE]):
            thumb=round_display.photo_preview(self.library_image(item),54)
            icons=[]
            for fill,outline in ((SURFACE,SCREEN_EDGE),("#334741",ACCENT),("#2e3734","#81968a")):
                square=Image.new("RGB",(LIBRARY_TILE_SIZE,LIBRARY_TILE_SIZE),fill)
                round_display.ImageDraw.Draw(square).rectangle(
                    (0,0,LIBRARY_TILE_SIZE-1,LIBRARY_TILE_SIZE-1),outline=outline)
                inset=(LIBRARY_TILE_SIZE-thumb.width)//2
                square.paste(thumb,(inset,inset),thumb)
                icons.append(ImageTk.PhotoImage(square,master=self.root))
            thumbs.extend(icons)
            name=item.label if len(item.label)<=18 else item.label[:17]+"…"
            holder=ttk.Frame(self.library_grid)
            holder.grid(row=cell//2,column=cell%2,pady=(0,9))
            tile=ttk.Radiobutton(holder,text=item.label,
                                 image=(icons[0],"selected",icons[1],"active",icons[2]),
                                 compound="image",
                                 variable=self.library_selection,value=first+cell,
                                 command=self.library_changed,style="Tile.TRadiobutton")
            tile.pack()
            caption=ttk.Label(holder,text=name,style="Muted.TLabel",cursor="hand2")
            caption.pack(pady=(3,0))
            caption.bind("<Button-1>",lambda event,button=tile:button.invoke())
            if name!=item.label:
                hover_help(tile,item.label)
        self.image_refs["library thumbnails"]=thumbs
        pages=(len(self.library_items)+LIBRARY_PAGE_SIZE-1)//LIBRARY_PAGE_SIZE
        if pages>1:
            self.library_pager.pack(fill="x",before=self.library_details,pady=(0,6))
            self.library_page_info.set(f"{self.library_page+1} / {pages}")
            self.library_previous.state(["!disabled" if self.library_page else "disabled"])
            self.library_next.state(["!disabled" if self.library_page+1<pages else "disabled"])
        else:
            self.library_pager.pack_forget()

    def change_library_page(self,step):
        page=self.library_page+step
        first=page*LIBRARY_PAGE_SIZE
        if not 0<=first<len(self.library_items):
            return
        self.library_page=page
        self.library_selection.set(first)
        self.render_library_grid()
        self.library_changed()

    def library_image(self,item,phase=0):
        return round_display.effect_image(item.encoded[0],phase)

    def library_changed(self,event=None):
        item=self.selected_item()
        self.effect_phase=0
        if item:
            job=replace(item,preset=self.presets[self.preset.get()])
            self.library_info.set(
                "Update the receiver firmware" if self.rx and self.rx.version<5 else
                f"About {self.photo_airtime(job)} to send")
            self.set_preview("library",self.library_image(item))
        else:
            self.library_info.set("")
            self.set_preview("library",None)
        self.sync_actions()

    def animate_library(self):
        if self.tabs.select()==str(self.library_tab):
            item=self.selected_item()
            if item and item.kind==protocol.EFFECT and item.encoded[0] in (1,2):
                self.effect_phase+=1
                self.set_preview("library",self.library_image(item,self.effect_phase))
        self.root.after(round_display.EFFECT_FRAME_MS,self.animate_library)

    def _hangman_layout(self):
        self.hangman_tab.columnconfigure((0,1),weight=1,uniform="workspace")
        controls = ttk.Frame(self.hangman_tab,padding=(13,10,10,0))
        controls.grid(row=0,column=0,sticky="new")
        ttk.Label(controls,text="Secret word").pack(anchor="w")
        self.hangman_entry = ttk.Entry(controls,textvariable=self.hangman_word,show="•",width=24)
        self.hangman_entry.pack(anchor="w",pady=(4,0))
        self.hangman_entry.bind("<Return>",self.start_hangman)
        ttk.Label(controls,text="1–12 letters, A–Z",style="Muted.TLabel").pack(anchor="w",pady=(3,12))
        ttk.Label(controls,text="Guess a letter").pack(anchor="w")
        keyboard = ttk.Frame(controls)
        keyboard.pack(anchor="w",pady=(4,8))
        self.hangman_letters = {}
        for i,letter in enumerate(hangman.ALPHABET):
            key = ttk.Button(keyboard,text=letter,width=2,style="HangmanLetter.TButton",
                             command=lambda letter=letter:self.guess_hangman(letter))
            key.grid(row=i//7,column=i%7,sticky="ew",padx=(0,3),pady=(0,3))
            self.hangman_letters[letter] = key
        self.hangman_resend = ttk.Button(controls,text="Resend board",command=self.send_hangman)
        self.hangman_resend.pack(anchor="w")
        ttk.Label(controls,textvariable=self.hangman_note,style="Muted.TLabel",
                  wraplength=238).pack(anchor="w",pady=(5,0))
        self.preview_column(self.hangman_tab,"hangman")
        self.set_preview("hangman",None)

    def hangman_key(self,event):
        shortcut_modifiers = 0x0004 | 0x0008 | 0x20000  # Control, Mod1 and Windows Alt.
        if (self.tabs.select()!=str(self.hangman_tab) or event.state & shortcut_modifiers or
                isinstance(event.widget,(ttk.Entry,tk.Entry,tk.Text))):
            return
        if len(event.char)==1 and event.char.isascii() and event.char.isalpha() and self.guess_hangman(event.char.upper()):
            return "break"

    def hangman_available(self):
        return self.tx is not None and (self.rx is None or self.rx.supports_hangman)

    def start_hangman(self,event=None):
        if (self.worker or not self.hangman_available() or
                self.tabs.select()!=str(self.hangman_tab)):
            return "break"
        try:
            self.hangman_round = hangman.Round.start(self.hangman_word.get())
        except ValueError as exc:
            self.status.set(str(exc))
            return "break"
        self.hangman_word.set("")
        self.hangman_tab.focus_set()
        self.send_hangman()
        return "break"

    def guess_hangman(self,letter):
        if self.worker or not self.hangman_available() or self.hangman_round is None:
            return False
        board = self.hangman_round.guess(letter)
        if board is self.hangman_round:
            return False
        self.hangman_round = board
        self.send_hangman()
        return True

    def send_hangman(self):
        if self.worker or not self.hangman_available() or self.hangman_round is None:
            return
        self.set_preview("hangman",hangman.preview(self.hangman_round))
        job = Job(protocol.new_id(),"Hangman board",protocol.HANGMAN,0,0,0,0,b"",
                  self.hangman_round.encode(),self.presets[self.preset.get()])
        self.send_job(job)

    def _diagnostics_layout(self):
        page=self.diagnostics
        page.columnconfigure((0,1),weight=1,uniform="setup")
        page.rowconfigure(1,weight=1)
        acoustic=ttk.Frame(page,style="Card.TFrame",padding=(11,9))
        acoustic.grid(row=0,column=0,sticky="nsew",padx=(0,5))
        ttk.Label(acoustic,text="Acoustic link",style="CardTitle.TLabel").pack(anchor="w",pady=(0,5))
        preset=ttk.Frame(acoustic,style="TFrame")
        preset.pack(fill="x")
        ttk.Button(preset,text="Edit presets…",command=self.edit_presets).pack(side="right",padx=(5,0))
        self.preset_list=ttk.Combobox(preset,textvariable=self.preset,values=list(self.presets),
                                      width=13,state="readonly")
        self.preset_list.pack(side="left",fill="x",expand=True)
        self.preset_list.bind("<<ComboboxSelected>>",lambda _:self.change_preset())
        diagnostics=ttk.Frame(page,style="Card.TFrame",padding=(11,9))
        diagnostics.grid(row=0,column=1,sticky="nsew",padx=(5,0))
        ttk.Label(diagnostics,text="Receiver tools",style="CardTitle.TLabel").pack(anchor="w",pady=(0,5))
        tools=ttk.Frame(diagnostics,style="TFrame")
        tools.pack(fill="x")
        tools.columnconfigure((0,1),weight=1,uniform="tools")
        self.lcd_button=ttk.Button(tools,text="LCD test",command=self.display_test)
        self.repair_button=ttk.Button(tools,text="Repair transfer",command=self.repair)
        self.trials_button=ttk.Button(tools,text="Run 20 trials",command=self.benchmark)
        for button,row,column in ((self.lcd_button,0,0),(self.repair_button,1,0),(self.trials_button,1,1)):
            button.grid(row=row,column=column,sticky="ew",padx=(0,5) if column==0 else (0,0),pady=(0,5))
        self.diagnostics_note=tk.StringVar()
        ttk.Label(diagnostics,textvariable=self.diagnostics_note,style="Muted.TLabel",
                  wraplength=221,justify="left").pack(anchor="w")

        activity=ttk.Frame(page,style="Card.TFrame",padding=(11,7))
        activity.grid(row=1,column=0,columnspan=2,sticky="nsew",pady=(8,0))
        header=ttk.Frame(activity,style="TFrame")
        header.pack(fill="x",pady=(0,5))
        ttk.Label(header,text="Activity",style="CardTitle.TLabel").pack(side="left")
        ttk.Button(header,text="Log folder…",command=self.choose_log).pack(side="right")
        ttk.Checkbutton(header,text="Write session log",style="TCheckbutton",variable=self.log_on,
                        command=self.toggle_log).pack(side="right",padx=(0,8))
        console=ttk.Frame(activity,style="TFrame")
        console.pack(fill="both",expand=True)
        self.console=tk.Text(console,wrap="none",height=3,state="disabled",font=("Consolas",9),
                             bg=SURFACE,fg=TEXT,relief="flat",padx=6,pady=4,takefocus=True)
        scrollbar=ttk.Scrollbar(console,orient="vertical",command=self.console.yview,
                                style="Log.Vertical.TScrollbar")

        def update_scrollbar(first,last):
            scrollbar.set(first,last)
            if float(first)>0 or float(last)<1:
                if not scrollbar.winfo_manager():
                    scrollbar.pack(side="right",fill="y",before=self.console)
            else:
                scrollbar.pack_forget()

        self.console.configure(yscrollcommand=update_scrollbar)
        self.console.pack(side="left",fill="both",expand=True)

    def set_preview(self,name,image):
        diameter = PREVIEW_DIAMETER
        bezel = Image.new("RGB",(diameter+12,diameter+12),PANEL)
        draw = round_display.ImageDraw.Draw(bezel)
        draw.ellipse((0,0,diameter+11,diameter+11),fill="#111414",outline="#63726c")
        draw.ellipse((4,4,diameter+7,diameter+7),fill="black",outline=SCREEN_EDGE)
        if image is not None:
            if name in ("photo","library"):
                display = round_display.photo_preview(image,diameter)
            else:
                display = image.resize((diameter,diameter),Image.Resampling.NEAREST)
            bezel.paste(display,(6,6),display)
        photo = ImageTk.PhotoImage(bezel,master=self.root)
        self.image_refs[name] = photo
        self.image_refs[name+" widget"].configure(image=photo)

    def open_image(self):
        path = filedialog.askopenfilename(filetypes=[("Images","*.png *.jpg *.jpeg *.bmp *.gif *.tif *.tiff *.webp"),
                                                     ("All files","*.*")])
        if path:
            self.load_image(Path(path))

    def load_image(self,path):
        try:
            with warnings.catch_warnings():
                warnings.simplefilter("error", Image.DecompressionBombWarning)
                with Image.open(path) as image:
                    source = ImageOps.exif_transpose(image).copy()
            self.source = source
            self.source_label=path.stem
            self.filename.configure(text=path.name)
            self.filename.pack(anchor="w",pady=(4,0),before=self.photo_mode_label)
            self.prepared.clear()
            if not self.worker:
                self.status.set("")
            self.schedule_preview()
        except (Image.DecompressionBombError, Image.DecompressionBombWarning):
            self.status.set("Image is too large. Choose a smaller file.")
        except (OSError,ValueError) as exc:
            self.status.set(str(exc))

    def schedule_preview(self):
        if self.after_prep:
            self.root.after_cancel(self.after_prep)
        self.after_prep=self.root.after(110,self.prepare)
        self.sync_actions()

    def receiver_identity(self):
        return self.rx.identity if self.rx else self.store.setting("receiver")

    def change_preset(self):
        self.store.setting("preset",self.preset.get())
        self.update_text()
        self.library_changed()
        self.schedule_preview()

    def edit_presets(self):
        if self.preset_editor and self.preset_editor.window.winfo_exists():
            self.preset_editor.window.lift()
            return
        self.preset_editor = PresetEditor(self.root, self.presets, self.preset.get(),
                                           self.save_preset, self.remove_preset)

    def save_preset(self, original, preset):
        if original and original != preset.name:
            del self.presets[original]
        self.presets[preset.name] = preset
        self.apply_presets(preset.name)

    def remove_preset(self, name):
        del self.presets[name]
        self.apply_presets(PRESETS[0] if self.preset.get() == name else self.preset.get())

    def apply_presets(self, selected):
        self.store.save_presets(self.presets)
        self.preset_list.configure(values=list(self.presets))
        self.preset.set(selected)
        self.change_preset()

    def coded_photos(self,preset):
        return (preset.repair and preset.mode!=PRESETS[2] and
                (not self.rx or self.rx.supports_coded_photo is True))

    def photo_key(self):
        mode = self.choice.get()
        preset = self.presets[self.preset.get()]
        return (mode,self.quality.get() if mode==round_display.FULL else None,
                 preset if mode==round_display.QUICK else None,
                 not self.rx or self.rx.version>=protocol.RX_CIRCLE_VERSION,
                 self.coded_photos(preset))

    def current_picture(self):
        return self.prepared.get(self.photo_key())

    @staticmethod
    def photo_airtime(job):
        seconds = round(protocol.total_seconds(job.plan(),job.preset))
        return f"{seconds} sec" if seconds < 60 else f"{seconds//60} min {seconds%60:02d} sec"

    def prepare(self):
        self.after_prep=None
        if self.source is None:
            return
        try:
            key = self.photo_key()
            mode, quality, preset, circle, coded = key
            picture = self.current_picture()
            if picture is None:
                picture = round_display.prepare(self.source,mode,quality,preset,circle=circle,coded=coded)
                self.prepared[key] = picture
            job = self.picture_job(picture,mode,0)
            self.photo_info.set(f"About {self.photo_airtime(job)} · Ø{job.width} px · {len(job.encoded):,} bytes")
            self.set_preview("photo",picture.image)
        except (ValueError,OSError) as exc:
            self.photo_info.set(str(exc))
            self.set_preview("photo",None)
            self.prepared.pop(key,None)
        self.sync_actions()

    def picture_job(self,pic,name,ident):
        w,h=pic.image.size
        preset = self.presets[self.preset.get()]
        return Job(ident,f"{self.source_label} · {name}",protocol.COLOR,w,h,0,
                   pic.codec,pic.canonical,pic.encoded,preset,coded=self.coded_photos(preset))

    def text_job(self):
        value=self.text.get("1.0","end-1c")
        raw=value.encode("utf-8")
        if not raw:
            raise ValueError("Enter a message")
        if len(round_display.text_lines(value))>round_display.TEXT_ROWS:
            raise ValueError("Shorten the message to fit one screen")
        return Job(protocol.new_id(),value.splitlines()[0][:50] if value.splitlines() else "Text",
                   protocol.TEXT,0,0,0,0,raw,raw,self.presets[self.preset.get()])

    def update_text(self):
        value = self.text.get("1.0","end-1c")
        self.text.tag_add("centered","1.0","end")
        lines=round_display.text_lines(value)
        self.set_preview("text",round_display.text_screen(lines))
        if value:
            job=self.text_job()
            self.text_info.set(f"{len(lines)} / {round_display.TEXT_ROWS} lines  ·  "
                               f"{protocol.total_seconds(job.plan(),job.preset):.1f}s to send")
        else:
            self.text_info.set(f"One screen · up to {round_display.TEXT_ROWS} lines")

    def refresh_ports(self):
        values=usb_ports()
        self.tx_list.configure(values=values)
        self.rx_list.configure(values=["",*values])
        if len(values)==1:
            self.tx_port.set(values[0])
        elif not self.tx_port.get() and values:
            self.tx_port.set(values[0])

    def sync_actions(self,event=None):
        tab=self.tabs.select()
        idle=self.worker is None
        picture=self.current_picture()
        has_photo=picture is not None
        has_text=bool(self.text.get("1.0","end-1c"))
        has_rx=self.rx is not None and self.rx.version>=4
        item=self.selected_item()
        can_play=item and (not self.rx or self.rx.version>=5)
        hangman_ready=idle and self.hangman_available()
        send_text,has_payload={
            str(self.image_tab):("Send photo",has_photo),
            str(self.text_tab):("Send message",has_text),
            str(self.library_tab):("Send command",can_play),
            str(self.hangman_tab):("Start Hangman",hangman_ready and bool(self.hangman_word.get().strip())),
        }.get(tab,("",False))
        board=self.hangman_round
        can_guess=hangman_ready and board and not (board.won or board.lost)
        self.hangman_entry.state(["!disabled" if idle else "disabled"])
        self.hangman_resend.state(["!disabled" if hangman_ready and board else "disabled"])
        for letter,button in self.hangman_letters.items():
            button.state(["!disabled" if can_guess and not board.tried(letter) else "disabled"])
        if self.rx and not self.rx.supports_hangman:
            hangman_note="Update the ESP32 firmware to play."
        elif not self.tx:
            hangman_note="Connect the transmitter to play."
        elif not self.rx:
            hangman_note="Use Hangman-capable ESP32 firmware."
        else:
            hangman_note=""
        self.hangman_note.set(hangman_note)
        can_repair=self.last and self.last.kind!=protocol.EFFECT and not self.last.cached
        buttons=(
            (self.send_button,idle and self.tx and has_payload),
            (self.lcd_button,idle and has_rx),
            (self.repair_button,idle and self.tx and self.rx and can_repair),
            (self.trials_button,idle and self.tx and has_rx and has_photo),
            (self.connect_button,idle),
        )
        for button,enabled in buttons:
            button.state(["!disabled" if enabled else "disabled"])
        ports_editable=idle and not (self.tx or self.rx)
        for control in (self.tx_list,self.rx_list,self.refresh_button):
            control.state(["!disabled" if ports_editable else "disabled"])
        if send_text:
            self.send_button.configure(text=send_text)
            self.send_button.grid()
        else:
            self.send_button.grid_remove()
        if self.cancelable and not idle:
            self.stop_button.state(["disabled" if self.abort.is_set() else "!disabled"])
            self.stop_button.grid()
            self.progress_bar.pack(fill="x",pady=(5,0))
        else:
            self.stop_button.grid_remove()
            self.progress_bar.pack_forget()
        self.sync_footer()

        note=self.stats.get()
        if not note:
            if not self.rx or not self.rx.ready.is_set() or self.rx.closed.is_set():
                note="LCD test, repair and trials require receiver USB."
            elif not has_rx:
                note="Update the receiver firmware for diagnostics."
            elif not self.tx:
                note="Transmitter required for repair and trials"
            elif not has_photo:
                note="Open a photo to run trials"
        self.diagnostics_note.set(note)

    def sync_footer(self,*_):
        if self.status.get() or self.send_button.winfo_manager() or self.stop_button.winfo_manager():
            self.footer.grid()
        else:
            self.footer.grid_remove()

    def log_event(self,source,line):
        if not line.startswith(("PIXELS ","SCREEN ")):
            self.log.write(source,line)
            self.events.put(("console",(source,line)))

    def connect(self):
        if self.worker:
            return
        if self.tx or self.rx:
            for port in (self.tx,self.rx):
                if port:
                    port.close()
            self.tx=self.rx=None
            self.connect_button.configure(text="Connect")
            self.connection.set(IDLE_CONNECTION)
            self.status.set("")
            self.refresh_library()
            self.schedule_preview()
            return
        names=list(dict.fromkeys(p for p in (self.tx_port.get(),self.rx_port.get()) if p))
        if not names:
            self.status.set("Select a COM port")
            return

        def open_ports():
            connected={}
            try:
                for name in names:
                    port=Port(name,self.log_event)
                    try:
                        role=port.identify()
                        if role in connected:
                            raise ValueError(f"Both selected ports identify as {role}")
                        connected[role]=port
                    except Exception:
                        port.close()
                        raise
                return connected
            except Exception:
                for port in connected.values():
                    port.close()
                raise
        self.launch(open_ports,self.ports_opened,"Identifying ports…")

    def ports_opened(self,ports):
        self.tx,self.rx=ports.get("TX"),ports.get("RX")
        if self.tx:
            self.tx_port.set(self.tx.name)
        if self.rx:
            self.rx_port.set(self.rx.name)
            self.store.setting("receiver",self.rx.identity)
        self.connect_button.configure(text="Disconnect")
        text=f"Transmitter {self.tx.name}" if self.tx else "Connect the transmitter to send"
        if self.rx:
            text+=f"   ·   Receiver {self.rx.name}"
        else:
            text+="   ·   receiver USB disconnected"
        self.connection.set(text)
        self.status.set("")
        self.refresh_library()
        self.schedule_preview()

    def launch(self,task,complete,status,*,cancelable=False):
        if self.worker:
            return
        self.abort.clear()
        self.status.set(status)
        self.cancelable=cancelable
        def run():
            try:
                self.events.put(("complete",(complete,task())))
            except Exception as exc:
                self.events.put(("failed",str(exc)))
        self.worker=threading.Thread(target=run,daemon=True)
        self.sync_actions()
        self.worker.start()

    def start_send(self):
        if self.worker or not self.tx:
            if not self.tx:
                self.status.set("Connect the transmitter to send")
            return
        try:
            if self.tabs.select()==str(self.text_tab):
                job=self.text_job()
            elif self.tabs.select()==str(self.image_tab):
                if self.after_prep:
                    self.root.after_cancel(self.after_prep)
                    self.prepare()
                name=self.choice.get()
                pic=self.current_picture()
                if not pic:
                    raise ValueError("Open an image to send")
                if name==round_display.FULL:
                    name=self.quality.get()
                job=self.picture_job(pic,name,protocol.new_id())
            elif self.tabs.select()==str(self.library_tab):
                item=self.selected_item()
                if not item:
                    raise ValueError("Select an item in the Library")
                job=replace(item,id=protocol.new_id(),preset=self.presets[self.preset.get()])
            elif self.tabs.select()==str(self.hangman_tab):
                self.start_hangman()
                return
            else:
                return
            self.send_job(job)
        except ValueError as exc:
            self.status.set(str(exc))

    def send_job(self,job,repair_only=False):
        tx=self.tx
        rx=self.rx
        if self.worker or not tx:
            if not tx:
                self.status.set("Connect the transmitter to send")
            return
        self.progress.set(0)
        track_transfer=job.kind!=protocol.HANGMAN
        if track_transfer:
            self.last=job
        start=time.monotonic()
        def task():
            frames=repair_plan(rx,job,self.abort) if repair_only else job.plan()
            payload_bytes=len(frames[0].payload) if job.cached and frames else len(job.encoded)
            self.log_event("APP",f"Send {job.id:08x} ({job.preset.name}), mode={job.preset.mode}, "
                           f"short_sends={job.preset.short_copies}, data_copies={job.preset.data_copies}, "
                           f"repair={job.preset.repair}, extra_gap_ms={job.preset.gap_ms}, codec={job.codec}, "
                           f"encoded={payload_bytes}, frames={len(frames)}, "
                           f"framed_bytes={protocol.airtime_size(frames,job.preset)}")
            if not repair_only and job.kind==protocol.COLOR and rx:
                return send_photo_with_repair(tx,rx,job,frames,self.abort,self.report,self.log_event,start)
            return send(tx,rx,job,frames,self.abort,self.report,start)
        def done(result):
            status,elapsed,success=result.status,result.elapsed,result.success
            if track_transfer:
                if rx and elapsed is not None:
                    self.started_maintenance+=1
                    self.verified_maintenance+=success
                elif rx and status!="Receiver already verified":
                    self.started_maintenance+=1
                self.show_stats()
            self.progress.set(1)
            self.status.set(status)
            self.log_event("APP",status)
        self.launch(task,done,"Sending…",cancelable=True)

    def stop(self):
        if self.worker and self.cancelable:
            self.abort.set()
            self.status.set("Stopping…")
            self.sync_actions()

    def repair(self):
        if not (self.tx and self.rx and self.last) or self.last.kind==protocol.EFFECT or self.last.cached:
            self.status.set("Connect both boards and send a transfer first")
            return
        self.send_job(self.last,repair_only=True)

    def display_test(self):
        if not self.rx or self.rx.version < 4:
            self.status.set("Connect the updated receiver to run the LCD test")
            return
        rx = self.rx
        def task():
            rx.clear()
            rx.write("lcd test")
            return rx.wait(lambda s:s.startswith("LCD TEST "))[1]
        self.launch(task,lambda line:self.status.set(
            "Color bars drawn" if line=="LCD TEST OK" else "LCD test unavailable"),"Testing LCD…")

    def benchmark(self):
        if self.after_prep:
            self.root.after_cancel(self.after_prep)
            self.prepare()
        pic=self.current_picture()
        if not (self.tx and self.rx and pic):
            self.status.set("Connect both boards and load an image first")
            return
        tx,rx=self.tx,self.rx
        job=self.picture_job(pic,f"{self.choice.get()} trial",0)
        self.tabs.select(self.diagnostics)
        self.progress.set(0)
        def task():
            durations=[]
            for i in range(20):
                if self.abort.is_set():
                    break
                run=replace(job,id=protocol.new_id())
                self.log_event("APP",f"Trial {i+1}/20 {run.id:08x} ({job.preset.name})")
                result=send(tx,rx,run,run.plan(),self.abort,self.report)
                durations.append(result.elapsed if result.success else None)
                self.log_event("APP",result.status)
            return durations
        def done(results):
            from statistics import median
            valid=[t for t in results if t is not None]
            within=sum(t<=60 for t in valid)
            center=f"{median(valid):.2f}s median" if valid else "No verified displays"
            summary=f"{len(valid)}/{len(results)} verified   ·   {within} within 60s   ·   {center}"
            self.stats.set(summary)
            self.status.set("Trials finished")
            self.log_event("APP",summary)
        self.launch(task,done,"Running image trials…",cancelable=True)

    def show_stats(self):
        if self.started_maintenance:
            self.stats.set(f"{self.verified_maintenance}/{self.started_maintenance} maintenance sends verified "
                           f"({self.verified_maintenance/self.started_maintenance:.0%})")

    def choose_log(self):
        folder=filedialog.askdirectory(initialdir=self.log_folder.get())
        if folder:
            self.log_folder.set(folder)
            self.store.setting("logs",folder)
            if self.log_on.get():
                self.toggle_log()

    def toggle_log(self):
        if self.log_on.get():
            stamp=datetime.now().strftime("%Y%m%d-%H%M%S-%f")
            self.log_file=Path(self.log_folder.get())/f"session-{stamp}.txt"
            self.log.path(self.log_file)
            self.log_event("APP",f"Logging to {self.log_file}")
            self.log_event("APP",self.connection.get())
        else:
            self.log.path(None)

    def report(self,kind,value):
        self.events.put((kind,value))

    def poll(self):
        for _ in range(175):
            try:
                kind,value=self.events.get_nowait()
            except queue.Empty:
                break
            if kind=="console":
                source,line=value
                self.console.configure(state="normal")
                self.console.insert("end",f"[{source}] {line}\n")
                if int(self.console.index("end").split(".")[0])>1200:
                    self.console.delete("1.0","201.0")
                self.console.see("end")
                self.console.configure(state="disabled")
            elif kind=="progress":
                self.progress.set(value[0])
                self.status.set(value[1])
            elif kind=="complete":
                self.worker=None
                self.cancelable=False
                value[0](value[1])
                self.sync_actions()
            elif kind in ("error","failed"):
                self.status.set(value or "Operation failed")
                if kind=="failed":
                    self.worker=None
                    self.cancelable=False
                    self.log_event("APP",value)
                    self.sync_actions()
        if not self.closing:
            self.root.after(80,self.poll)

    def close(self):
        self.abort.set()
        self.closing=True
        for port in (self.tx,self.rx):
            if port:
                try:
                    if port.role=="TX" and not port.closed.is_set():
                        port.write("stop")
                except OSError:
                    pass
                port.close()
        self.log.close()
        self.root.destroy()


if __name__ == "__main__":
    root=tk.Tk()
    app=App(root)
    if len(sys.argv)==3 and sys.argv[1]=="--preview":
        app.load_image(Path(sys.argv[2]))
    root.mainloop()

