#!/usr/bin/env python3
"""
CIDOO V75 Plus hardware control, RTC sync & 15 FPS CMED media uploader CLI (MCUmgr group 68).

Supports videos (.mov/.mp4/.webm via ffmpeg), animated GIF/WebP/APNG, and static images
(.png/.jpg/.heic) across 3 independent U9 8MB partitions:
  - boot  (0x000000, 2,688 KB -> up to 5.5s @ 15 FPS in PAL8)
  - slot1 (0x2A0000, 2,752 KB -> up to 5.6s @ 15 FPS in PAL8, or lossless RAW565)
  - slot2 (0x550000, 2,752 KB -> up to 5.6s @ 15 FPS in PAL8, or lossless RAW565)

Usage:
    .venv/bin/python tools/cidoo_ctl.py --port /dev/cu.usbmodem21701 status
    .venv/bin/python tools/cidoo_ctl.py --port /dev/cu.usbmodem21701 sync-time
    .venv/bin/python tools/cidoo_ctl.py --port /dev/cu.usbmodem21701 lcd cycle|replay-boot
    .venv/bin/python tools/cidoo_ctl.py --port /dev/cu.usbmodem21701 upload-media boot ../bootanimation.mov
    .venv/bin/python tools/cidoo_ctl.py --port /dev/cu.usbmodem21701 upload-media slot1 photo.png
    .venv/bin/python tools/cidoo_ctl.py --port /dev/cu.usbmodem21701 upload-media slot2 anim.gif
"""

import argparse
import datetime
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import restore_original as smp
import cidoo_dfu as dfu

CIDOO_GROUP   = 68
CMD_STATUS    = 0
CMD_RTC_SET   = 1
CMD_U9_READ   = 2
CMD_LCD       = 3
CMD_U9_ERASE  = 4
CMD_U9_WRITE  = 5
CMD_MEDIA_CFG = 6
CMD_RF_PAIR   = 7
CMD_SLEEP     = 8

LCD_W = 240
LCD_H = 135
RAW565_BYTES = LCD_W * LCD_H * 2        # 64,800 B
PAL8_BYTES   = 512 + LCD_W * LCD_H      # 32,912 B
BLOCK_SIZE   = 65536                    # 64 KB erase block

CMED_MAGIC      = 0x44454D43            # "CMED"
CMED_VERSION    = 1
CMED_HDR_SIZE   = 64
CMED_FMT_RAW565 = 1
CMED_FMT_PAL8   = 2

PARTITIONS = {
    "boot":  (0x000000, 42 * BLOCK_SIZE, 75),  # 2,688 KB, default cap 5.0s @ 15fps = 75f (max 83f)
    "slot1": (0x2A0000, 43 * BLOCK_SIZE, 85),  # 2,752 KB, up to 85f PAL8 = 5.6s @ 15fps
    "slot2": (0x550000, 43 * BLOCK_SIZE, 85),  # 2,752 KB, up to 85f PAL8 = 5.6s @ 15fps
}

VIDEO_EXTS = {".mov", ".mp4", ".m4v", ".webm", ".mkv", ".avi", ".mpg", ".mpeg"}

MODE_NAMES     = {0: "BLE", 1: "2.4GHz", 2: "USB"}
RF_STATE_NAMES = {0: "OFF", 1: "SEARCHING", 2: "CONNECTED", 3: "PAIRING"}
CHG_NAMES      = {0: "Battery", 1: "Charging", 2: "Full"}
LCD_MODE_NAMES = {0: "Dashboard", 1: "Slot 1", 2: "Slot 2"}
LCD_TO_NAMES   = {0: "30s", 1: "1m", 2: "2m", 3: "5m", 4: "10m", 5: "Never"}
LCD_TO_PARSE   = {"30s": 0, "1m": 1, "2m": 2, "5m": 3, "10m": 4, "never": 5, "0": 0, "1": 1, "2": 2, "3": 3, "4": 4, "5": 5}
OS_SLOT_NAMES  = {0: "USB", 1: "2.4G", 2: "BLE1", 3: "BLE2", 4: "BLE3"}
SLEEP_TO_NAMES = {0: "5m", 1: "15m", 2: "30m", 3: "60m", 4: "120m", 5: "Never"}
SLEEP_TO_PARSE = {"5m": 0, "15m": 1, "30m": 2, "60m": 3, "120m": 4, "never": 5, "0": 0, "1": 1, "2": 2, "3": 3, "4": 4, "5": 5}
FMT_NAMES      = {0: "Empty", 1: "RAW565", 2: "PAL8"}
WDAY_NAMES     = ["Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"]


