#!/usr/bin/env python3
"""Live Mac display simulator for the ISMA Guitar Pedal.

Mirrors the XMC4700's live UI state (`pb`) and encoder GPIO pins over the
built-in SEGGER J-Link debugger (SWD, non-intrusive — does not halt the CPU
or require any firmware changes), renders the exact firmware C UI (`api/ui/`
and `api/pedalboard/`) natively on macOS, and streams the 480x320 screen plus
live knob/pin solder diagnostics to a local browser window.

Usage:
    python3 tools/display_sim.py              # live XMC4700 over J-Link
    python3 tools/display_sim.py --demo       # offline test with virtual knobs
    python3 tools/display_sim.py --no-browser # don't auto-open browser tab
"""

import argparse
import ctypes
import glob
import hashlib
import http.server
import json
import os
import re
import socketserver
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse
import webbrowser

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_ELF = os.path.join(
    REPO_ROOT, "build", "APP_KIT_XMC47_RELAX_V1", "Debug", "mtb-example-xmc-empty-app.elf"
)

UI_C_SOURCES = [
    "api/pedalboard/fx_library.c",
    "api/pedalboard/pedalboard.c",
    "api/ui/fonts.c",
    "api/ui/gfx.c",
    "api/ui/kit.c",
    "api/ui/ui_frame.c",
    "api/ui/screens/home.c",
    "api/ui/screens/menu.c",
    "api/ui/screens/presets.c",
    "api/ui/screens/board.c",
    "api/ui/screens/tuner.c",
    "api/ui/screens/looper.c",
    "api/ui/screens/settings.c",
    "api/ui/screens/system.c",
    "api/ui/screens/eq.c",
]

SCREEN_NAMES = [
    "HOME", "MENU", "PRESETS", "BOARD", "TUNER", "LOOPER", "SETTINGS", "SYSTEM", "EQ"
]

# C shim compiled alongside the firmware's portable UI sources.
SHIM_C_SOURCE = r"""
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "api/pedalboard/pedalboard.h"
#include "api/ui/gfx.h"
#include "api/ui/ui_frame.h"

static uint16_t fb_rgb565[GFX_WIDTH * GFX_HEIGHT];
static int win_x, win_y, win_w, win_h;
static int cur_col, cur_row;

void gfx_backend_begin_window(int x, int y, int width, int height)
{
    win_x = x;
    win_y = y;
    win_w = width;
    win_h = height;
    cur_col = 0;
    cur_row = 0;
}

void gfx_backend_send_pixels(const uint16_t *pixels, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++) {
        int px = win_x + cur_col;
        int py = win_y + cur_row;
        if (px >= 0 && px < GFX_WIDTH && py >= 0 && py < GFX_HEIGHT) {
            fb_rgb565[py * GFX_WIDTH + px] = pixels[i];
        }
        if (++cur_col >= win_w) {
            cur_col = 0;
            cur_row++;
        }
    }
}

void gfx_backend_end_window(void) {}

size_t sim_pb_size(void)
{
    return sizeof(pb_state_t);
}

void sim_init(void)
{
    memset(fb_rgb565, 0, sizeof(fb_rgb565));
    pb_init();
    gfx_invalidate();
}

void sim_invalidate(void)
{
    gfx_invalidate();
}

static bool pb_is_sane(const pb_state_t *s)
{
    if ((unsigned)s->screen >= SCREEN_COUNT) return false;
    if ((unsigned)s->tuner_return >= SCREEN_COUNT) return false;
    if ((unsigned)s->eq_return >= SCREEN_COUNT) return false;
    if (s->preset_index < 0 || s->preset_index >= PB_PRESET_COUNT) return false;
    if (s->board_count < 0 || s->board_count > PB_MAX_PEDALS) return false;
    if (s->selected < 0 || s->selected >= PB_MAX_PEDALS) return false;
    if (s->page < 0 || s->page > 4) return false;
    for (int i = 0; i < s->board_count; i++) {
        if (s->board[i].type < 0 || s->board[i].type >= FX_TYPE_COUNT) return false;
    }
    for (int p = 0; p < PB_PRESET_COUNT; p++) {
        if (s->presets[p].count > PB_MAX_PEDALS) return false;
        for (int i = 0; i < s->presets[p].count; i++) {
            if (s->presets[p].slots[i].type < 0 || s->presets[p].slots[i].type >= FX_TYPE_COUNT) return false;
        }
    }
    if ((unsigned)s->looper.state > LOOPER_STOPPING) return false;
    if (s->looper.slot < 0 || s->looper.slot >= (int)LOOPER_SLOT_COUNT) return false;
    for (int i = 0; i < (int)LOOPER_SLOT_COUNT; i++) {
        if ((unsigned)s->looper.slot_states[i] > LOOPER_STOPPING) return false;
    }
    if (s->system.test_signal < 0 || s->system.test_signal >= TEST_SIGNAL_COUNT) return false;
    return true;
}

typedef struct {
    uint32_t time_ms;
    int32_t screen_id;
    int32_t preset_index;
    int32_t board_count;
    int32_t selected;
    int32_t cpu_load;
    int32_t lt_valid;
    int32_t lt_knob;
    int32_t lt_dir;
    uint32_t lt_ms;
    int32_t lp_valid;
    int32_t lp_knob;
    int32_t lp_dir;
    uint32_t lp_ms;
} sim_summary_t;

void sim_get_summary(sim_summary_t *out)
{
    out->time_ms      = pb.time_ms;
    out->screen_id    = (int32_t)pb.screen;
    out->preset_index = pb.preset_index;
    out->board_count  = pb.board_count;
    out->selected     = pb.selected;
    out->cpu_load     = pb.system.cpu_load_percent;
    out->lt_valid     = pb.last_turn.valid ? 1 : 0;
    out->lt_knob      = pb.last_turn.knob;
    out->lt_dir       = pb.last_turn.dir;
    out->lt_ms        = pb.last_turn.time_ms;
    out->lp_valid     = pb.last_press.valid ? 1 : 0;
    out->lp_knob      = pb.last_press.knob;
    out->lp_dir       = pb.last_press.dir;
    out->lp_ms        = pb.last_press.time_ms;
}

int sim_set_pb(const void *data, size_t len)
{
    if (len != sizeof(pb_state_t)) return -1;
    pb_state_t tmp;
    memcpy(&tmp, data, sizeof(pb_state_t));
    if (!pb_is_sane(&tmp)) return 0;
    // Clamp strings to guarantee NUL-termination even on a transient torn read.
    tmp.toast.text[sizeof(tmp.toast.text) - 1] = '\0';
    tmp.tuner.note[sizeof(tmp.tuner.note) - 1] = '\0';
    for (int p = 0; p < PB_PRESET_COUNT; p++) {
        tmp.presets[p].name[PB_NAME_LENGTH - 1] = '\0';
    }
    memcpy(&pb, &tmp, sizeof(pb_state_t));
    return 1;
}

void sim_get_pb(void *out, size_t len)
{
    if (len == sizeof(pb_state_t)) {
        memcpy(out, &pb, sizeof(pb_state_t));
    }
}

void sim_set_time(uint32_t ms)
{
    pb_set_time(ms);
}

void sim_handle_event(int type, int knob, int dir)
{
    pb_event_t ev = { .type = (pb_event_type_t)type, .knob = knob, .dir = dir };
    ui_handle_event(&ev);
}

uint32_t sim_render_rgb565(uint16_t *out_rgb565)
{
    uint32_t sent = ui_render_frame();
    if (out_rgb565) {
        memcpy(out_rgb565, fb_rgb565, sizeof(fb_rgb565));
    }
    return sent;
}
"""


