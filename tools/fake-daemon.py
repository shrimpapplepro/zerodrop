#!/usr/bin/env python3
"""A stand-in for zerodrop-daemon, to see every screen in the simulator, where
there is no AWDL radio. Speaks the same JSON lines (daemon/src/ipc.rs).

    ZERODROP_DAEMON=$PWD/tools/fake-daemon.py build/darwin-arm64/Debug/zerodrop

FAKE picks what happens: normal (default), empty, noadapter, setup,
unsupported, request, link, receive, fail, cjk (names Inter can't write),
crash (dies during the first transfer), dead (dies at every start), twice (a
file arrives, and the next one fails right after it), late (a request 6 s
after the start, in the middle of something else).
"""
import json
import os
import sys
import threading
import time

mode = os.environ.get("FAKE", "normal")
lock = threading.Lock()
cancelled = threading.Event()


def emit(ev, **fields):
    with lock:
        sys.stdout.write(json.dumps({"ev": ev, **fields}) + "\n")
        sys.stdout.flush()


def transfer(start, done, total):
    cancelled.clear()
    for i in range(21):
        if mode == "crash" and i == 7:
            os._exit(1)
        if cancelled.is_set():
            emit(done, ok=False, alias="Test iPhone", text="Cancelled")
            return
        emit("progress", done=total * i // 20, total=total, speed=6_400_000)
        time.sleep(0.2)
    emit(done, ok=True, alias="Test iPhone", text=start, files=1, paths=["/tmp/IMG_0042.HEIC"])


def browse():
    if mode in ("noadapter", "setup", "unsupported"):
        return
    emit("scan", active=True)
    if mode == "empty":
        time.sleep(1)
        emit("devices", list=[], hidden=2)
        return
    time.sleep(0.5)
    if mode == "cjk":
        emit("devices", hidden=0, list=[
            {"fp": "王小明的 iPhone|iPhone18,2", "alias": "王小明的 iPhone", "model": "iPhone", "type": "mobile"},
            {"fp": "さくらのiPad|", "alias": "さくらのiPad", "model": "", "type": "unknown"},
            {"fp": "Điện thoại của Hà|", "alias": "Điện thoại của Hà", "model": "", "type": "mobile"},
            {"fp": "서연의 MacBook|", "alias": "서연의 MacBook", "model": "", "type": "laptop"},
        ])
        return
    emit("devices", hidden=1, list=[
        {"fp": "Test iPhone|iPhone18,2", "alias": "Test iPhone", "model": "iPhone", "type": "mobile"},
        {"fp": "Test iPad|iPad16,3", "alias": "Test iPad", "model": "iPad", "type": "mobile"},
        {"fp": "Test MacBook|Mac16,1", "alias": "Test MacBook", "model": "MacBook", "type": "laptop"},
    ])


if mode == "dead":
    sys.exit(1)
emit("ready", alias="Test Zero", dest="/home/test/Downloads", auto_accept="--auto-accept" in sys.argv)
emit("radio", state="starting")
if mode == "noadapter":
    emit("radio", state="down", kind="no_adapter", text="Plug in the USB Wi-Fi adapter.")
elif mode == "unsupported":
    emit("radio", state="down", kind="unsupported", text="This adapter doesn't work with AirDrop (rtw88_8821au).")
elif mode == "setup":
    emit("radio", state="down", kind="setup", text="AirDrop isn't set up yet. Press OK.")
else:
    emit("radio", state="up", driver="mt76x2u", channel=149)
files = [{"name": "IMG_0042.HEIC", "size": 3_400_000}, {"name": "IMG_0043.MOV", "size": 41_000_000}]
if mode == "cjk":
    files = [{"name": "台北101夜景.HEIC", "size": 3_400_000}, {"name": "鎌倉の海.MOV", "size": 41_000_000}]
    emit("request", alias="王小明的 iPhone", model="iPhone18,2", count=2, total=44_400_000, link=False, files=files)
if mode == "late":
    threading.Timer(6, emit, ["request"], {"alias": "Test iPhone", "model": "iPhone18,2", "count": 2, "total": 44_400_000,
                                           "link": False, "files": files}).start()
if mode == "twice":
    emit("recv_done", ok=True, alias="Test iPhone", text="1 file, 3.4 MB from Test iPhone", files=1, paths=["/tmp/IMG_0042.HEIC"])
    time.sleep(1.5)
    emit("recv_done", ok=False, alias="Test iPhone", text="The other device stopped.")
if mode in ("request", "receive"):
    emit("request", alias="Test iPhone", model="iPhone18,2", count=2, total=44_400_000, link=False, files=files)
if mode == "link":
    emit("message", alias="Test iPhone", text="https://example.com/a/long page/that-would-wrap/in-its-row?with=query&and=more")

for line in sys.stdin:
    command = json.loads(line)
    what = command["cmd"]
    if what == "quit":
        break
    if what == "refresh" and mode == "setup":  # as after a successful setup
        mode = "normal"
        emit("radio", state="up", driver="mt76x2u", channel=149)
    if what == "browse" and command["on"] or what == "refresh":
        browse()
    elif what == "cancel":
        cancelled.set()
    elif what == "answer":
        if command["accept"]:
            emit("recv_start", alias="Test iPhone", count=2, total=44_400_000)
            threading.Thread(target=transfer, args=("2 files, 44 MB from Test iPhone", "recv_done", 44_400_000), daemon=True).start()
        else:
            emit("request_ended", alias="Test iPhone", text="Declined")
    elif what in ("send_files", "send_text"):
        alias = command["fp"].split("|")[0]
        emit("send_waiting", alias=alias, count=1, total=3_400_000, text=what == "send_text")
        if mode == "fail":
            emit("send_done", ok=False, alias=alias, text=f"{alias} declined, or nobody answered.")
            continue
        time.sleep(1)
        emit("send_accepted", total=3_400_000)
        threading.Thread(target=transfer, args=(f"1 file, 3.4 MB to {alias}", "send_done", 3_400_000), daemon=True).start()
emit("stopped")