def get_status(client):
    r = client.request(smp.SMP_OP_READ_REQ, CIDOO_GROUP, CMD_STATUS, [])
    if r.get("rc", -1) != 0:
        raise RuntimeError(f"Status error: {r}")
    return r


def fmt_slot(r, prefix):
    f = r.get(f"{prefix}_f", 0)
    fmt = FMT_NAMES.get(r.get(f"{prefix}_fmt", 0), "?")
    fps = r.get(f"{prefix}_fps", 0)
    if f == 0:
        return "empty"
    if f == 1:
        return f"1f ({fmt})"
    return f"{f}f ({fmt} @ {fps}fps, {f / max(fps, 1):.1f}s)"


def cmd_status(client):
    r = get_status(client)
    mode = MODE_NAMES.get(r.get("mode"), str(r.get("mode")))
    chg = CHG_NAMES.get(r.get("chg"), str(r.get("chg")))
    print(f"Mode Switch : {mode}")
    if "os" in r:
        slot = OS_SLOT_NAMES.get(r.get("os_slot"), "")
        slot_s = f" (Slot: {slot})" if slot else ""
        print(f"OS Mode     : {'Win' if r['os'] == 1 else 'Mac'}{slot_s}")
    if "sleep_to" in r:
        print(f"Deep Sleep  : {SLEEP_TO_NAMES.get(r['sleep_to'], str(r['sleep_to']))} (battery idle)")
    print(f"Power / USB : VBUS={r.get('vbus')} ({chg})")
    print(f"Battery     : {r.get('bat_mv')} mV ({r.get('bat_pct')}%)")
    jedec = r.get("u9_jedec", 0)
    u9_id = r.get("u9_id", 0)
    print(f"U9 Flash    : JEDEC=0x{jedec:06X}, Dual-ID=0x{u9_id:04X}")
    if "lcd_on" in r:
        lm = LCD_MODE_NAMES.get(r.get("lcd_mode", 0), str(r.get("lcd_mode")))
        bri = r.get("lcd_bri")
        bri_s = f", Bri={bri}/5" if bri is not None else ""
        to = r.get("lcd_to")
        to_s = f", Timeout={LCD_TO_NAMES.get(to, str(to))}" if to is not None else ""
        c12 = r.get("lcd_12h")
        c12_s = f", Clock={'12h' if c12 else '24h'}" if c12 is not None else ""
        pwm_cnt = r.get("pwm_cnt")
        pwm_s = f", PWM1_cnt={pwm_cnt}" if pwm_cnt else ""
        wpm = r.get("wpm")
        wpm_s = f", WPM={wpm}" if wpm is not None else ""
        fms = r.get("f_ms", 0)
        fms_s = f", last frame={fms}ms ({1000/fms:.1f}fps max)" if fms > 0 else ""
        print(f"TFT LCD     : {'ON' if r['lcd_on'] else 'OFF'}  (Mode: {lm}{bri_s}{to_s}{c12_s}{pwm_s}{wpm_s}{fms_s})")
        if "boot_f" in r:
            print(f"U9 CMED     : Boot={fmt_slot(r, 'boot')} | "
                  f"Slot1={fmt_slot(r, 's1')} | Slot2={fmt_slot(r, 's2')}")
    if "rf_st" in r:
        rst = RF_STATE_NAMES.get(r.get("rf_st", 0), str(r.get("rf_st")))
        rf_id = r.get("rf_id", 0)
        print(f"RF 2.4GHz   : {rst}  (DongleID=0x{rf_id:08X}, ch={r.get('rf_ch', 0)}, "
              f"tx_ok={r.get('rf_ok', 0)}, tx_fail={r.get('rf_fail', 0)}, "
              f"rx_ack={r.get('rf_ack', 0)}, rx_raw={r.get('rf_raw', 0)}, "
              f"rx_to={r.get('rf_to', 0)}, rec={r.get('rf_rec', 0)}, "
              f"leds=0x{r.get('rf_leds', 0):02X}, rssi={r.get('rf_rssi', 0)} dBm)")
    if r.get("rtc_ok"):
        w = WDAY_NAMES[r.get("wday", 0) % 7]
        print(f"H8563T RTC  : {r['year']:04d}-{r['mon']:02d}-{r['day']:02d} ({w}) "
              f"{r['hour']:02d}:{r['min']:02d}:{r['sec']:02d}  (VL={r.get('vl')})")
    else:
        print("H8563T RTC  : NOT DETECTED")