class SimSummary(ctypes.Structure):
    _fields_ = [
        ("time_ms", ctypes.c_uint32),
        ("screen_id", ctypes.c_int32),
        ("preset_index", ctypes.c_int32),
        ("board_count", ctypes.c_int32),
        ("selected", ctypes.c_int32),
        ("cpu_load", ctypes.c_int32),
        ("lt_valid", ctypes.c_int32),
        ("lt_knob", ctypes.c_int32),
        ("lt_dir", ctypes.c_int32),
        ("lt_ms", ctypes.c_uint32),
        ("lp_valid", ctypes.c_int32),
        ("lp_knob", ctypes.c_int32),
        ("lp_dir", ctypes.c_int32),
        ("lp_ms", ctypes.c_uint32),
    ]


def compute_ui_hash() -> tuple[str, list[str]]:
    """Hash source mtimes/sizes + shim contents to detect UI edits."""
    h = hashlib.sha256(SHIM_C_SOURCE.encode())
    abs_sources = []
    for rel in UI_C_SOURCES:
        path = os.path.join(REPO_ROOT, rel)
        abs_sources.append(path)
        st = os.stat(path)
        h.update(f"{rel}:{st.st_mtime_ns}:{st.st_size}\n".encode())
    for header in sorted(glob.glob(os.path.join(REPO_ROOT, "api", "**", "*.h"), recursive=True)):
        st = os.stat(header)
        h.update(f"{header}:{st.st_mtime_ns}:{st.st_size}\n".encode())
    return h.hexdigest()[:16], abs_sources


def build_ui_library() -> tuple[ctypes.CDLL, str]:
    """Compile the firmware's C UI + shim into a cached macOS shared library."""
    cache_dir = os.path.join(tempfile.gettempdir(), "isma_display_sim")
    os.makedirs(cache_dir, exist_ok=True)

    key, abs_sources = compute_ui_hash()
    dylib_path = os.path.join(cache_dir, f"libui_sim_{key}.dylib")

    if not os.path.exists(dylib_path):
        shim_path = os.path.join(cache_dir, "ui_sim_shim.c")
        with open(shim_path, "w") as f:
            f.write(SHIM_C_SOURCE)
        tmp_out = dylib_path + ".tmp"
        cmd = [
            "clang",
            "-O2",
            "-shared",
            "-fPIC",
            "-fshort-enums",
            "-I", REPO_ROOT,
            "-I", os.path.join(REPO_ROOT, "api"),
            "-I", os.path.join(REPO_ROOT, "api", "ui"),
            "-I", os.path.join(REPO_ROOT, "api", "pedalboard"),
            shim_path,
            *abs_sources,
            "-lm",
            "-o", tmp_out,
        ]
        print("[sim] Compiling firmware C UI for macOS...", flush=True)
        res = subprocess.run(cmd, capture_output=True, text=True)
        if res.returncode != 0:
            err_msg = (res.stderr or res.stdout or "clang failed").strip()
            raise RuntimeError(err_msg)
        os.replace(tmp_out, dylib_path)
        print(f"[sim] Built {dylib_path}", flush=True)

    lib = ctypes.CDLL(dylib_path)
    lib.sim_pb_size.restype = ctypes.c_size_t
    lib.sim_set_pb.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
    lib.sim_set_pb.restype = ctypes.c_int
    lib.sim_get_pb.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
    lib.sim_get_summary.argtypes = [ctypes.POINTER(SimSummary)]
    lib.sim_set_time.argtypes = [ctypes.c_uint32]
    lib.sim_handle_event.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_int]
    lib.sim_render_rgb565.argtypes = [ctypes.c_void_p]
    lib.sim_render_rgb565.restype = ctypes.c_uint32
    return lib, key


def read_elf_symbols(elf_path: str) -> dict:
    """Return {name: (addr, size)} for needed firmware symbols."""
    out = subprocess.check_output(["nm", "-S", elf_path], text=True)
    syms = {}
    wanted = {
        "pb",
        "encoders",
        "dbg_display_restarts",
        "dbg_ui_frame_us",
        "is_frozen",
        "current_step",
    }
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 4 and parts[3] in wanted:
            syms[parts[3]] = (int(parts[0], 16), int(parts[1], 16))
    return syms


def find_jlink_dylib() -> str:
    """Locate the newest SEGGER libjlinkarm.dylib installed on macOS."""
    candidates = sorted(glob.glob("/Applications/SEGGER/JLink*/libjlinkarm.dylib"))
    if candidates:
        return candidates[-1]
    for p in ("/usr/local/lib/libjlinkarm.dylib", "/opt/homebrew/lib/libjlinkarm.dylib"):
        if os.path.exists(p):
            return p
    raise FileNotFoundError(
        "Could not find SEGGER libjlinkarm.dylib in /Applications/SEGGER/JLink*/"
    )


