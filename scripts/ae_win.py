"""Win32 helpers for the AE test runners: list AE top-level windows, save a window as PNG."""
import ctypes
import ctypes.wintypes as wt
import struct
import zlib

u32 = ctypes.windll.user32
g32 = ctypes.windll.gdi32
u32.SetProcessDPIAware()

WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
u32.EnumWindows.argtypes = [WNDENUMPROC, wt.LPARAM]
u32.EnumChildWindows.argtypes = [wt.HWND, WNDENUMPROC, wt.LPARAM]
u32.IsWindowVisible.argtypes = [wt.HWND]
u32.IsWindow.argtypes = [wt.HWND]
u32.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
u32.GetWindowTextW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
u32.GetWindowRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
u32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
u32.PostMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
u32.GetDC.argtypes = [wt.HWND]
u32.GetDC.restype = wt.HDC
u32.ReleaseDC.argtypes = [wt.HWND, wt.HDC]
u32.PrintWindow.argtypes = [wt.HWND, wt.HDC, wt.UINT]
g32.CreateCompatibleDC.argtypes = [wt.HDC]
g32.CreateCompatibleDC.restype = wt.HDC
g32.CreateDIBSection.argtypes = [wt.HDC, ctypes.c_void_p, wt.UINT, ctypes.c_void_p, wt.HANDLE, wt.DWORD]
g32.CreateDIBSection.restype = wt.HBITMAP
g32.SelectObject.argtypes = [wt.HDC, wt.HGDIOBJ]
g32.SelectObject.restype = wt.HGDIOBJ
g32.DeleteObject.argtypes = [wt.HGDIOBJ]
g32.DeleteDC.argtypes = [wt.HDC]


class BMIH(ctypes.Structure):
    _fields_ = [
        ("biSize", wt.DWORD), ("biWidth", wt.LONG), ("biHeight", wt.LONG),
        ("biPlanes", wt.WORD), ("biBitCount", wt.WORD), ("biCompression", wt.DWORD),
        ("biSizeImage", wt.DWORD), ("biXPelsPerMeter", wt.LONG), ("biYPelsPerMeter", wt.LONG),
        ("biClrUsed", wt.DWORD), ("biClrImportant", wt.DWORD),
    ]


def print_window_png(hwnd, path):
    rc = wt.RECT()
    u32.GetWindowRect(hwnd, ctypes.byref(rc))
    w, h = rc.right - rc.left, rc.bottom - rc.top
    if w <= 0 or h <= 0:
        return False
    sdc = u32.GetDC(None)
    mdc = g32.CreateCompatibleDC(sdc)
    bmi = BMIH(ctypes.sizeof(BMIH), w, -h, 1, 32, 0, 0, 0, 0, 0, 0)
    bits = ctypes.c_void_p()
    hbmp = g32.CreateDIBSection(sdc, ctypes.byref(bmi), 0, ctypes.byref(bits), None, 0)
    old = g32.SelectObject(mdc, hbmp)
    ok = u32.PrintWindow(hwnd, mdc, 2)  # PW_RENDERFULLCONTENT
    raw = ctypes.string_at(bits.value, w * h * 4)
    g32.SelectObject(mdc, old)
    g32.DeleteObject(hbmp)
    g32.DeleteDC(mdc)
    u32.ReleaseDC(None, sdc)

    rows = bytearray()
    stride = w * 4
    for y in range(h):
        rows.append(0)
        row = raw[y * stride:(y + 1) * stride]
        for x in range(0, stride, 4):
            rows += bytes((row[x + 2], row[x + 1], row[x]))

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) \
        + chunk(b"IDAT", zlib.compress(bytes(rows), 6)) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)
    return bool(ok)


def list_ae_windows(ae_pid):
    found = []

    @WNDENUMPROC
    def cb(hwnd, _):
        pid = wt.DWORD()
        u32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if pid.value == ae_pid and u32.IsWindowVisible(hwnd):
            cls = ctypes.create_unicode_buffer(128)
            txt = ctypes.create_unicode_buffer(256)
            u32.GetClassNameW(hwnd, cls, 127)
            u32.GetWindowTextW(hwnd, txt, 255)
            rc = wt.RECT()
            u32.GetWindowRect(hwnd, ctypes.byref(rc))
            found.append((hwnd, cls.value, txt.value, (rc.left, rc.top, rc.right, rc.bottom)))
        return True

    u32.EnumWindows(cb, 0)
    return found
