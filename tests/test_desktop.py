"""Check image preparation, the desktop UI and local settings."""

from dataclasses import replace
from pathlib import Path
import sys
import threading
from tempfile import TemporaryDirectory
from unittest.mock import Mock, patch
import tkinter as tk

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "desktop"))
import app as desktop_app
import hangman
import pictures
import protocol
import round_display
from transport import Job, Port, PRESETS, SendResult, photo_status, repair_plan, send, send_photo_with_repair


def test_image_preparation():
    test=Image.new("L",(128,64),128)
    assert min(len(p.encoded) for p in pictures.exact(test,128,False,False,0))<1024
    assert len(pictures.fast(test,128,False,0)[0].canonical)==1024
    split=Image.new("RGB",(8,8),"black")
    split.paste("white",(4,0,8,8))
    preview=round_display.photo_preview(split,336)
    assert preview.size==(336,336) and preview.getpixel((0,0))[3]==0
    assert preview.getpixel((167,168))[0]==0 and preview.getpixel((168,168))[0]==255

    bars=Image.new("RGB",(240,240),"#002040")
    for x in range(2,240,7):
        bars.paste("#f0e810",(x,0,x+1,240))
    quick=round_display.prepare(bars,round_display.QUICK)
    assert quick.image.size==(240,240) and quick.codec==protocol.PALETTE_DEFLATE
    stock=protocol.DEFAULT_PRESETS[protocol.PRESETS[0]]
    plan=stock.schedule(protocol.color_frames(*quick.image.size,quick.codec,quick.encoded))
    assert protocol.total_seconds(plan,stock)<=round_display.QUICK_AIRTIME
    command=protocol.Frame(protocol.COLOR_ICON,0,b"\x01")
    for mode,rate in (("4-PPM 625",625),("4-PPM 800",800)):
        plan=protocol.DEFAULT_PRESETS[mode].schedule([command])
        symbols=len(protocol.PREAMBLE)+4*len(command.wire(1))
        assert abs(protocol.total_seconds(plan,mode)-len(plan)*(.032+2*symbols/rate))<1e-9