def cmd_sync_time(client):
    now = datetime.datetime.now()
    wday = (now.weekday() + 1) % 7
    pairs = [
        ("year", smp.cbor_encode_uint(now.year)),
        ("mon",  smp.cbor_encode_uint(now.month)),
        ("day",  smp.cbor_encode_uint(now.day)),
        ("wday", smp.cbor_encode_uint(wday)),
        ("hour", smp.cbor_encode_uint(now.hour)),
        ("min",  smp.cbor_encode_uint(now.minute)),
        ("sec",  smp.cbor_encode_uint(now.second)),
    ]
    r = client.request(smp.SMP_OP_WRITE_REQ, CIDOO_GROUP, CMD_RTC_SET, pairs)
    if r.get("rc", -1) != 0:
        print(f"RTC set failed: {r}")
        sys.exit(1)
    print(f"Synced H8563T RTC -> {now.strftime('%Y-%m-%d (%a) %H:%M:%S')}")


def cmd_u9_read(client, off, length):
    pairs = [
        ("off", smp.cbor_encode_uint(off)),
        ("len", smp.cbor_encode_uint(min(length, 256))),
    ]
    r = client.request(smp.SMP_OP_READ_REQ, CIDOO_GROUP, CMD_U9_READ, pairs)
    if r.get("rc", -1) != 0:
        print(f"U9 read failed: {r}")
        sys.exit(1)
    data = r.get("data", b"")
    print(f"U9 @ 0x{off:06X} ({len(data)} bytes):")
    for i in range(0, len(data), 16):
        hp = " ".join(f"{b:02x}" for b in data[i:i + 16])
        ap = "".join(chr(b) if 32 <= b < 127 else "." for b in data[i:i + 16])
        print(f"  {off + i:06X}: {hp:<48s}  {ap}")


