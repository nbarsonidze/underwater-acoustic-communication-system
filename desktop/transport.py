"""USB ports, acoustic jobs, receiver readback and optional plain-text logging."""
from dataclasses import dataclass, asdict, replace
from datetime import datetime
from pathlib import Path
import json
import queue
import sqlite3
import threading
import time

import serial
from serial.tools import list_ports

import pictures
import protocol


PRESETS = protocol.PRESETS


@dataclass(frozen=True)
class Job:
    id: int
    label: str
    kind: int
    width: int
    height: int
    view: int
    codec: int
    canonical: bytes
    encoded: bytes
    preset: protocol.Preset
    cached: bool = False
    coded: bool = False

    def __post_init__(self):
        if self.kind == protocol.COLOR and self.cached:
            object.__setattr__(self, "cached", False)
        if isinstance(self.preset, str):
            object.__setattr__(self, "preset", protocol.DEFAULT_PRESETS[self.preset])
        if self.coded and (self.kind != protocol.COLOR or self.preset.mode == PRESETS[2] or not self.preset.repair):
            object.__setattr__(self, "coded", False)

    def plan(self):
        if self.kind == protocol.HANGMAN:
            return self.preset.schedule([protocol.Frame(protocol.COLOR_ICON,0,self.encoded)])
        if self.kind == protocol.EFFECT:
            if len(self.encoded)!=1 or self.encoded[0] not in protocol.EFFECT_NAMES:
                raise ValueError("Unknown Library effect")
            return self.preset.schedule([protocol.Frame(protocol.COLOR_ICON,0,self.encoded)])
        if self.kind == protocol.COLOR:
            if self.coded:
                return self.preset.schedule(protocol.coded_color_frames(
                    self.width, self.height, self.codec, self.encoded))
            frames = protocol.color_frames(
                self.width, self.height, self.codec, self.encoded,
                range_mode=self.preset.mode == PRESETS[2])
            return self.preset.schedule(frames)
        create = protocol.range_frames if self.preset.mode == PRESETS[2] else protocol.frames
        frames = create(self.canonical,self.width,self.height,self.view,self.codec,
                        self.encoded,kind=self.kind,cached=self.cached)
        return self.preset.schedule(frames)

    def serialize(self):
        values = asdict(self)
        if self.kind == protocol.COLOR:
            del values["canonical"]
        else:
            values["canonical"] = self.canonical.hex()
        values["encoded"] = self.encoded.hex()
        return json.dumps(values)

    @classmethod
    def deserialize(cls, values):
        fields = json.loads(values)
        fields["canonical"] = bytes.fromhex(fields.get("canonical",fields["encoded"]))
        fields["encoded"] = bytes.fromhex(fields["encoded"])
        if isinstance(fields["preset"], dict):
            fields["preset"] = protocol.Preset(**fields["preset"])
        return cls(**fields)


class LibraryStore:
    def __init__(self,path):
        path.parent.mkdir(parents=True,exist_ok=True)
        self.db = sqlite3.connect(path)
        self.db.executescript("""
          CREATE TABLE IF NOT EXISTS settings (key TEXT PRIMARY KEY, value TEXT);
          CREATE TABLE IF NOT EXISTS icons (receiver TEXT, crc INTEGER, pixels BLOB,
              PRIMARY KEY(receiver,crc));
          CREATE TABLE IF NOT EXISTS icon_details (receiver TEXT, crc INTEGER, name TEXT,
              width INTEGER, height INTEGER, codec INTEGER, PRIMARY KEY(receiver,crc));
        """)

    def setting(self,key,value=None):
        if value is not None:
            with self.db:
                self.db.execute("REPLACE INTO settings VALUES (?,?)",(key,value))
            return value
        row = self.db.execute("SELECT value FROM settings WHERE key=?",(key,)).fetchone()
        return row[0] if row else ""

    def load_presets(self):
        presets = protocol.DEFAULT_PRESETS.copy()
        records = json.loads(self.setting("acoustic_presets") or "[]")
        for values in records:
            preset = protocol.Preset(**values)
            presets[preset.name] = preset
        return presets

    def save_presets(self, presets):
        self.setting("acoustic_presets", json.dumps([asdict(preset) for preset in presets.values()]))

    def saved_icons(self,receiver):
        return self.db.execute("""
            SELECT detail.name, detail.width, detail.height, detail.codec, icon.pixels
            FROM icon_details AS detail JOIN icons AS icon USING (receiver, crc)
            WHERE receiver=? ORDER BY detail.name COLLATE NOCASE, detail.crc
            """,(receiver,)).fetchall()