def test_desktop():
    with TemporaryDirectory() as data_dir:
        with patch.object(desktop_app, "LOCAL", Path(data_dir)):
            root = tk.Tk()
            root.withdraw()
            app = desktop_app.App(root)
            try:
                assert app.diagnostics_note.get()=="LCD test, repair and trials require receiver USB."
                photo = Path(data_dir) / "photo.png"
                Image.new("RGB", (4, 4)).save(photo)
                with patch.object(Image, "MAX_IMAGE_PIXELS", 10):
                    app.load_image(photo)
                assert app.source is None
                assert app.status.get() == "Image is too large. Choose a smaller file."
                app.load_image(photo)
                assert app.source.size == (4, 4)
                assert not app.status.get()
                app.choice.set(round_display.QUICK)
                app.source=Image.effect_noise((128,64),46)
                root.after_cancel(app.after_prep)
                app.prepare()
                root.update_idletasks()
                assert app.current_picture().image.size[0]<240
                app.choice.set(round_display.FULL)
                root.after_cancel(app.after_prep)
                app.prepare()
                assert app.current_picture().image.size==(240,240)
                full_message="\n".join(["ABCDEFGHIJKL"]*8)
                app.text.insert("1.0",full_message)
                app.text.insert("end","Z")
                app.text.replace("1.0","end","Too many lines\n"*9)
                assert app.text.get("1.0","end-1c")==full_message
                assert "Screen full" in app.text_info.get()
                app.text.replace("1.0","end","HELLO\nunderwater")
                app.update_text()
                assert app.text_job().encoded==b"HELLO\nunderwater"
                assert app.text.tag_ranges("centered")
                assert "2 / 8 lines" in app.text_info.get()
                assert [app.tabs.tab(tab,"text") for tab in app.tabs.tabs()]==[
                    "Photo","Text","Library","Hangman","Setup"]
                app.library_selection.set(0)
                app.library_page=0
                app.render_library_grid()
                app.tabs.select(app.library_tab)
                app.sync_actions()
                wave=app.selected_item()
                tiles=app.library_grid.winfo_children()
                assert {(tile.grid_info()["row"],tile.grid_info()["column"]) for tile in tiles}=={
                    (0,0),(0,1),(1,0),(1,1)}
                assert app.image_refs["library widget"].master.grid_info()["column"]==1
                assert wave.label=="Wave" and app.send_button.cget("text")=="Send command"
                assert app.send_button.winfo_manager()=="grid" and app.send_button.instate(["disabled"])
                tiles[1].winfo_children()[0].invoke()
                assert app.selected_item().label=="Beacon"
                for mode in PRESETS:
                    job=replace(wave,preset=protocol.DEFAULT_PRESETS[mode])
                    frames=job.plan()
                    assert all(frame.kind==protocol.COLOR_ICON and frame.payload==b"\x01" for frame in frames)
                    assert len(protocol.range_wire(frames[0],1))==7
                assert round_display.effect_image(1,0).tobytes()!=round_display.effect_image(1,1).tobytes()
                app.store.setting("receiver","library-smoke")
                pic=app.current_picture()
                job=app.picture_job(pic,round_display.FULL,1)
                # Both a confirmed transfer and a TX-only send must leave the library empty.
                for receiver in (None,Mock(version=8)):
                    with patch.object(app,"tx",Mock()), patch.object(app,"rx",receiver), patch.object(
                            app,"launch",side_effect=lambda task,done,*args,**kwargs:done(SendResult("Sent",1,True))):
                        app.send_job(job)
                    assert not app.store.saved_icons("library-smoke")
                    assert app.store.db.execute("select count(*) from icons").fetchone()==(0,)
                # Libraries created by the previous version still contain the full encoded bytes.
                w,h=pic.image.size
                crc=protocol.color_crc(w,h,pic.codec,pic.encoded)
                with app.store.db:
                    app.store.db.execute("insert into icons values(?,?,?)",("library-smoke",crc,pic.encoded))
                    app.store.db.execute("insert into icon_details values(?,?,?,?,?,?)",
                                         ("library-smoke",crc,"Test photo",w,h,pic.codec))
                app.refresh_library()
                assert all(item.kind==protocol.EFFECT for item in app.library_items)
                assert app.send_button.cget("text")=="Send command"
                for mode in PRESETS:
                    legacy=replace(job,cached=True,preset=protocol.DEFAULT_PRESETS[mode])
                    assert not legacy.cached
                    assert all(frame.kind!=protocol.COLOR_ICON for frame in legacy.plan())
                app.tabs.select(app.image_tab)
                app.sync_actions()
                assert app.send_button.cget("text")=="Send photo"
                app.tabs.select(app.library_tab)
                assert not app.library_pager.winfo_manager()
                assert app.selected_item().label=="Beacon"
                app.tabs.select(app.text_tab)
                app.sync_actions()
                assert app.send_button.cget("text")=="Send message" and app.send_button.instate(["disabled"])
                app.tabs.select(app.diagnostics)
                app.sync_actions()
                assert not app.send_button.winfo_manager() and not app.progress_bar.winfo_manager()
                assert app.lcd_button.instate(["disabled"])
                tool_positions = {}
                for button in app.lcd_button.master.winfo_children():
                    grid = button.grid_info()
                    tool_positions[grid["row"],grid["column"]] = button.cget("text")
                assert tool_positions == {
                    (0,0): "LCD test", (1,0): "Repair transfer", (1,1): "Run 20 trials",
                }
                app.edit_presets()
                editor=app.preset_editor
                editor.load(PRESETS[1])
                editor.duplicate()
                name=f"Smoke preset {protocol.new_id():08x}"
                editor.name.set(name)
                editor.data.set("4")
                editor.save()
                assert editor.error.get()
                editor.data.set("2")
                editor.gap.set("250")
                editor.save()
                preset=app.presets[name]
                assert preset.mode==PRESETS[1]
                assert preset == app.store.load_presets()[name]
                job=app.picture_job(app.current_picture(),round_display.FULL,1)
                assert job.preset == preset and Job.deserialize(job.serialize()) == job
            finally:
                app.store.db.close()
                app.close()