def cmd_lcd(client, action, value=None):
    if action == "brightness":
        if value is None:
            print("Specify brightness level 1..5 (e.g. lcd brightness 3)")
            sys.exit(1)
        lvl = max(1, min(5, int(value)))
        pairs = [
            ("op", smp.cbor_encode_uint(6)),
            ("bri", smp.cbor_encode_uint(lvl)),
        ]
    elif action == "timeout":
        if value is None or value.lower() not in LCD_TO_PARSE:
            print("Specify timeout: 30s | 1m | 2m | 5m | 10m | never")
            sys.exit(1)
        tidx = LCD_TO_PARSE[value.lower()]
        pairs = [
            ("op", smp.cbor_encode_uint(7)),
            ("to", smp.cbor_encode_uint(tidx)),
        ]
    elif action == "clock":
        if value is None or value.lower() not in ("12h", "24h"):
            print("Specify clock format: 12h | 24h")
            sys.exit(1)
        pairs = [
            ("op", smp.cbor_encode_uint(8)),
            ("c12", smp.cbor_encode_uint(1 if value.lower() == "12h" else 0)),
        ]
    elif action in ("dashboard", "slot1", "slot2"):
        mode_val = {"dashboard": 0, "slot1": 1, "slot2": 2}[action]
        pairs = [
            ("op", smp.cbor_encode_uint(4)),
            ("mode", smp.cbor_encode_uint(mode_val)),
        ]
    else:
        op = {
            "off": 0, "on": 1, "toggle": 2, "cycle": 3, "replay-boot": 5,
        }[action]
        pairs = [("op", smp.cbor_encode_uint(op))]

    r = client.request(smp.SMP_OP_WRITE_REQ, CIDOO_GROUP, CMD_LCD, pairs)
    if r.get("rc", -1) != 0:
        print(f"LCD command failed: {r}")
        sys.exit(1)
    lm = LCD_MODE_NAMES.get(r.get("lcd_mode", 0), str(r.get("lcd_mode")))
    bri = r.get("lcd_bri")
    bri_s = f", Bri={bri}/5" if bri is not None else ""
    to = r.get("lcd_to")
    to_s = f", Timeout={LCD_TO_NAMES.get(to, str(to))}" if to is not None else ""
    print(f"LCD -> {action} (Active Mode: {lm}{bri_s}{to_s})")


def rgb_to_be565(r, g, b):
    px = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
    return ((px >> 8) & 0xFF), (px & 0xFF)


def fit_rgb_image(img, fit="cover", bg=(0, 0, 0)):
    from PIL import Image, ImageOps

    rgba = img.convert("RGBA")
    canvas = Image.new("RGBA", rgba.size, bg + (255,))
    canvas.alpha_composite(rgba)
    rgb = canvas.convert("RGB")

    if rgb.size == (LCD_W, LCD_H):
        return rgb
    if fit == "stretch":
        return rgb.resize((LCD_W, LCD_H), Image.Resampling.LANCZOS)
    elif fit == "contain":
        return ImageOps.pad(rgb, (LCD_W, LCD_H), method=Image.Resampling.LANCZOS, color=bg)
    else:
        return ImageOps.fit(rgb, (LCD_W, LCD_H), method=Image.Resampling.LANCZOS)


def encode_raw565(rgb_img):
    raw = rgb_img.tobytes()
    buf = bytearray(RAW565_BYTES)
    j = 0
    for i in range(0, len(raw), 3):
        hi, lo = rgb_to_be565(raw[i], raw[i + 1], raw[i + 2])
        buf[j] = hi
        buf[j + 1] = lo
        j += 2
    return bytes(buf)


def encode_pal8(rgb_img):
    """Adaptive 256-color median-cut palette + Floyd-Steinberg dither -> 512 B BE565 LUT + 32,400 B indices."""
    from PIL import Image

    q = rgb_img.quantize(colors=256, method=Image.Quantize.MEDIANCUT,
                         dither=Image.Dither.FLOYDSTEINBERG)
    pal_rgb = q.getpalette() or [0] * 768
    if len(pal_rgb) < 768:
        pal_rgb = list(pal_rgb) + [0] * (768 - len(pal_rgb))

    pal_be = bytearray(512)
    for c in range(256):
        hi, lo = rgb_to_be565(pal_rgb[c * 3], pal_rgb[c * 3 + 1], pal_rgb[c * 3 + 2])
        pal_be[c * 2] = hi
        pal_be[c * 2 + 1] = lo

    return bytes(pal_be) + q.tobytes()