class SessionLog:
    def __init__(self,report):
        self.queue = queue.Queue(maxsize=2048)
        self.report = report
        self.thread = threading.Thread(target=self.run,daemon=True)
        self.thread.start()

    def path(self,path):
        self.queue.put(("path",path))

    def write(self,source,line):
        try:
            self.queue.put_nowait(("line",(datetime.now().astimezone().isoformat(timespec="milliseconds"),source,line)))
        except queue.Full:
            pass

    def close(self):
        self.queue.put(("close",None))
        self.thread.join(timeout=1)

    def run(self):
        handle = None
        while True:
            command,value = self.queue.get()
            try:
                if command in ("path","close"):
                    if handle:
                        handle.close()
                    handle = None
                    if command == "close":
                        return
                    if value:
                        path = Path(value)
                        path.parent.mkdir(parents=True,exist_ok=True)
                        handle = path.open("a",encoding="utf-8")
                elif handle:
                    stamp,source,line = value
                    handle.write(f"{stamp} [{source}] {line}\n")
                    handle.flush()
            except OSError as exc:
                if handle:
                    try:
                        handle.close()
                    except OSError:
                        pass
                    handle = None
                self.report(f"Log file error: {exc}")


def usb_ports():
    return [p.device for p in list_ports.comports()]