class JLinkReader:
    """Non-intrusive SWD memory reader using SEGGER libjlinkarm.dylib."""

    LOG_CB = ctypes.CFUNCTYPE(None, ctypes.c_char_p)

    def __init__(self, device: str = "XMC4700-2048", speed_khz: int = 4000):
        self.device = device
        self.speed_khz = speed_khz
        self.lib_path = find_jlink_dylib()
        self.jl = ctypes.CDLL(self.lib_path)
        self._noop_log = self.LOG_CB(lambda msg: None)
        self._err_log = self.LOG_CB(lambda msg: None)

        self.jl.JLINKARM_OpenEx.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
        self.jl.JLINKARM_OpenEx.restype = ctypes.c_char_p
        self.jl.JLINKARM_Close.argtypes = []
        self.jl.JLINKARM_IsOpen.restype = ctypes.c_uint8
        self.jl.JLINKARM_IsConnected.restype = ctypes.c_uint8
        self.jl.JLINKARM_IsHalted.restype = ctypes.c_int
        self.jl.JLINKARM_Go.argtypes = []
        self.jl.JLINKARM_Connect.restype = ctypes.c_int
        self.jl.JLINKARM_TIF_Select.argtypes = [ctypes.c_int]
        self.jl.JLINKARM_TIF_Select.restype = ctypes.c_int
        self.jl.JLINKARM_SetSpeed.argtypes = [ctypes.c_uint32]
        self.jl.JLINKARM_ExecCommand.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_int]
        self.jl.JLINKARM_ExecCommand.restype = ctypes.c_int
        self.jl.JLINKARM_ReadMemU8.argtypes = [
            ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_void_p
        ]
        self.jl.JLINKARM_ReadMemU8.restype = ctypes.c_int
        self.jl.JLINKARM_ReadMemU32.argtypes = [
            ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_void_p
        ]
        self.jl.JLINKARM_ReadMemU32.restype = ctypes.c_int
        self.jl.JLINKARM_GetSN.restype = ctypes.c_int
        self.jl.JLINKARM_EMU_GetNumDevices.restype = ctypes.c_uint32
        self.connected = False
        self.serial_number = 0
        self.last_error = ""

    def _exec(self, cmd: str) -> str:
        err = ctypes.create_string_buffer(256)
        self.jl.JLINKARM_ExecCommand(cmd.encode(), err, len(err))
        return err.value.decode(errors="replace")

    def connect(self) -> bool:
        try:
            self.disconnect()
            n = self.jl.JLINKARM_EMU_GetNumDevices()
            if n == 0:
                self.last_error = "No J-Link probe detected (check USB cable to XMC4700 Relax Kit)"
                return False
            # Disable any SEGGER GUI popups before opening.
            self._exec("SuppressGUI = 1")
            self._exec("DisableInfoWin = 1")
            err = self.jl.JLINKARM_OpenEx(None, None)
            if err:
                self.last_error = err.decode(errors="replace")
                return False
            self._exec("SuppressGUI = 1")
            self._exec(f"Device = {self.device}")
            self.jl.JLINKARM_TIF_Select(1)  # 1 = SWD
            self.jl.JLINKARM_SetSpeed(self.speed_khz)
            rc = self.jl.JLINKARM_Connect()
            if rc < 0:
                self.last_error = f"JLINKARM_Connect failed ({rc})"
                self.disconnect()
                return False
            # J-Link OB on the XMC4700 Relax Kit can halt the CPU on SWD attach;
            # make sure the firmware keeps running.
            if self.jl.JLINKARM_IsHalted() == 1:
                self.jl.JLINKARM_Go()
                print("[sim] XMC CPU was halted on connect — resumed (Go)", flush=True)
            self.serial_number = self.jl.JLINKARM_GetSN()
            self.connected = True
            self.last_error = ""
            return True
        except Exception as exc:
            self.last_error = str(exc)
            self.disconnect()
            return False

    def disconnect(self):
        self.connected = False
        try:
            if self.jl.JLINKARM_IsOpen():
                self.jl.JLINKARM_Close()
        except Exception:
            pass

    def read_bytes(self, addr: int, count: int) -> bytes:
        buf = (ctypes.c_uint8 * count)()
        n = self.jl.JLINKARM_ReadMemU8(addr, count, buf, None)
        if n < 0:
            self.connected = False
            raise IOError(f"JLINKARM_ReadMemU8(0x{addr:08x}, {count}) failed: {n}")
        return bytes(buf)

    def read_u32(self, addr: int) -> int:
        val = ctypes.c_uint32(0)
        n = self.jl.JLINKARM_ReadMemU32(addr, 1, ctypes.byref(val), None)
        if n < 0:
            self.connected = False
            raise IOError(f"JLINKARM_ReadMemU32(0x{addr:08x}) failed: {n}")
        return int(val.value)

    def ensure_running(self) -> bool:
        """Resume the CPU if it was halted. Returns True if it had to be resumed."""
        if self.jl.JLINKARM_IsHalted() == 1:
            self.jl.JLINKARM_Go()
            return True
        return False


def read_pb_summary(ui_lib: ctypes.CDLL) -> dict:
    """Read diagnostic fields directly from the compiled C pb_state_t."""
    s = SimSummary()
    ui_lib.sim_get_summary(ctypes.byref(s))
    screen = s.screen_id
    return {
        "time_ms": int(s.time_ms),
        "screen_id": screen,
        "screen": SCREEN_NAMES[screen] if 0 <= screen < len(SCREEN_NAMES) else f"UNKNOWN({screen})",
        "preset_index": int(s.preset_index),
        "board_count": int(s.board_count),
        "selected": int(s.selected),
        "cpu_load": int(s.cpu_load),
        "last_turn": {
            "valid": bool(s.lt_valid), "knob": int(s.lt_knob), "dir": int(s.lt_dir), "time_ms": int(s.lt_ms)
        },
        "last_press": {
            "valid": bool(s.lp_valid), "knob": int(s.lp_knob), "dir": int(s.lp_dir), "time_ms": int(s.lp_ms)
        },
    }


NUM_ENCODERS = 5
DEFAULT_ENCODER_PINS = [
    ("P0.0", "P0.1", "P0.2"),
    ("P0.3", "P0.4", "P0.5"),
    ("P0.6", "P0.7", "P0.8"),
    ("P0.9", "P0.10", "P0.11"),
    ("P1.0", "P1.1", "P1.8"),
]


def _port_label(port_addr: int, pin_num: int) -> str:
    if 0x48028000 <= port_addr <= 0x48029000:
        port_idx = (port_addr - 0x48028000) >> 8
        return f"P{port_idx}.{pin_num}"
    return f"P?.{pin_num}"


def collect_encoder_port_bases(enc_raw: bytes) -> list[int]:
    """Return unique valid XMC4700 GPIO port base addresses referenced by encoders[]."""
    bases = []
    count = len(enc_raw) // 0x24
    for i in range(count):
        off = i * 0x24
        for pin_off in (0, 8, 16):
            base = struct.unpack_from("<I", enc_raw, off + pin_off)[0]
            if 0x48028000 <= base <= 0x48029000 and base not in bases:
                bases.append(base)
    return bases


def parse_encoders(enc_raw: bytes, port_in_map: dict) -> list:
    """Decode all ARM encoder_t structs (0x24 bytes each) + live PORTx->IN bits."""
    # encoder_t ARM layout (sizeof = 0x24):
    #   0x00: pin_a (port u32, number u8, pad3)
    #   0x08: pin_b (port u32, number u8, pad3)
    #   0x10: button_pin (port u32, number u8, pad3)
    #   0x18: uint8_t previous_state
    #   0x19: int8_t  steps_since_detent
    #   0x1c: int32_t clicks
    #   0x20: uint8_t ms_different
    #   0x21: uint8_t is_pressed
    #   0x22: uint8_t was_pressed
    out = []
    count = len(enc_raw) // 0x24
    for i in range(count):
        off = i * 0x24
        pin_a_port = struct.unpack_from("<I", enc_raw, off + 0)[0]
        pin_a_num = enc_raw[off + 4]
        pin_b_port = struct.unpack_from("<I", enc_raw, off + 8)[0]
        pin_b_num = enc_raw[off + 12]
        pin_sw_port = struct.unpack_from("<I", enc_raw, off + 16)[0]
        pin_sw_num = enc_raw[off + 20]
        prev_state = enc_raw[off + 0x18]
        steps = struct.unpack_from("<b", enc_raw, off + 0x19)[0]
        is_pressed = bool(enc_raw[off + 0x21])
        out.append({
            "index": i,
            "clk_pin": _port_label(pin_a_port, pin_a_num),
            "dt_pin": _port_label(pin_b_port, pin_b_num),
            "sw_pin": _port_label(pin_sw_port, pin_sw_num),
            "clk": bool((port_in_map.get(pin_a_port, 0xFFFF) >> pin_a_num) & 1),
            "dt": bool((port_in_map.get(pin_b_port, 0xFFFF) >> pin_b_num) & 1),
            "sw": bool((port_in_map.get(pin_sw_port, 0xFFFF) >> pin_sw_num) & 1),
            "ab_state": f"{(prev_state >> 1) & 1}{prev_state & 1}",
            "steps": steps,
            "pressed": is_pressed,
        })
    return out


