"""Windows 服务主进程的 CPU 时间及工作集。未采集到时返回缺省值。"""
import ctypes as c
import os
import time


if os.name == "nt":
    kernel = c.WinDLL("kernel32", use_last_error=True)
    kernel.OpenProcess.restype = c.c_void_p

    class Counters(c.Structure):
        _fields_ = [("size", c.c_ulong), ("faults", c.c_ulong),
                    ("peak", c.c_size_t), ("working_set", c.c_size_t),
                    ("other", c.c_size_t * 6)]


class Metrics:
    def __init__(self):
        self.previous = None
        self.cpu = None

    def read(self, pid):
        if os.name != "nt":
            return None, None
        handle = c.c_void_p(kernel.OpenProcess(0x1000, False, pid))  # PROCESS_QUERY_LIMITED_INFORMATION
        if not handle:
            return None, None
        try:
            mem = Counters()
            mem.size = c.sizeof(mem)
            rss = mem.working_set if kernel.K32GetProcessMemoryInfo(handle, c.byref(mem), mem.size) else None
            ticks = [c.c_uint64() for _ in range(4)]
            if kernel.GetProcessTimes(handle, *(c.byref(t) for t in ticks)):
                now, total = time.monotonic(), (ticks[2].value + ticks[3].value) / 1e7
                if self.previous is None:
                    self.previous = now, total
                elif now - self.previous[0] >= 0.4:
                    rate = (total - self.previous[1]) / (now - self.previous[0])
                    self.cpu = round(100 * rate / (os.cpu_count() or 1), 2)
                    self.previous = now, total
            return self.cpu, rss
        finally:
            kernel.CloseHandle(handle)