def decode_video_with_ffmpeg(path, fps, max_frames, fit, bg):
    from PIL import Image

    if not shutil.which("ffmpeg"):
        raise RuntimeError("ffmpeg is required to decode video files (brew install ffmpeg)")

    if fit == "stretch":
        vf = f"fps={fps},scale={LCD_W}:{LCD_H}:flags=lanczos"
    elif fit == "contain":
        bg_hex = f"0x{bg[0]:02x}{bg[1]:02x}{bg[2]:02x}"
        vf = (f"fps={fps},scale={LCD_W}:{LCD_H}:force_original_aspect_ratio=decrease:flags=lanczos,"
              f"pad={LCD_W}:{LCD_H}:(ow-iw)/2:(oh-ih)/2:color={bg_hex}")
    else:  # cover
        vf = (f"fps={fps},scale={LCD_W}:{LCD_H}:force_original_aspect_ratio=increase:flags=lanczos,"
              f"crop={LCD_W}:{LCD_H}")

    with tempfile.TemporaryDirectory() as td:
        out_pat = os.path.join(td, "f_%04d.png")
        cmd = [
            "ffmpeg", "-y", "-v", "error", "-i", path,
            "-vf", vf, "-frames:v", str(max_frames), out_pat
        ]
        subprocess.run(cmd, check=True)
        files = sorted(f for f in os.listdir(td) if f.endswith(".png"))
        imgs = []
        for fn in files[:max_frames]:
            with Image.open(os.path.join(td, fn)) as im:
                imgs.append(im.convert("RGB").copy())
        return imgs


def decode_image_or_gif(path, fps, max_frames, fit, bg):
    """Resamples animated GIF/WebP/APNG onto a consistent `fps` timeline (or loads single image)."""
    from PIL import Image, ImageSequence

    with Image.open(path) as im:
        n_src = getattr(im, "n_frames", 1)
        if n_src <= 1:
            return [fit_rgb_image(im, fit=fit, bg=bg)]

        # Collect source frames + cumulative timestamps in ms
        src_frames = []
        t_cur = 0.0
        for fr in ImageSequence.Iterator(im):
            dur = float(fr.info.get("duration", im.info.get("duration", 67)) or 67)
            if dur < 15.0:
                dur = 67.0
            src_frames.append((t_cur, t_cur + dur, fit_rgb_image(fr, fit=fit, bg=bg)))
            t_cur += dur

        total_ms = t_cur
        step_ms = 1000.0 / float(fps)
        n_out = max(1, min(max_frames, int(round(total_ms / step_ms))))
        out = []
        si = 0
        for k in range(n_out):
            ts = k * step_ms
            while si + 1 < len(src_frames) and src_frames[si][1] <= ts:
                si += 1
            out.append(src_frames[si][2])
        return out


def build_cmed_blob(rgb_frames, fps, fmt_choice, part_size):
    n = len(rgb_frames)
    if fmt_choice == "auto":
        fmt = CMED_FMT_RAW565 if n == 1 else CMED_FMT_PAL8
    elif fmt_choice == "raw565":
        fmt = CMED_FMT_RAW565
    else:
        fmt = CMED_FMT_PAL8

    frame_bytes = RAW565_BYTES if fmt == CMED_FMT_RAW565 else PAL8_BYTES
    max_fit = (part_size - CMED_HDR_SIZE) // frame_bytes
    if n > max_fit:
        print(f"  Trimming from {n} to {max_fit} frames to fit partition ({part_size // 1024} KB)")
        rgb_frames = rgb_frames[:max_fit]
        n = len(rgb_frames)

    hdr = struct.pack(
        "<IBBHHHHHI44s",
        CMED_MAGIC, CMED_VERSION, fmt, fps, n, LCD_W, LCD_H, 0, frame_bytes, b"\x00" * 44
    )
    assert len(hdr) == CMED_HDR_SIZE

    enc = encode_raw565 if fmt == CMED_FMT_RAW565 else encode_pal8
    chunks = [hdr] + [enc(im) for im in rgb_frames]
    return b"".join(chunks), fmt, n, frame_bytes