class SimulatorState:
    """Thread-safe shared framebuffer, hardware telemetry, and event log."""

    def __init__(self, ui_lib: ctypes.CDLL, ui_hash: str, demo: bool):
        self.ui = ui_lib
        self.ui_hash = ui_hash
        self.build_num = 1
        self.build_error = ""
        self._old_libs = []
        self.demo = demo
        self.lock = threading.Lock()
        self.frame_cond = threading.Condition(self.lock)

        self.pb_size = int(self.ui.sim_pb_size())
        self.fb_buf = (ctypes.c_uint16 * (480 * 320))()
        self.frame_bytes = b""
        self.frame_seq = 0

        self.connected = demo
        self.mode = "demo" if demo else "live"
        self.status_text = "Demo mode (auto-reloads on C UI edits)" if demo else "Connecting to XMC4700..."
        self.jlink_sn = 0
        self.poll_fps = 0.0
        self.display_restarts = 0
        self.xmc_frozen = False
        self.xmc_step = ""
        self.pb_info = {}
        self.encoders = [
            {
                "index": i,
                "clk_pin": clk_pin,
                "dt_pin": dt_pin,
                "sw_pin": sw_pin,
                "clk": True,
                "dt": True,
                "sw": True,
                "ab_state": "11",
                "steps": 0,
                "pressed": False,
            }
            for i, (clk_pin, dt_pin, sw_pin) in enumerate(DEFAULT_ENCODER_PINS)
        ]
        self.footswitches = [
            {"index": i, "pin": f"P0.{15 - i}", "high": False} for i in range(4)
        ]
        self.events = []
        self._moments_initialized = False
        self._last_turn_seen = None
        self._last_press_seen = None
        self._demo_start = time.monotonic()

        self.ui.sim_init()
        with self.lock:
            self._render_locked(force=True)

    def _render_locked(self, force: bool = False):
        if force:
            self.ui.sim_invalidate()
        sent = self.ui.sim_render_rgb565(self.fb_buf)
        if sent > 0 or force or not self.frame_bytes:
            self.frame_bytes = bytes(self.fb_buf)
            self.frame_seq += 1
            self.frame_cond.notify_all()

        self.pb_info = read_pb_summary(self.ui)
        self._record_moments_locked(self.pb_info)

    def reload_ui(self, new_lib: ctypes.CDLL, new_hash: str):
        """Hot-swap the compiled C UI library while preserving current pb state if compatible."""
        with self.lock:
            old_pb_size = self.pb_size
            old_raw = (ctypes.c_uint8 * old_pb_size)()
            self.ui.sim_get_pb(old_raw, old_pb_size)

            self._old_libs.append(self.ui)
            self.ui = new_lib
            self.ui_hash = new_hash
            self.pb_size = int(new_lib.sim_pb_size())
            self.build_num += 1
            self.build_error = ""

            new_lib.sim_init()
            if self.pb_size == old_pb_size:
                new_lib.sim_set_pb(old_raw, old_pb_size)
            self._render_locked(force=True)
            print(f"[sim] Hot-reloaded UI (build #{self.build_num}, {new_hash})", flush=True)

    def set_build_error(self, msg: str):
        with self.lock:
            self.build_error = msg

    def _knob_label(self, knob: int) -> str:
        labels = {0: "KNOB 0 (TL)", 1: "KNOB 1 (TR)", 2: "KNOB 2 (BL)", 3: "KNOB 3 (BR)", 4: "KNOB 5 (MASTER)"}
        return labels.get(knob, f"KNOB {knob}")

    def _record_moments_locked(self, info: dict):
        lt = info.get("last_turn", {})
        lt_key = (lt["time_ms"], lt["knob"], lt["dir"]) if lt.get("valid") else None
        lp = info.get("last_press", {})
        lp_key = (lp["time_ms"], lp["knob"]) if lp.get("valid") else None

        if not self._moments_initialized:
            self._moments_initialized = True
            self._last_turn_seen = lt_key
            self._last_press_seen = lp_key
            return

        if lt_key is not None and lt_key != self._last_turn_seen:
            arrow = "CW  (+1)" if lt["dir"] > 0 else "CCW (-1)"
            self._push_event_locked(
                lt["time_ms"], f"{self._knob_label(lt['knob'])} TURN {arrow}", info["screen"]
            )
            self._last_turn_seen = lt_key

        if lp_key is not None and lp_key != self._last_press_seen:
            self._push_event_locked(
                lp["time_ms"], f"{self._knob_label(lp['knob'])} PRESS", info["screen"]
            )
            self._last_press_seen = lp_key

    def _push_event_locked(self, t_ms: int, text: str, screen: str):
        self.events.insert(0, {"t_ms": t_ms, "text": text, "screen": screen})
        del self.events[40:]

    def update_from_xmc(
        self,
        pb_bytes: bytes,
        enc_bytes: bytes,
        port_in_map: dict,
        sn: int,
        fps: float,
        restarts: int,
        frozen: bool = False,
        step: str = "",
    ):
        with self.lock:
            self.connected = True
            self.jlink_sn = sn
            self.poll_fps = fps
            self.display_restarts = restarts
            self.xmc_frozen = frozen
            self.xmc_step = step
            self.status_text = (
                f"XMC FROZEN ({step})" if frozen else f"Live XMC4700 (J-Link #{sn})"
            )
            self.encoders = parse_encoders(enc_bytes, port_in_map)
            port0_in = port_in_map.get(0x48028000, 0)
            self.footswitches = [
                {"index": i, "pin": f"P0.{15 - i}", "high": bool((port0_in >> (15 - i)) & 1)}
                for i in range(4)
            ]
            ok = self.ui.sim_set_pb(pb_bytes, len(pb_bytes))
            if ok == 1:
                self._render_locked(force=False)

    def set_disconnected(self, msg: str):
        with self.lock:
            self.connected = False
            self.status_text = msg

    def demo_event(self, ev_type: int, knob: int, dir_val: int):
        if not self.demo:
            return
        with self.lock:
            ms = int((time.monotonic() - self._demo_start) * 1000) & 0xFFFFFFFF
            self.ui.sim_set_time(ms)
            self.ui.sim_handle_event(ev_type, knob, dir_val)
            self._render_locked(force=False)

    def demo_tick(self):
        with self.lock:
            ms = int((time.monotonic() - self._demo_start) * 1000) & 0xFFFFFFFF
            self.ui.sim_set_time(ms)
            self._render_locked(force=False)

    def get_frame(self, since_seq: int, timeout: float = 0.25):
        with self.frame_cond:
            if since_seq >= self.frame_seq:
                self.frame_cond.wait(timeout=timeout)
            return self.frame_seq, self.frame_bytes

    def get_status(self) -> dict:
        with self.lock:
            return {
                "mode": self.mode,
                "connected": self.connected and not self.build_error,
                "status": f"UI compile error: {self.build_error.splitlines()[0]}" if self.build_error else self.status_text,
                "build_num": self.build_num,
                "build_error": self.build_error,
                "poll_fps": round(self.poll_fps, 1),
                "display_restarts": self.display_restarts,
                "xmc_frozen": self.xmc_frozen,
                "xmc_step": self.xmc_step,
                "frame_seq": self.frame_seq,
                "pb": self.pb_info,
                "encoders": self.encoders,
                "footswitches": self.footswitches,
                "events": self.events[:25],
            }