def test_hangman_rules():
    initial = hangman.Round.start("  letter ")
    assert initial.visible_word=="------" and initial.misses==0
    with_t = initial.guess("T")
    assert with_t.visible_word=="--TT--" and with_t.guess("T") is with_t
    win = with_t.guess("L").guess("E").guess("R")
    assert win.won and win.visible_word=="LETTER" and win.guess("X") is win
    lose = with_t
    figure = (122,67,162,140)
    pixels = hangman.preview(lose).crop(figure).tobytes()
    for misses,letter in enumerate("ABCDFG",start=1):
        lose = lose.guess(letter)
        assert lose.misses==misses
        drawing = hangman.preview(lose).crop(figure).tobytes()
        assert drawing!=pixels
        pixels = drawing
    assert lose.lost and lose.visible_word=="LETTER" and lose.guess("R") is lose
    for invalid in ("","A B","012","é","A"*13):
        try:
            hangman.Round.start(invalid)
            assert False,invalid
        except ValueError:
            pass
    longest = hangman.Round.start("TRANSMISSION")
    assert len(longest.visible_word)==12
    for mode in PRESETS:
        job = Job(1,"Hangman board",protocol.HANGMAN,0,0,0,0,b"",longest.encode(),mode)
        frames = job.plan()
        assert len(frames)==2 and frames[0]==frames[1]
        assert frames[0].kind==protocol.COLOR_ICON
        assert len(protocol.range_wire(frames[0],1))<=32


def test_hangman_tab():
    with TemporaryDirectory() as data_dir, patch.object(desktop_app,"LOCAL",Path(data_dir)):
        root = tk.Tk()
        root.withdraw()
        app = desktop_app.App(root)
        try:
            app.tabs.select(app.hangman_tab)
            app.hangman_word.set("WAVES")
            assert app.hangman_entry.cget("show")
            assert app.send_button.instate(["disabled"])
            with patch.object(app,"tx",Mock()), patch.object(app,"rx",Mock(version=9,supports_hangman=False)):
                app.sync_actions()
                assert app.send_button.instate(["disabled"]) and "Update" in app.hangman_note.get()
            with patch.object(app,"tx",Mock()), patch.object(app,"launch") as launch:
                app.sync_actions()
                assert app.send_button.cget("text")=="Start Hangman"
                app.send_button.invoke()
                assert app.hangman_word.get()=="" and app.hangman_round.visible_word=="-----"
                assert not app.last and launch.call_count==1
                first = app.hangman_round
                keypress = Mock(char="a",state=0,widget=app.hangman_entry)
                assert app.hangman_key(keypress) is None and app.hangman_round is first
                keypress.widget = app.hangman_tab
                assert app.hangman_key(keypress)=="break"
                turn = app.hangman_round
                app.sync_actions()
                assert turn.visible_word=="-A---" and app.hangman_letters["A"].instate(["disabled"])
                assert app.hangman_key(keypress) is None and launch.call_count==2
                app.tabs.select(app.text_tab)
                assert app.hangman_key(Mock(char="w",state=0,widget=app.text)) is None
                app.tabs.select(app.hangman_tab)
                with patch.object(app,"worker",Mock()):
                    app.sync_actions()
                    assert app.hangman_letters["W"].instate(["disabled"])
                    assert app.hangman_key(Mock(char="w",state=0,widget=app.hangman_tab)) is None
                app.sync_actions()
                app.hangman_resend.invoke()
                assert launch.call_count==3 and app.hangman_round is turn
        finally:
            app.store.db.close()
            app.close()


