import atexit
import ctypes
from ctypes import wintypes
from datetime import datetime
import hashlib
import http.client
from io import BytesIO
import json
import mmap
import os
import queue
import socket
import struct
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
import webbrowser
from collections import deque
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse, parse_qs

import psutil
from PIL import Image

try:
    import pynvml
    HAS_NVML_PKG = True
except Exception:
    pynvml = None
    HAS_NVML_PKG = False

HOST = "0.0.0.0"
PORT = 5055
ICON_SIZE = 36
CARD_BG_RGB = (21, 31, 48)
DEFAULT_ESP_URL = ""
DEFAULT_ESP_ENABLED = False
WINDOW_TITLE = "RePOS — Telemetry Hub"

IGNORE_EXES = {
    "explorer.exe", "dwm.exe", "chrome.exe", "msedge.exe", "firefox.exe",
    "discord.exe", "steamwebhelper.exe", "obs64.exe", "wallpaper32.exe",
    "wallpaper64.exe", "rtss.exe", "rtsshooksloader64.exe",
    "hyphelper.exe", "epicgameslauncher.exe", "riotclientservices.exe",
    "battle.net.exe", "ubisoftconnect.exe"
}

API_NAMES = {
    1: "OGL", 2: "DD", 3: "DX8", 4: "DX9", 5: "DX9EX",
    6: "DX10", 7: "DX11", 8: "DX12", 9: "DX12", 10: "VULKAN"
}

# Win32 API bindings
kernel32 = ctypes.windll.kernel32
user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32
shell32 = ctypes.windll.shell32

kernel32.GetCurrentProcess.argtypes = []
kernel32.GetCurrentProcess.restype = wintypes.HANDLE
kernel32.SetPriorityClass.argtypes = [wintypes.HANDLE, wintypes.DWORD]
kernel32.SetPriorityClass.restype = wintypes.BOOL
kernel32.SetProcessInformation.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
kernel32.SetProcessInformation.restype = wintypes.BOOL
kernel32.OpenFileMappingW.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.LPCWSTR]
kernel32.OpenFileMappingW.restype = wintypes.HANDLE
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
kernel32.CloseHandle.restype = wintypes.BOOL
kernel32.GetModuleHandleW.argtypes = [wintypes.LPCWSTR]
kernel32.GetModuleHandleW.restype = wintypes.HMODULE
kernel32.CreateMutexW.argtypes = [ctypes.c_void_p, wintypes.BOOL, wintypes.LPCWSTR]
kernel32.CreateMutexW.restype = wintypes.HANDLE
kernel32.GetLastError.argtypes = []
kernel32.GetLastError.restype = wintypes.DWORD

user32.GetDC.argtypes = [wintypes.HWND]
user32.GetDC.restype = wintypes.HDC
user32.ReleaseDC.argtypes = [wintypes.HWND, wintypes.HDC]
user32.ReleaseDC.restype = ctypes.c_int
user32.DrawIconEx.argtypes = [wintypes.HDC, ctypes.c_int, ctypes.c_int, wintypes.HICON,
                              ctypes.c_int, ctypes.c_int, wintypes.UINT, wintypes.HBRUSH, wintypes.UINT]
user32.DrawIconEx.restype = wintypes.BOOL
user32.DestroyIcon.argtypes = [wintypes.HICON]
user32.DestroyIcon.restype = wintypes.BOOL
user32.IsWindowVisible.argtypes = [wintypes.HWND]
user32.IsWindowVisible.restype = wintypes.BOOL
user32.GetWindowTextLengthW.argtypes = [wintypes.HWND]
user32.GetWindowTextLengthW.restype = ctypes.c_int
user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
user32.GetWindowThreadProcessId.restype = wintypes.DWORD
user32.GetWindowTextW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
user32.GetWindowTextW.restype = ctypes.c_int
user32.FindWindowW.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR]
user32.FindWindowW.restype = wintypes.HWND
user32.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
user32.ShowWindow.restype = wintypes.BOOL
user32.SetForegroundWindow.argtypes = [wintypes.HWND]
user32.SetForegroundWindow.restype = wintypes.BOOL
user32.LoadImageW.argtypes = [wintypes.HINSTANCE, wintypes.LPCWSTR, wintypes.UINT, ctypes.c_int, ctypes.c_int, wintypes.UINT]
user32.LoadImageW.restype = wintypes.HANDLE
user32.SendMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.SendMessageW.restype = ctypes.c_ssize_t
user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.PostMessageW.restype = wintypes.BOOL
user32.GetSystemMetrics.argtypes = [ctypes.c_int]
user32.GetSystemMetrics.restype = ctypes.c_int

gdi32.CreateCompatibleDC.argtypes = [wintypes.HDC]
gdi32.CreateCompatibleDC.restype = wintypes.HDC
gdi32.DeleteDC.argtypes = [wintypes.HDC]
gdi32.DeleteDC.restype = wintypes.BOOL
gdi32.CreateDIBSection.argtypes = [wintypes.HDC, ctypes.c_void_p, wintypes.UINT,
                                   ctypes.POINTER(ctypes.c_void_p), wintypes.HANDLE, wintypes.DWORD]
gdi32.CreateDIBSection.restype = wintypes.HBITMAP
gdi32.SelectObject.argtypes = [wintypes.HDC, wintypes.HGDIOBJ]
gdi32.SelectObject.restype = wintypes.HGDIOBJ
gdi32.DeleteObject.argtypes = [wintypes.HGDIOBJ]
gdi32.DeleteObject.restype = wintypes.BOOL

shell32.ExtractIconExW.argtypes = [wintypes.LPCWSTR, ctypes.c_int, ctypes.POINTER(wintypes.HICON),
                                   ctypes.POINTER(wintypes.HICON), wintypes.UINT]
shell32.ExtractIconExW.restype = wintypes.UINT
shell32.IsUserAnAdmin.argtypes = []
shell32.IsUserAnAdmin.restype = wintypes.BOOL
shell32.ShellExecuteW.argtypes = [wintypes.HWND, wintypes.LPCWSTR, wintypes.LPCWSTR,
                                  wintypes.LPCWSTR, wintypes.LPCWSTR, ctypes.c_int]
shell32.ShellExecuteW.restype = ctypes.c_ssize_t


class PROCESS_POWER_THROTTLING_STATE(ctypes.Structure):
    _fields_ = [
        ("Version", wintypes.ULONG),
        ("ControlMask", wintypes.ULONG),
        ("StateMask", wintypes.ULONG),
    ]


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [
        ("biSize", wintypes.DWORD),
        ("biWidth", wintypes.LONG),
        ("biHeight", wintypes.LONG),
        ("biPlanes", wintypes.WORD),
        ("biBitCount", wintypes.WORD),
        ("biCompression", wintypes.DWORD),
        ("biSizeImage", wintypes.DWORD),
        ("biXPelsPerMeter", wintypes.LONG),
        ("biYPelsPerMeter", wintypes.LONG),
        ("biClrUsed", wintypes.DWORD),
        ("biClrImportant", wintypes.DWORD),
    ]


class BITMAPINFO(ctypes.Structure):
    _fields_ = [
        ("bmiHeader", BITMAPINFOHEADER),
        ("bmiColors", wintypes.DWORD * 3),
    ]


def disable_power_throttling(proc_handle=None):
    """Ngăn Windows Battery Saver (EcoQoS) bóp xung/timer của RePOS và PCMonitorSender."""
    try:
        h = proc_handle or kernel32.GetCurrentProcess()
        # ABOVE_NORMAL_PRIORITY_CLASS = 0x00008000
        kernel32.SetPriorityClass(h, 0x00008000)
        state_throttling = PROCESS_POWER_THROTTLING_STATE()
        state_throttling.Version = 1
        state_throttling.ControlMask = 0x1  # PROCESS_POWER_THROTTLING_EXECUTION_SPEED
        state_throttling.StateMask = 0x0    # 0 = Opt-out khỏi EcoQoS throttling
        kernel32.SetProcessInformation(
            h,
            4,  # ProcessPowerThrottling
            ctypes.byref(state_throttling),
            ctypes.sizeof(state_throttling),
        )
    except Exception:
        pass


def get_app_dir():
    if getattr(sys, "frozen", False):
        return os.path.dirname(sys.executable)
    return os.path.dirname(os.path.abspath(__file__))


def get_ico_path():
    candidates = [
        os.path.join(getattr(sys, "_MEIPASS", ""), "repos.ico"),
        os.path.join(get_app_dir(), "repos.ico"),
        os.path.join(os.path.dirname(os.path.abspath(__file__)), "repos.ico"),
    ]
    for path in candidates:
        if path and os.path.exists(path):
            return path
    return os.path.join(get_app_dir(), "repos.ico")


def load_win32_icons():
    cx_big = user32.GetSystemMetrics(11) or 32
    cy_big = user32.GetSystemMetrics(12) or 32
    cx_sm = user32.GetSystemMetrics(49) or 16
    cy_sm = user32.GetSystemMetrics(50) or 16

    ico_path = get_ico_path()
    h_big = None
    h_small = None

    if os.path.exists(ico_path):
        h_big = user32.LoadImageW(None, ico_path, 1, cx_big, cy_big, 0x0010)
        h_small = user32.LoadImageW(None, ico_path, 1, cx_sm, cy_sm, 0x0010)

    if (not h_big or not h_small) and getattr(sys, "frozen", False):
        hb = wintypes.HICON()
        hs = wintypes.HICON()
        shell32.ExtractIconExW(sys.executable, 0, ctypes.byref(hb), ctypes.byref(hs), 1)
        h_big = h_big or hb.value or None
        h_small = h_small or hs.value or None

    return h_big, h_small


def is_admin():
    try:
        return bool(shell32.IsUserAnAdmin())
    except Exception:
        return False


def relaunch_as_admin():
    args = sys.argv[1:] if getattr(sys, "frozen", False) else sys.argv
    params = subprocess.list2cmdline(args)
    ret = shell32.ShellExecuteW(None, "runas", sys.executable, params, get_app_dir(), 1)
    return ret > 32


def get_config_path():
    return os.path.join(get_app_dir(), "config.json")


def load_config():
    cfg = {"esp_url": DEFAULT_ESP_URL, "esp_enabled": DEFAULT_ESP_ENABLED}
    try:
        with open(get_config_path(), "r", encoding="utf-8") as f:
            data = json.load(f)
            if isinstance(data, dict):
                if isinstance(data.get("esp_url"), str):
                    cfg["esp_url"] = data["esp_url"].strip()
                if isinstance(data.get("esp_enabled"), bool):
                    cfg["esp_enabled"] = data["esp_enabled"]
    except Exception:
        pass
    return cfg


def save_config(cfg):
    path = get_config_path()
    tmp_path = path + ".tmp"
    try:
        with open(tmp_path, "w", encoding="utf-8") as f:
            json.dump(cfg, f, indent=2, ensure_ascii=False)
        os.replace(tmp_path, path)
        return True
    except Exception:
        try:
            if os.path.exists(tmp_path):
                os.remove(tmp_path)
        except Exception:
            pass
        return False


def find_lhm_sender_exe():
    app_dir = get_app_dir()
    candidates = [
        os.path.join(app_dir, "sender", "PCMonitorSender.exe"),
        os.path.join(app_dir, "PCMonitorSender.exe"),
        os.path.join(app_dir, "PCMonitorSender", "bin", "Release", "net10.0", "win-x64", "publish", "PCMonitorSender.exe"),
        os.path.join(app_dir, "PCMonitorSender", "bin", "Debug", "net10.0", "win-x64", "PCMonitorSender.exe"),
    ]
    for path in candidates:
        if os.path.exists(path):
            return path
    return None


_ip_cache_lock = threading.Lock()
_ip_cache_val = "127.0.0.1"
_ip_cache_ts = 0.0


def invalidate_ip_cache():
    global _ip_cache_ts
    with _ip_cache_lock:
        _ip_cache_ts = 0.0


def get_local_ip():
    global _ip_cache_val, _ip_cache_ts
    now = time.time()
    with _ip_cache_lock:
        if now - _ip_cache_ts < 10.0 and _ip_cache_val != "127.0.0.1":
            return _ip_cache_val

    ip = None
    # Thử route ra LAN/WAN (hoạt động cả khi router không có Internet)
    for target in ("8.8.8.8", "192.168.1.1", "10.0.0.1"):
        s = None
        try:
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            s.settimeout(0.25)
            s.connect((target, 80))
            cand = s.getsockname()[0]
            if cand and not cand.startswith("127.") and not cand.startswith("169.254."):
                ip = cand
                break
        except Exception:
            pass
        finally:
            if s is not None:
                try:
                    s.close()
                except Exception:
                    pass

    if not ip:
        try:
            infos = socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET)
            for info in infos:
                cand = info[4][0]
                if cand and not cand.startswith("127.") and not cand.startswith("169.254."):
                    ip = cand
                    break
        except Exception:
            pass

    if not ip:
        ip = "127.0.0.1"

    with _ip_cache_lock:
        _ip_cache_val = ip
        _ip_cache_ts = now
    return ip


def is_port_open(port=PORT):
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=0.4):
            return True
    except Exception:
        return False


def copy_to_clipboard(text):
    try:
        subprocess.run(
            ["clip"],
            input=text.encode("ascii", errors="ignore"),
            creationflags=0x08000000,
            timeout=2,
        )
    except Exception:
        pass


def open_dashboard():
    existing = user32.FindWindowW(None, WINDOW_TITLE)
    if existing:
        user32.ShowWindow(existing, 9)  # SW_RESTORE
        user32.SetForegroundWindow(existing)
        return
    cmd = [sys.executable, "--window"] if getattr(sys, "frozen", False) else [sys.executable, os.path.abspath(__file__), "--window"]
    subprocess.Popen(cmd)


def open_web_hub():
    webbrowser.open(f"http://localhost:{PORT}/")


def get_window_titles_by_pid():
    titles = {}
    WNDENUMPROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

    def callback(hwnd, lparam):
        if not user32.IsWindowVisible(hwnd):
            return True
        length = user32.GetWindowTextLengthW(hwnd)
        if length <= 0:
            return True
        pid = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        buf = ctypes.create_unicode_buffer(length + 1)
        user32.GetWindowTextW(hwnd, buf, length + 1)
        txt = buf.value.strip()
        if txt and pid.value not in titles:
            titles[pid.value] = txt
        return True

    user32.EnumWindows(WNDENUMPROC(callback), 0)
    return titles