def upload_cmed_blob(client, target, blob, fmt, n_frames, fps, is_ble):
    part_addr, part_size, _ = PARTITIONS[target]
    if len(blob) > part_size:
        raise RuntimeError(f"Blob ({len(blob)} B) exceeds {target} partition ({part_size} B)")

    n_blks = (len(blob) + BLOCK_SIZE - 1) // BLOCK_SIZE
    fmt_name = FMT_NAMES[fmt]
    print(f"Uploading {target.upper()} ({n_frames}f, {fmt_name} @ {fps}fps, "
          f"{len(blob) / 1024:.1f} KB = {n_blks} x 64KB blocks @ 0x{part_addr:06X})...")

    t0 = time.monotonic()
    # 1. Erase needed 64 KB blocks
    for b in range(n_blks):
        blk_addr = part_addr + b * BLOCK_SIZE
        r = client.request(smp.SMP_OP_WRITE_REQ, CIDOO_GROUP, CMD_U9_ERASE,
                           [("off", smp.cbor_encode_uint(blk_addr))])
        if r.get("rc", -1) != 0:
            raise RuntimeError(f"Erase failed @ 0x{blk_addr:06X}: {r}")
        print(f"\r  Erasing blocks: {b + 1}/{n_blks}", end="", flush=True)
    print(f"\r  Erased {n_blks} blocks in {time.monotonic() - t0:.1f}s          ")

    # 2. Stream packed CMED blob in 384 B USB chunks (192 B BLE)
    chunk_sz = 192 if is_ble else 384
    t_wr = time.monotonic()
    total = len(blob)
    for off in range(0, total, chunk_sz):
        chunk = blob[off:off + chunk_sz]
        r = client.request(smp.SMP_OP_WRITE_REQ, CIDOO_GROUP, CMD_U9_WRITE, [
            ("off",  smp.cbor_encode_uint(part_addr + off)),
            ("data", smp.cbor_encode_bstr(chunk)),
        ])
        if r.get("rc", -1) != 0:
            raise RuntimeError(f"Write failed @ 0x{part_addr + off:06X}: {r}")
        sent = off + len(chunk)
        pct = sent * 100 // total
        el = max(time.monotonic() - t_wr, 0.001)
        kbps = (sent / 1024.0) / el
        print(f"\r  Writing [{pct:3d}%]  {sent // 1024}/{total // 1024} KB  ({kbps:.1f} KB/s)",
              end="", flush=True)

    el_wr = max(time.monotonic() - t_wr, 0.001)
    print(f"\nUploaded {total / 1024:.1f} KB in {el_wr:.1f}s ({(total / 1024.0) / el_wr:.1f} KB/s)")

    # 3. Rescan CMED headers on device & activate/replay immediately
    pairs = []
    if target == "boot":
        pairs = [("replay", smp.cbor_encode_uint(1))]
    elif target == "slot1":
        pairs = [("mode", smp.cbor_encode_uint(1))]
    else:
        pairs = [("mode", smp.cbor_encode_uint(2))]

    r = client.request(smp.SMP_OP_WRITE_REQ, CIDOO_GROUP, CMD_MEDIA_CFG, pairs)
    if r.get("rc", -1) != 0:
        raise RuntimeError(f"media rescan failed: {r}")
    print(f"Done! {target.upper()} is now active on the keyboard.")


def cmd_upload_media(client, target, path, fit, fps, fmt_choice, max_frames_override, bg_str, is_ble):
    bg = tuple(int(x.strip()) for x in bg_str.split(","))
    if len(bg) != 3:
        raise ValueError("--bg must be R,G,B (e.g. 0,0,0)")

    _, part_size, default_max = PARTITIONS[target]
    max_frames = max_frames_override if max_frames_override is not None else default_max

    ext = os.path.splitext(path)[1].lower()
    print(f"Decoding {path} @ {fps} FPS (fit={fit}, max_frames={max_frames})...")
    if ext in VIDEO_EXTS:
        rgb_frames = decode_video_with_ffmpeg(path, fps, max_frames, fit, bg)
    else:
        rgb_frames = decode_image_or_gif(path, fps, max_frames, fit, bg)

    if not rgb_frames:
        raise RuntimeError(f"No frames decoded from {path}")

    print(f"Encoding {len(rgb_frames)} frame(s) (format={fmt_choice})...")
    blob, fmt, n_frames, _ = build_cmed_blob(rgb_frames, fps, fmt_choice, part_size)
    upload_cmed_blob(client, target, blob, fmt, n_frames, fps, is_ble)