def watch_ui_sources(state: SimulatorState, stop_event: threading.Event):
    """Watch api/ui and api/pedalboard C/H files and hot-reload on any save."""
    last_seen_hash = state.ui_hash
    while not stop_event.is_set():
        stop_event.wait(0.5)
        try:
            cur_hash, _ = compute_ui_hash()
        except OSError:
            continue
        if cur_hash == last_seen_hash:
            continue
        last_seen_hash = cur_hash
        try:
            new_lib, built_hash = build_ui_library()
            state.reload_ui(new_lib, built_hash)
        except Exception as exc:
            err = str(exc)
            print(f"[sim] UI compile error:\n{err}", flush=True)
            state.set_build_error(err)


LOOP_STEP_NAMES = [
    "start-up",
    "waiting for audio clock",
    "buttons",
    "screen",
    "looper / SD card",
    "meters and LEDs",
]


def jlink_poll_loop(
    state: SimulatorState,
    syms: dict,
    device: str,
    fps: float,
    stop_event: threading.Event,
):
    reader = JLinkReader(device=device)
    pb_addr, pb_size = syms["pb"]
    enc_addr, enc_size = syms["encoders"]
    restarts_addr = syms.get("dbg_display_restarts", (0, 0))[0]
    frozen_addr = syms.get("is_frozen", (0, 0))[0]
    step_addr = syms.get("current_step", (0, 0))[0]
    interval = 1.0 / max(1.0, fps)
    port0_in_addr = 0x48028024  # XMC4700 PORT0->IN (verified from encoders[0].pin_a.port + 0x24)

    frames = 0
    t0 = time.monotonic()
    measured_fps = 0.0

    while not stop_event.is_set():
        if not reader.connected:
            if not reader.connect():
                state.set_disconnected(reader.last_error or "Waiting for XMC4700...")
                stop_event.wait(1.0)
                continue
            print(f"[sim] Connected to {device} via J-Link #{reader.serial_number}", flush=True)
            t0 = time.monotonic()
            frames = 0

        tick_start = time.monotonic()
        try:
            pb_bytes = reader.read_bytes(pb_addr, pb_size)
            enc_bytes = reader.read_bytes(enc_addr, enc_size)
            port_bases = collect_encoder_port_bases(enc_bytes)
            if 0x48028000 not in port_bases:
                port_bases.append(0x48028000)
            port_in_map = {base: reader.read_u32(base + 0x24) for base in port_bases}
            restarts = reader.read_u32(restarts_addr) if restarts_addr else 0
            frozen = bool(reader.read_bytes(frozen_addr, 1)[0]) if frozen_addr else False
            step_idx = reader.read_bytes(step_addr, 1)[0] if step_addr else 255
            step_str = (
                LOOP_STEP_NAMES[step_idx] if step_idx < len(LOOP_STEP_NAMES) else ""
            )

            frames += 1
            now = time.monotonic()
            if now - t0 >= 1.0:
                measured_fps = frames / (now - t0)
                frames = 0
                t0 = now
                if reader.ensure_running():
                    print("[sim] Resumed halted XMC CPU", flush=True)

            state.update_from_xmc(
                pb_bytes,
                enc_bytes,
                port_in_map,
                reader.serial_number,
                measured_fps,
                restarts,
                frozen=frozen,
                step=step_str,
            )
        except Exception as exc:
            print(f"[sim] Read error ({exc}); reconnecting...", flush=True)
            reader.disconnect()
            state.set_disconnected(f"Reconnecting... ({exc})")
            stop_event.wait(0.5)
            continue

        elapsed = time.monotonic() - tick_start
        if elapsed < interval:
            stop_event.wait(interval - elapsed)

    reader.disconnect()