def extract_exe_icon_rgb565(exe_path):
    if not exe_path or not os.path.exists(exe_path):
        return None
    large_icon = wintypes.HICON()
    count = shell32.ExtractIconExW(exe_path, 0, ctypes.byref(large_icon), None, 1)
    if count == 0 or not large_icon.value:
        return None

    size = 32
    hdc_screen = user32.GetDC(None)
    hdc_mem = gdi32.CreateCompatibleDC(hdc_screen)

    bmi = BITMAPINFO()
    bmi.bmiHeader.biSize = ctypes.sizeof(BITMAPINFOHEADER)
    bmi.bmiHeader.biWidth = size
    bmi.bmiHeader.biHeight = -size
    bmi.bmiHeader.biPlanes = 1
    bmi.bmiHeader.biBitCount = 32
    bmi.bmiHeader.biCompression = 0

    bits = ctypes.c_void_p()
    hbmp = gdi32.CreateDIBSection(hdc_mem, ctypes.byref(bmi), 0, ctypes.byref(bits), None, 0)
    if not hbmp or not bits.value:
        gdi32.DeleteDC(hdc_mem)
        user32.ReleaseDC(None, hdc_screen)
        user32.DestroyIcon(large_icon)
        return None

    old_bmp = gdi32.SelectObject(hdc_mem, hbmp)
    ctypes.memset(bits, 0, size * size * 4)
    user32.DrawIconEx(hdc_mem, 0, 0, large_icon, size, size, 0, None, 0x0003)
    raw = ctypes.string_at(bits, size * size * 4)

    gdi32.SelectObject(hdc_mem, old_bmp)
    gdi32.DeleteObject(hbmp)
    gdi32.DeleteDC(hdc_mem)
    user32.ReleaseDC(None, hdc_screen)
    user32.DestroyIcon(large_icon)

    img = Image.frombuffer("RGBA", (size, size), raw, "raw", "BGRA", 0, 1)
    if ICON_SIZE != size:
        img = img.resize((ICON_SIZE, ICON_SIZE), Image.Resampling.LANCZOS)

    bg = Image.new("RGBA", (ICON_SIZE, ICON_SIZE), CARD_BG_RGB + (255,))
    comp = Image.alpha_composite(bg, img).convert("RGB")
    raw_rgb = comp.tobytes()

    out = bytearray(ICON_SIZE * ICON_SIZE * 2)
    j = 0
    for i in range(0, len(raw_rgb), 3):
        r, g, b = raw_rgb[i], raw_rgb[i + 1], raw_rgb[i + 2]
        rgb565 = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
        out[j] = rgb565 & 0xFF
        out[j + 1] = (rgb565 >> 8) & 0xFF
        j += 2
    return bytes(out)


def safe_float(s, default=-1.0):
    try:
        return float(s)
    except Exception:
        return default


class RTSSState:
    def __init__(self):
        self.lock = threading.Lock()
        self.games = []
        self.icons = {}
        self.history = {}
        self.cpu_load = 0.0
        self.cpu_ghz = -1.0
        self.gpu_load = -1.0
        self.gpu_temp = -1.0
        self.gpu_clk = -1.0
        self.gpu_pwr = -1.0
        self.gpu_fan = -1.0
        self.vram_used = -1.0
        self.vram_total = -1.0
        self.ram_used = 0.0
        self.ram_pct = 0.0
        self.rtss_running = False
        self._last_sys_poll = 0.0
        self._nvml_ready = False
        self._nvml_backoff_until = 0.0
        self._has_nvidia_smi = True
        self._nvsmi_backoff_until = 0.0
        self._last_fps_req = 0.0
        self._last_sensors_req = 0.0

        cfg = load_config()
        self.esp_url = cfg["esp_url"]
        self.esp_enabled = cfg["esp_enabled"]
        self.lhm_running = False
        self.lhm_exe_found = find_lhm_sender_exe() is not None
        self.lhm_data = None
        self.lhm_raw = None
        self.lhm_last_ts = 0.0
        self.esp_status = "Not configured" if (not self.esp_enabled or not self.esp_url) else "Waiting for data..."

    def _ensure_nvml(self, now):
        if not HAS_NVML_PKG:
            return False
        if self._nvml_ready:
            return True
        if now < self._nvml_backoff_until:
            return False
        try:
            pynvml.nvmlInit()
            self._nvml_ready = True
            return True
        except Exception:
            self._nvml_backoff_until = now + 20.0
            return False

    def poll_system(self):
        now = time.time()
        if now - self._last_sys_poll < 1.0:
            return
        self._last_sys_poll = now

        cpu_load = psutil.cpu_percent(interval=None)
        try:
            fq = psutil.cpu_freq()
            cpu_ghz = (fq.current / 1000.0) if (fq and fq.current > 0) else -1.0
        except Exception:
            cpu_ghz = -1.0

        vm = psutil.virtual_memory()
        ram_used = vm.used / (1024 ** 3)
        ram_pct = vm.percent

        with self.lock:
            has_games = bool(self.games)
            last_sensors = self._last_sensors_req
            last_fps = self._last_fps_req

        # Trên laptop Optimus: chỉ đánh thức dGPU khi có game, web/app mở (/sensors), hoặc thiết bị đang poll /fps
        gpu_needed = (
            has_games
            or (now - last_sensors) < 5.0
            or (now - last_fps) < 3.0
        )

        gpu_load = -1.0
        gpu_temp = -1.0
        gpu_clk = -1.0
        gpu_pwr = -1.0
        gpu_fan = -1.0
        vram_used = -1.0
        vram_total = -1.0

        if gpu_needed:
            got_gpu = False
            if self._ensure_nvml(now):
                try:
                    h = pynvml.nvmlDeviceGetHandleByIndex(0)
                    util = pynvml.nvmlDeviceGetUtilizationRates(h)
                    mem = pynvml.nvmlDeviceGetMemoryInfo(h)
                    gpu_load = float(util.gpu)
                    vram_used = mem.used / (1024 ** 3)
                    vram_total = mem.total / (1024 ** 3)
                    try:
                        gpu_temp = float(pynvml.nvmlDeviceGetTemperature(h, pynvml.NVML_TEMPERATURE_GPU))
                    except Exception:
                        pass
                    try:
                        gpu_clk = float(pynvml.nvmlDeviceGetClockInfo(h, pynvml.NVML_CLOCK_GRAPHICS))
                    except Exception:
                        pass
                    try:
                        gpu_pwr = float(pynvml.nvmlDeviceGetPowerUsage(h)) / 1000.0
                    except Exception:
                        pass
                    try:
                        gpu_fan = float(pynvml.nvmlDeviceGetFanSpeed(h))
                    except Exception:
                        pass
                    got_gpu = True
                except Exception:
                    self._nvml_ready = False
                    self._nvml_backoff_until = now + 15.0

            if not got_gpu and self._has_nvidia_smi and now >= self._nvsmi_backoff_until:
                try:
                    res = subprocess.run(
                        ["nvidia-smi",
                         "--query-gpu=utilization.gpu,temperature.gpu,memory.used,memory.total,clocks.gr,power.draw,fan.speed",
                         "--format=csv,noheader,nounits"],
                        capture_output=True, text=True, timeout=0.6,
                        creationflags=0x08000000
                    )
                    if res.returncode == 0 and res.stdout.strip():
                        parts = [p.strip() for p in res.stdout.strip().splitlines()[0].split(",")]
                        if len(parts) >= 7:
                            gpu_load = safe_float(parts[0])
                            gpu_temp = safe_float(parts[1])
                            vu = safe_float(parts[2])
                            vt = safe_float(parts[3])
                            vram_used = (vu / 1024.0) if vu >= 0 else -1.0
                            vram_total = (vt / 1024.0) if vt >= 0 else -1.0
                            gpu_clk = safe_float(parts[4])
                            gpu_pwr = safe_float(parts[5])
                            gpu_fan = safe_float(parts[6])
                            got_gpu = True
                    if not got_gpu:
                        self._nvsmi_backoff_until = now + 30.0
                except FileNotFoundError:
                    self._has_nvidia_smi = False
                except Exception:
                    self._nvsmi_backoff_until = now + 30.0

        with self.lock:
            self.cpu_load = cpu_load
            self.cpu_ghz = cpu_ghz
            self.ram_used = ram_used
            self.ram_pct = ram_pct
            self.gpu_load = gpu_load
            self.gpu_temp = gpu_temp
            self.gpu_clk = gpu_clk
            self.gpu_pwr = gpu_pwr
            self.gpu_fan = gpu_fan
            self.vram_used = vram_used
            self.vram_total = vram_total

    def poll_rtss(self):
        self.poll_system()
        now = time.time()
        found_games = []
        rtss_ok = False
        new_icons = {}

        # Chỉ mở nếu RTSSSharedMemoryV2 thực sự tồn tại (tránh tự tạo mapping rỗng)
        h_map = kernel32.OpenFileMappingW(0x0004, False, "RTSSSharedMemoryV2")
        if h_map:
            try:
                hdr_mm = mmap.mmap(-1, 64, "RTSSSharedMemoryV2", access=mmap.ACCESS_READ)
                hdr = hdr_mm.read(36)
                hdr_mm.close()

                sig, ver, app_entry_size, app_arr_off, app_arr_size, *_ = struct.unpack("<9I", hdr)
                if sig == 0x52545353 and app_entry_size >= 316 and app_arr_size > 0:
                    rtss_ok = True
                    total_size = app_arr_off + app_arr_size * app_entry_size
                    mm = mmap.mmap(-1, total_size, "RTSSSharedMemoryV2", access=mmap.ACCESS_READ)
                    buf = mm.read(total_size)
                    mm.close()

                    titles = None
                    with self.lock:
                        known_icons = set(self.icons.keys())

                    for i in range(app_arr_size):
                        off = app_arr_off + i * app_entry_size
                        pid = struct.unpack_from("<I", buf, off)[0]
                        if pid == 0:
                            continue

                        raw_name = buf[off + 4: off + 264]
                        exe_path = raw_name.split(b"\x00", 1)[0].decode("mbcs", errors="ignore").strip()
                        if not exe_path:
                            continue

                        exe_base = os.path.basename(exe_path)
                        if exe_base.lower() in IGNORE_EXES:
                            continue

                        try:
                            proc = psutil.Process(pid)
                            if not proc.is_running():
                                continue
                            create_ts = proc.create_time()
                        except Exception:
                            continue

                        dwFlags, dwTime0, dwTime1, dwFrames, dwFrameTime = struct.unpack_from("<5I", buf, off + 264)

                        st = self.history.setdefault(pid, {
                            "fps": deque(maxlen=180),
                            "max_fps": 0.0,
                            "last_time1": 0,
                            "last_active": 0.0,
                            "create_ts": create_ts
                        })

                        if dwTime1 != st["last_time1"] and dwTime1 > dwTime0 and dwFrames > 0:
                            st["last_time1"] = dwTime1
                            st["last_active"] = now
                        elif now - st["last_active"] > 4.0:
                            continue

                        dt = dwTime1 - dwTime0
                        fps = (dwFrames * 1000.0 / dt) if (dt > 0 and dwFrames > 0) else 0.0
                        ft_ms = (dwFrameTime / 1000.0) if dwFrameTime > 0 else ((1000.0 / fps) if fps > 0 else 0.0)
                        if fps <= 0.1 or fps > 5000:
                            continue

                        st["fps"].append(fps)
                        if fps > st["max_fps"]:
                            st["max_fps"] = fps
                        samples = sorted(st["fps"])
                        avg_fps = sum(samples) / len(samples)
                        idx_1pct = max(0, int(len(samples) * 0.01))
                        idx_01pct = max(0, int(len(samples) * 0.001))
                        low1_fps = samples[idx_1pct]
                        low01_fps = samples[idx_01pct]

                        api_id = dwFlags & 0xFFFF
                        api_str = API_NAMES.get(api_id, "3D")

                        if pid not in known_icons and pid not in new_icons:
                            icon_bytes = extract_exe_icon_rgb565(exe_path)
                            if icon_bytes:
                                h = hashlib.md5(icon_bytes).hexdigest()[:8]
                                new_icons[pid] = (h, icon_bytes)
                            else:
                                new_icons[pid] = ("", b"")

                        if pid in new_icons:
                            icon_hash = new_icons[pid][0]
                        else:
                            with self.lock:
                                icon_hash = self.icons.get(pid, ("", b""))[0]

                        if titles is None:
                            titles = get_window_titles_by_pid()
                        title = titles.get(pid) or os.path.splitext(exe_base)[0]

                        elapsed = max(0, int(now - st["create_ts"]))
                        eh, rem = divmod(elapsed, 3600)
                        em, es = divmod(rem, 60)
                        start_str = datetime.fromtimestamp(st["create_ts"]).strftime("%H:%M")
                        dur_str = f"{eh:02d}:{em:02d}:{es:02d}"

                        found_games.append({
                            "pid": pid,
                            "title": title[:40],
                            "api": api_str,
                            "fps": round(fps, 1),
                            "low1": round(low1_fps, 1),
                            "low01": round(low01_fps, 1),
                            "avg": round(avg_fps, 1),
                            "max": round(st["max_fps"], 1),
                            "ft": round(ft_ms, 1),
                            "start": start_str,
                            "dur": dur_str,
                            "icon": icon_hash,
                        })
            except Exception:
                pass
            finally:
                kernel32.CloseHandle(h_map)

        active_pids = {g["pid"] for g in found_games}
        dead_pids = [p for p in self.history.keys() if p not in active_pids and not psutil.pid_exists(p)]
        for old_pid in dead_pids:
            self.history.pop(old_pid, None)

        with self.lock:
            self.icons.update(new_icons)
            for old_pid in dead_pids:
                self.icons.pop(old_pid, None)
            self.rtss_running = rtss_ok
            self.games = found_games[:4]


state = RTSSState()
esp_queue = queue.Queue(maxsize=1)
stop_event = threading.Event()
force_restart_lhm_event = threading.Event()
sender_proc = None
sender_proc_lock = threading.Lock()


def stop_sender_process():
    global sender_proc
    with sender_proc_lock:
        if sender_proc is not None and sender_proc.poll() is None:
            try:
                sender_proc.terminate()
                sender_proc.wait(timeout=2)
            except Exception:
                try:
                    sender_proc.kill()
                except Exception:
                    pass
        sender_proc = None


atexit.register(stop_sender_process)