class Port:
    def __init__(self,name,report):
        self.name = name
        self.report = report
        self.role = ""
        self.identity = ""
        self.ppm_hint = False
        self.supports_hangman = False
        self.supports_coded_photo = False
        self.version = 0
        self.inbox = queue.Queue(maxsize=2048)
        self.closed = threading.Event()
        self.ready = threading.Event()
        self.ready.set()
        self.port_lock = threading.Lock()
        self.serial = serial.Serial(name,115200,timeout=.10,write_timeout=.5)
        self.thread = threading.Thread(target=self.read_lines,daemon=True)
        self.thread.start()

    def read_lines(self):
        pending = bytearray()
        try:
            while not self.closed.is_set():
                try:
                    pending.extend(self.serial.read(self.serial.in_waiting or 1))
                except (OSError,serial.SerialException):
                    if self.closed.is_set() or self.role!="RX" or self.identity==self.name:
                        raise
                    pending=self.reopen_receiver()
                while b"\n" in pending:
                    raw, _, pending = pending.partition(b"\n")
                    line = raw.decode("utf-8","replace").rstrip()
                    if not line:
                        continue
                    if line=="CAP RX PPM_LISTEN":
                        self.ppm_hint=True
                    elif line=="CAP RX HANGMAN":
                        self.supports_hangman=True
                    elif line=="CAP RX CODED_PHOTO":
                        self.supports_coded_photo=True
                    item = (time.monotonic(),line)
                    if self.inbox.full():
                        try:
                            self.inbox.get_nowait()
                        except queue.Empty:
                            pass
                    self.inbox.put_nowait(item)
                    self.report(self.role or self.name,line)
                if len(pending)>8192:
                    pending.clear()
        except (OSError,serial.SerialException,ValueError) as exc:
            if not self.closed.is_set():
                self.report(self.role or self.name,f"DISCONNECTED {exc}")
            self.closed.set()
        finally:
            self.ready.set()

    def reopen_receiver(self):
        self.ready.clear()
        self.report(self.role,f"USB interrupted on {self.name}. Reconnecting to {self.identity}")
        with self.port_lock:
            self.serial.close()
        deadline=time.monotonic()+4
        while not self.closed.is_set() and time.monotonic()<deadline:
            candidate=serial.Serial(port=None,baudrate=115200,timeout=.10,write_timeout=.5)
            try:
                # Deassert both boot-control lines before opening. The ESP32
                # keeps the already received photo chunks in RAM.
                candidate.dtr=candidate.rts=False
                candidate.port=self.name
                candidate.open()
                buffered=bytearray()
                partial=bytearray()
                next_query=0
                while time.monotonic()<deadline and not self.closed.is_set():
                    if time.monotonic()>=next_query:
                        candidate.write(b"identify\n")
                        next_query=time.monotonic()+.4
                    partial.extend(candidate.read(candidate.in_waiting or 1))
                    while b"\n" in partial:
                        row,_,partial=partial.partition(b"\n")
                        fields=row.split()
                        if fields[:1]==[b"LINK"]:
                            if fields!=[b"LINK",b"RX",str(self.version).encode(),self.identity.encode()]:
                                raise ValueError(f"A different device is connected on {self.name}")
                            with self.port_lock:
                                if self.closed.is_set():
                                    raise OSError("Connection closed")
                                self.serial=candidate
                                candidate=None
                                self.ready.set()
                            self.report(self.role,f"USB restored on {self.name}, receiver {self.identity}")
                            return buffered+partial
                        buffered.extend(row+b"\n")
                    if len(partial)+len(buffered)>65536:
                        raise OSError("Receiver identification exceeded the buffer")
            except (OSError,serial.SerialException):
                self.closed.wait(.1)
            finally:
                if candidate is not None:
                    candidate.close()
        raise OSError(f"Could not reconnect to receiver {self.identity} on {self.name}")

    def write(self,line):
        self.ready.wait(4.5)
        with self.port_lock:
            if self.closed.is_set() or not self.ready.is_set():
                raise OSError(f"{self.name} is disconnected")
            self.report(f"{self.role or self.name} USB",line if not line.startswith(("part ","put ","cput ")) else line.split()[0])
            self.serial.write((line+"\n").encode("ascii"))

    def clear(self):
        while True:
            try:
                self.inbox.get_nowait()
            except queue.Empty:
                return

    def wait(self,accept,timeout=3,stop=None):
        deadline = time.monotonic()+timeout
        while time.monotonic()<deadline:
            if self.closed.is_set():
                raise OSError(f"{self.name} is disconnected")
            if stop and stop.is_set():
                raise InterruptedError("Send stopped")
            try:
                stamp,line = self.inbox.get(timeout=min(.1,max(0,deadline-time.monotonic())))
            except queue.Empty:
                continue
            if line.startswith(("HOST ERROR","BURST CUTOFF","STORE ERROR","DUMP MISS")):
                raise RuntimeError(line)
            if accept(line):
                return stamp,line
        raise TimeoutError(f"No matching reply from {self.name}")

    def identify(self):
        deadline = time.monotonic()+7
        while time.monotonic()<deadline:
            self.write("identify")
            try:
                _,line = self.wait(lambda s:s.startswith("LINK "),.75)
            except TimeoutError:
                continue
            parts = line.split()
            if len(parts)>=3 and parts[1] in ("TX","RX") and parts[2] in ("3","4","5","6","7","8","9"):
                self.role = parts[1]
                self.version = int(parts[2])
                self.identity = parts[3] if len(parts)==4 else self.name
                return self.role
        raise TimeoutError(f"{self.name} did not identify as a compatible board")

    def close(self):
        self.closed.set()
        self.ready.set()
        with self.port_lock:
            self.serial.close()