HTML_PAGE = r"""<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<title>ISMA Pedal — Live Display Simulator</title>
<style>
  :root {
    color-scheme: dark;
    --bg: #0d1115; --card: #151b21; --raised: #1c242c; --line: #2a343e;
    --fg: #e7eaed; --muted: #8f9aa6; --amber: #ffb23e;
    --good: #3ddc84; --bad: #ff5a4a; --low: #38bdf8;
    --mono: ui-monospace, SFMono-Regular, Menlo, monospace;
    --sans: -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif;
  }
  * { box-sizing: border-box; }
  body { margin: 0; background: var(--bg); color: var(--fg); font-family: var(--sans); font-size: 14px; }
  .wrap { max-width: 1180px; margin: 0 auto; padding: 18px 20px 36px; display: flex; flex-direction: column; gap: 16px; }
  header { display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between; gap: 12px; }
  h1 { margin: 0; font-size: 22px; letter-spacing: 0.04em; }
  h1 span { color: var(--amber); }
  .pill { display: inline-flex; align-items: center; gap: 8px; padding: 6px 12px; border-radius: 999px; background: var(--card); border: 1px solid var(--line); font-family: var(--mono); font-size: 12px; }
  .dot { width: 9px; height: 9px; border-radius: 50%; background: var(--bad); }
  .dot.ok { background: var(--good); box-shadow: 0 0 8px var(--good); }
  .grid { display: grid; grid-template-columns: auto minmax(260px, 1fr); gap: 20px; align-items: start; }
  @media (max-width: 980px) { .grid { grid-template-columns: 1fr; } }

  .enclosure {
    background: linear-gradient(160deg, #2b3a46, #1d2730 55%, #161d24);
    border: 1px solid #32424f; border-radius: 16px; padding: 18px;
    box-shadow: 0 18px 40px rgba(0,0,0,0.5);
    display: flex; flex-direction: column; gap: 14px;
  }
  .bezel { background: #050607; padding: 10px; border-radius: 8px; border: 1px solid #000; }
  canvas#lcd { display: block; width: var(--lcd-w, 720px); height: auto; image-rendering: pixelated; background: #0b0d10; border-radius: 2px; }

  .controls-deck { display: grid; grid-template-columns: 1fr 200px; gap: 12px; align-items: stretch; }
  .quad-wrap { display: flex; flex-direction: column; gap: 6px; }
  .deck-label { font-family: var(--mono); font-size: 10px; letter-spacing: 0.08em; text-transform: uppercase; color: var(--muted); }
  .knobs-quad { display: grid; grid-template-columns: repeat(2, 1fr); gap: 8px; }
  .master-wrap { display: flex; flex-direction: column; gap: 6px; padding-left: 12px; border-left: 1px solid var(--line); }
  .master-wrap .knob-card { flex: 1; justify-content: space-between; border-color: #3a4652; }
  .knob-card {
    background: rgba(10, 14, 18, 0.7); border: 1px solid var(--line); border-radius: 10px;
    padding: 8px 10px; display: flex; flex-direction: column; gap: 6px; transition: border-color 0.15s;
  }
  .knob-card.flash { border-color: var(--amber); box-shadow: 0 0 0 1px var(--amber) inset; }
  .knob-card.pressed { border-color: var(--good); }
  .knob-head { display: flex; justify-content: space-between; align-items: center; font-weight: 600; font-size: 13px; }
  .knob-pos { font-family: var(--mono); font-size: 10px; color: var(--amber); margin-left: 5px; }
  .knob-ab { font-family: var(--mono); font-size: 11px; color: var(--muted); }
  .master-note { font-size: 11px; color: var(--muted); line-height: 1.35; }
  .pins { display: flex; flex-direction: column; gap: 4px; font-family: var(--mono); font-size: 11px; }
  .pin-row { display: flex; align-items: center; justify-content: space-between; padding: 2px 6px; border-radius: 5px; background: var(--raised); }
  .pin-val { padding: 1px 6px; border-radius: 4px; font-weight: 600; }
  .pin-val.hi { background: #1e2a22; color: #8fd16a; }
  .pin-val.lo { background: #162a3a; color: var(--low); }
  .demo-btns { display: none; gap: 4px; margin-top: 2px; }
  .demo-btns.show { display: flex; }
  .demo-btns button { flex: 1; padding: 4px 0; border-radius: 5px; border: 1px solid var(--line); background: var(--raised); color: var(--fg); cursor: pointer; font-family: var(--mono); font-size: 12px; }
  .demo-btns button:hover { border-color: var(--amber); }

  .toolbar { display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between; gap: 10px; color: var(--muted); font-size: 12px; font-family: var(--mono); }
  .seg { display: inline-flex; border: 1px solid var(--line); border-radius: 6px; overflow: hidden; }
  .seg button { border: 0; background: var(--card); color: var(--muted); padding: 4px 10px; cursor: pointer; font-family: var(--mono); font-size: 12px; }
  .seg button.active { background: var(--raised); color: var(--amber); }

  .side { display: flex; flex-direction: column; gap: 14px; }
  .card { background: var(--card); border: 1px solid var(--line); border-radius: 10px; padding: 14px 16px; display: flex; flex-direction: column; gap: 10px; }
  .card h2 { margin: 0; font-size: 13px; text-transform: uppercase; letter-spacing: 0.08em; color: var(--muted); }
  .kv { display: grid; grid-template-columns: repeat(2, 1fr); gap: 8px; }
  .kv div { background: var(--raised); padding: 8px 10px; border-radius: 7px; }
  .kv span { display: block; font-size: 11px; color: var(--muted); }
  .kv b { font-family: var(--mono); font-size: 14px; }
  .fs-row { display: grid; grid-template-columns: repeat(4, 1fr); gap: 6px; font-family: var(--mono); font-size: 11px; text-align: center; }
  .fs { background: var(--raised); padding: 6px 4px; border-radius: 6px; border: 1px solid var(--line); }
  .fs.hi { border-color: var(--good); color: var(--good); }
  .fs.clickable { cursor: pointer; }
  .fs.clickable:hover { border-color: var(--amber); }
  .demo-btn2 { display: none; width: 100%; padding: 6px 10px; border-radius: 6px; border: 1px solid var(--line); background: var(--raised); color: var(--fg); cursor: pointer; font-family: var(--mono); font-size: 12px; }
  .demo-btn2.show { display: block; }
  .demo-btn2:hover { border-color: var(--amber); }
  .log { list-style: none; margin: 0; padding: 0; max-height: 260px; overflow-y: auto; font-family: var(--mono); font-size: 12px; }
  .log li { display: flex; justify-content: space-between; gap: 10px; padding: 5px 0; border-bottom: 1px solid var(--line); }
  .log li .t { color: var(--muted); }
  .tip { font-size: 12px; color: var(--muted); line-height: 1.45; }
  .tip code { font-family: var(--mono); color: var(--fg); }
</style>
</head>
<body>
<div class="wrap">
  <header>
    <h1>ISMA <span>LIVE DISPLAY SIMULATOR</span></h1>
    <div class="pill"><span class="dot" id="dot"></span><span id="status">Connecting...</span></div>
  </header>

  <div class="grid">
    <div>
      <div class="enclosure">
        <div class="bezel">
          <canvas id="lcd" width="480" height="320"></canvas>
        </div>
        <div class="controls-deck">
          <div class="quad-wrap">
            <div class="deck-label">UI Quadrant Knobs (0–3)</div>
            <div class="knobs-quad" id="knobs-quad"></div>
          </div>
          <div class="master-wrap">
            <div class="deck-label">Hardware Knob 5</div>
            <div id="knob-master"></div>
          </div>
        </div>
        <div class="toolbar">
          <div class="seg" id="zoom">
            <button data-w="480">1x</button>
            <button data-w="720" class="active">1.5x</button>
            <button data-w="960">2x</button>
          </div>
          <span id="stats">480x320 RGB565</span>
        </div>
      </div>
    </div>

    <div class="side">
      <div class="card">
        <h2>XMC4700 Telemetry</h2>
        <div class="kv">
          <div><span>Screen</span><b id="t-screen">—</b></div>
          <div><span>XMC Uptime</span><b id="t-time">—</b></div>
          <div><span>Poll Rate</span><b id="t-fps">—</b></div>
          <div><span>Audio CPU</span><b id="t-cpu">—</b></div>
        </div>
        <div class="fs-row" id="footswitches"></div>
        <button class="demo-btn2" id="demo-btn2" onclick="sendDemo(2, 0, 0)">BUTTON 2 (Next Pedal / Home)</button>
      </div>

      <div class="card">
        <h2>Knob Event Log</h2>
        <ul class="log" id="log"><li class="t">Turn or press any knob on the XMC...</li></ul>
      </div>

      <div class="card">
        <h2>Solder Check Guide</h2>
        <div class="tip">
          Each encoder rests at <code>CLK=HIGH</code>, <code>DT=HIGH</code>, <code>SW=HIGH</code> (pull-ups on <code>P0.0</code>–<code>P0.11</code> and <code>P1.0</code>/<code>P1.1</code>/<code>P1.8</code>).<br><br>
          • <b>Turn CW</b>: AB walks <code>11 → 01 → 00 → 10 → 11</code>.<br>
          • <b>Turn CCW</b>: AB walks <code>11 → 10 → 00 → 01 → 11</code>.<br>
          • <b>Press knob</b>: <code>SW</code> drops to <code>LOW</code>.<br>
          • Stuck <code>LOW</code> usually means a short to GND; never changing means an open joint or wrong pin.
        </div>
      </div>
    </div>
  </div>
</div>

<script>
const lcd = document.getElementById("lcd");
const ctx = lcd.getContext("2d");
const img = ctx.createImageData(480, 320);
const rgba = img.data;

// Precompute RGB565 -> 8-bit R, G, B lookup tables for instant canvas blitting.
const R5 = new Uint8Array(32), G6 = new Uint8Array(64), B5 = new Uint8Array(32);
for (let i = 0; i < 32; i++) { R5[i] = B5[i] = (i * 255 + 15) / 31 | 0; }
for (let i = 0; i < 64; i++) { G6[i] = (i * 255 + 31) / 63 | 0; }

// Build the 2x2 UI quadrant knob cards (0=TL, 1=TR, 2=BL, 3=BR) + separate Knob 5.
const quadEl = document.getElementById("knobs-quad");
const masterEl = document.getElementById("knob-master");
const knobMeta = [
  { title: "KNOB 0", pos: "TL" },
  { title: "KNOB 1", pos: "TR" },
  { title: "KNOB 2", pos: "BL" },
  { title: "KNOB 3", pos: "BR" },
  { title: "KNOB 5", pos: "MASTER" },
];
const knobEls = [];
for (let i = 0; i < 5; i++) {
  const card = document.createElement("div");
  card.className = "knob-card";
  card.innerHTML = `
    <div class="knob-head">
      <span>${knobMeta[i].title}<span class="knob-pos">${knobMeta[i].pos}</span></span>
      <span class="knob-ab" id="ab-${i}">AB 11</span>
    </div>
    ${i === 4 ? `<div class="master-note">Pedal nav (Board) · Noise filter · Press for EQ</div>` : ""}
    <div class="pins">
      <div class="pin-row"><span id="pclk-${i}">CLK</span><span class="pin-val hi" id="vclk-${i}">HI</span></div>
      <div class="pin-row"><span id="pdt-${i}">DT</span><span class="pin-val hi" id="vdt-${i}">HI</span></div>
      <div class="pin-row"><span id="psw-${i}">SW</span><span class="pin-val hi" id="vsw-${i}">HI</span></div>
    </div>
    <div class="demo-btns" id="demo-${i}">
      <button onclick="sendDemo(0, ${i}, -1)">-</button>
      <button onclick="sendDemo(1, ${i}, 0)">PRESS</button>
      <button onclick="sendDemo(0, ${i}, 1)">+</button>
    </div>`;
  (i < 4 ? quadEl : masterEl).appendChild(card);
  knobEls.push(card);
}

document.querySelectorAll("#zoom button").forEach(btn => {
  btn.onclick = () => {
    document.querySelectorAll("#zoom button").forEach(b => b.classList.remove("active"));
    btn.classList.add("active");
    document.documentElement.style.setProperty("--lcd-w", btn.dataset.w + "px");
  };
});

async function sendDemo(type, knob, dir) {
  await fetch(`/demo?type=${type}&knob=${knob}&dir=${dir}`, { method: "POST" });
}

let frameSeq = 0;
async function pollFrames() {
  while (true) {
    try {
      const res = await fetch(`/frame?since=${frameSeq}`);
      if (res.status === 200) {
        const seq = Number(res.headers.get("X-Seq") || 0);
        const buf = await res.arrayBuffer();
        const u16 = new Uint16Array(buf);
        for (let i = 0, j = 0; i < u16.length; i++, j += 4) {
          const c = u16[i];
          rgba[j]     = R5[(c >> 11) & 31];
          rgba[j + 1] = G6[(c >> 5) & 63];
          rgba[j + 2] = B5[c & 31];
          rgba[j + 3] = 255;
        }
        ctx.putImageData(img, 0, 0);
        frameSeq = seq;
      }
    } catch (e) {
      await new Promise(r => setTimeout(r, 400));
    }
  }
}

let lastTurnStamp = "";
function setPin(el, val) {
  el.textContent = val ? "HI" : "LO";
  el.className = "pin-val " + (val ? "hi" : "lo");
}

async function pollStatus() {
  try {
    const res = await fetch("/status");
    const s = await res.json();
    document.getElementById("dot").className = "dot" + (s.connected ? " ok" : "");
    document.getElementById("status").textContent = s.status;
    document.getElementById("t-screen").textContent = s.pb?.screen || "—";
    const tms = s.pb?.time_ms ?? 0;
    document.getElementById("t-time").textContent = (tms / 1000).toFixed(1) + " s";
    document.getElementById("t-fps").textContent = s.mode === "demo" ? "DEMO" : s.poll_fps.toFixed(1) + " Hz";
    document.getElementById("t-cpu").textContent = (s.pb?.cpu_load ?? 0) + " %";
    document.getElementById("stats").textContent =
      `480x320 RGB565 · frame #${s.frame_seq} · build #${s.build_num || 1}` +
      (s.display_restarts ? ` · spi resets: ${s.display_restarts}` : "");

    const showDemo = s.mode === "demo";
    (s.encoders || []).forEach((enc, i) => {
      document.getElementById(`pclk-${i}`).textContent = `CLK ${enc.clk_pin}`;
      document.getElementById(`pdt-${i}`).textContent  = `DT  ${enc.dt_pin}`;
      document.getElementById(`psw-${i}`).textContent  = `SW  ${enc.sw_pin}`;
      setPin(document.getElementById(`vclk-${i}`), enc.clk);
      setPin(document.getElementById(`vdt-${i}`), enc.dt);
      setPin(document.getElementById(`vsw-${i}`), enc.sw);
      document.getElementById(`ab-${i}`).textContent = `AB ${enc.ab_state} (${enc.steps >= 0 ? "+" : ""}${enc.steps})`;
      knobEls[i].classList.toggle("pressed", !!enc.pressed);
      document.getElementById(`demo-${i}`).classList.toggle("show", showDemo);
    });

    const lt = s.pb?.last_turn;
    if (lt?.valid) {
      const stamp = `${lt.time_ms}:${lt.knob}:${lt.dir}`;
      if (stamp !== lastTurnStamp) {
        lastTurnStamp = stamp;
        const card = knobEls[lt.knob];
        if (card) {
          card.classList.add("flash");
          setTimeout(() => card.classList.remove("flash"), 250);
        }
      }
    }

    const fsEl = document.getElementById("footswitches");
    const fsHtml = (s.footswitches || []).map(f =>
      showDemo
        ? `<div class="fs clickable" onclick="sendDemo(3, ${f.index}, 0)">FS${f.index + 1}<br>TAP</div>`
        : `<div class="fs ${f.high ? "hi" : ""}">FS${f.index + 1}<br>${f.pin}: ${f.high ? "HI" : "LO"}</div>`
    ).join("");
    if (fsEl.dataset.lastHtml !== fsHtml) {
      fsEl.dataset.lastHtml = fsHtml;
      fsEl.innerHTML = fsHtml;
    }
    document.getElementById("demo-btn2").classList.toggle("show", showDemo);

    const logEl = document.getElementById("log");
    if (s.events && s.events.length) {
      logEl.innerHTML = s.events.map(e =>
        `<li><span>${e.text}</span><span class="t">${e.screen} · ${(e.t_ms / 1000).toFixed(2)}s</span></li>`
      ).join("");
    }
  } catch (e) {
    document.getElementById("dot").className = "dot";
    document.getElementById("status").textContent = "Simulator server disconnected";
  }
  setTimeout(pollStatus, 60);
}

pollFrames();
pollStatus();
</script>
</body>
</html>
"""