def poll_loop():
    psutil.cpu_percent(interval=None)
    while not stop_event.is_set():
        state.poll_rtss()
        now = time.time()
        with state.lock:
            has_game = len(state.games) > 0
            recent_fps = (now - state._last_fps_req) < 5.0
        delay = 0.4 if has_game else (1.0 if recent_fps else 1.5)
        stop_event.wait(delay)


def esp_sender_loop():
    fail_streak = 0
    next_try_at = 0.0

    while not stop_event.is_set():
        try:
            raw_json = esp_queue.get(timeout=0.5)
        except queue.Empty:
            continue

        with state.lock:
            enabled = state.esp_enabled
            url = state.esp_url

        if not enabled:
            fail_streak = 0
            with state.lock:
                state.esp_status = "Paused"
            continue
        if not url:
            fail_streak = 0
            with state.lock:
                state.esp_status = "Not configured"
            continue

        now = time.time()
        if fail_streak >= 3 and now < next_try_at:
            continue

        u = urlparse(url)
        host = u.hostname
        port = u.port or (443 if u.scheme == "https" else 80)
        path = (u.path or "/data") + (f"?{u.query}" if u.query else "")
        if not host:
            with state.lock:
                state.esp_status = "Invalid URL"
            continue

        body = raw_json.encode("utf-8")
        headers = {
            "Content-Type": "application/json; charset=utf-8",
            "Content-Length": str(len(body)),
            "Connection": "close",
        }

        sent_ok = False
        last_err = ""
        max_attempts = 2 if fail_streak == 0 else 1
        for attempt in range(max_attempts):
            conn = None
            try:
                conn_cls = http.client.HTTPSConnection if u.scheme == "https" else http.client.HTTPConnection
                conn = conn_cls(host, port, timeout=2.5)
                conn.request("POST", path, body=body, headers=headers)
                resp = conn.getresponse()
                resp.read()
                code = resp.status
                with state.lock:
                    state.esp_status = f"OK (HTTP {code})" if code < 400 else f"HTTP {code}"
                sent_ok = (code < 500)
                if sent_ok:
                    fail_streak = 0
                    break
            except Exception as e:
                last_err = f"Error: {str(e)[:60]}"
                if attempt == 0 and max_attempts > 1 and esp_queue.empty():
                    stop_event.wait(0.25)
            finally:
                if conn is not None:
                    try:
                        conn.close()
                    except Exception:
                        pass

        if not sent_ok:
            fail_streak += 1
            # Nếu ESP8266 mất kết nối, giãn nhẹ retry (tối đa 3s) để tránh spam socket khi đang mất Wi-Fi
            backoff = min(3.0, 0.8 * fail_streak)
            next_try_at = time.time() + backoff
            if last_err:
                with state.lock:
                    state.esp_status = last_err


def _pump_stdout_lines(pipe, out_q):
    try:
        for line in pipe:
            if stop_event.is_set():
                break
            out_q.put(line)
    except Exception:
        pass
    finally:
        try:
            out_q.put(None)
        except Exception:
            pass


def lhm_reader_loop():
    global sender_proc
    while not stop_event.is_set():
        force_restart_lhm_event.clear()
        exe_path = find_lhm_sender_exe()
        if not exe_path:
            with state.lock:
                state.lhm_exe_found = False
                state.lhm_running = False
                state.esp_status = "Hardware worker not found"
            stop_event.wait(3.0)
            continue

        with state.lock:
            state.lhm_exe_found = True

        proc = None
        try:
            proc = subprocess.Popen(
                [exe_path],
                stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL,
                text=True,
                encoding="utf-8",
                errors="replace",
                bufsize=1,
                creationflags=0x08000000
            )
            if hasattr(proc, "_handle") and proc._handle:
                disable_power_throttling(int(proc._handle))

            with sender_proc_lock:
                sender_proc = proc

            line_q = queue.Queue()
            threading.Thread(target=_pump_stdout_lines, args=(proc.stdout, line_q), daemon=True).start()

            got_first_line = False
            while not stop_event.is_set():
                if force_restart_lhm_event.is_set():
                    break
                try:
                    wait_sec = 15.0 if got_first_line else 35.0
                    line = line_q.get(timeout=wait_sec)
                except queue.Empty:
                    with state.lock:
                        state.lhm_running = False
                    break

                if line is None:
                    break

                line = line.strip()
                if not line or not line.startswith("{"):
                    continue
                try:
                    parsed = json.loads(line)
                except Exception:
                    continue
                got_first_line = True

                sensors = parsed.get("sensors")
                if isinstance(sensors, list):
                    pruned = []
                    for s in sensors:
                        if not isinstance(s, dict):
                            continue
                        dev = str(s.get("device") or s.get("Device") or "").lower()
                        if "nuvoton" in dev or "nct6798d" in dev:
                            stype = s.get("type") or s.get("Type") or ""
                            sname = s.get("name") or s.get("Name") or ""
                            if stype == "Fan" and sname in ("Fan #2", "Fan #3"):
                                s_copy = dict(s)
                                new_name = "CPU Fan" if sname == "Fan #2" else "Case Fan"
                                if "name" in s_copy:
                                    s_copy["name"] = new_name
                                else:
                                    s_copy["Name"] = new_name
                                pruned.append(s_copy)
                        else:
                            pruned.append(s)
                    esp_payload = json.dumps(
                        {**parsed, "sensors": pruned},
                        separators=(",", ":"),
                        ensure_ascii=False,
                    )
                else:
                    esp_payload = line

                with state.lock:
                    state.lhm_running = True
                    state.lhm_raw = esp_payload
                    state.lhm_data = parsed
                    state.lhm_last_ts = time.time()

                try:
                    while True:
                        esp_queue.get_nowait()
                except queue.Empty:
                    pass
                try:
                    esp_queue.put_nowait(esp_payload)
                except queue.Full:
                    pass

        except Exception:
            pass
        finally:
            if proc is not None and proc.poll() is None:
                try:
                    proc.terminate()
                    proc.wait(timeout=1.5)
                except Exception:
                    try:
                        proc.kill()
                    except Exception:
                        pass
            with sender_proc_lock:
                if sender_proc is proc:
                    sender_proc = None
            with state.lock:
                state.lhm_running = False

        if not stop_event.is_set():
            stop_event.wait(2.0)