def test_hangman_receipt():
    board = hangman.Round.start("WAVES")
    job = Job(15,"Hangman board",protocol.HANGMAN,0,0,0,0,b"",board.encode(),PRESETS[0])
    tx = Mock(version=5)
    tx.closed.is_set.return_value = False
    rx = Mock(version=9,supports_hangman=True,ppm_hint=False)
    stop = threading.Event()
    for receipt,status in (("1","Hangman board displayed"),("0","Hangman board received · display unavailable")):
        def wait(accept,*args):
            assert not accept("HANGMAN 00000001 1") and not accept("EFFECT 0000000f 1")
            reply = f"HANGMAN 0000000f {receipt}"
            assert accept(reply)
            return 2,reply
        rx.wait.side_effect = wait
        result = send(tx,rx,job,job.plan(),stop,Mock(),1)
        assert result.success==(receipt=="1") and result.status==status
        rx.write.assert_not_called()
    rx.wait.side_effect = TimeoutError
    assert send(tx,rx,job,job.plan(),stop,Mock()).status=="Receiver did not confirm the board"
    assert send(tx,None,job,job.plan(),stop,Mock()).status=="Sent · reception unknown"
    rx.supports_hangman = False
    tx.reset_mock()
    try:
        send(tx,rx,job,job.plan(),stop,Mock())
        assert False,"Old receiver firmware must not start a game"
    except ValueError:
        tx.write.assert_not_called()


def test_photo_diagnostics():
    job=Job(15,"Test",protocol.COLOR,1,1,0,protocol.PALETTE,b"a",b"a",PRESETS[0])
    tx=Mock(version=5)
    rx=Mock(version=7)
    try:
        send(tx,rx,job,job.plan(),None,None)
        assert False,"Old firmware must not receive an automatically stored photo"
    except ValueError as exc:
        assert "v8" in str(exc)
    tx.write.assert_not_called()
    rx.version=8
    for preset,mode in ((PRESETS[0],0),(PRESETS[2],1)):
        trial=replace(job,preset=preset)
        rx.wait.side_effect=TimeoutError("receiver offline")
        try:
            send(tx,rx,trial,trial.plan(),None,None)
            assert False,"A connected receiver must acknowledge the expected photo"
        except TimeoutError:
            pass
        rx.write.assert_called_with(f"photo expect 0000000f {mode}")
        tx.write.assert_not_called()
    for reason in ("Missing chunks","Low image memory","Power dipped"):
        rx.wait.side_effect=[(2,f"PHOTO STATUS 0000000f {reason}")]
        result=photo_status(rx,job,None,0)
        assert not result.success and reason in result.status
        assert result.incomplete==(reason=="Missing chunks")
    crc=protocol.color_crc(1,1,job.codec,job.encoded)
    rx.wait.side_effect=[(2,"PHOTO STATUS 0000000f drawing"),(3,f"VERIFIED 0000000f {crc:08x} 3 1 1 1 1")]
    assert photo_status(rx,job,None,0).success


def test_photo_repair():
    job=Job(15,"Logo",protocol.COLOR,240,240,0,protocol.PALETTE,b"",bytes(range(200)),PRESETS[-1])
    frames=job.plan()
    missing=[frames[0],frames[2]]
    result=SendResult("ESP32 · Missing chunks",incomplete=True)
    with patch("transport.repair_plan",return_value=missing) as plan, patch(
            "transport.send",side_effect=[result,SendResult("Verified",5,True)]) as air:
        received=send_photo_with_repair(Mock(),Mock(),job,frames,threading.Event(),Mock(),Mock(),1)
        retry=plan.call_args.args[1]
        assert retry.id==job.id and retry.plan()==frames and retry.preset.mode==PRESETS[1]
        assert air.call_count==2 and air.call_args.args[3]==missing and received.success
    with patch("transport.send",return_value=SendResult("Power dipped")) as air:
        assert not send_photo_with_repair(Mock(),Mock(),job,frames,threading.Event(),Mock(),Mock(),1).success
        assert air.call_count==1