def make_handler(state: SimulatorState):
    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            pass  # keep terminal clean

        def do_GET(self):
            parsed = urllib.parse.urlparse(self.path)
            if parsed.path in ("/", "/index.html"):
                body = HTML_PAGE.encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
            elif parsed.path == "/frame":
                qs = urllib.parse.parse_qs(parsed.query)
                since = int(qs.get("since", ["0"])[0])
                seq, data = state.get_frame(since, timeout=0.25)
                if seq == since:
                    self.send_response(204)
                    self.end_headers()
                    return
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("X-Seq", str(seq))
                self.send_header("Cache-Control", "no-store")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
            elif parsed.path == "/status":
                body = json.dumps(state.get_status()).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Cache-Control", "no-store")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
            else:
                self.send_response(404)
                self.end_headers()

        def do_POST(self):
            parsed = urllib.parse.urlparse(self.path)
            if parsed.path == "/demo":
                qs = urllib.parse.parse_qs(parsed.query)
                t = int(qs.get("type", ["0"])[0])
                k = int(qs.get("knob", ["0"])[0])
                d = int(qs.get("dir", ["0"])[0])
                state.demo_event(t, k, d)
                self.send_response(204)
                self.end_headers()
            else:
                self.send_response(404)
                self.end_headers()

    return Handler


class ThreadedHTTPServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def main():
    ap = argparse.ArgumentParser(description="Live Mac display simulator for the ISMA Guitar Pedal")
    ap.add_argument("--elf", default=DEFAULT_ELF, help="Path to firmware .elf (for pb & encoders addresses)")
    ap.add_argument("--device", default="XMC4700-2048", help="SEGGER J-Link device name")
    ap.add_argument("--port", type=int, default=8765, help="Local web UI port (default 8765)")
    ap.add_argument("--fps", type=float, default=30.0, help="Target XMC poll rate in Hz (default 30)")
    ap.add_argument("--demo", action="store_true", help="Run offline without an XMC4700")
    ap.add_argument("--probe", action="store_true", help="Test J-Link connection and print live XMC state once")
    ap.add_argument("--no-browser", action="store_true", help="Do not open a browser window automatically")
    args = ap.parse_args()

    ui_lib, ui_hash = build_ui_library()
    sim_pb_size = int(ui_lib.sim_pb_size())

    syms = {}
    if not args.demo:
        if not os.path.exists(args.elf):
            sys.exit(f"ELF file not found: {args.elf}\nBuild the firmware first or pass --elf / --demo.")
        syms = read_elf_symbols(args.elf)
        if "pb" not in syms or "encoders" not in syms:
            sys.exit(f"Could not locate 'pb' and 'encoders' symbols in {args.elf}")
        elf_pb_size = syms["pb"][1]
        if elf_pb_size != sim_pb_size:
            sys.exit(
                f"pb_state_t size mismatch: ELF has {elf_pb_size} bytes, macOS build has {sim_pb_size} bytes."
            )
        print(
            f"[sim] ELF symbols: pb=0x{syms['pb'][0]:08x} ({elf_pb_size} B), "
            f"encoders=0x{syms['encoders'][0]:08x} ({syms['encoders'][1]} B)",
            flush=True,
        )

    if args.probe:
        r = JLinkReader(device=args.device)
        print(f"[probe] J-Link library: {r.lib_path}", flush=True)
        print(f"[probe] Devices found: {r.jl.JLINKARM_EMU_GetNumDevices()}", flush=True)
        ok = r.connect()
        print(f"[probe] connect={ok} sn={r.serial_number} err={r.last_error!r}", flush=True)
        if ok:
            pb_bytes = r.read_bytes(*syms["pb"])
            enc_bytes = r.read_bytes(*syms["encoders"])
            port_bases = collect_encoder_port_bases(enc_bytes)
            port_in_map = {base: r.read_u32(base + 0x24) for base in port_bases}
            ui_lib.sim_init()
            ui_lib.sim_set_pb(pb_bytes, len(pb_bytes))
            print("[probe] pb:", read_pb_summary(ui_lib), flush=True)
            for base, val in port_in_map.items():
                print(f"[probe] PORT{(base - 0x48028000) >> 8} (0x{base:08x}) IN=0x{val:04x}", flush=True)
            print("[probe] encoders:", parse_encoders(enc_bytes, port_in_map), flush=True)
            r.disconnect()
        return

    state = SimulatorState(ui_lib, ui_hash, demo=args.demo)
    stop_event = threading.Event()

    server = ThreadedHTTPServer(("127.0.0.1", args.port), make_handler(state))
    url = f"http://127.0.0.1:{args.port}/"
    print(f"[sim] Display simulator running at {url}  (Ctrl+C to stop)", flush=True)

    threading.Thread(target=watch_ui_sources, args=(state, stop_event), daemon=True).start()

    if args.demo:
        def demo_loop():
            while not stop_event.is_set():
                state.demo_tick()
                stop_event.wait(0.05)
        threading.Thread(target=demo_loop, daemon=True).start()
    else:
        threading.Thread(
            target=jlink_poll_loop,
            args=(state, syms, args.device, args.fps, stop_event),
            daemon=True,
        ).start()

    if not args.no_browser:
        threading.Timer(0.3, lambda: webbrowser.open(url)).start()

    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\n[sim] Stopping...", flush=True)
    finally:
        stop_event.set()
        server.shutdown()


if __name__ == "__main__":
    main()