STATUS_HTML = """<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>RePOS — Telemetry Hub</title>
<link rel="icon" type="image/png" sizes="256x256" href="/logo.png?v=6">
<style>
  :root {
    --bg: #070d18;
    --panel: #0d1626;
    --card: #101c30;
    --card-hi: #13223a;
    --border: #1c2e4a;
    --green: #22c55e;
    --green-glow: rgba(34, 197, 94, 0.22);
    --amber: #f59e0b;
    --red: #ef4444;
    --cyan: #38bdf8;
    --text: #e6edf7;
    --muted: #8ea1bd;
  }
  * { box-sizing: border-box; }
  body {
    margin: 0;
    padding: 20px 24px 28px;
    font-family: "Segoe UI", system-ui, -apple-system, sans-serif;
    background: radial-gradient(circle at top left, #0e1c33 0%, var(--bg) 55%);
    color: var(--text);
    min-height: 100vh;
  }
  .wrap { max-width: 1280px; margin: 0 auto; }

  .topbar {
    display: flex; flex-wrap: wrap; gap: 16px;
    align-items: center; justify-content: space-between;
    padding-bottom: 16px; margin-bottom: 18px;
    border-bottom: 1px solid var(--border);
  }
  .brand { display: flex; align-items: center; gap: 14px; }
  .brand-logo-box {
    width: 44px; height: 44px; border-radius: 12px;
    background: rgba(34, 197, 94, 0.12);
    border: 1px solid rgba(34, 197, 94, 0.38);
    display: flex; align-items: center; justify-content: center;
    box-shadow: 0 0 20px var(--green-glow);
  }
  .brand-logo-box img { width: 28px; height: 28px; object-fit: contain; }
  .brand-title { font-size: 21px; font-weight: 700; letter-spacing: .2px; display: flex; align-items: center; gap: 8px; }
  .brand-title span { color: var(--green); }
  .brand-sub { font-size: 12.5px; color: var(--muted); margin-top: 2px; }

  .top-meta { display: flex; flex-wrap: wrap; align-items: center; gap: 12px; }
  .meta-text { font-size: 12.5px; color: var(--muted); }
  .pill-online {
    display: inline-flex; align-items: center; gap: 7px;
    padding: 6px 13px; border-radius: 999px;
    background: rgba(34, 197, 94, 0.12);
    border: 1px solid rgba(34, 197, 94, 0.4);
    color: #4ade80; font-size: 12px; font-weight: 700; letter-spacing: .5px;
  }
  .dot { width: 8px; height: 8px; border-radius: 50%; background: var(--green); box-shadow: 0 0 8px var(--green); }

  .status-grid {
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(290px, 1fr));
    gap: 12px;
    margin-bottom: 16px;
  }
  .svc-card {
    background: var(--panel);
    border: 1px solid var(--border);
    border-radius: 12px;
    padding: 14px 16px;
    display: flex; flex-direction: column; gap: 6px;
  }
  .svc-card.ok { border-color: rgba(34, 197, 94, 0.42); background: linear-gradient(180deg, rgba(34,197,94,.06), var(--panel)); }
  .svc-card.warn { border-color: rgba(245, 158, 11, 0.42); background: linear-gradient(180deg, rgba(245,158,11,.06), var(--panel)); }
  .svc-card.err { border-color: rgba(239, 68, 68, 0.45); background: linear-gradient(180deg, rgba(239,68,68,.06), var(--panel)); }
  .svc-head { display: flex; align-items: center; justify-content: space-between; font-size: 12.5px; color: var(--muted); font-weight: 600; }
  .svc-badge { font-size: 11px; font-weight: 700; padding: 2px 8px; border-radius: 999px; text-transform: uppercase; letter-spacing: .4px; }
  .svc-badge.ok { color: #4ade80; background: rgba(34,197,94,.14); }
  .svc-badge.warn { color: #fbbf24; background: rgba(245,158,11,.14); }
  .svc-badge.err { color: #f87171; background: rgba(239,68,68,.14); }
  .svc-main { font-size: 15px; font-weight: 700; color: var(--text); }
  .svc-sub { font-size: 12px; color: var(--muted); word-break: break-all; }

  .config-bar {
    background: var(--panel);
    border: 1px solid var(--border);
    border-radius: 12px;
    padding: 14px 16px;
    margin-bottom: 18px;
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(280px, 1fr));
    gap: 12px;
  }
  .cfg-group label { display: block; font-size: 11.5px; color: var(--muted); margin-bottom: 6px; font-weight: 600; }
  .row { display: flex; gap: 8px; align-items: center; }
  code.ep {
    flex: 1; background: var(--bg); border: 1px solid var(--border);
    padding: 8px 11px; border-radius: 8px; font-size: 12.5px; color: var(--cyan);
    overflow: hidden; text-overflow: ellipsis; white-space: nowrap;
  }
  input[type=text] {
    flex: 1; min-width: 0;
    background: var(--bg); color: var(--text);
    border: 1px solid var(--border); padding: 8px 11px;
    border-radius: 8px; font-size: 13px; outline: none;
  }
  input[type=text]:focus { border-color: var(--green); }
  button {
    background: #1a6b3c; color: #fff; border: 1px solid rgba(34,197,94,.45);
    padding: 8px 13px; border-radius: 8px; cursor: pointer;
    font-weight: 600; font-size: 12.5px; white-space: nowrap;
  }
  button:hover { background: #1f8048; }
  .chk { font-size: 12.5px; color: var(--text); display: inline-flex; align-items: center; gap: 7px; cursor: pointer; user-select: none; }
  .chk input[type=checkbox] {
    appearance: none;
    -webkit-appearance: none;
    width: 16px; height: 16px;
    margin: 0;
    border-radius: 4px;
    border: 1px solid #2e4872;
    background: #070d18;
    display: inline-grid;
    place-content: center;
    cursor: pointer;
    flex-shrink: 0;
  }
  .chk input[type=checkbox]::before {
    content: "";
    width: 9px; height: 5px;
    border-left: 2.2px solid #070d18;
    border-bottom: 2.2px solid #070d18;
    transform: rotate(-45deg) translate(0.5px, -0.5px);
    opacity: 0;
  }
  .chk input[type=checkbox]:checked {
    background: var(--green);
    border-color: var(--green);
  }
  .chk input[type=checkbox]:checked::before {
    opacity: 1;
  }

  .section-title {
    display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between;
    gap: 10px; margin: 18px 0 10px;
  }
  .section-title h3 { margin: 0; font-size: 14.5px; font-weight: 700; color: var(--text); display: flex; align-items: center; gap: 8px; }
  .count-pill { font-size: 11.5px; color: var(--muted); background: var(--panel); border: 1px solid var(--border); padding: 2px 9px; border-radius: 999px; }

  .summary-grid {
    display: grid;
    grid-template-columns: repeat(auto-fit, minmax(185px, 1fr));
    gap: 12px;
  }
  .cards-grid {
    display: grid;
    grid-template-columns: repeat(auto-fill, minmax(230px, 1fr));
    gap: 12px;
  }
  .t-card {
    background: var(--card);
    border: 1px solid rgba(34, 197, 94, 0.3);
    border-radius: 12px;
    padding: 14px 16px;
    box-shadow: inset 0 1px 0 rgba(255,255,255,.03);
  }
  .t-card.muted-border { border-color: var(--border); }
  .t-head { display: flex; justify-content: space-between; align-items: center; font-size: 12px; color: var(--muted); margin-bottom: 8px; gap: 8px; }
  .t-dev { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
  .t-tag { font-size: 10.5px; font-weight: 700; color: #4ade80; letter-spacing: .4px; flex-shrink: 0; }
  .t-val { font-size: 26px; font-weight: 700; color: #34da76; line-height: 1.15; font-variant-numeric: tabular-nums; }
  .t-unit { font-size: 13px; font-weight: 600; color: var(--muted); margin-left: 3px; }
  .t-sub { font-size: 11.5px; color: var(--muted); margin-top: 5px; }

  .games-grid {
    display: grid;
    grid-template-columns: repeat(auto-fill, minmax(300px, 1fr));
    gap: 12px;
  }
  .game-card {
    background: var(--card-hi);
    border: 1px solid rgba(56, 189, 248, 0.35);
    border-radius: 12px;
    padding: 14px 16px;
  }
  .game-top { display: flex; justify-content: space-between; align-items: center; gap: 10px; margin-bottom: 8px; }
  .game-name { font-size: 15px; font-weight: 700; color: #fff; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
  .game-api { font-size: 11px; font-weight: 700; color: var(--cyan); background: rgba(56,189,248,.12); border: 1px solid rgba(56,189,248,.35); padding: 2px 8px; border-radius: 6px; }
  .game-fps { font-size: 28px; font-weight: 700; color: var(--cyan); font-variant-numeric: tabular-nums; }
  .game-stats { display: flex; flex-wrap: wrap; gap: 10px; margin-top: 8px; font-size: 12px; color: var(--muted); }
  .game-stats b { color: var(--text); }

  .toolbar {
    display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between;
    gap: 10px; background: var(--panel); border: 1px solid var(--border);
    border-radius: 12px; padding: 10px 14px; margin: 18px 0 12px;
  }
  .filters, .view-btns { display: flex; flex-wrap: wrap; gap: 6px; }
  .chip {
    background: var(--bg); color: var(--muted); border: 1px solid var(--border);
    padding: 5px 11px; border-radius: 999px; font-size: 12px; font-weight: 600; cursor: pointer;
  }
  .chip.active { background: rgba(34, 197, 94, 0.16); color: #4ade80; border-color: rgba(34, 197, 94, 0.5); }

  .table-wrap {
    background: var(--panel); border: 1px solid var(--border);
    border-radius: 12px; overflow-x: auto;
  }
  table { width: 100%; border-collapse: collapse; font-size: 13px; }
  th, td { text-align: left; padding: 9px 14px; border-bottom: 1px solid #16243a; }
  th { color: var(--muted); font-size: 11.5px; text-transform: uppercase; letter-spacing: .5px; background: #0a1220; }
  tr:last-child td { border-bottom: 0; }
  td.val-cell { color: #34da76; font-weight: 700; font-variant-numeric: tabular-nums; }
  .empty-box {
    background: var(--panel); border: 1px dashed var(--border);
    border-radius: 12px; padding: 16px; color: var(--muted); font-size: 13px;
  }

  .footer {
    margin-top: 28px;
    padding-top: 16px;
    border-top: 1px solid var(--border);
    text-align: center;
    font-size: 12.5px;
    color: var(--muted);
  }
  .footer b { color: var(--text); }
</style>
</head>
<body>
<div class="wrap">
  <div class="topbar">
    <div class="brand">
      <div class="brand-logo-box"><img src="/logo.png?v=6" alt="RePOS"></div>
      <div>
        <div class="brand-title"><span>RePOS</span> — Telemetry Hub</div>
        <div class="brand-sub">PC Hardware &amp; RTSS Bridge • LibreHardwareMonitor 0.9.6 + RivaTuner</div>
      </div>
    </div>
    <div class="top-meta">
      <div class="meta-text">Host: <b id="hostIp">__IP__:__PORT__</b> • Update: <b id="lastUpd">--:--:--</b></div>
      <div class="pill-online"><span class="dot"></span> AGENT ONLINE</div>
    </div>
  </div>

  <div class="status-grid">
    <div class="svc-card" id="cardRtss">
      <div class="svc-head"><span>RivaTuner Statistics Server</span><span class="svc-badge" id="badgeRtss">CHECKING</span></div>
      <div class="svc-main" id="txtRtss">Checking RTSS shared memory...</div>
      <div class="svc-sub" id="subRtss">Port __PORT__ • /fps &amp; /icon</div>
    </div>
    <div class="svc-card" id="cardLhm">
      <div class="svc-head"><span>LibreHardwareMonitor Engine (0.9.6)</span><span class="svc-badge" id="badgeLhm">CHECKING</span></div>
      <div class="svc-main" id="txtLhm">Starting hardware probe...</div>
      <div class="svc-sub" id="subLhm">Hardware telemetry service (Admin)</div>
    </div>
    <div class="svc-card" id="cardEsp">
      <div class="svc-head"><span>Remote Receiver (HTTP POST)</span><span class="svc-badge" id="badgeEsp">CHECKING</span></div>
      <div class="svc-main" id="txtEsp">Waiting for configuration...</div>
      <div class="svc-sub" id="subEsp">HTTP POST telemetry (1s interval)</div>
    </div>
  </div>

  <div class="config-bar">
    <div class="cfg-group">
      <label>RTSS FPS API (LAN)</label>
      <div class="row">
        <code class="ep" id="u1">http://__IP__:__PORT__/fps</code>
        <button onclick="cp('u1', this)">Copy</button>
      </div>
    </div>
    <div class="cfg-group">
      <label>Hardware Sensors API (LAN)</label>
      <div class="row">
        <code class="ep" id="u2">http://__IP__:__PORT__/sensors</code>
        <button onclick="cp('u2', this)">Copy</button>
      </div>
    </div>
    <div class="cfg-group">
      <label>Receiver POST URL</label>
      <div class="row">
        <input type="text" id="espUrl" placeholder="http://192.168.1.x/data">
        <label class="chk"><input type="checkbox" id="espEnabled"> Send</label>
        <button onclick="saveCfg(this)">Save</button>
      </div>
    </div>
  </div>

  <div class="section-title">
    <h3>System &amp; Power Summary</h3>
    <span class="count-pill" id="sysSummaryTime">Live 1s telemetry</span>
  </div>
  <div class="summary-grid" id="summaryGrid"></div>

  <div class="section-title">
    <h3>Active 3D Applications (RTSS) <span class="count-pill" id="gamesCount">0 active</span></h3>
  </div>
  <div id="gamesArea"></div>

  <div class="toolbar">
    <div style="display:flex;align-items:center;gap:10px;flex-wrap:wrap;">
      <strong style="font-size:14px;">Hardware Monitoring (Details)</strong>
      <span class="count-pill" id="sensorCount">0 sensors</span>
    </div>
    <div class="filters" id="filterBtns">
      <button class="chip active" data-type="ALL" onclick="setFilter('ALL')">All</button>
      <button class="chip" data-type="Temperature" onclick="setFilter('Temperature')">Temperature</button>
      <button class="chip" data-type="Fan" onclick="setFilter('Fan')">Fan Speed</button>
      <button class="chip" data-type="Voltage" onclick="setFilter('Voltage')">Voltage</button>
    </div>
    <div class="view-btns">
      <button class="chip active" id="btnCard" onclick="setView('card')">Card View</button>
      <button class="chip" id="btnTable" onclick="setView('table')">Table View</button>
    </div>
  </div>
  <div id="sensorsArea"></div>

  <footer class="footer">
    RePOS: Remote Power Operation &amp; SCADA · Developed by <b>Chu Xuân Hồng</b>
  </footer>
</div>

<script>
let cfgLoaded = false;
let lastSrvUrl = '';
let lastSrvEn = false;
let currentFilter = 'ALL';
let currentView = 'card';
let lastFps = null;
let lastSensors = null;

function cp(id, btn){
  navigator.clipboard.writeText(document.getElementById(id).textContent);
  btn.textContent = "Copied!"; setTimeout(() => btn.textContent = "Copy", 1200);
}

async function saveCfg(btn){
  const url = document.getElementById('espUrl').value.trim();
  const enabled = document.getElementById('espEnabled').checked;
  const r = await fetch('/config', {
    method: 'POST',
    headers: {'Content-Type': 'application/json'},
    body: JSON.stringify({esp_url: url, esp_enabled: enabled})
  });
  if (r.ok) {
    lastSrvUrl = url;
    lastSrvEn = enabled;
  }
  btn.textContent = r.ok ? "Saved!" : "Error";
  setTimeout(() => btn.textContent = "Save", 1200);
}

function setFilter(t){
  currentFilter = t;
  document.querySelectorAll('#filterBtns .chip').forEach(b => {
    b.classList.toggle('active', b.dataset.type === t);
  });
  renderSensors();
}

function setView(v){
  currentView = v;
  document.getElementById('btnCard').classList.toggle('active', v === 'card');
  document.getElementById('btnTable').classList.toggle('active', v === 'table');
  renderSensors();
}

function esc(s){
  return String(s ?? '').replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
}

function setSvcCard(prefix, stateCls, badgeText, mainText, subText){
  const card = document.getElementById('card' + prefix);
  const badge = document.getElementById('badge' + prefix);
  card.className = 'svc-card ' + stateCls;
  badge.className = 'svc-badge ' + stateCls;
  badge.textContent = badgeText;
  document.getElementById('txt' + prefix).textContent = mainText;
  document.getElementById('sub' + prefix).textContent = subText;
}

function renderSummary(d, s){
  const data = s.data || {};
  const fmt = (v) => (v !== null && v !== undefined) ? Number(v).toFixed(2) : '--';
  const cards = [
    { label: 'CPU Power', tag: 'LHM', val: fmt(data.cpuPowerWatts), unit: 'W', sub: `Load: ${d.cpu}%` + (d.cclk ? ` • ${d.cclk} GHz` : '') },
    { label: 'GPU Power', tag: 'LHM', val: fmt(data.gpuPowerWatts), unit: 'W', sub: d.gpu !== null ? `Load: ${d.gpu}%` + (d.gtemp !== null ? ` • ${d.gtemp} °C` : '') : 'No NVIDIA GPU metric' },
    { label: 'CPU + GPU Total', tag: 'COMBINED', val: fmt(data.totalPowerWatts), unit: 'W', sub: 'Package + Board Power' },
    { label: 'System Memory', tag: 'HOST', val: d.ram_u, unit: 'GB', sub: `Utilization: ${d.ram_p}%` },
    { label: 'CPU Utilization', tag: 'HOST', val: d.cpu, unit: '%', sub: d.cclk ? `Clock: ${d.cclk} GHz` : 'Clock: N/A' },
    { label: 'GPU Telemetry', tag: 'HOST', val: d.gpu !== null ? d.gpu : '--', unit: d.gpu !== null ? '%' : '', sub: d.vram_u !== null ? `VRAM: ${d.vram_u} / ${d.vram_t} GB` : 'Waiting GPU data' }
  ];
  document.getElementById('summaryGrid').innerHTML = cards.map(c => `
    <div class="t-card">
      <div class="t-head"><span>${esc(c.label)}</span><span class="t-tag">${esc(c.tag)}</span></div>
      <div class="t-val">${esc(c.val)}<span class="t-unit">${esc(c.unit)}</span></div>
      <div class="t-sub">${esc(c.sub)}</div>
    </div>
  `).join('');
}

function renderGames(d){
  const games = Array.isArray(d.games) ? d.games : [];
  document.getElementById('gamesCount').textContent = `${games.length} active`;
  const area = document.getElementById('gamesArea');
  if (!games.length) {
    area.innerHTML = `<div class="empty-box">${d.rtss ? 'RTSS is running — no active 3D game detected.' : 'Waiting for RivaTuner Statistics Server (RTSS) to start...'}</div>`;
    return;
  }
  area.innerHTML = '<div class="games-grid">' + games.map(g => `
    <div class="game-card">
      <div class="game-top">
        <div class="game-name" title="${esc(g.title)}">${esc(g.title)}</div>
        <span class="game-api">${esc(g.api)}</span>
      </div>
      <div class="game-fps">${esc(g.fps)} <span style="font-size:13px;color:var(--muted);">FPS</span></div>
      <div class="game-stats">
        <span>AVG: <b>${esc(g.avg)}</b></span>
        <span>1% Low: <b>${esc(g.low1)}</b></span>
        <span>Max: <b>${esc(g.max)}</b></span>
        <span>FT: <b>${esc(g.ft)} ms</b></span>
        <span>Time: <b>${esc(g.dur)}</b></span>
      </div>
    </div>
  `).join('') + '</div>';
}

function renderSensors(){
  const area = document.getElementById('sensorsArea');
  const all = (lastSensors && lastSensors.data && Array.isArray(lastSensors.data.sensors)) ? lastSensors.data.sensors : [];
  const list = currentFilter === 'ALL' ? all : all.filter(x => x.Type === currentFilter);
  document.getElementById('sensorCount').textContent = `${list.length} sensors`;

  if (!list.length) {
    area.innerHTML = `<div class="empty-box">${all.length ? 'No sensors match the selected filter.' : 'Waiting for LibreHardwareMonitor sensor data...'}</div>`;
    return;
  }

  if (currentView === 'table') {
    area.innerHTML = '<div class="table-wrap"><table><thead><tr><th>Device</th><th>Sensor</th><th>Type</th><th>Value</th></tr></thead><tbody>' +
      list.map(x => `<tr><td>${esc(x.Device)}</td><td>${esc(x.Name)}</td><td>${esc(x.Type)}</td><td class="val-cell">${esc(x.Value)} ${esc(x.Unit)}</td></tr>`).join('') +
      '</tbody></table></div>';
  } else {
    area.innerHTML = '<div class="cards-grid">' + list.map(x => `
      <div class="t-card muted-border">
        <div class="t-head"><span class="t-dev" title="${esc(x.Device)}">${esc(x.Device)}</span><span class="t-tag">${esc(x.Type)}</span></div>
        <div class="t-val">${esc(x.Value)}<span class="t-unit">${esc(x.Unit)}</span></div>
        <div class="t-sub">${esc(x.Name)}</div>
      </div>
    `).join('') + '</div>';
  }
}

async function refresh(){
  try {
    const [rFps, rLhm] = await Promise.all([fetch('/fps'), fetch('/sensors')]);
    const d = await rFps.json();
    const s = await rLhm.json();
    lastFps = d;
    lastSensors = s;

    const urlEl = document.getElementById('espUrl');
    const chkEl = document.getElementById('espEnabled');
    const srvUrl = s.esp_url || '';
    const srvEn = !!s.esp_enabled;

    if (!cfgLoaded) {
      urlEl.value = srvUrl;
      chkEl.checked = srvEn;
      lastSrvUrl = srvUrl;
      lastSrvEn = srvEn;
      cfgLoaded = true;
    } else {
      if (srvUrl !== lastSrvUrl) {
        if (document.activeElement !== urlEl && urlEl.value.trim() === lastSrvUrl) {
          urlEl.value = srvUrl;
        }
        lastSrvUrl = srvUrl;
      }
      if (srvEn !== lastSrvEn) {
        if (chkEl.checked === lastSrvEn) {
          chkEl.checked = srvEn;
        }
        lastSrvEn = srvEn;
      }
    }

    document.getElementById('lastUpd').textContent = new Date().toLocaleTimeString('en-GB');

    if (d.rtss) {
      const n = (d.games || []).length;
      setSvcCard('Rtss', 'ok', 'RUNNING', n ? `Streaming ${n} active 3D app(s)` : 'Connected (Idle — No 3D game)', 'Port __PORT__ • /fps & /icon');
    } else {
      setSvcCard('Rtss', 'warn', 'WAITING', 'Waiting for RTSS to start', 'Open RivaTuner / MSI Afterburner for FPS');
    }

    const sc = (s.data && Array.isArray(s.data.sensors)) ? s.data.sensors.length : 0;
    if (s.lhm_running) {
      setSvcCard('Lhm', 'ok', 'RUNNING', `Active — ${sc} hardware sensors`, 'Hardware telemetry service (Admin)');
    } else if (!s.lhm_exe_found) {
      setSvcCard('Lhm', 'err', 'MISSING', 'Hardware worker not found', 'Check sender\\PCMonitorSender.exe');
    } else {
      setSvcCard('Lhm', 'warn', 'WAITING', 'Initializing hardware sensors...', 'Hardware telemetry service (Admin)');
    }

    const st = String(s.esp_status || '');
    if (st.startsWith('OK')) {
      setSvcCard('Esp', 'ok', 'CONNECTED', `Delivering every 1s (${st})`, 'HTTP POST telemetry (1s interval)');
    } else if (st === 'Paused' || st === 'Not configured' || st === 'Connecting...') {
      setSvcCard('Esp', 'warn', 'IDLE', st === 'Paused' ? 'Transmission paused by user' : (st === 'Connecting...' ? 'Connecting to receiver...' : 'Not configured (local mode)'), 'Enable Send & Save to stream data');
    } else {
      setSvcCard('Esp', 'err', 'OFFLINE', st || 'Cannot reach receiver', 'Check receiver URL & Wi-Fi/LAN');
    }

    renderSummary(d, s);
    renderGames(d);
    renderSensors();
  } catch {
    setSvcCard('Rtss', 'err', 'OFFLINE', 'Connection to RePOS agent lost', 'Check if RePOS.exe is running');
  }
}
refresh();
setInterval(refresh, 1000);
</script>
</body>
</html>"""


class RePOSHTTPServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True
    request_queue_size = 32


class Handler(BaseHTTPRequestHandler):
    def log_message(self, format, *args):
        return

    def setup(self):
        super().setup()
        try:
            self.connection.settimeout(5.0)
        except Exception:
            pass

    def handle(self):
        try:
            super().handle()
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError, TimeoutError, socket.timeout, OSError):
            pass

    def _send_cors(self):
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
        self.send_header("Access-Control-Allow-Headers", "Content-Type")

    def do_OPTIONS(self):
        self.send_response(204)
        self._send_cors()
        self.end_headers()

    def do_POST(self):
        parsed = urlparse(self.path)
        if parsed.path == "/config":
            length = int(self.headers.get("Content-Length", "0") or 0)
            body = self.rfile.read(length) if length > 0 else b"{}"
            try:
                data = json.loads(body.decode("utf-8"))
                with state.lock:
                    if isinstance(data.get("esp_url"), str):
                        state.esp_url = data["esp_url"].strip()
                    if isinstance(data.get("esp_enabled"), bool):
                        state.esp_enabled = data["esp_enabled"]
                    if not state.esp_enabled:
                        state.esp_status = "Paused"
                    elif not state.esp_url:
                        state.esp_status = "Not configured"
                    else:
                        state.esp_status = "Connecting..."
                    cfg = {"esp_url": state.esp_url, "esp_enabled": state.esp_enabled}
                    latest_raw = state.lhm_raw

                save_config(cfg)

                if cfg["esp_enabled"] and cfg["esp_url"] and latest_raw:
                    try:
                        while True:
                            esp_queue.get_nowait()
                    except queue.Empty:
                        pass
                    try:
                        esp_queue.put_nowait(latest_raw)
                    except queue.Full:
                        pass

                resp = json.dumps({"ok": True, **cfg}).encode("utf-8")
                self.send_response(200)
                self._send_cors()
                self.send_header("Content-Type", "application/json; charset=utf-8")
                self.send_header("Content-Length", str(len(resp)))
                self.end_headers()
                self.wfile.write(resp)
            except Exception:
                self.send_response(400)
                self._send_cors()
                self.end_headers()
        else:
            self.send_response(404)
            self._send_cors()
            self.end_headers()

    def do_GET(self):
        parsed = urlparse(self.path)
        if parsed.path == "/":
            html = (
                STATUS_HTML
                .replace("__IP__", get_local_ip())
                .replace("__PORT__", str(PORT))
                .encode("utf-8")
            )
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(html)))
            self.end_headers()
            self.wfile.write(html)

        elif parsed.path == "/logo.png":
            ico_path = get_ico_path()
            if os.path.exists(ico_path):
                try:
                    img = Image.open(ico_path)
                    if hasattr(img, "ico") and img.ico:
                        avail = list(img.ico.sizes())
                        if avail:
                            best = max(avail, key=lambda s: s[0] * s[1])
                            img = img.ico.getimage(best)
                    img = img.convert("RGBA")
                    buf = BytesIO()
                    img.save(buf, format="PNG")
                    data = buf.getvalue()
                    ctype = "image/png"
                except Exception:
                    with open(ico_path, "rb") as f:
                        data = f.read()
                    ctype = "image/x-icon"
                self.send_response(200)
                self.send_header("Content-Type", ctype)
                self.send_header("Cache-Control", "public, max-age=86400")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
            else:
                self.send_response(404)
                self.end_headers()

        elif parsed.path == "/favicon.ico":
            ico_path = get_ico_path()
            if os.path.exists(ico_path):
                with open(ico_path, "rb") as f:
                    data = f.read()
                self.send_response(200)
                self.send_header("Content-Type", "image/x-icon")
                self.send_header("Cache-Control", "public, max-age=86400")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
            else:
                self.send_response(404)
                self.end_headers()

        elif parsed.path == "/fps":
            with state.lock:
                state._last_fps_req = time.time()
                payload = json.dumps({
                    "rtss": state.rtss_running,
                    "cpu": round(state.cpu_load, 1),
                    "cclk": round(state.cpu_ghz, 2) if state.cpu_ghz > 0 else None,
                    "gpu": round(state.gpu_load, 1) if state.gpu_load >= 0 else None,
                    "gtemp": round(state.gpu_temp, 0) if state.gpu_temp >= 0 else None,
                    "gclk": round(state.gpu_clk, 0) if state.gpu_clk >= 0 else None,
                    "gpwr": round(state.gpu_pwr, 0) if state.gpu_pwr >= 0 else None,
                    "gfan": round(state.gpu_fan, 0) if state.gpu_fan >= 0 else None,
                    "vram_u": round(state.vram_used, 1) if state.vram_used >= 0 else None,
                    "vram_t": round(state.vram_total, 0) if state.vram_total >= 0 else None,
                    "ram_u": round(state.ram_used, 1),
                    "ram_p": round(state.ram_pct, 0),
                    "games": state.games,
                }, ensure_ascii=False).encode("utf-8")
            self.send_response(200)
            self._send_cors()
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)

        elif parsed.path == "/sensors":
            ip_now = get_local_ip()
            with state.lock:
                state._last_sensors_req = time.time()
                payload = json.dumps({
                    "ip": ip_now,
                    "port": PORT,
                    "lhm_running": state.lhm_running,
                    "lhm_exe_found": state.lhm_exe_found,
                    "esp_url": state.esp_url,
                    "esp_enabled": state.esp_enabled,
                    "esp_status": state.esp_status,
                    "data": state.lhm_data,
                }, ensure_ascii=False).encode("utf-8")
            self.send_response(200)
            self._send_cors()
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)

        elif parsed.path == "/icon":
            qs = parse_qs(parsed.query)
            try:
                pid = int(qs.get("pid", ["0"])[0])
            except ValueError:
                pid = 0
            with state.lock:
                icon_data = state.icons.get(pid, ("", b""))[1]
            if not icon_data:
                self.send_response(404)
                self._send_cors()
                self.end_headers()
                return
            self.send_response(200)
            self._send_cors()
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(len(icon_data)))
            self.end_headers()
            self.wfile.write(icon_data)
        else:
            self.send_response(404)
            self._send_cors()
            self.end_headers()