def test_coded_photo():
    small = Job(15,"Logo",protocol.COLOR,240,240,0,protocol.CIRCLE_MASKS,b"",bytes(350),PRESETS[1],coded=True)
    assert len(small.plan())==6
    assert abs(protocol.total_seconds(small.plan(),small.preset)-
               protocol.coded_photo_seconds(350,small.preset))<1e-8
    assert Job.deserialize(small.serialize())==replace(small,canonical=small.encoded)
    preset=small.preset
    for capability, expect_coded in ((None,True),(False,False),(True,True)):
        rx=Mock(supports_coded_photo=capability) if capability is not None else None
        assert desktop_app.App.coded_photos(Mock(rx=rx),preset)==expect_coded
    assert not desktop_app.App.coded_photos(Mock(rx=None),replace(preset,mode=PRESETS[2]))
    legacy = replace(small,preset=protocol.DEFAULT_PRESETS[PRESETS[2]])
    assert not legacy.coded and legacy.plan()[0].kind==protocol.COLOR_START

    large=replace(small,encoded=bytes(26000))
    rx=Mock()
    rx.wait.side_effect=[(0,f"CMISSING 0000000f {first} {mask.to_bytes(16,'little').hex()}")
                         for first,mask in ((0,1),(128,0),(256,1))]
    missing=repair_plan(rx,large)
    assert all(f.kind==protocol.COLOR_CODED_DATA for f in missing)
    assert {protocol.photo_chunk_index(f) for f in missing}=={0,256}

    for first_mode, repair_mode in ((PRESETS[0],PRESETS[0]),(PRESETS[-1],PRESETS[1])):
        job=replace(large,preset=protocol.DEFAULT_PRESETS[first_mode])
        partial=SendResult("Missing chunks",incomplete=True)
        last=SendResult("Verified",elapsed=8,success=True)
        with patch("transport.repair_plan",side_effect=[missing,missing[:1]]) as plan, patch(
                "transport.send",side_effect=[partial,replace(partial),last]) as air:
            result=send_photo_with_repair(Mock(),Mock(),job,job.plan(),threading.Event(),Mock(),Mock(),1)
            assert result.success and air.call_count==3 and plan.call_count==2
            assert [call.args[2].preset.mode for call in air.call_args_list]==[first_mode,repair_mode,repair_mode]
            assert air.call_args.args[3]==missing[:1]


def test_receiver_reconnect():
    for ident in ("original","different"):
        port=Port.__new__(Port)
        port.name,port.role,port.identity,port.version="test","RX","original",8
        port.ready,port.closed=threading.Event(),threading.Event()
        port.port_lock=threading.Lock()
        port.report,port.serial=Mock(),Mock()
        candidate=Mock(in_waiting=80)
        candidate.read.return_value=f"VERIFIED sample\nLINK RX 8 {ident}\n".encode()
        with patch("transport.serial.Serial",return_value=candidate):
            if ident=="original":
                assert port.reopen_receiver()==b"VERIFIED sample\n"
                assert port.serial is candidate and port.ready.is_set()
                assert candidate.dtr is False and candidate.rts is False
            else:
                try:
                    port.reopen_receiver()
                    assert False,"A replacement receiver must not take over a transfer"
                except ValueError:
                    candidate.close.assert_called_once()


if __name__ == "__main__":
    test_image_preparation()
    test_photo_diagnostics()
    test_photo_repair()
    test_coded_photo()
    test_receiver_reconnect()
    test_hangman_rules()
    test_hangman_tab()
    test_hangman_receipt()
    test_desktop()
    print("PASS desktop image preparation, UI and settings")