def cmd_import_stock_dump(client, dump_path, target, start_blk, count, fps, fmt_choice, is_ble):
    """Extract raw RGB565 frames from a stock 8MB U9 backup dump and upload in CMED format."""
    from PIL import Image

    _, part_size, _ = PARTITIONS[target]
    with open(dump_path, "rb") as f:
        u9 = f.read()

    rgb_frames = []
    for k in range(count):
        off = (start_blk + k) * BLOCK_SIZE
        raw = u9[off:off + RAW565_BYTES]
        rgb = bytearray(LCD_W * LCD_H * 3)
        j = 0
        for i in range(0, RAW565_BYTES, 2):
            px = (raw[i] << 8) | raw[i + 1]
            r5 = (px >> 11) & 0x1F
            g6 = (px >> 5) & 0x3F
            b5 = px & 0x1F
            rgb[j]     = (r5 << 3) | (r5 >> 2)
            rgb[j + 1] = (g6 << 2) | (g6 >> 4)
            rgb[j + 2] = (b5 << 3) | (b5 >> 2)
            j += 3
        rgb_frames.append(Image.frombytes("RGB", (LCD_W, LCD_H), bytes(rgb)))

    blob, fmt, n_frames, _ = build_cmed_blob(rgb_frames, fps, fmt_choice, part_size)
    upload_cmed_blob(client, target, blob, fmt, n_frames, fps, is_ble)


def cmd_rf_pair(client):
    r = client.request(smp.SMP_OP_WRITE_REQ, CIDOO_GROUP, CMD_RF_PAIR, [])
    if r.get("rc", -1) != 0:
        print(f"RF pair command failed: {r}")
        sys.exit(1)
    print("2.4 GHz pairing mode triggered (20s window — replug dongle now if pairing a new dongle)")


def cmd_sleep(client, action):
    if action == "now":
        pairs = [("op", smp.cbor_encode_uint(1))]
    else:
        if action.lower() not in SLEEP_TO_PARSE:
            print("Specify sleep timeout: 5m | 15m | 30m | 60m | 120m | never | now")
            sys.exit(1)
        pairs = [
            ("op", smp.cbor_encode_uint(0)),
            ("to", smp.cbor_encode_uint(SLEEP_TO_PARSE[action.lower()])),
        ]
    r = client.request(smp.SMP_OP_WRITE_REQ, CIDOO_GROUP, CMD_SLEEP, pairs)
    if r.get("rc", -1) != 0:
        print(f"Sleep command failed: {r}")
        sys.exit(1)
    if action == "now":
        print("Keyboard entering deep sleep now (press any key to wake)")
    else:
        st = SLEEP_TO_NAMES.get(r.get("sleep_to", 1), str(r.get("sleep_to")))
        print(f"Battery deep sleep timeout -> {st}")