# =====================================================================
# Native Windows Desktop UI (PySide6 / Qt 6)
# =====================================================================
def run_native_window():
    existing = user32.FindWindowW(None, WINDOW_TITLE)
    if existing:
        user32.ShowWindow(existing, 9)
        user32.SetForegroundWindow(existing)
        return

    from PySide6.QtCore import Qt, QObject, Signal, QTimer, QPointF
    from PySide6.QtGui import QIcon, QColor, QPainter, QPen, QPixmap, QImage
    from PySide6.QtWidgets import (
        QApplication, QMainWindow, QWidget, QVBoxLayout, QHBoxLayout,
        QGridLayout, QLabel, QPushButton, QLineEdit, QCheckBox, QFrame,
        QScrollArea, QTableWidget, QTableWidgetItem, QHeaderView,
        QAbstractItemView, QSizePolicy, QStyle, QStyleOptionButton
    )

    QSS = """
    QMainWindow, QScrollArea, QWidget#ScrollContent {
        background-color: #070d18;
        color: #e6edf7;
        font-family: "Segoe UI", sans-serif;
    }
    QScrollBar:vertical { background: #070d18; width: 10px; margin: 0; }
    QScrollBar::handle:vertical { background: #1c2e4a; border-radius: 5px; min-height: 30px; }
    QScrollBar::handle:vertical:hover { background: #2a436b; }
    QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }

    QFrame#LogoBox {
        background-color: rgba(34, 197, 94, 0.12);
        border: 1px solid rgba(34, 197, 94, 0.42);
        border-radius: 12px;
    }
    QLabel#PillOnline {
        background-color: rgba(34, 197, 94, 0.13);
        border: 1px solid rgba(34, 197, 94, 0.45);
        border-radius: 14px;
        color: #4ade80;
        font-size: 11px;
        font-weight: 700;
        padding: 5px 12px;
    }
    QFrame#TopDivider { background-color: #1c2e4a; max-height: 1px; min-height: 1px; }

    QFrame#SvcCardOk { background-color: #0d1a26; border: 1px solid rgba(34, 197, 94, 0.45); border-radius: 12px; }
    QFrame#SvcCardWarn { background-color: #141923; border: 1px solid rgba(245, 158, 11, 0.45); border-radius: 12px; }
    QFrame#SvcCardErr { background-color: #171321; border: 1px solid rgba(239, 68, 68, 0.48); border-radius: 12px; }
    QFrame#SvcCard { background-color: #0d1626; border: 1px solid #1c2e4a; border-radius: 12px; }

    QLabel#BadgeOk { background-color: rgba(34, 197, 94, 0.15); color: #4ade80; border-radius: 9px; padding: 2px 8px; font-size: 10px; font-weight: 700; }
    QLabel#BadgeWarn { background-color: rgba(245, 158, 11, 0.15); color: #fbbf24; border-radius: 9px; padding: 2px 8px; font-size: 10px; font-weight: 700; }
    QLabel#BadgeErr { background-color: rgba(239, 68, 68, 0.15); color: #f87171; border-radius: 9px; padding: 2px 8px; font-size: 10px; font-weight: 700; }

    QFrame#ConfigBar, QFrame#Toolbar { background-color: #0d1626; border: 1px solid #1c2e4a; border-radius: 12px; }
    QLineEdit { background-color: #070d18; border: 1px solid #1c2e4a; border-radius: 8px; padding: 7px 10px; color: #38bdf8; font-size: 12px; }
    QLineEdit#InputUrl { color: #e6edf7; }
    QLineEdit#InputUrl:focus { border-color: #22c55e; }

    QPushButton#ActionBtn {
        background-color: #1a6b3c; border: 1px solid rgba(34, 197, 94, 0.48);
        border-radius: 8px; color: #ffffff; font-weight: 600; font-size: 12px; padding: 7px 14px;
    }
    QPushButton#ActionBtn:hover { background-color: #1f8048; }
    QPushButton#WebHubBtn {
        background-color: rgba(56, 189, 248, 0.12);
        border: 1px solid rgba(56, 189, 248, 0.42);
        border-radius: 14px;
        color: #38bdf8;
        font-size: 11.5px;
        font-weight: 700;
        padding: 5px 12px;
    }
    QPushButton#WebHubBtn:hover {
        background-color: rgba(56, 189, 248, 0.22);
        border-color: rgba(56, 189, 248, 0.68);
    }
    QPushButton#ChipBtn {
        background-color: #070d18; border: 1px solid #1c2e4a; border-radius: 13px;
        color: #8ea1bd; font-weight: 600; font-size: 12px; padding: 5px 12px;
    }
    QPushButton#ChipBtn:hover { border-color: #2e4872; color: #e6edf7; }
    QPushButton#ChipBtn[active="true"] {
        background-color: rgba(34, 197, 94, 0.16); border: 1px solid rgba(34, 197, 94, 0.55); color: #4ade80;
    }

    QCheckBox { color: #e6edf7; font-size: 12px; spacing: 7px; }
    QCheckBox::indicator { width: 16px; height: 16px; margin: 0px; border-radius: 4px; border: 1px solid #2e4872; background: #070d18; }
    QCheckBox::indicator:checked { background: #22c55e; border-color: #22c55e; }

    QFrame#TeleCard { background-color: #101c30; border: 1px solid rgba(34, 197, 94, 0.34); border-radius: 12px; }
    QFrame#SensorCard { background-color: #101c30; border: 1px solid #1c2e4a; border-radius: 12px; }
    QFrame#GameCard { background-color: #13223a; border: 1px solid rgba(56, 189, 248, 0.38); border-radius: 12px; }
    QFrame#EmptyBox { background-color: #0d1626; border: 1px dashed #253b5e; border-radius: 12px; }
    QLabel#CountPill { background-color: #0d1626; border: 1px solid #1c2e4a; border-radius: 10px; color: #8ea1bd; font-size: 11px; padding: 2px 9px; }
    QLabel#ApiBadge { background-color: rgba(56, 189, 248, 0.14); border: 1px solid rgba(56, 189, 248, 0.4); border-radius: 6px; color: #38bdf8; font-size: 11px; font-weight: 700; padding: 2px 8px; }

    QTableWidget { background-color: #0d1626; border: 1px solid #1c2e4a; border-radius: 12px; gridline-color: #16243a; color: #e6edf7; font-size: 12.5px; }
    QHeaderView::section { background-color: #0a1220; color: #8ea1bd; font-size: 11px; font-weight: 700; text-transform: uppercase; border: none; border-bottom: 1px solid #1c2e4a; padding: 8px 12px; }
    QTableWidget::item { padding: 6px 12px; border-bottom: 1px solid #16243a; }
    """

    def build_qt_icon():
        ico_path = get_ico_path()
        if os.path.exists(ico_path):
            icon = QIcon(ico_path)
            if not icon.isNull():
                return icon
            try:
                img = Image.open(ico_path).convert("RGBA")
                qimg = QImage(img.tobytes("raw", "RGBA"), img.width, img.height, QImage.Format_RGBA8888)
                return QIcon(QPixmap.fromImage(qimg))
            except Exception:
                pass
        return QIcon()

    class CheckBox(QCheckBox):
        def paintEvent(self, event):
            super().paintEvent(event)
            if self.isChecked():
                opt = QStyleOptionButton()
                self.initStyleOption(opt)
                rect = self.style().subElementRect(QStyle.SE_CheckBoxIndicator, opt, self)
                cx = rect.x() + rect.width() / 2.0
                cy = rect.y() + rect.height() / 2.0
                p = QPainter(self)
                p.setRenderHint(QPainter.Antialiasing)
                pen = QPen(QColor("#070d18"), 2.1, Qt.SolidLine, Qt.RoundCap, Qt.RoundJoin)
                p.setPen(pen)
                p.drawPolyline([
                    QPointF(cx - 4.2, cy + 0.2),
                    QPointF(cx - 1.2, cy + 3.2),
                    QPointF(cx + 4.3, cy - 3.0),
                ])
                p.end()

    class FetchBridge(QObject):
        updated = Signal(dict, dict, bool)
        saved = Signal(bool)

    class RePOSWindow(QMainWindow):
        def __init__(self, app_icon: QIcon):
            super().__init__()
            self.setWindowTitle(WINDOW_TITLE)
            self.setWindowIcon(app_icon)
            self.resize(1260, 840)
            self.setMinimumSize(880, 600)
            self._win32_icons = (None, None)
            self._apply_win32_icon()

            self.cfg_loaded = False
            self.last_srv_url = None
            self.last_srv_en = None
            self.current_filter = "ALL"
            self.current_view = "card"
            self.last_fps = {}
            self.last_sensors = {}
            self.sensor_sig = None
            self.sensor_widgets = []
            self.game_sig = None
            self.game_widgets = []

            scroll = QScrollArea()
            scroll.setWidgetResizable(True)
            scroll.setFrameShape(QFrame.NoFrame)
            self.setCentralWidget(scroll)

            container = QWidget()
            container.setObjectName("ScrollContent")
            scroll.setWidget(container)

            root = QVBoxLayout(container)
            root.setContentsMargins(24, 20, 24, 24)
            root.setSpacing(14)

            hdr = QHBoxLayout()
            hdr.setSpacing(14)

            logo_box = QFrame()
            logo_box.setObjectName("LogoBox")
            logo_box.setFixedSize(46, 46)
            lb_lay = QVBoxLayout(logo_box)
            lb_lay.setContentsMargins(0, 0, 0, 0)
            lb_lay.setAlignment(Qt.AlignCenter)
            logo_lbl = QLabel()
            logo_lbl.setPixmap(app_icon.pixmap(28, 28))
            lb_lay.addWidget(logo_lbl)
            hdr.addWidget(logo_box)

            title_col = QVBoxLayout()
            title_col.setSpacing(2)
            title_lbl = QLabel('<span style="color:#22c55e;">RePOS</span> <span style="color:#e6edf7;">— Telemetry Hub</span>')
            title_lbl.setStyleSheet("font-size: 20px; font-weight: 700;")
            sub_lbl = QLabel("PC Hardware & RTSS Bridge • LibreHardwareMonitor 0.9.6 + RivaTuner")
            sub_lbl.setStyleSheet("font-size: 12px; color: #8ea1bd;")
            title_col.addWidget(title_lbl)
            title_col.addWidget(sub_lbl)
            hdr.addLayout(title_col)
            hdr.addStretch(1)

            self.meta_lbl = QLabel(f"Host: <b>{get_local_ip()}:{PORT}</b> • Update: <b>--:--:--</b>")
            self.meta_lbl.setStyleSheet("font-size: 12px; color: #8ea1bd;")
            hdr.addWidget(self.meta_lbl)

            self.btn_web_hub = QPushButton("Open Web Telemetry Hub")
            self.btn_web_hub.setObjectName("WebHubBtn")
            self.btn_web_hub.setCursor(Qt.PointingHandCursor)
            self.btn_web_hub.clicked.connect(open_web_hub)
            hdr.addWidget(self.btn_web_hub)

            self.online_pill = QLabel("●  AGENT ONLINE")
            self.online_pill.setObjectName("PillOnline")
            hdr.addWidget(self.online_pill)
            root.addLayout(hdr)

            div = QFrame()
            div.setObjectName("TopDivider")
            root.addWidget(div)

            svc_row = QHBoxLayout()
            svc_row.setSpacing(12)
            self.card_rtss = self._make_svc_card("RivaTuner Statistics Server", "Checking RTSS shared memory...", f"Port {PORT} • /fps & /icon")
            self.card_lhm = self._make_svc_card("LibreHardwareMonitor Engine (0.9.6)", "Starting hardware probe...", "Hardware telemetry service (Admin)")
            self.card_esp = self._make_svc_card("Remote Receiver (HTTP POST)", "Waiting for configuration...", "HTTP POST telemetry (1s interval)")
            svc_row.addWidget(self.card_rtss[0], 1)
            svc_row.addWidget(self.card_lhm[0], 1)
            svc_row.addWidget(self.card_esp[0], 1)
            root.addLayout(svc_row)

            cfg_bar = QFrame()
            cfg_bar.setObjectName("ConfigBar")
            cfg_lay = QHBoxLayout(cfg_bar)
            cfg_lay.setContentsMargins(16, 14, 16, 14)
            cfg_lay.setSpacing(14)

            ip_now = get_local_ip()
            self.ep_fps, btn_cp1 = self._make_endpoint_col(cfg_lay, "RTSS FPS API (LAN)", f"http://{ip_now}:{PORT}/fps")
            self.ep_lhm, btn_cp2 = self._make_endpoint_col(cfg_lay, "Hardware Sensors API (LAN)", f"http://{ip_now}:{PORT}/sensors")
            btn_cp1.clicked.connect(lambda: self._copy_text(self.ep_fps.text(), btn_cp1))
            btn_cp2.clicked.connect(lambda: self._copy_text(self.ep_lhm.text(), btn_cp2))

            col3 = QVBoxLayout()
            col3.setSpacing(6)
            lbl3 = QLabel("Receiver POST URL")
            lbl3.setStyleSheet("font-size: 11.5px; color: #8ea1bd; font-weight: 600;")
            col3.addWidget(lbl3)
            row3 = QHBoxLayout()
            row3.setSpacing(8)
            self.url_input = QLineEdit()
            self.url_input.setObjectName("InputUrl")
            self.url_input.setPlaceholderText("http://192.168.1.x/data")
            self.chk_send = CheckBox("Send")
            self.chk_send.setCursor(Qt.PointingHandCursor)
            self.chk_send.setChecked(False)
            self.btn_save = QPushButton("Save")
            self.btn_save.setObjectName("ActionBtn")
            self.btn_save.clicked.connect(self._save_config)
            row3.addWidget(self.url_input, 1)
            row3.addWidget(self.chk_send)
            row3.addWidget(self.btn_save)
            col3.addLayout(row3)
            cfg_lay.addLayout(col3, 1)
            root.addWidget(cfg_bar)

            sum_hdr = QHBoxLayout()
            sum_title = QLabel("System & Power Summary")
            sum_title.setStyleSheet("font-size: 14.5px; font-weight: 700;")
            sum_pill = QLabel("Live 1s telemetry")
            sum_pill.setObjectName("CountPill")
            sum_hdr.addWidget(sum_title)
            sum_hdr.addStretch(1)
            sum_hdr.addWidget(sum_pill)
            root.addLayout(sum_hdr)

            sum_row = QHBoxLayout()
            sum_row.setSpacing(12)
            self.sum_cards = [
                self._make_tele_card("CPU Power", "LHM", "W"),
                self._make_tele_card("GPU Power", "LHM", "W"),
                self._make_tele_card("CPU + GPU Total", "COMBINED", "W"),
                self._make_tele_card("System Memory", "HOST", "GB"),
                self._make_tele_card("CPU Utilization", "HOST", "%"),
                self._make_tele_card("GPU Telemetry", "HOST", "%"),
            ]
            for card, *_ in self.sum_cards:
                sum_row.addWidget(card, 1)
            root.addLayout(sum_row)

            game_hdr = QHBoxLayout()
            game_title = QLabel("Active 3D Applications (RTSS)")
            game_title.setStyleSheet("font-size: 14.5px; font-weight: 700;")
            self.games_pill = QLabel("0 active")
            self.games_pill.setObjectName("CountPill")
            game_hdr.addWidget(game_title)
            game_hdr.addSpacing(8)
            game_hdr.addWidget(self.games_pill)
            game_hdr.addStretch(1)
            root.addLayout(game_hdr)

            self.games_container = QWidget()
            self.games_layout = QGridLayout(self.games_container)
            self.games_layout.setContentsMargins(0, 0, 0, 0)
            self.games_layout.setSpacing(12)
            root.addWidget(self.games_container)

            tbar = QFrame()
            tbar.setObjectName("Toolbar")
            t_lay = QHBoxLayout(tbar)
            t_lay.setContentsMargins(14, 10, 14, 10)
            t_lay.setSpacing(8)

            det_lbl = QLabel("Hardware Monitoring (Details)")
            det_lbl.setStyleSheet("font-size: 14px; font-weight: 700;")
            self.sensor_pill = QLabel("0 sensors")
            self.sensor_pill.setObjectName("CountPill")
            t_lay.addWidget(det_lbl)
            t_lay.addSpacing(4)
            t_lay.addWidget(self.sensor_pill)
            t_lay.addStretch(1)

            self.filter_btns = {}
            for key, text in [("ALL", "All"), ("Temperature", "Temperature"), ("Fan", "Fan Speed"), ("Voltage", "Voltage")]:
                b = QPushButton(text)
                b.setObjectName("ChipBtn")
                b.setProperty("active", key == "ALL")
                b.clicked.connect(lambda _=False, k=key: self._set_filter(k))
                t_lay.addWidget(b)
                self.filter_btns[key] = b

            t_lay.addSpacing(12)
            self.btn_card = QPushButton("Card View")
            self.btn_card.setObjectName("ChipBtn")
            self.btn_card.setProperty("active", True)
            self.btn_card.clicked.connect(lambda: self._set_view("card"))
            self.btn_table = QPushButton("Table View")
            self.btn_table.setObjectName("ChipBtn")
            self.btn_table.setProperty("active", False)
            self.btn_table.clicked.connect(lambda: self._set_view("table"))
            t_lay.addWidget(self.btn_card)
            t_lay.addWidget(self.btn_table)
            root.addWidget(tbar)

            self.sensors_container = QWidget()
            self.sensors_layout = QGridLayout(self.sensors_container)
            self.sensors_layout.setContentsMargins(0, 0, 0, 0)
            self.sensors_layout.setSpacing(12)
            root.addWidget(self.sensors_container)

            self.sensor_table = QTableWidget(0, 4)
            self.sensor_table.setHorizontalHeaderLabels(["Device", "Sensor", "Type", "Value"])
            self.sensor_table.verticalHeader().setVisible(False)
            self.sensor_table.setEditTriggers(QAbstractItemView.NoEditTriggers)
            self.sensor_table.setSelectionMode(QAbstractItemView.NoSelection)
            self.sensor_table.setFocusPolicy(Qt.NoFocus)
            self.sensor_table.horizontalHeader().setSectionResizeMode(0, QHeaderView.Stretch)
            self.sensor_table.horizontalHeader().setSectionResizeMode(1, QHeaderView.Stretch)
            self.sensor_table.horizontalHeader().setSectionResizeMode(2, QHeaderView.ResizeToContents)
            self.sensor_table.horizontalHeader().setSectionResizeMode(3, QHeaderView.ResizeToContents)
            self.sensor_table.hide()
            root.addWidget(self.sensor_table)

            root.addStretch(1)

            fdiv = QFrame()
            fdiv.setObjectName("TopDivider")
            root.addWidget(fdiv)
            footer = QLabel('RePOS: Remote Power Operation &amp; SCADA · Developed by <b style="color:#e6edf7;">Chu Xuân Hồng</b>')
            footer.setAlignment(Qt.AlignCenter)
            footer.setStyleSheet("font-size: 12.5px; color: #8ea1bd; padding-top: 6px;")
            root.addWidget(footer)

            self.bridge = FetchBridge()
            self.bridge.updated.connect(self._on_data)
            self.bridge.saved.connect(self._after_save)
            self.fetching = False

            self.timer = QTimer(self)
            self.timer.timeout.connect(self._trigger_fetch)
            self.timer.start(1000)
            self._trigger_fetch()

        def _apply_win32_icon(self):
            try:
                hwnd = int(self.winId())
                h_big, h_small = load_win32_icons()
                self._win32_icons = (h_big, h_small)
                if h_big:
                    user32.SendMessageW(hwnd, 0x0080, 1, h_big)
                if h_small or h_big:
                    user32.SendMessageW(hwnd, 0x0080, 0, h_small or h_big)
            except Exception:
                pass

        def closeEvent(self, event):
            for h in self._win32_icons:
                if h:
                    try:
                        user32.DestroyIcon(h)
                    except Exception:
                        pass
            self._win32_icons = (None, None)
            super().closeEvent(event)

        def _make_svc_card(self, head_txt, main_txt, sub_txt):
            frame = QFrame()
            frame.setObjectName("SvcCard")
            lay = QVBoxLayout(frame)
            lay.setContentsMargins(16, 13, 16, 13)
            lay.setSpacing(5)
            top = QHBoxLayout()
            h_lbl = QLabel(head_txt)
            h_lbl.setStyleSheet("font-size: 12px; color: #8ea1bd; font-weight: 600;")
            badge = QLabel("CHECKING")
            badge.setObjectName("BadgeWarn")
            top.addWidget(h_lbl)
            top.addStretch(1)
            top.addWidget(badge)
            m_lbl = QLabel(main_txt)
            m_lbl.setStyleSheet("font-size: 14.5px; font-weight: 700; color: #e6edf7;")
            s_lbl = QLabel(sub_txt)
            s_lbl.setStyleSheet("font-size: 11.5px; color: #8ea1bd;")
            lay.addLayout(top)
            lay.addWidget(m_lbl)
            lay.addWidget(s_lbl)
            return frame, badge, m_lbl, s_lbl

        def _set_svc(self, tup, mode, badge_txt, main_txt, sub_txt):
            frame, badge, m_lbl, s_lbl = tup
            obj = {"ok": "SvcCardOk", "warn": "SvcCardWarn", "err": "SvcCardErr"}[mode]
            bobj = {"ok": "BadgeOk", "warn": "BadgeWarn", "err": "BadgeErr"}[mode]
            if frame.objectName() != obj:
                frame.setObjectName(obj)
                frame.style().unpolish(frame)
                frame.style().polish(frame)
            if badge.objectName() != bobj:
                badge.setObjectName(bobj)
                badge.style().unpolish(badge)
                badge.style().polish(badge)
            badge.setText(badge_txt)
            m_lbl.setText(main_txt)
            s_lbl.setText(sub_txt)

        def _make_endpoint_col(self, parent_lay, label_txt, url_txt):
            col = QVBoxLayout()
            col.setSpacing(6)
            lbl = QLabel(label_txt)
            lbl.setStyleSheet("font-size: 11.5px; color: #8ea1bd; font-weight: 600;")
            col.addWidget(lbl)
            row = QHBoxLayout()
            row.setSpacing(8)
            edit = QLineEdit(url_txt)
            edit.setReadOnly(True)
            btn = QPushButton("Copy")
            btn.setObjectName("ActionBtn")
            row.addWidget(edit, 1)
            row.addWidget(btn)
            col.addLayout(row)
            parent_lay.addLayout(col, 1)
            return edit, btn

        def _make_tele_card(self, title, tag, unit):
            frame = QFrame()
            frame.setObjectName("TeleCard")
            lay = QVBoxLayout(frame)
            lay.setContentsMargins(15, 13, 15, 13)
            lay.setSpacing(4)
            top = QHBoxLayout()
            t_lbl = QLabel(title)
            t_lbl.setStyleSheet("font-size: 12px; color: #8ea1bd;")
            g_lbl = QLabel(tag)
            g_lbl.setStyleSheet("font-size: 10px; font-weight: 700; color: #4ade80;")
            top.addWidget(t_lbl)
            top.addStretch(1)
            top.addWidget(g_lbl)
            val_lbl = QLabel(f'<span style="font-size:25px;font-weight:700;color:#34da76;">--</span>'
                             f'<span style="font-size:12.5px;font-weight:600;color:#8ea1bd;"> {unit}</span>')
            sub_lbl = QLabel("--")
            sub_lbl.setStyleSheet("font-size: 11px; color: #8ea1bd;")
            lay.addLayout(top)
            lay.addWidget(val_lbl)
            lay.addWidget(sub_lbl)
            return frame, val_lbl, sub_lbl, unit

        def _copy_text(self, text, btn):
            QApplication.clipboard().setText(text)
            btn.setText("Copied!")
            QTimer.singleShot(1200, lambda: btn.setText("Copy"))

        def _save_config(self):
            url = self.url_input.text().strip()
            enabled = self.chk_send.isChecked()
            self.btn_save.setEnabled(False)
            self.btn_save.setText("Saving...")

            def worker():
                ok = False
                try:
                    req = urllib.request.Request(
                        f"http://127.0.0.1:{PORT}/config",
                        data=json.dumps({"esp_url": url, "esp_enabled": enabled}).encode("utf-8"),
                        headers={"Content-Type": "application/json"},
                        method="POST"
                    )
                    with urllib.request.urlopen(req, timeout=2.0) as r:
                        ok = r.getcode() == 200
                except Exception:
                    ok = False
                self.bridge.saved.emit(ok)

            threading.Thread(target=worker, daemon=True).start()

        def _after_save(self, ok):
            if ok:
                self.last_srv_url = self.url_input.text().strip()
                self.last_srv_en = self.chk_send.isChecked()
            self.btn_save.setEnabled(True)
            self.btn_save.setText("Saved!" if ok else "Error")
            QTimer.singleShot(1200, lambda: self.btn_save.setText("Save"))
            QTimer.singleShot(250, self._trigger_fetch)

        def _set_filter(self, key):
            self.current_filter = key
            for k, btn in self.filter_btns.items():
                btn.setProperty("active", k == key)
                btn.style().unpolish(btn)
                btn.style().polish(btn)
            self._render_sensors()

        def _set_view(self, view):
            self.current_view = view
            self.btn_card.setProperty("active", view == "card")
            self.btn_table.setProperty("active", view == "table")
            for b in (self.btn_card, self.btn_table):
                b.style().unpolish(b)
                b.style().polish(b)
            self._render_sensors()

        def _trigger_fetch(self):
            if self.fetching:
                return
            self.fetching = True

            def worker():
                try:
                    with urllib.request.urlopen(f"http://127.0.0.1:{PORT}/fps", timeout=1.5) as r1:
                        d = json.loads(r1.read().decode("utf-8"))
                    with urllib.request.urlopen(f"http://127.0.0.1:{PORT}/sensors", timeout=1.5) as r2:
                        s = json.loads(r2.read().decode("utf-8"))
                    self.bridge.updated.emit(d, s, True)
                except Exception:
                    self.bridge.updated.emit({}, {}, False)

            threading.Thread(target=worker, daemon=True).start()

        def _on_data(self, d, s, ok):
            self.fetching = False
            if not ok:
                self._set_svc(self.card_rtss, "err", "OFFLINE", "Connection to RePOS agent lost", "Check if RePOS.exe is running")
                self.online_pill.setText("●  AGENT OFFLINE")
                return

            self.online_pill.setText("●  AGENT ONLINE")
            ip_now = s.get("ip") or get_local_ip()
            self.meta_lbl.setText(f"Host: <b>{ip_now}:{PORT}</b> • Update: <b>{datetime.now().strftime('%H:%M:%S')}</b>")
            self.ep_fps.setText(f"http://{ip_now}:{PORT}/fps")
            self.ep_lhm.setText(f"http://{ip_now}:{PORT}/sensors")

            srv_url = s.get("esp_url") or ""
            srv_en = bool(s.get("esp_enabled", False))
            if not self.cfg_loaded:
                self.url_input.setText(srv_url)
                self.chk_send.setChecked(srv_en)
                self.last_srv_url = srv_url
                self.last_srv_en = srv_en
                self.cfg_loaded = True
            else:
                if srv_url != self.last_srv_url:
                    if not self.url_input.hasFocus() and self.url_input.text().strip() == (self.last_srv_url or ""):
                        self.url_input.setText(srv_url)
                    self.last_srv_url = srv_url
                if srv_en != self.last_srv_en:
                    if self.chk_send.isChecked() == self.last_srv_en:
                        self.chk_send.setChecked(srv_en)
                    self.last_srv_en = srv_en

            self.last_fps = d
            self.last_sensors = s

            games = d.get("games") or []
            if d.get("rtss"):
                n = len(games)
                self._set_svc(
                    self.card_rtss, "ok", "RUNNING",
                    f"Streaming {n} active 3D app(s)" if n else "Connected (Idle — No 3D game)",
                    f"Port {PORT} • /fps & /icon"
                )
            else:
                self._set_svc(self.card_rtss, "warn", "WAITING", "Waiting for RTSS to start", "Open RivaTuner / MSI Afterburner for FPS")

            lhm_data = s.get("data") or {}
            sensors = lhm_data.get("sensors") or []
            if s.get("lhm_running"):
                self._set_svc(self.card_lhm, "ok", "RUNNING", f"Active — {len(sensors)} hardware sensors", "Hardware telemetry service (Admin)")
            elif not s.get("lhm_exe_found"):
                self._set_svc(self.card_lhm, "err", "MISSING", "Hardware worker not found", "Check sender\\PCMonitorSender.exe")
            else:
                self._set_svc(self.card_lhm, "warn", "WAITING", "Initializing hardware sensors...", "Hardware telemetry service (Admin)")

            st = str(s.get("esp_status") or "")
            if st.startswith("OK"):
                self._set_svc(self.card_esp, "ok", "CONNECTED", f"Delivering every 1s ({st})", "HTTP POST telemetry (1s interval)")
            elif st in ("Paused", "Not configured", "Connecting..."):
                msg = (
                    "Transmission paused by user" if st == "Paused"
                    else ("Connecting to receiver..." if st == "Connecting..." else "Not configured (local mode)")
                )
                self._set_svc(self.card_esp, "warn", "IDLE", msg, "Enable Send & Save to stream data")
            else:
                self._set_svc(self.card_esp, "err", "OFFLINE", st or "Cannot reach receiver", "Check receiver URL & Wi-Fi/LAN")

            fmt = lambda v: f"{float(v):.2f}" if v is not None else "--"
            cclk = d.get("cclk")
            gtemp = d.get("gtemp")
            gpu_v = d.get("gpu")
            vram_u, vram_t = d.get("vram_u"), d.get("vram_t")
            vals = [
                (fmt(lhm_data.get("cpuPowerWatts")), "W", f"Load: {d.get('cpu', 0)}%" + (f" • {cclk} GHz" if cclk else "")),
                (fmt(lhm_data.get("gpuPowerWatts")), "W", f"Load: {gpu_v}%" + (f" • {int(gtemp)} °C" if gtemp is not None else "") if gpu_v is not None else "No NVIDIA GPU metric"),
                (fmt(lhm_data.get("totalPowerWatts")), "W", "Package + Board Power"),
                (str(d.get("ram_u", "--")), "GB", f"Utilization: {int(d.get('ram_p', 0))}%"),
                (str(d.get("cpu", "--")), "%", f"Clock: {cclk} GHz" if cclk else "Clock: N/A"),
                (str(gpu_v) if gpu_v is not None else "--", "%" if gpu_v is not None else "", f"VRAM: {vram_u} / {int(vram_t)} GB" if (vram_u is not None and vram_t is not None) else "Waiting GPU data"),
            ]
            for (_, v_lbl, s_lbl, _), (val_str, unit_str, sub_str) in zip(self.sum_cards, vals):
                v_lbl.setText(f'<span style="font-size:25px;font-weight:700;color:#34da76;">{val_str}</span>'
                              f'<span style="font-size:12.5px;font-weight:600;color:#8ea1bd;"> {unit_str}</span>')
                s_lbl.setText(sub_str)

            self._render_games(games, bool(d.get("rtss")))
            self._render_sensors()

        def _clear_layout(self, lay):
            while lay.count():
                item = lay.takeAt(0)
                w = item.widget()
                if w is not None:
                    w.deleteLater()

        def _render_games(self, games, rtss_ok):
            self.games_pill.setText(f"{len(games)} active")
            sig = tuple((g.get("pid"), g.get("api")) for g in games) if games else ("EMPTY", rtss_ok)
            if sig == self.game_sig and games:
                for (lbl_fps, lbl_stats), g in zip(self.game_widgets, games):
                    lbl_fps.setText(f'<span style="font-size:26px;font-weight:700;color:#38bdf8;">{g.get("fps")}</span>'
                                    f'<span style="font-size:12.5px;color:#8ea1bd;"> FPS</span>')
                    lbl_stats.setText(
                        f'AVG: <b>{g.get("avg")}</b>   1% Low: <b>{g.get("low1")}</b>   '
                        f'Max: <b>{g.get("max")}</b>   FT: <b>{g.get("ft")} ms</b>   Time: <b>{g.get("dur")}</b>'
                    )
                return

            self.game_sig = sig
            self.game_widgets = []
            self._clear_layout(self.games_layout)

            if not games:
                box = QFrame()
                box.setObjectName("EmptyBox")
                bl = QHBoxLayout(box)
                bl.setContentsMargins(16, 14, 16, 14)
                msg = QLabel("RTSS is running — no active 3D game detected." if rtss_ok else "Waiting for RivaTuner Statistics Server (RTSS) to start...")
                msg.setStyleSheet("color: #8ea1bd; font-size: 13px;")
                bl.addWidget(msg)
                self.games_layout.addWidget(box, 0, 0)
                return

            cols = 2
            for idx, g in enumerate(games):
                card = QFrame()
                card.setObjectName("GameCard")
                lay = QVBoxLayout(card)
                lay.setContentsMargins(16, 14, 16, 14)
                lay.setSpacing(6)
                top = QHBoxLayout()
                name_lbl = QLabel(str(g.get("title", "")))
                name_lbl.setStyleSheet("font-size: 15px; font-weight: 700; color: #ffffff;")
                api_lbl = QLabel(str(g.get("api", "3D")))
                api_lbl.setObjectName("ApiBadge")
                top.addWidget(name_lbl, 1)
                top.addWidget(api_lbl)
                fps_lbl = QLabel(f'<span style="font-size:26px;font-weight:700;color:#38bdf8;">{g.get("fps")}</span>'
                                 f'<span style="font-size:12.5px;color:#8ea1bd;"> FPS</span>')
                stats_lbl = QLabel(
                    f'AVG: <b>{g.get("avg")}</b>   1% Low: <b>{g.get("low1")}</b>   '
                    f'Max: <b>{g.get("max")}</b>   FT: <b>{g.get("ft")} ms</b>   Time: <b>{g.get("dur")}</b>'
                )
                stats_lbl.setStyleSheet("font-size: 12px; color: #8ea1bd;")
                lay.addLayout(top)
                lay.addWidget(fps_lbl)
                lay.addWidget(stats_lbl)
                self.games_layout.addWidget(card, idx // cols, idx % cols)
                self.game_widgets.append((fps_lbl, stats_lbl))

        def _render_sensors(self):
            all_sensors = ((self.last_sensors.get("data") or {}).get("sensors")) or []
            filtered = all_sensors if self.current_filter == "ALL" else [
                x for x in all_sensors if x.get("Type") == self.current_filter
            ]
            self.sensor_pill.setText(f"{len(filtered)} sensors")

            if self.current_view == "table":
                self.sensors_container.hide()
                if not filtered:
                    self.sensor_table.hide()
                    self.sensors_container.show()
                    self._show_empty_sensor_box(bool(all_sensors))
                    return
                self.sensor_table.show()
                self.sensor_table.setRowCount(len(filtered))
                for r, x in enumerate(filtered):
                    vals = [str(x.get("Device", "")), str(x.get("Name", "")), str(x.get("Type", "")), f'{x.get("Value", "")} {x.get("Unit", "")}']
                    for c, txt in enumerate(vals):
                        it = self.sensor_table.item(r, c)
                        if it is None:
                            it = QTableWidgetItem(txt)
                            if c == 3:
                                it.setForeground(QColor("#34da76"))
                                f = it.font()
                                f.setBold(True)
                                it.setFont(f)
                            self.sensor_table.setItem(r, c, it)
                        elif it.text() != txt:
                            it.setText(txt)
                row_h = 34
                for r in range(len(filtered)):
                    self.sensor_table.setRowHeight(r, row_h)
                self.sensor_table.setFixedHeight(36 + len(filtered) * row_h + 6)
                return

            self.sensor_table.hide()
            self.sensors_container.show()

            if not filtered:
                sig = ("EMPTY", bool(all_sensors), self.current_filter)
                if sig != self.sensor_sig:
                    self.sensor_sig = sig
                    self._show_empty_sensor_box(bool(all_sensors))
                return

            sig = tuple((x.get("Device"), x.get("Name"), x.get("Type")) for x in filtered)
            if sig == self.sensor_sig and len(self.sensor_widgets) == len(filtered):
                for val_lbl, x in zip(self.sensor_widgets, filtered):
                    val_lbl.setText(
                        f'<span style="font-size:24px;font-weight:700;color:#34da76;">{x.get("Value")}</span>'
                        f'<span style="font-size:12px;font-weight:600;color:#8ea1bd;"> {x.get("Unit", "")}</span>'
                    )
                return

            self.sensor_sig = sig
            self.sensor_widgets = []
            self._clear_layout(self.sensors_layout)
            cols = 4
            for idx, x in enumerate(filtered):
                card = QFrame()
                card.setObjectName("SensorCard")
                card.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Fixed)
                lay = QVBoxLayout(card)
                lay.setContentsMargins(15, 13, 15, 13)
                lay.setSpacing(4)
                top = QHBoxLayout()
                dev_lbl = QLabel(str(x.get("Device", "")))
                dev_lbl.setStyleSheet("font-size: 11.5px; color: #8ea1bd;")
                typ_lbl = QLabel(str(x.get("Type", "")))
                typ_lbl.setStyleSheet("font-size: 10px; font-weight: 700; color: #4ade80;")
                top.addWidget(dev_lbl, 1)
                top.addWidget(typ_lbl)
                val_lbl = QLabel(
                    f'<span style="font-size:24px;font-weight:700;color:#34da76;">{x.get("Value")}</span>'
                    f'<span style="font-size:12px;font-weight:600;color:#8ea1bd;"> {x.get("Unit", "")}</span>'
                )
                name_lbl = QLabel(str(x.get("Name", "")))
                name_lbl.setStyleSheet("font-size: 11.5px; color: #8ea1bd;")
                lay.addLayout(top)
                lay.addWidget(val_lbl)
                lay.addWidget(name_lbl)
                self.sensors_layout.addWidget(card, idx // cols, idx % cols)
                self.sensor_widgets.append(val_lbl)

        def _show_empty_sensor_box(self, has_any):
            self.sensor_sig = None
            self.sensor_widgets = []
            self._clear_layout(self.sensors_layout)
            box = QFrame()
            box.setObjectName("EmptyBox")
            bl = QHBoxLayout(box)
            bl.setContentsMargins(16, 14, 16, 14)
            msg = QLabel("No sensors match the selected filter." if has_any else "Waiting for LibreHardwareMonitor sensor data...")
            msg.setStyleSheet("color: #8ea1bd; font-size: 13px;")
            bl.addWidget(msg)
            self.sensors_layout.addWidget(box, 0, 0)

    app = QApplication(sys.argv)
    app.setStyleSheet(QSS)
    app_icon = build_qt_icon()
    if not app_icon.isNull():
        app.setWindowIcon(app_icon)
    win = RePOSWindow(app_icon)
    win.show()
    app.exec()


# =====================================================================
# Win32 System Tray Daemon
# =====================================================================
class GUID(ctypes.Structure):
    _fields_ = [
        ("Data1", wintypes.DWORD),
        ("Data2", wintypes.WORD),
        ("Data3", wintypes.WORD),
        ("Data4", ctypes.c_ubyte * 8),
    ]


class NOTIFYICONDATAW(ctypes.Structure):
    _fields_ = [
        ("cbSize", wintypes.DWORD),
        ("hWnd", wintypes.HWND),
        ("uID", wintypes.UINT),
        ("uFlags", wintypes.UINT),
        ("uCallbackMessage", wintypes.UINT),
        ("hIcon", wintypes.HICON),
        ("szTip", wintypes.WCHAR * 128),
        ("dwState", wintypes.DWORD),
        ("dwStateMask", wintypes.DWORD),
        ("szInfo", wintypes.WCHAR * 256),
        ("uVersion", wintypes.UINT),
        ("szInfoTitle", wintypes.WCHAR * 64),
        ("dwInfoFlags", wintypes.DWORD),
        ("guidItem", GUID),
        ("hBalloonIcon", wintypes.HICON),
    ]


WNDPROC = ctypes.WINFUNCTYPE(ctypes.c_ssize_t, wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM)


class WNDCLASSW(ctypes.Structure):
    _fields_ = [
        ("style", wintypes.UINT),
        ("lpfnWndProc", WNDPROC),
        ("cbClsExtra", ctypes.c_int),
        ("cbWndExtra", ctypes.c_int),
        ("hInstance", wintypes.HINSTANCE),
        ("hIcon", wintypes.HICON),
        ("hCursor", wintypes.HANDLE),
        ("hbrBackground", wintypes.HBRUSH),
        ("lpszMenuName", wintypes.LPCWSTR),
        ("lpszClassName", wintypes.LPCWSTR),
    ]


def run_win32_tray(httpd):
    user32.DefWindowProcW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
    user32.DefWindowProcW.restype = ctypes.c_ssize_t
    user32.RegisterClassW.argtypes = [ctypes.c_void_p]
    user32.RegisterClassW.restype = wintypes.ATOM
    user32.RegisterWindowMessageW.argtypes = [wintypes.LPCWSTR]
    user32.RegisterWindowMessageW.restype = wintypes.UINT
    user32.CreateWindowExW.argtypes = [
        wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD,
        ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
        wintypes.HWND, wintypes.HMENU, wintypes.HINSTANCE, wintypes.LPVOID
    ]
    user32.CreateWindowExW.restype = wintypes.HWND
    user32.LoadIconW.argtypes = [wintypes.HINSTANCE, wintypes.LPCWSTR]
    user32.LoadIconW.restype = wintypes.HICON
    user32.GetMessageW.argtypes = [ctypes.POINTER(wintypes.MSG), wintypes.HWND, wintypes.UINT, wintypes.UINT]
    user32.GetMessageW.restype = wintypes.BOOL
    user32.TranslateMessage.argtypes = [ctypes.POINTER(wintypes.MSG)]
    user32.DispatchMessageW.argtypes = [ctypes.POINTER(wintypes.MSG)]
    user32.DispatchMessageW.restype = ctypes.c_ssize_t
    user32.PostQuitMessage.argtypes = [ctypes.c_int]
    user32.DestroyWindow.argtypes = [wintypes.HWND]
    user32.CreatePopupMenu.restype = wintypes.HMENU
    user32.AppendMenuW.argtypes = [wintypes.HMENU, wintypes.UINT, ctypes.c_size_t, wintypes.LPCWSTR]
    user32.TrackPopupMenu.argtypes = [wintypes.HMENU, wintypes.UINT, ctypes.c_int, ctypes.c_int, ctypes.c_int, wintypes.HWND, ctypes.c_void_p]
    user32.TrackPopupMenu.restype = ctypes.c_int
    user32.DestroyMenu.argtypes = [wintypes.HMENU]
    user32.GetCursorPos.argtypes = [ctypes.POINTER(wintypes.POINT)]
    shell32.Shell_NotifyIconW.argtypes = [wintypes.DWORD, ctypes.c_void_p]
    shell32.Shell_NotifyIconW.restype = wintypes.BOOL

    WM_TRAY = 0x0400 + 20
    WM_LBUTTONUP = 0x0202
    WM_RBUTTONUP = 0x0205
    WM_DESTROY = 0x0002
    WM_POWERBROADCAST = 0x0218
    PBT_APMRESUMESUSPEND = 0x0007
    PBT_APMRESUMEAUTOMATIC = 0x0012
    PBT_APMPOWERSTATUSCHANGE = 0x000A
    WM_TASKBARCREATED = user32.RegisterWindowMessageW("TaskbarCreated")

    _, hicon = load_win32_icons()
    if not hicon:
        hicon = user32.LoadIconW(None, ctypes.cast(32512, wintypes.LPCWSTR))

    nid = NOTIFYICONDATAW()

    def wnd_proc(hwnd, msg, wparam, lparam):
        if msg == WM_TASKBARCREATED and WM_TASKBARCREATED != 0:
            shell32.Shell_NotifyIconW(0, ctypes.byref(nid))
            return 0
        if msg == WM_POWERBROADCAST:
            if wparam in (PBT_APMRESUMESUSPEND, PBT_APMRESUMEAUTOMATIC):
                # Laptop vừa thức dậy từ Sleep/Modern Standby -> làm mới IP & khởi động lại LHM nếu bị đơ
                invalidate_ip_cache()
                force_restart_lhm_event.set()
            elif wparam == PBT_APMPOWERSTATUSCHANGE:
                # Chuyển AC <-> Pin -> đảm bảo vẫn opt-out EcoQoS
                disable_power_throttling()
            return 1
        if msg == WM_TRAY:
            ev = lparam & 0xFFFF
            if ev in (WM_LBUTTONUP, WM_RBUTTONUP):
                pt = wintypes.POINT()
                user32.GetCursorPos(ctypes.byref(pt))
                hmenu = user32.CreatePopupMenu()
                ip = get_local_ip()
                user32.AppendMenuW(hmenu, 0x0000, 1001, "Open App Telemetry Hub")
                user32.AppendMenuW(hmenu, 0x0000, 1005, f"Open Web Telemetry Hub ({ip}:{PORT})")
                user32.AppendMenuW(hmenu, 0x0800, 0, None)
                user32.AppendMenuW(hmenu, 0x0000, 1002, "Copy Local FPS URL")
                user32.AppendMenuW(hmenu, 0x0000, 1003, f"Copy LAN FPS URL ({ip})")
                user32.AppendMenuW(hmenu, 0x0800, 0, None)
                user32.AppendMenuW(hmenu, 0x0000, 1004, "Exit RePOS")
                user32.SetForegroundWindow(hwnd)
                cmd = user32.TrackPopupMenu(hmenu, 0x0100 | 0x0080 | 0x0002, pt.x, pt.y, 0, hwnd, None)
                user32.PostMessageW(hwnd, 0, 0, 0)
                user32.DestroyMenu(hmenu)
                if cmd == 1001:
                    open_dashboard()
                elif cmd == 1005:
                    open_web_hub()
                elif cmd == 1002:
                    copy_to_clipboard(f"http://localhost:{PORT}/fps")
                elif cmd == 1003:
                    copy_to_clipboard(f"http://{ip}:{PORT}/fps")
                elif cmd == 1004:
                    existing = user32.FindWindowW(None, WINDOW_TITLE)
                    if existing:
                        user32.PostMessageW(existing, 0x0010, 0, 0)  # WM_CLOSE
                    shell32.Shell_NotifyIconW(2, ctypes.byref(nid))
                    user32.DestroyWindow(hwnd)
            return 0
        elif msg == WM_DESTROY:
            user32.PostQuitMessage(0)
            return 0
        return user32.DefWindowProcW(hwnd, msg, wparam, lparam)

    proc_ref = WNDPROC(wnd_proc)
    hinst = kernel32.GetModuleHandleW(None)
    cls_name = f"RePOSTray_{os.getpid()}"

    wc = WNDCLASSW()
    wc.lpfnWndProc = proc_ref
    wc.hInstance = hinst
    wc.hIcon = hicon
    wc.lpszClassName = cls_name
    user32.RegisterClassW(ctypes.byref(wc))

    hwnd = user32.CreateWindowExW(0, cls_name, "RePOS", 0, 0, 0, 0, 0, None, None, hinst, None)

    nid.cbSize = ctypes.sizeof(NOTIFYICONDATAW)
    nid.hWnd = hwnd
    nid.uID = 1
    nid.uFlags = 0x01 | 0x02 | 0x04
    nid.uCallbackMessage = WM_TRAY
    nid.hIcon = hicon
    nid.szTip = "RePOS - Telemetry Hub"

    ok = False
    for _ in range(30):
        if shell32.Shell_NotifyIconW(0, ctypes.byref(nid)):
            ok = True
            break
        time.sleep(1.0)
    print("RePOS tray started:", ok, flush=True)

    msg = wintypes.MSG()
    while user32.GetMessageW(ctypes.byref(msg), None, 0, 0) > 0:
        user32.TranslateMessage(ctypes.byref(msg))
        user32.DispatchMessageW(ctypes.byref(msg))

    stop_event.set()
    stop_sender_process()
    threading.Thread(target=httpd.shutdown, daemon=True).start()


if __name__ == "__main__":
    disable_power_throttling()

    if "--window" in sys.argv:
        run_native_window()
        raise SystemExit(0)

    open_ui = "--open" in sys.argv
    no_tray = "--no-tray" in sys.argv

    if is_port_open(PORT):
        open_dashboard()
        raise SystemExit(0)

    if not is_admin():
        if relaunch_as_admin():
            raise SystemExit(0)

    _single_mutex = kernel32.CreateMutexW(None, False, "Local\\RePOS_SingleInstance_Mutex")
    if kernel32.GetLastError() == 183:
        if open_ui:
            open_dashboard()
        raise SystemExit(0)

    threading.Thread(target=poll_loop, daemon=True).start()
    threading.Thread(target=esp_sender_loop, daemon=True).start()
    threading.Thread(target=lhm_reader_loop, daemon=True).start()

    httpd = None
    for _ in range(6):
        try:
            httpd = RePOSHTTPServer((HOST, PORT), Handler)
            break
        except OSError:
            time.sleep(0.5)
    if httpd is None:
        httpd = RePOSHTTPServer((HOST, PORT), Handler)

    if open_ui:
        threading.Timer(0.6, open_dashboard).start()

    try:
        if not no_tray:
            srv_thread = threading.Thread(target=httpd.serve_forever, daemon=True)
            srv_thread.start()
            run_win32_tray(httpd)
        else:
            httpd.serve_forever()
    finally:
        stop_event.set()
        stop_sender_process()