def repair_plan(rx,job,stop=None):
    rx.clear()
    if job.kind == protocol.COLOR:
        frames = job.plan()
        data_kind = protocol.COLOR_CODED_DATA if job.coded else protocol.COLOR_DATA
        if not any(f.kind == data_kind for f in frames):
            return frames
        missing = set()
        block = protocol.RANGE_BLOCK if job.preset.mode == PRESETS[2] else protocol.BLOCK
        count = (protocol.coded_photo_chunks(len(job.encoded)) if job.coded else
                 (len(job.encoded) + block - 4) // (block - 3))
        for first in range(0,count,128):
            rx.write(f"cmissing {job.id:08x} {first}")
            _,line = rx.wait(lambda s:s.startswith(f"CMISSING {job.id:08x} {first} "),stop=stop)
            flags = line.split()[3]
            if flags == "verified":
                return []
            if flags == "all":
                return frames
            mask = int.from_bytes(bytes.fromhex(flags), "little")
            missing.update(first+i for i in range(min(128,count-first)) if mask & (1<<i))
        return [f for f in frames if f.kind == protocol.COLOR_START or
                (f.kind == data_kind and protocol.photo_chunk_index(f) in missing)]
    rx.write(f"missing {job.id:08x}")
    _,line = rx.wait(lambda s:s.startswith(f"MISSING {job.id:08x}"),stop=stop)
    items = line.split()[2:]
    if items==["verified"]:
        return []
    frames = job.plan()
    if items==["all"] or not any(f.kind==protocol.DATA for f in frames):
        return frames
    missing = {int(i) for i in items}
    return [f for f in frames if f.kind==protocol.START or
            (f.kind==protocol.DATA and f.index in missing)]


def readback(rx,job,stop):
    rx.write(f"dump {job.id:08x}")
    result = {"PIXELS":bytearray(),"SCREEN":bytearray()}
    while True:
        _,line = rx.wait(lambda s:s.startswith(("PIXELS ","SCREEN ","DUMP END ")),3,stop)
        parts = line.split()
        if parts[:2]==["DUMP","END"]:
            if int(parts[2],16)==job.id:
                return result
            continue
        stream,ident,offset,data = parts
        if int(ident,16)!=job.id:
            continue
        if len(result[stream])!=int(offset):
            raise ValueError(f"Incomplete {stream.lower()} readback")
        result[stream].extend(bytes.fromhex(data))


def count_bits(expected,actual):
    if len(expected)!=len(actual):
        raise ValueError("Readback length differs from the preview")
    return sum((a^b).bit_count() for a,b in zip(expected,actual))


@dataclass
class SendResult:
    status: str
    elapsed: float | None = None
    success: bool = False
    incomplete: bool = False


def color_receipt(job, line, elapsed):
    _, _, crc, kind, width, height, length, painted = line.split()
    expected = protocol.color_crc(job.width, job.height, job.codec, job.encoded)
    if (int(crc,16), int(kind), int(width), int(height), int(length)) != (
            expected, job.kind, job.width, job.height, len(job.encoded)):
        return SendResult("Color payload verification mismatch",elapsed)
    if painted == "1":
        return SendResult(f"Color image verified and drawn in {elapsed:.2f}s",elapsed,True)
    return None


def photo_status(rx, job, stop, start):
    prefix = f"PHOTO STATUS {job.id:08x} "
    for attempt in range(2):
        rx.write(f"photo status {job.id:08x}")
        try:
            _, line = rx.wait(lambda s:s.startswith(prefix),3,stop)
        except TimeoutError:
            if attempt == 0:
                continue
            return SendResult("ESP32 did not answer the photo status request")
        reason = line[len(prefix):]
        if reason == "verified":
            return SendResult("Receiver already verified",success=True)
        if reason != "drawing":
            incomplete=reason in ("No photo decoded","Missing chunks","Missing header","Bad frame header",
                                   "Frame decode error","Frame CRC failed","Audio sample gap") or (
                                       job.coded and reason=="Checksum failed")
            return SendResult(f"ESP32 · {reason}",incomplete=incomplete)
        try:
            stamp, receipt = rx.wait(lambda s:s.startswith(f"VERIFIED {job.id:08x} "),3,stop)
            result = color_receipt(job,receipt,stamp-start)
            if result is not None:
                return result
        except TimeoutError:
            pass
    return SendResult("ESP32 has the photo and has not confirmed drawing it yet")


def send_photo_with_repair(tx,rx,job,frames,stop,report,log,started):
    result=send(tx,rx,job,frames,stop,report,started,probe_photo=True)
    if not rx or job.kind!=protocol.COLOR or job.preset.mode==PRESETS[2]:
        return result
    # Keep 250 bit/s photo repairs at the selected rate. Faster modes and the
    # older photo format can still fall back to 125 with the same chunk layout.
    mode=PRESETS[0] if job.coded and job.preset.mode==PRESETS[0] else PRESETS[1]
    preset=replace(job.preset,mode=mode)
    retry=replace(job,preset=preset)
    for attempt in range(2 if job.coded else 1):
        if not result.incomplete or stop.is_set():
            break
        missing=repair_plan(rx,retry,stop)
        if not missing:
            return SendResult("Receiver already verified",success=True)
        message=f"{result.status}. Repair pass {attempt+1}: {len(missing)} frames at {preset.mode}"
        log("APP",message)
        report("progress",(0,message))
        result=send(tx,rx,retry,missing,stop,report,started)
        result.status+=f" · repair at {preset.mode}"
    return result


def send(tx,rx,job,frames,stop,report,started=None,*,probe_photo=False):
    if not frames:
        return SendResult("Receiver already verified",success=True)
    if job.preset.mode in PRESETS[4:] and (tx.version<5 or (rx and rx.version<7)):
        raise ValueError(f"{job.preset.mode} requires Nano firmware v5 and ESP32 firmware v7")
    if job.preset.mode == protocol.FAST_MODE and (
            tx.version < protocol.TX_FAST_VERSION or (rx and rx.version < protocol.RX_CIRCLE_VERSION)):
        raise ValueError("4-PPM 500 requires updated transmitter and receiver firmware")
    if rx and job.kind == protocol.COLOR and rx.version < protocol.RX_PHOTO_VERSION:
        raise ValueError("Upload ESP32 firmware v8 for photos without automatic storage")
    if job.coded and rx and rx.supports_coded_photo is not True:
        raise ValueError("Upload the current ESP32 firmware for Reed–Solomon photo repair")
    if rx and job.kind == protocol.EFFECT and rx.version < 5:
        raise ValueError("Update the receiver firmware to play Library animations")
    if rx and job.kind == protocol.HANGMAN and not rx.supports_hangman:
        raise ValueError("Update the ESP32 firmware to play Hangman")
    if rx:
        rx.clear()
        if job.kind == protocol.COLOR:
            rx.write(f"photo expect {job.id:08x} {int(job.preset.mode == PRESETS[2])}")
            rx.wait(lambda s:s==f"PHOTO READY {job.id:08x}",3,stop)
    tx.clear()
    start = time.monotonic() if started is None else started
    budget = protocol.total_seconds(frames,job.preset)
    aired = 0.
    probe=(probe_photo and rx and job.kind==protocol.COLOR and job.preset.mode not in (PRESETS[1],PRESETS[2])
           and any(f.kind==protocol.COLOR_DATA and f.index==3 for f in frames))
    try:
        tx.write(f"job {PRESETS.index(job.preset.mode)+1}")
        tx.wait(lambda s:s=="HOST READY",3,stop)
        for index,frame in enumerate(frames,1):
            if index > 1 and job.preset.extra_gap:
                if stop.wait(job.preset.extra_gap):
                    raise InterruptedError("Send stopped")
                aired += job.preset.extra_gap
            wire = protocol.range_wire(frame,job.id) if job.preset.mode==PRESETS[2] else frame.wire(job.id)
            for i in range(0,len(wire),24):
                piece = wire[i:i+24]
                tx.write(f"part {piece.hex()}")
                tx.wait(lambda s:s==f"MORE {i+len(piece)}",3,stop)
            if rx and rx.ppm_hint is True:
                rate=job.preset.mode.rsplit(" ",1)[-1] if job.preset.mode!=PRESETS[2] else "0"
                rx.write(f"ppm listen {rate}")
            tx.write(f"emit {protocol.crc16(wire)}")
            seconds = protocol.duration(frame,job.preset)
            tx.wait(lambda s:s==f"AIRED {index}",seconds+8,stop)
            aired += seconds
            report("progress",(aired/budget,f"Aired {index}/{len(frames)}  ·  about {max(0,budget-aired):.1f}s remaining"))
            if probe and frame.kind==protocol.COLOR_DATA and frame.index==1:
                probe=False
                prefix=f"CMISSING {job.id:08x} 0 "
                rx.write(f"cmissing {job.id:08x} 0")
                try:
                    _,line=rx.wait(lambda line:line.startswith(prefix),1,stop)
                except TimeoutError:
                    continue
                mask=line[len(prefix):]
                if len(mask)==32 and int(mask[:2],16)&3==3:
                    return SendResult(f"First two photo chunks missing at {job.preset.mode}",incomplete=True)
    finally:
        if not tx.closed.is_set():
            tx.write("stop")
    if not rx:
        return SendResult("Sent · reception unknown")
    if job.kind == protocol.HANGMAN:
        prefix=f"HANGMAN {job.id:08x} "
        try:
            stamp,line = rx.wait(lambda s:s in (prefix+"0",prefix+"1"),2.5,stop)
        except TimeoutError:
            return SendResult("Receiver did not confirm the board")
        if line==prefix+"0":
            return SendResult("Hangman board received · display unavailable",stamp-start)
        return SendResult("Hangman board displayed",stamp-start,True)
    if job.kind == protocol.EFFECT:
        prefix=f"EFFECT {job.id:08x} {job.encoded[0]} "
        try:
            stamp,line = rx.wait(lambda s:s.startswith(prefix),2.5,stop)
        except TimeoutError:
            return SendResult("Receiver did not confirm the command")
        if line[len(prefix):]!="1":
            return SendResult("Command received · display unavailable",stamp-start)
        return SendResult(f"Receiver displayed {job.label}",stamp-start,True)
    missing_icon=f"ICON MISS {job.id:08x}"
    def verified_reply(line):
        return line.startswith(f"VERIFIED {job.id:08x} ") or (job.cached and line==missing_icon)

    try:
        stamp,line = rx.wait(verified_reply,2.5,stop)
    except TimeoutError:
        # A repair can re-air an object already displayed under the same ID.
        if job.kind == protocol.COLOR:
            return photo_status(rx,job,stop,start)
        command = "missing"
        rx.write(f"{command} {job.id:08x}")
        try:
            _,line = rx.wait(lambda s:s.startswith(f"{command.upper()} {job.id:08x} "),2,stop)
            if line.endswith(" verified"):
                return SendResult("Receiver already verified",success=True)
        except TimeoutError:
            pass
        return SendResult("Receiver did not verify")
    elapsed = stamp-start
    if line==missing_icon:
        return SendResult("Stored image is missing · use Send full photo",elapsed)
    if job.kind == protocol.COLOR:
        return color_receipt(job,line,elapsed) or photo_status(rx,job,stop,start)
    read = readback(rx,job,stop)
    raw_wrong = count_bits(job.canonical,read["PIXELS"]) if job.kind==protocol.IMAGE else (
        0 if job.canonical==read["PIXELS"] else 1)
    oled_wrong = 0
    if job.kind==protocol.IMAGE:
        image = pictures.Image.frombytes("1",(job.width,job.height),job.canonical)
        oled_wrong = count_bits(pictures.pages(pictures.display(image,job.view)),read["SCREEN"])
    mismatch = raw_wrong+oled_wrong
    visible = line.split()[-1]=="1"
    ok = mismatch==0 and visible
    status = (f"Verified in {elapsed:.2f}s · {raw_wrong} payload and {oled_wrong} OLED pixel mismatches"
              if not mismatch else f"Readback mismatch · {raw_wrong} payload, {oled_wrong} OLED")
    if not visible:
        status += " · display unavailable"
    return SendResult(status,elapsed,ok)