def main():
    p = argparse.ArgumentParser(description="CIDOO V75 Plus hardware control & 15 FPS media CLI")
    p.add_argument("--port", help="mcumgr CDC-ACM port (e.g. /dev/cu.usbmodem21701)")
    p.add_argument("--ble", action="store_true", help="Connect over Bluetooth LE")
    sub = p.add_subparsers(dest="cmd", required=True)

    sub.add_parser("status", help="Show mode switch, VBUS, battery, U9 CMED slots, LCD, 2.4G RF, and RTC")
    sub.add_parser("sync-time", help="Sync Mac local time to H8563T RTC")
    sub.add_parser("rf-pair", help="Start 2.4 GHz dongle pairing mode (20s window)")

    ur = sub.add_parser("u9-read", help="Read bytes from U9 8MB external flash")
    ur.add_argument("offset", help="Hex or decimal byte offset (0x0..0x7FFFFF)")
    ur.add_argument("length", nargs="?", default="64", help="Bytes to read (1..256)")

    lc = sub.add_parser("lcd", help="Control TFT LCD power, display mode, brightness, timeout, and 12h/24h clock")
    lc.add_argument("action", choices=[
        "on", "off", "toggle", "cycle", "dashboard", "slot1", "slot2", "replay-boot", "brightness", "timeout", "clock"
    ])
    lc.add_argument("value", nargs="?", default=None, help="1..5 for brightness, 30s/1m/2m/5m/10m/never for timeout, 12h/24h for clock")

    sl = sub.add_parser("sleep", help="Set battery deep-sleep timeout or sleep immediately")
    sl.add_argument("action", choices=["5m", "15m", "30m", "60m", "120m", "never", "now"])

    um = sub.add_parser("upload-media", help="Encode & upload video/GIF/image to U9 CMED partition")
    um.add_argument("target", choices=["boot", "slot1", "slot2"], help="Target U9 partition")
    um.add_argument("file", help="Path to video (.mov/.mp4), GIF/WebP, or image (.png/.jpg)")
    um.add_argument("--fit", choices=["cover", "contain", "stretch"], default="cover",
                    help="Aspect resize mode (default: cover)")
    um.add_argument("--fps", type=int, default=15,
                    help="Consistent playback FPS (default: 15)")
    um.add_argument("--format", dest="fmt", choices=["auto", "pal8", "raw565"], default="auto",
                    help="Pixel format: auto (RAW565 static / PAL8 anim), pal8, or raw565")
    um.add_argument("--max-frames", type=int, default=None,
                    help="Max frames (default: 75 for 5s boot, 85 for slot1/slot2)")
    um.add_argument("--bg", default="0,0,0",
                    help="Background R,G,B for transparency/letterboxing (default: 0,0,0)")

    imp = sub.add_parser("import-stock", help="Re-encode frames from a stock 8MB U9 backup dump")
    imp.add_argument("dump", help="Path to v75plus_u9_external_8mb.bin")
    imp.add_argument("target", choices=["boot", "slot1", "slot2"])
    imp.add_argument("start_blk", type=int, help="Starting 64KB block in stock dump (e.g. 28=Moza, 29=Nyan)")
    imp.add_argument("count", type=int, help="Number of frames to extract")
    imp.add_argument("--fps", type=int, default=15)
    imp.add_argument("--format", dest="fmt", choices=["auto", "pal8", "raw565"], default="auto")

    args = p.parse_args()
    if not args.ble and not args.port:
        p.error("Specify --port <device> or --ble")

    client = dfu.BleDfuClient() if args.ble else dfu.DfuClient(args.port)
    try:
        if args.cmd == "status":
            cmd_status(client)
        elif args.cmd == "sync-time":
            cmd_sync_time(client)
        elif args.cmd == "rf-pair":
            cmd_rf_pair(client)
        elif args.cmd == "u9-read":
            cmd_u9_read(client, int(args.offset, 0), int(args.length, 0))
        elif args.cmd == "lcd":
            cmd_lcd(client, args.action, args.value)
        elif args.cmd == "sleep":
            cmd_sleep(client, args.action)
        elif args.cmd == "upload-media":
            cmd_upload_media(client, args.target, args.file, args.fit,
                             args.fps, args.fmt, args.max_frames, args.bg, args.ble)
        elif args.cmd == "import-stock":
            cmd_import_stock_dump(client, args.dump, args.target, args.start_blk,
                                  args.count, args.fps, args.fmt, args.ble)
    finally:
        client.close()


if __name__ == "__main__":
    main()
