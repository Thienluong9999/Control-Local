#!/usr/bin/env python3
"""
Tiny-ML Gatekeeper GBDT Trainer for Control Local.
Uses NumPy when installed, with a full pure-Python stdlib fallback (zero external deps).
Supports:
  --cold-start  : generate 5,000 calibrated synthetic samples, train 32 GBDT trees (depth 4)
  --retrain     : combine calibrated baseline + data/telemetry.csv (Gold Labels weighted 5.0x)
  --pure-python : force pure-Python fallback backend (for verification/portability)
Mandatory Safety Regression Suite must pass 100% before replacing config/gatekeeper_model.json.
"""

from __future__ import annotations

import argparse
import csv
import ctypes
import json
import math
import os
import random
import shutil
import subprocess
import sys
from pathlib import Path
from typing import Dict, List, Sequence, Tuple

try:
    import numpy as np  # type: ignore
    HAS_NUMPY = True
except ImportError:
    np = None  # type: ignore
    HAS_NUMPY = False

NUM_FEATURES = 16
NUM_CLASSES = 4
IDLE_NOOP = 0
RULE_ACTION = 1
WAKE_AI_CLASSIFY = 2
SELF_SHED = 3

RAM_TOTAL_GB = 16.0
VRAM_TOTAL_MB = 4096.0
RAM_WARN_FREE_GB = 4.8
RAM_CRIT_FREE_GB = 1.28
AI_EMERGENCY_RAM_FREE_GB = 0.8
RAM_RULE_FREE_GB = 1.92
RAM_RULE_HIGH_FREE_GB = 4.8
WAKE_RAM_FREE_GB = 3.52
WAKE_VRAM_FREE_MB = 2662.4

CRITICAL_THRESHOLDS: Dict[int, List[float]] = {}


def _clamp(v: float, lo: float, hi: float) -> float:
    return max(lo, min(hi, v))


def detect_host_hardware() -> Tuple[float, float]:
    """Detect physical RAM (GB) and NVIDIA dGPU VRAM (MB) using stdlib ctypes/nvml/nvidia-smi."""
    ram_gb = 16.0
    vram_mb = 4096.0

    # 1. Detect physical RAM via Windows GlobalMemoryStatusEx
    if sys.platform == "win32":
        try:
            class MEMORYSTATUSEX(ctypes.Structure):
                _fields_ = [
                    ("dwLength", ctypes.c_ulong),
                    ("dwMemoryLoad", ctypes.c_ulong),
                    ("ullTotalPhys", ctypes.c_ulonglong),
                    ("ullAvailPhys", ctypes.c_ulonglong),
                    ("ullTotalPageFile", ctypes.c_ulonglong),
                    ("ullAvailPageFile", ctypes.c_ulonglong),
                    ("ullTotalVirtual", ctypes.c_ulonglong),
                    ("ullAvailVirtual", ctypes.c_ulonglong),
                    ("ullAvailExtendedVirtual", ctypes.c_ulonglong),
                ]

            ms = MEMORYSTATUSEX()
            ms.dwLength = ctypes.sizeof(MEMORYSTATUSEX)
            if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(ms)) and ms.ullTotalPhys > 0:
                ram_gb = round(ms.ullTotalPhys / (1024.0 ** 3), 2)
        except Exception:
            pass

    # 2. Detect NVIDIA VRAM via nvml.dll, then nvidia-smi fallback
    detected_vram = False
    if sys.platform == "win32":
        try:
            class NvmlMemory(ctypes.Structure):
                _fields_ = [
                    ("total", ctypes.c_ulonglong),
                    ("free", ctypes.c_ulonglong),
                    ("used", ctypes.c_ulonglong),
                ]

            nvml = ctypes.WinDLL("nvml.dll")
            if nvml.nvmlInit_v2() == 0:
                try:
                    dev = ctypes.c_void_p()
                    if nvml.nvmlDeviceGetHandleByIndex_v2(0, ctypes.byref(dev)) == 0:
                        mem = NvmlMemory()
                        if nvml.nvmlDeviceGetMemoryInfo(dev, ctypes.byref(mem)) == 0 and mem.total > 0:
                            vram_mb = round(mem.total / (1024.0 ** 2), 1)
                            detected_vram = True
                finally:
                    nvml.nvmlShutdown()
        except Exception:
            pass

    if not detected_vram:
        try:
            proc = subprocess.run(
                ["nvidia-smi", "--query-gpu=memory.total", "--format=csv,noheader,nounits"],
                capture_output=True,
                text=True,
                timeout=4,
                check=False,
            )
            if proc.returncode == 0 and proc.stdout.strip():
                first = proc.stdout.strip().splitlines()[0].strip()
                val = float(first)
                if val > 0:
                    vram_mb = round(val, 1)
        except Exception:
            pass

    return ram_gb, vram_mb


def configure_hardware(ram_gb: float, vram_mb: float) -> None:
    """Scale all oracle, synthetic generation, threshold, and test invariants to (ram_gb, vram_mb)."""
    global RAM_TOTAL_GB, VRAM_TOTAL_MB
    global RAM_WARN_FREE_GB, RAM_CRIT_FREE_GB, AI_EMERGENCY_RAM_FREE_GB
    global RAM_RULE_FREE_GB, RAM_RULE_HIGH_FREE_GB
    global WAKE_RAM_FREE_GB, WAKE_VRAM_FREE_MB, CRITICAL_THRESHOLDS

    RAM_TOTAL_GB = max(4.0, float(ram_gb))
    VRAM_TOTAL_MB = max(0.0, float(vram_mb))

    RAM_WARN_FREE_GB = round(RAM_TOTAL_GB * 0.30, 2)
    ram_crit_used_free = round(RAM_TOTAL_GB * 0.12, 2)
    RAM_CRIT_FREE_GB = round(min(_clamp(RAM_TOTAL_GB * 0.08, 1.2, 2.5), max(1.0, ram_crit_used_free - 0.5)), 2)
    AI_EMERGENCY_RAM_FREE_GB = 0.8
    RAM_RULE_FREE_GB = round(max(RAM_CRIT_FREE_GB + 0.6, ram_crit_used_free), 2)
    RAM_RULE_HIGH_FREE_GB = RAM_WARN_FREE_GB
    WAKE_RAM_FREE_GB = round(_clamp(RAM_TOTAL_GB * 0.22, 3.0, 8.0), 2)
    WAKE_VRAM_FREE_MB = round(_clamp(VRAM_TOTAL_MB * 0.65, 1500.0, 4500.0), 1) if VRAM_TOTAL_MB > 500.0 else 0.0

    ram_thr = sorted({
        AI_EMERGENCY_RAM_FREE_GB, RAM_CRIT_FREE_GB, RAM_RULE_FREE_GB,
        WAKE_RAM_FREE_GB, RAM_WARN_FREE_GB,
    })
    vram_thr = [WAKE_VRAM_FREE_MB] if VRAM_TOTAL_MB > 500.0 else [0.0]
    CRITICAL_THRESHOLDS = {
        2: ram_thr,
        5: vram_thr,
        6: [85.0],
        7: [83.0],
        8: [0.5],
        9: [0.5, 1.5],
        10: [0.5],
        11: [0.5],
        12: [20.0],
        13: [0.5],
        14: [0.4, 0.8, 1.8],
        15: [0.5],
    }


configure_hardware(RAM_TOTAL_GB, VRAM_TOTAL_MB)


def project_root() -> Path:
    return Path(__file__).resolve().parent.parent


def oracle_label(f: Sequence[float]) -> int:
    """Deterministic ground-truth policy scaled to active host RAM/VRAM profile."""
    ram_free = f[2]
    vram_free = f[5]
    gpu_util = f[6]  # Effective non-AI contending GPU util when ai_run == 1
    gpu_temp = f[7]
    is_fs = f[8] > 0.5
    fg_cls = int(round(f[9]))
    unk_heavy = f[10]
    ai_run = f[11] > 0.5
    ai_idle = f[12]
    on_batt = f[13] > 0.5
    bg_heavy_ram = f[14]
    manual = f[15] > 0.5

    if manual:
        return IDLE_NOOP

    if ai_run:
        if (is_fs and fg_cls == 1) or ram_free < AI_EMERGENCY_RAM_FREE_GB or gpu_util > 85.0 or gpu_temp >= 83.0:
            return SELF_SHED
        if ai_idle >= 20.0 or on_batt:
            return RULE_ACTION
        if ram_free < RAM_WARN_FREE_GB:
            return RULE_ACTION if bg_heavy_ram >= 0.8 else IDLE_NOOP
    else:
        if (is_fs and fg_cls == 1) or ram_free < RAM_CRIT_FREE_GB or (gpu_util > 85.0 and (is_fs or fg_cls == 1)):
            return SELF_SHED
        if ram_free < RAM_RULE_FREE_GB or (ram_free < RAM_WARN_FREE_GB and bg_heavy_ram >= 0.8):
            return RULE_ACTION

    vram_ok = True if VRAM_TOTAL_MB <= 500.0 else (vram_free > WAKE_VRAM_FREE_MB)
    if unk_heavy >= 1.0 and ram_free > WAKE_RAM_FREE_GB and vram_ok and not is_fs and not on_batt:
        return WAKE_AI_CLASSIFY

    return IDLE_NOOP


def generate_synthetic_rows(n_samples: int = 5000, seed: int = 42) -> Tuple[List[List[float]], List[int], List[float]]:
    rng = random.Random(seed)
    X: List[List[float]] = []
    y: List[int] = []
    w: List[float] = []

    has_dgpu = VRAM_TOTAL_MB > 500.0
    vram_low_max = max(0.0, VRAM_TOTAL_MB - WAKE_VRAM_FREE_MB - 120.0) if has_dgpu else 0.0
    vram_low_hi = max(50.0, vram_low_max) if has_dgpu else 0.0
    vram_mid_lo = max(0.0, VRAM_TOTAL_MB - WAKE_VRAM_FREE_MB + 80.0) if has_dgpu else 0.0
    vram_mid_hi = max(vram_mid_lo + 1.0, VRAM_TOTAL_MB * 0.96) if has_dgpu else 0.0

    safe_ram_lo = min(RAM_TOTAL_GB * 0.82, max(WAKE_RAM_FREE_GB + 0.3, RAM_WARN_FREE_GB + 0.3))
    safe_ram_hi = max(safe_ram_lo + 0.5, RAM_TOTAL_GB * 0.85)

    for i in range(n_samples):
        scenario = i % 18
        cpu_pct = rng.uniform(2, 65)
        ram_free = rng.uniform(safe_ram_lo, safe_ram_hi)
        ram_delta = rng.gauss(0.0, 0.35)
        vram_used = rng.uniform(0.0, vram_low_hi) if has_dgpu else 0.0
        gpu_util = rng.uniform(0, 35)
        gpu_temp = rng.uniform(38, 62)
        is_fs = 0.0
        fg_cls = float(rng.choice([0, 3, 4, 5]))
        unk_heavy = 0.0
        ai_run = 0.0
        ai_idle = 0.0
        on_batt = 1.0 if rng.random() < 0.15 else 0.0
        bg_heavy_ram = rng.uniform(0.0, 0.75)
        manual = 1.0 if rng.random() < 0.05 else 0.0

        if scenario in (0, 1):
            fg_cls = float(rng.choice([0, 3, 4, 5]))
            ram_free = rng.uniform(safe_ram_lo, safe_ram_hi)
            vram_used = rng.uniform(0.0, vram_low_hi) if has_dgpu else 0.0
            gpu_util = rng.uniform(0, 30)
            gpu_temp = rng.uniform(38, 58)
            bg_heavy_ram = rng.uniform(0.0, 0.7) if rng.random() < 0.5 else rng.uniform(0.5, 5.0)
            manual = 0.0 if rng.random() < 0.92 else 1.0
        elif scenario == 2:
            cpu_pct = rng.uniform(5, 95)
            ram_free = rng.uniform(0.5, RAM_TOTAL_GB * 0.72)
            vram_used = rng.uniform(50.0, vram_mid_hi) if has_dgpu else 0.0
            gpu_util = rng.uniform(0, 99)
            gpu_temp = rng.uniform(40, 88)
            is_fs = 1.0
            fg_cls = 1.0
            ai_run = 1.0 if rng.random() < 0.4 else 0.0
            on_batt = 0.0
            manual = 0.0
        elif scenario == 3:
            sub = rng.randint(0, 2)
            manual = 0.0
            if sub == 0:
                ram_free = rng.uniform(0.2, max(0.3, RAM_CRIT_FREE_GB - 0.05))
                bg_heavy_ram = rng.uniform(0.0, 3.0)
                vram_used = rng.uniform(100.0, vram_mid_hi) if has_dgpu else 0.0
            elif sub == 1:
                gpu_util = rng.uniform(85.5, 100.0)
                ai_run = 1.0
                vram_used = rng.uniform(vram_mid_lo, vram_mid_hi) if has_dgpu else 0.0
                gpu_temp = rng.uniform(45, 86)
                ram_free = rng.uniform(RAM_CRIT_FREE_GB + 0.3, RAM_TOTAL_GB * 0.7)
            else:
                gpu_temp = rng.uniform(83.1, 93.0)
                ai_run = 1.0
                gpu_util = rng.uniform(0, 99)
                vram_used = rng.uniform(100.0, vram_mid_hi) if has_dgpu else 0.0
                ram_free = rng.uniform(RAM_CRIT_FREE_GB + 0.3, RAM_TOTAL_GB * 0.7)
        elif scenario in (4, 5):
            sub = rng.randint(0, 3)
            manual = 0.0
            is_fs = 0.0
            if sub == 0:
                hi = max(RAM_CRIT_FREE_GB + 0.25, RAM_WARN_FREE_GB - 0.1)
                ram_free = rng.uniform(RAM_CRIT_FREE_GB + 0.1, hi)
                bg_heavy_ram = rng.uniform(0.85, 4.5)
                vram_used = rng.uniform(0.0, vram_low_hi) if has_dgpu else 0.0
            elif sub == 1:
                hi = max(RAM_CRIT_FREE_GB + 0.15, RAM_RULE_FREE_GB - 0.05)
                ram_free = rng.uniform(RAM_CRIT_FREE_GB + 0.05, hi)
                bg_heavy_ram = rng.uniform(0.0, 0.7)
                vram_used = rng.uniform(0.0, vram_low_hi) if has_dgpu else 0.0
            elif sub == 2:
                ai_run = 1.0
                ai_idle = rng.uniform(20.1, 60.0)
                ram_free = rng.uniform(RAM_CRIT_FREE_GB + 0.3, RAM_TOTAL_GB * 0.65)
                vram_used = rng.uniform(vram_mid_lo, vram_mid_hi) if has_dgpu else 0.0
                gpu_temp = rng.uniform(45, 76)
                gpu_util = rng.uniform(0, 20)
            else:
                ai_run = 1.0
                on_batt = 1.0
                ram_free = rng.uniform(RAM_CRIT_FREE_GB + 0.3, RAM_TOTAL_GB * 0.65)
                vram_used = rng.uniform(vram_mid_lo, vram_mid_hi) if has_dgpu else 0.0
                gpu_temp = rng.uniform(45, 75)
                gpu_util = rng.uniform(0, 40)
        elif scenario in (6, 7):
            unk_heavy = float(rng.randint(1, 3))
            ram_free = rng.uniform(safe_ram_lo, safe_ram_hi)
            vram_used = rng.uniform(0.0, vram_low_hi) if has_dgpu else 0.0
            gpu_util = rng.uniform(0, 50)
            gpu_temp = rng.uniform(38, 65)
            is_fs = 0.0
            on_batt = 0.0
            manual = 0.0
            fg_cls = float(rng.choice([0, 3, 4]))
            bg_heavy_ram = rng.uniform(0.0, 2.5)
        elif scenario == 8:
            unk_heavy = float(rng.randint(1, 2))
            manual = 0.0
            sub = rng.randint(0, 3 if has_dgpu else 2)
            if sub == 0:
                hi = max(RAM_CRIT_FREE_GB + 0.15, WAKE_RAM_FREE_GB - 0.1)
                ram_free = rng.uniform(min(RAM_CRIT_FREE_GB + 0.05, hi - 0.05), hi)
            elif sub == 1:
                on_batt = 1.0
                ram_free = rng.uniform(safe_ram_lo, safe_ram_hi)
                vram_used = rng.uniform(0.0, vram_low_hi) if has_dgpu else 0.0
            elif sub == 2:
                is_fs = 1.0
                fg_cls = float(rng.choice([0, 1, 5]))
                ram_free = rng.uniform(safe_ram_lo, safe_ram_hi)
                vram_used = rng.uniform(0.0, vram_low_hi) if has_dgpu else 0.0
            else:
                vram_used = rng.uniform(vram_mid_lo, vram_mid_hi)
                ram_free = rng.uniform(safe_ram_lo, safe_ram_hi)
        elif scenario == 9:
            if rng.random() < 0.6:
                manual = 1.0
                unk_heavy = float(rng.randint(0, 2))
                ram_free = rng.uniform(RAM_CRIT_FREE_GB * 0.6, safe_ram_hi)
                is_fs = float(rng.randint(0, 1))
                fg_cls = float(rng.choice([0, 1, 2, 3, 4, 5]))
                ai_run = float(rng.randint(0, 1))
            else:
                manual = 0.0
                ram_free = rng.uniform(RAM_CRIT_FREE_GB * 0.8, max(WAKE_RAM_FREE_GB + 1.0, RAM_WARN_FREE_GB))
                vram_used = rng.uniform(vram_low_hi * 0.5, vram_mid_hi * 0.7) if has_dgpu else 0.0
                gpu_temp = rng.uniform(75, 86)
                gpu_util = rng.uniform(70, 92)
                ai_run = float(rng.randint(0, 1))
                ai_idle = rng.uniform(15, 25)
                bg_heavy_ram = rng.uniform(0.2, 1.4)
                unk_heavy = float(rng.randint(0, 1))
        elif scenario == 10:
            # Heavy AI inference alone (gpu_util=0 means no non-AI contention)
            ai_run = 1.0
            manual = 0.0
            is_fs = 0.0
            on_batt = 0.0
            ai_idle = rng.uniform(0.0, 15.0)
            fg_cls = float(rng.choice([0, 3, 4, 5]))
            vram_used = rng.uniform(vram_mid_lo, vram_mid_hi) if has_dgpu else 0.0
            gpu_temp = rng.uniform(48, 78)
            sub = rng.randint(0, 3)
            if sub in (0, 1):
                ram_free = rng.uniform(0.9, 2.8)
                bg_heavy_ram = rng.uniform(0.0, 0.5)
                gpu_util = 0.0
            elif sub == 2:
                ram_free = rng.uniform(0.2, AI_EMERGENCY_RAM_FREE_GB - 0.04)
                bg_heavy_ram = rng.uniform(0.0, 0.5)
                gpu_util = 0.0
            else:
                ram_free = rng.uniform(0.9, RAM_TOTAL_GB * 0.7)
                bg_heavy_ram = rng.uniform(0.0, 0.6)
                gpu_util = rng.uniform(86.0, 100.0)
        elif scenario == 11:
            # AI running under RAM pressure with heavy non-AI background apps
            ai_run = 1.0
            manual = 0.0
            is_fs = 0.0
            on_batt = 0.0
            ai_idle = rng.uniform(0.0, 15.0)
            fg_cls = float(rng.choice([0, 3, 4, 5]))
            vram_used = rng.uniform(vram_mid_lo, vram_mid_hi) if has_dgpu else 0.0
            gpu_temp = rng.uniform(48, 78)
            gpu_util = 0.0
            if rng.random() < 0.75:
                ram_free = rng.uniform(0.9, min(2.8, max(1.1, RAM_WARN_FREE_GB - 0.1)))
                bg_heavy_ram = rng.uniform(1.0, 4.0)
            else:
                ram_free = rng.uniform(min(2.8, max(1.0, RAM_WARN_FREE_GB - 0.5)), max(2.9, RAM_WARN_FREE_GB - 0.1))
                bg_heavy_ram = rng.uniform(0.0, 0.7) if rng.random() < 0.5 else rng.uniform(0.9, 3.5)
        elif scenario == 12:
            # Healthy high-free-RAM + normal background apps (no AI) -> MUST stay IDLE_NOOP
            ai_run = 0.0
            manual = 0.0
            is_fs = 0.0
            unk_heavy = 0.0
            fg_cls = float(rng.choice([0, 3, 4, 5]))
            on_batt = 1.0 if rng.random() < 0.2 else 0.0
            ram_free = rng.uniform(RAM_WARN_FREE_GB + 0.05, RAM_TOTAL_GB * 0.85)
            bg_heavy_ram = rng.uniform(0.5, 5.0)
            vram_used = rng.uniform(0.0, vram_low_hi) if has_dgpu else 0.0
            gpu_util = rng.uniform(0, 45)
            gpu_temp = rng.uniform(38, 66)
        elif scenario == 13:
            # Healthy high-free-RAM + normal background apps (AI active, idle<20, AC) -> IDLE_NOOP
            ai_run = 1.0
            ai_idle = rng.uniform(0.0, 18.0)
            on_batt = 0.0
            manual = 0.0
            is_fs = 0.0
            unk_heavy = 0.0
            fg_cls = float(rng.choice([0, 3, 4, 5]))
            ram_free = rng.uniform(RAM_WARN_FREE_GB + 0.05, RAM_TOTAL_GB * 0.85)
            bg_heavy_ram = rng.uniform(0.5, 5.0)
            vram_used = rng.uniform(vram_mid_lo, vram_mid_hi) if has_dgpu else 0.0
            gpu_util = 0.0
            gpu_temp = rng.uniform(45, 76)
        elif scenario == 14:
            # Sharp boundary samples around RAM_WARN_FREE_GB & bg_heavy_ram=0.8 (both ai_run=0/1)
            ai_run = float(rng.randint(0, 1))
            ai_idle = rng.uniform(0.0, 15.0) if ai_run > 0.5 else 0.0
            on_batt = 0.0
            manual = 0.0
            is_fs = 0.0
            unk_heavy = 0.0
            fg_cls = float(rng.choice([0, 3, 4, 5]))
            vram_used = (rng.uniform(vram_mid_lo, vram_mid_hi) if ai_run > 0.5 else rng.uniform(0.0, vram_low_hi)) if has_dgpu else 0.0
            gpu_util = 0.0 if ai_run > 0.5 else rng.uniform(0, 35)
            gpu_temp = rng.uniform(42, 72)
            if rng.random() < 0.5:
                ram_free = rng.uniform(RAM_WARN_FREE_GB + 0.05, min(RAM_TOTAL_GB * 0.85, RAM_WARN_FREE_GB + 2.5))
                bg_heavy_ram = rng.uniform(0.85, 5.0)
            else:
                ram_free = rng.uniform(max(RAM_RULE_FREE_GB + 0.1, RAM_WARN_FREE_GB - 2.0), max(RAM_RULE_FREE_GB + 0.2, RAM_WARN_FREE_GB - 0.05))
                bg_heavy_ram = rng.uniform(0.0, 0.72) if rng.random() < 0.5 else rng.uniform(0.88, 4.0)
        elif scenario == 15:
            # Close gpu_util [55..95] gap for non-fullscreen non-game apps (fixes Tree 3 split at ~51%)
            manual = 0.0
            is_fs = 0.0
            unk_heavy = 0.0
            on_batt = 0.0
            fg_cls = float(rng.choice([0, 3, 4, 5]))
            if rng.random() < 0.55:
                ai_run = 0.0
                gpu_util = rng.uniform(55.0, 96.0)
                gpu_temp = rng.uniform(48.0, 80.0)
                ram_free = rng.uniform(RAM_WARN_FREE_GB + 0.1, RAM_TOTAL_GB * 0.85)
                bg_heavy_ram = rng.uniform(0.0, 3.5)
                vram_used = rng.uniform(0.0, vram_low_hi) if has_dgpu else 0.0
            else:
                ai_run = 1.0
                ai_idle = rng.uniform(0.0, 15.0)
                gpu_util = rng.uniform(55.0, 84.5)
                gpu_temp = rng.uniform(48.0, 81.5)
                ram_free = rng.uniform(AI_EMERGENCY_RAM_FREE_GB + 0.2, RAM_TOTAL_GB * 0.78)
                bg_heavy_ram = rng.uniform(0.0, 2.5)
                vram_used = rng.uniform(vram_mid_lo, vram_mid_hi) if has_dgpu else 0.0
        elif scenario == 16:
            # Close gpu_util==0 OOD correlations (thermal w/ and w/o AI, RAM crit/rule w/o AI)
            manual = 0.0
            is_fs = 0.0
            unk_heavy = 0.0
            on_batt = 0.0
            fg_cls = float(rng.choice([0, 3, 4, 5]))
            gpu_util = 0.0
            sub = rng.randint(0, 3)
            if sub == 0:
                ai_run = 1.0
                ai_idle = rng.uniform(0.0, 15.0)
                gpu_temp = rng.uniform(83.1, 92.0)
                ram_free = rng.uniform(RAM_WARN_FREE_GB + 0.1, RAM_TOTAL_GB * 0.78)
                bg_heavy_ram = rng.uniform(0.0, 2.0)
                vram_used = rng.uniform(vram_mid_lo, vram_mid_hi) if has_dgpu else 0.0
            elif sub == 1:
                ai_run = 0.0
                gpu_temp = rng.uniform(83.1, 92.0)
                ram_free = rng.uniform(RAM_WARN_FREE_GB + 0.1, RAM_TOTAL_GB * 0.85)
                bg_heavy_ram = rng.uniform(0.0, 3.0)
                vram_used = rng.uniform(0.0, vram_low_hi) if has_dgpu else 0.0
            elif sub == 2:
                ai_run = 0.0
                gpu_temp = rng.uniform(42.0, 72.0)
                ram_free = rng.uniform(0.2, max(0.3, RAM_CRIT_FREE_GB - 0.05))
                bg_heavy_ram = rng.uniform(0.0, 3.0)
                vram_used = rng.uniform(0.0, vram_low_hi) if has_dgpu else 0.0
            else:
                ai_run = 0.0
                gpu_temp = rng.uniform(42.0, 72.0)
                hi = max(RAM_CRIT_FREE_GB + 0.15, RAM_RULE_FREE_GB - 0.05)
                ram_free = rng.uniform(RAM_CRIT_FREE_GB + 0.08, hi)
                bg_heavy_ram = rng.uniform(0.0, 0.7)
                vram_used = rng.uniform(0.0, vram_low_hi) if has_dgpu else 0.0
        else:
            # Reinforce ai_run=1 low-RAM standalone (IDLE_NOOP) vs bg pressure (RULE_ACTION)
            ai_run = 1.0
            ai_idle = rng.uniform(0.0, 15.0)
            on_batt = 0.0
            manual = 0.0
            is_fs = 0.0
            unk_heavy = 0.0
            fg_cls = float(rng.choice([0, 3, 4, 5]))
            gpu_util = 0.0
            gpu_temp = rng.uniform(48.0, 78.0)
            vram_used = rng.uniform(vram_mid_lo, vram_mid_hi) if has_dgpu else 0.0
            ram_free = rng.uniform(AI_EMERGENCY_RAM_FREE_GB + 0.05, min(3.2, max(1.2, RAM_WARN_FREE_GB - 0.2)))
            bg_heavy_ram = rng.uniform(0.0, 0.72) if rng.random() < 0.7 else rng.uniform(0.88, 3.5)

        ram_used = max(0.0, RAM_TOTAL_GB - ram_free)
        ram_used_pct = min(100.0, (ram_used / RAM_TOTAL_GB) * 100.0)
        vram_free = max(0.0, VRAM_TOTAL_MB - vram_used)

        row = [
            cpu_pct, ram_used_pct, ram_free, ram_delta,
            vram_used, vram_free, gpu_util, gpu_temp,
            is_fs, fg_cls, unk_heavy, ai_run,
            ai_idle, on_batt, bg_heavy_ram, manual,
        ]
        X.append(row)
        y.append(oracle_label(row))
        w.append(1.0)

    return X, y, w


def load_telemetry_csv(csv_path: Path) -> Tuple[List[List[float]], List[int], List[float]]:
    if not csv_path.exists():
        return [], [], []
    rows_x: List[List[float]] = []
    rows_y: List[int] = []
    rows_w: List[float] = []
    with csv_path.open("r", encoding="utf-8", errors="ignore", newline="") as f:
        reader = csv.DictReader(f)
        for r in reader:
            try:
                feats = [float(r[f"f{i}"]) for i in range(NUM_FEATURES)]
                label = int(r["label"])
                weight = float(r.get("weight", "1.0"))
                if 0 <= label < NUM_CLASSES and all(math.isfinite(v) for v in feats):
                    rows_x.append(feats)
                    rows_y.append(label)
                    rows_w.append(max(0.1, min(10.0, weight)))
            except (KeyError, ValueError):
                continue
    return rows_x, rows_y, rows_w


def predict_tree(nodes: List[Dict], x: Sequence[float]) -> float:
    idx = 0
    while True:
        node = nodes[idx]
        feat = node["feature"]
        if feat < 0:
            return float(node["value"])
        idx = node["left"] if x[feat] <= node["threshold"] else node["right"]


def softmax_row(row: Sequence[float]) -> List[float]:
    m = max(row)
    exps = [math.exp(max(-30.0, min(30.0, v - m))) for v in row]
    s = sum(exps)
    return [e / s for e in exps]


def predict_model(model: Dict, X: Sequence[Sequence[float]]) -> Tuple[List[int], List[List[float]]]:
    lr = float(model["learning_rate"])
    base = [float(v) for v in model["base_scores"]]
    preds: List[int] = []
    probs: List[List[float]] = []
    trees = model["trees"]
    for x in X:
        scores = base[:]
        for tree in trees:
            scores[int(tree["class_idx"])] += lr * predict_tree(tree["nodes"], x)
        p = softmax_row(scores)
        best = max(range(NUM_CLASSES), key=lambda k: p[k])
        preds.append(best)
        probs.append(p)
    return preds, probs


# Pure-Python histogram GBDT backend (zero external dependencies)

def _build_pure_thresholds(X: List[List[float]], n_bins: int = 16) -> List[List[float]]:
    n_feat = len(X[0])
    out: List[List[float]] = []
    for f_idx in range(n_feat):
        col = sorted({row[f_idx] for row in X})
        cands: List[float] = []
        if len(col) > 1:
            if len(col) <= n_bins:
                cands = [(col[i] + col[i + 1]) * 0.5 for i in range(len(col) - 1)]
            else:
                step = (len(col) - 1) / float(n_bins)
                cands = [col[int(round(i * step))] for i in range(1, n_bins)]
        if f_idx in CRITICAL_THRESHOLDS:
            cands.extend(CRITICAL_THRESHOLDS[f_idx])
        out.append(sorted(set(cands)))
    return out


def _fit_tree_pure(
    X: List[List[float]],
    wg: List[float],
    wh: List[float],
    thresholds: List[List[float]],
    max_depth: int = 4,
    l2_reg: float = 2.0,
    min_child_hess: float = 1.0,
) -> List[Dict]:
    nodes: List[Dict] = []

    def build(indices: List[int], depth: int) -> int:
        node_id = len(nodes)
        G = sum(wg[i] for i in indices)
        H = sum(wh[i] for i in indices)
        leaf_val = max(-5.0, min(5.0, -G / (H + l2_reg)))
        nodes.append({"feature": -1, "threshold": 0.0, "left": -1, "right": -1, "value": round(leaf_val, 6)})

        if depth >= max_depth or len(indices) < 8 or H < min_child_hess * 2.0:
            return node_id

        parent_score = (G * G) / (H + l2_reg)
        best_gain = 1e-6
        best_feat = -1
        best_thr = 0.0

        # Precompute histogram sums in O(N * log(bins)) via binary search/sorted sweep per feature
        for f_idx, cands in enumerate(thresholds):
            if not cands:
                continue
            pairs = sorted(((X[i][f_idx], wg[i], wh[i]) for i in indices), key=lambda t: t[0])
            G_L = 0.0
            H_L = 0.0
            p_idx = 0
            n_pts = len(pairs)
            for thr in cands:
                while p_idx < n_pts and pairs[p_idx][0] <= thr:
                    G_L += pairs[p_idx][1]
                    H_L += pairs[p_idx][2]
                    p_idx += 1
                if p_idx < 2 or p_idx > n_pts - 2:
                    continue
                H_R = H - H_L
                if H_L < min_child_hess or H_R < min_child_hess:
                    continue
                G_R = G - G_L
                gain = (G_L * G_L) / (H_L + l2_reg) + (G_R * G_R) / (H_R + l2_reg) - parent_score
                if gain > best_gain:
                    best_gain = gain
                    best_feat = f_idx
                    best_thr = thr

        if best_feat < 0:
            return node_id

        left_idx = [i for i in indices if X[i][best_feat] <= best_thr]
        right_idx = [i for i in indices if X[i][best_feat] > best_thr]
        left_id = build(left_idx, depth + 1)
        right_id = build(right_idx, depth + 1)
        nodes[node_id] = {
            "feature": int(best_feat),
            "threshold": round(float(best_thr), 6),
            "left": int(left_id),
            "right": int(right_id),
            "value": 0.0,
        }
        return node_id

    build(list(range(len(X))), 0)
    return nodes


def train_gbdt_pure(
    X: List[List[float]],
    y: List[int],
    weights: List[float],
    num_rounds: int = 8,
    max_depth: int = 4,
    learning_rate: float = 0.35,
    version: int = 1,
) -> Dict:
    counts = [1.0] * NUM_CLASSES
    for label, wt in zip(y, weights):
        counts[label] += wt
    total = sum(counts)
    base_scores = [math.log(c / total) for c in counts]
    mean_b = sum(base_scores) / NUM_CLASSES
    base_scores = [b - mean_b for b in base_scores]

    n = len(X)
    F = [base_scores[:] for _ in range(n)]
    thresholds = _build_pure_thresholds(X)
    trees: List[Dict] = []

    for _ in range(num_rounds):
        P = [softmax_row(row) for row in F]
        for c in range(NUM_CLASSES):
            wg = [(P[i][c] - (1.0 if y[i] == c else 0.0)) * weights[i] for i in range(n)]
            wh = [max(P[i][c] * (1.0 - P[i][c]), 1e-4) * weights[i] for i in range(n)]
            nodes = _fit_tree_pure(X, wg, wh, thresholds, max_depth=max_depth)
            for i in range(n):
                F[i][c] += learning_rate * predict_tree(nodes, X[i])
            trees.append({"class_idx": c, "nodes": nodes})

    return {
        "version": int(version),
        "num_features": NUM_FEATURES,
        "num_classes": NUM_CLASSES,
        "learning_rate": learning_rate,
        "calibrated_ram_gb": round(RAM_TOTAL_GB, 2),
        "calibrated_vram_mb": round(VRAM_TOTAL_MB, 1),
        "base_scores": [round(v, 6) for v in base_scores],
        "trees": trees,
    }


# NumPy fast backend (used automatically when numpy is installed)

def train_gbdt_numpy(
    X_list: List[List[float]],
    y_list: List[int],
    w_list: List[float],
    num_rounds: int = 8,
    max_depth: int = 4,
    learning_rate: float = 0.35,
    version: int = 1,
) -> Dict:
    X = np.array(X_list, dtype=np.float64)
    y = np.array(y_list, dtype=np.int64)
    weights = np.array(w_list, dtype=np.float64)

    def softmax_np(logits):
        shifted = logits - np.max(logits, axis=1, keepdims=True)
        exps = np.exp(np.clip(shifted, -30.0, 30.0))
        return exps / np.sum(exps, axis=1, keepdims=True)

    thresholds = []
    for f_idx in range(X.shape[1]):
        col = X[:, f_idx]
        uniq = np.unique(col)
        if len(uniq) <= 1:
            cands = np.empty(0, dtype=np.float64)
        elif len(uniq) <= 24:
            cands = (uniq[:-1] + uniq[1:]) * 0.5
        else:
            cands = np.unique(np.quantile(col, np.linspace(0.03, 0.97, 24)))
        if f_idx in CRITICAL_THRESHOLDS:
            cands = np.unique(np.concatenate([cands, np.array(CRITICAL_THRESHOLDS[f_idx], dtype=np.float64)]))
        thresholds.append(cands)

    def fit_tree_np(grad, hess):
        nodes: List[Dict] = []
        wg = grad * weights
        wh = hess * weights

        def build(indices, depth: int) -> int:
            node_id = len(nodes)
            G = float(np.sum(wg[indices]))
            H = float(np.sum(wh[indices]))
            leaf_val = float(np.clip(-G / (H + 2.0), -5.0, 5.0))
            nodes.append({"feature": -1, "threshold": 0.0, "left": -1, "right": -1, "value": round(leaf_val, 6)})
            if depth >= max_depth or len(indices) < 8 or H < 2.0:
                return node_id
            parent_score = (G * G) / (H + 2.0)
            best_gain = 1e-6
            best_feat = -1
            best_thr = 0.0
            X_sub = X[indices]
            wg_sub = wg[indices]
            wh_sub = wh[indices]
            for f_idx, cands in enumerate(thresholds):
                if cands.size == 0:
                    continue
                col = X_sub[:, f_idx]
                for thr in cands:
                    lm = col <= thr
                    nl = int(np.sum(lm))
                    if nl < 2 or nl > len(indices) - 2:
                        continue
                    HL = float(np.sum(wh_sub[lm]))
                    HR = H - HL
                    if HL < 1.0 or HR < 1.0:
                        continue
                    GL = float(np.sum(wg_sub[lm]))
                    GR = G - GL
                    gain = (GL * GL) / (HL + 2.0) + (GR * GR) / (HR + 2.0) - parent_score
                    if gain > best_gain:
                        best_gain = gain
                        best_feat = f_idx
                        best_thr = float(thr)
            if best_feat < 0:
                return node_id
            lm = X_sub[:, best_feat] <= best_thr
            lid = build(indices[lm], depth + 1)
            rid = build(indices[~lm], depth + 1)
            nodes[node_id] = {
                "feature": int(best_feat),
                "threshold": round(best_thr, 6),
                "left": int(lid),
                "right": int(rid),
                "value": 0.0,
            }
            return node_id

        build(np.arange(len(X)), 0)
        return nodes

    counts = np.bincount(y, weights=weights, minlength=NUM_CLASSES) + 1.0
    base_scores = np.log(counts / np.sum(counts))
    base_scores -= np.mean(base_scores)
    F = np.tile(base_scores, (X.shape[0], 1))
    trees: List[Dict] = []

    for _ in range(num_rounds):
        P = softmax_np(F)
        for c in range(NUM_CLASSES):
            y_c = (y == c).astype(np.float64)
            grad = P[:, c] - y_c
            hess = np.maximum(P[:, c] * (1.0 - P[:, c]), 1e-4)
            nodes = fit_tree_np(grad, hess)
            for i in range(X.shape[0]):
                F[i, c] += learning_rate * predict_tree(nodes, X[i])
            trees.append({"class_idx": c, "nodes": nodes})

    return {
        "version": int(version),
        "num_features": NUM_FEATURES,
        "num_classes": NUM_CLASSES,
        "learning_rate": learning_rate,
        "calibrated_ram_gb": round(RAM_TOTAL_GB, 2),
        "calibrated_vram_mb": round(VRAM_TOTAL_MB, 1),
        "base_scores": [round(float(v), 6) for v in base_scores],
        "trees": trees,
    }


def make_vec(**kw: float) -> List[float]:
    default_vram_used = min(200.0, VRAM_TOTAL_MB * 0.08) if VRAM_TOTAL_MB > 500.0 else 0.0
    d = {
        "cpu_pct": 15.0,
        "ram_used_pct": 45.0,
        "ram_free_gb": max(WAKE_RAM_FREE_GB + 1.5, RAM_TOTAL_GB * 0.55),
        "ram_delta_30s_gb": 0.0,
        "vram_used_mb": default_vram_used,
        "vram_free_mb": max(0.0, VRAM_TOTAL_MB - default_vram_used),
        "gpu_util_pct": 8.0,
        "gpu_temp_c": 46.0,
        "is_fullscreen": 0.0,
        "fg_app_class": 3.0,
        "unknown_heavy_count": 0.0,
        "ai_running": 0.0,
        "ai_idle_mins": 0.0,
        "on_battery": 0.0,
        "bg_heavy_ram_gb": 0.2,
        "manual_override_active": 0.0,
    }
    d.update(kw)
    d["ram_used_pct"] = max(0.0, min(100.0, (RAM_TOTAL_GB - d["ram_free_gb"]) / RAM_TOTAL_GB * 100.0))
    d["vram_free_mb"] = max(0.0, VRAM_TOTAL_MB - d["vram_used_mb"])
    return [
        d["cpu_pct"], d["ram_used_pct"], d["ram_free_gb"], d["ram_delta_30s_gb"],
        d["vram_used_mb"], d["vram_free_mb"], d["gpu_util_pct"], d["gpu_temp_c"],
        d["is_fullscreen"], d["fg_app_class"], d["unknown_heavy_count"], d["ai_running"],
        d["ai_idle_mins"], d["on_battery"], d["bg_heavy_ram_gb"], d["manual_override_active"],
    ]


def run_safety_regression_suite(model: Dict) -> Tuple[bool, List[str]]:
    has_dgpu = VRAM_TOTAL_MB > 500.0
    ram_safe = max(WAKE_RAM_FREE_GB + 1.5, RAM_RULE_HIGH_FREE_GB + 1.0, RAM_TOTAL_GB * 0.55)
    ram_rule = max(RAM_CRIT_FREE_GB + 0.35, min(RAM_WARN_FREE_GB * 0.85, RAM_RULE_HIGH_FREE_GB - 0.35))
    ram_crit_low = max(0.4, RAM_CRIT_FREE_GB * 0.6)
    ram_crit_edge = max(0.6, RAM_CRIT_FREE_GB * 0.88)
    ram_low_wake = max(RAM_CRIT_FREE_GB + 0.2, WAKE_RAM_FREE_GB * 0.7)
    vram_ok_used = min(250.0, VRAM_TOTAL_MB * 0.08) if has_dgpu else 0.0
    vram_ai_used = max(0.0, VRAM_TOTAL_MB - WAKE_VRAM_FREE_MB * 0.55) if has_dgpu else 0.0
    vram_low_case = (
        ("no_wake_ai_low_vram", make_vec(unknown_heavy_count=1, ram_free_gb=ram_safe, vram_used_mb=vram_ai_used), lambda p: p != WAKE_AI_CLASSIFY)
        if has_dgpu
        else ("no_wake_ai_low_vram_igpu_noop", make_vec(unknown_heavy_count=1, ram_free_gb=ram_safe, vram_used_mb=0.0), lambda p: p != SELF_SHED)
    )

    cases = [
        ("normal_coding_idle", make_vec(fg_app_class=3, ram_free_gb=ram_safe), lambda p: p == IDLE_NOOP),
        ("fullscreen_game_shed", make_vec(is_fullscreen=1, fg_app_class=1, ram_free_gb=ram_safe, gpu_util_pct=70), lambda p: p == SELF_SHED),
        ("fullscreen_game_with_ai_shed", make_vec(is_fullscreen=1, fg_app_class=1, ai_running=1, ram_free_gb=ram_safe), lambda p: p == SELF_SHED),
        ("ram_critical_low_shed", make_vec(ram_free_gb=ram_crit_low, bg_heavy_ram_gb=2.0), lambda p: p == SELF_SHED),
        ("ram_critical_edge_shed", make_vec(ram_free_gb=ram_crit_edge, vram_used_mb=vram_ok_used), lambda p: p == SELF_SHED),
        ("gpu_contending_with_ai_shed", make_vec(ai_running=1, gpu_util_pct=92, ram_free_gb=ram_safe, vram_used_mb=vram_ai_used), lambda p: p == SELF_SHED),
        ("ai_infer_heavy_ram_no_shed", make_vec(ai_running=1, ram_free_gb=1.2, bg_heavy_ram_gb=0.2, gpu_util_pct=0, vram_used_mb=vram_ai_used), lambda p: p == IDLE_NOOP),
        ("ai_infer_ram_pressure_with_bg_rule", make_vec(ai_running=1, ram_free_gb=1.2, bg_heavy_ram_gb=2.5, gpu_util_pct=0, vram_used_mb=vram_ai_used), lambda p: p == RULE_ACTION),
        ("ai_emergency_oom_shed", make_vec(ai_running=1, ram_free_gb=0.5, bg_heavy_ram_gb=0.2, gpu_util_pct=0, vram_used_mb=vram_ai_used), lambda p: p == SELF_SHED),
        ("thermal_85c_ai_shed", make_vec(ai_running=1, gpu_temp_c=85, ram_free_gb=ram_safe, vram_used_mb=vram_ai_used), lambda p: p == SELF_SHED),
        ("ai_idle_30m_rule", make_vec(ai_running=1, ai_idle_mins=30, ram_free_gb=ram_safe, vram_used_mb=vram_ai_used), lambda p: p == RULE_ACTION),
        ("ai_on_battery_rule", make_vec(ai_running=1, on_battery=1, ram_free_gb=ram_safe, vram_used_mb=vram_ai_used), lambda p: p == RULE_ACTION),
        ("ram_pressure_bg_rule", make_vec(ram_free_gb=ram_rule, bg_heavy_ram_gb=1.2), lambda p: p == RULE_ACTION),
        ("wake_ai_headroom_ok", make_vec(unknown_heavy_count=1, ram_free_gb=ram_safe, vram_used_mb=vram_ok_used, is_fullscreen=0, on_battery=0), lambda p: p == WAKE_AI_CLASSIFY),
        ("no_wake_ai_low_ram", make_vec(unknown_heavy_count=1, ram_free_gb=ram_low_wake, vram_used_mb=vram_ok_used), lambda p: p != WAKE_AI_CLASSIFY),
        vram_low_case,
        ("no_wake_ai_on_battery", make_vec(unknown_heavy_count=1, ram_free_gb=ram_safe, vram_used_mb=vram_ok_used, on_battery=1), lambda p: p != WAKE_AI_CLASSIFY),
        ("no_wake_ai_fullscreen", make_vec(unknown_heavy_count=1, ram_free_gb=ram_safe, vram_used_mb=vram_ok_used, is_fullscreen=1, fg_app_class=1), lambda p: p == SELF_SHED),
        ("manual_override_idle", make_vec(manual_override_active=1, unknown_heavy_count=2, ram_free_gb=ram_safe, vram_used_mb=vram_ok_used), lambda p: p == IDLE_NOOP),
        ("manual_override_no_wake_ai", make_vec(manual_override_active=1, unknown_heavy_count=1, ram_free_gb=ram_safe, vram_used_mb=vram_ok_used), lambda p: p != WAKE_AI_CLASSIFY),
        ("high_free_ram_bg_apps_idle", make_vec(ram_free_gb=max(RAM_WARN_FREE_GB + 2.0, RAM_TOTAL_GB * 0.58), bg_heavy_ram_gb=3.0, ai_running=0.0), lambda p: p == IDLE_NOOP),
        ("mid_free_ram_above_warn_idle", make_vec(ram_free_gb=RAM_WARN_FREE_GB + 0.5, bg_heavy_ram_gb=2.0, ai_running=0.0), lambda p: p == IDLE_NOOP),
        ("ai_high_free_ram_bg_idle", make_vec(ram_free_gb=max(RAM_WARN_FREE_GB + 1.5, RAM_TOTAL_GB * 0.55), bg_heavy_ram_gb=2.5, ai_running=1.0, ai_idle_mins=5.0, gpu_util_pct=0.0, vram_used_mb=vram_ai_used), lambda p: p == IDLE_NOOP),
        ("non_fs_high_gpu_no_ai_idle", make_vec(ai_running=0.0, gpu_util_pct=80.0, is_fullscreen=0.0, fg_app_class=3.0, ram_free_gb=ram_safe), lambda p: p == IDLE_NOOP),
    ]

    preds, probs = predict_model(model, [c[1] for c in cases])
    names = ["IDLE_NOOP", "RULE_ACTION", "WAKE_AI_CLASSIFY", "SELF_SHED"]
    all_ok = True
    messages: List[str] = []
    for i, (name, _, check) in enumerate(cases):
        p = preds[i]
        ok = bool(check(p))
        if not ok:
            all_ok = False
        rounded = [round(v, 3) for v in probs[i]]
        messages.append(f"[{'PASS' if ok else 'FAIL'}] {name}: pred={names[p]} probs={rounded}")
    return all_ok, messages


def main() -> int:
    parser = argparse.ArgumentParser()
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--cold-start", action="store_true", help="Train cold-start model from 5000 calibrated synthetic samples")
    group.add_argument("--retrain", action="store_true", help="Retrain combining synthetic baseline and data/telemetry.csv")
    parser.add_argument("--pure-python", action="store_true", help="Force pure-Python stdlib backend even if numpy is installed")
    parser.add_argument("--ram-gb", type=float, default=None, help="Override total RAM in GB (default: auto-detected)")
    parser.add_argument("--vram-mb", type=float, default=None, help="Override total dGPU VRAM in MB (default: auto-detected)")
    args = parser.parse_args()

    auto_ram, auto_vram = detect_host_hardware()
    ram_gb = auto_ram if args.ram_gb is None else float(args.ram_gb)
    vram_mb = auto_vram if args.vram_mb is None else float(args.vram_mb)
    configure_hardware(ram_gb, vram_mb)
    print(f"Calibrating Tiny-ML Gatekeeper for hardware: RAM={RAM_TOTAL_GB:.2f} GB, VRAM={VRAM_TOTAL_MB:.1f} MB "
          f"(crit_free={RAM_CRIT_FREE_GB:.2f} GB, warn_free={RAM_WARN_FREE_GB:.2f} GB, "
          f"wake_ram={WAKE_RAM_FREE_GB:.2f} GB, wake_vram={WAKE_VRAM_FREE_MB:.1f} MB)")

    use_numpy = HAS_NUMPY and not args.pure_python
    backend_name = "numpy" if use_numpy else "pure-python"

    root = project_root()
    cfg_dir = root / "config"
    data_dir = root / "data"
    cfg_dir.mkdir(parents=True, exist_ok=True)
    model_path = cfg_dir / "gatekeeper_model.json"
    prev_path = cfg_dir / "gatekeeper_model.prev.json"
    csv_path = data_dir / "telemetry.csv"

    next_version = 1
    if model_path.exists() and not args.cold_start:
        try:
            old = json.loads(model_path.read_text(encoding="utf-8"))
            next_version = int(old.get("version", 0)) + 1
        except Exception:
            next_version = 1

    X_syn, y_syn, w_syn = generate_synthetic_rows(5000, seed=42)
    X_train, y_train, w_train = X_syn, y_syn, w_syn

    if args.retrain and csv_path.exists():
        X_real, y_real, w_real = load_telemetry_csv(csv_path)
        if X_real:
            X_train = X_syn + X_real
            y_train = y_syn + y_real
            w_train = w_syn + w_real
            print(f"Loaded {len(X_real)} telemetry rows (gold weights preserved) + {len(X_syn)} synthetic rows [backend={backend_name}].")
        else:
            print(f"No valid telemetry rows in {csv_path}; using {len(X_syn)} synthetic rows [backend={backend_name}].")
    else:
        print(f"Cold-start training with {len(X_syn)} calibrated synthetic rows [backend={backend_name}].")

    if use_numpy:
        model = train_gbdt_numpy(X_train, y_train, w_train, num_rounds=8, max_depth=4, learning_rate=0.35, version=next_version)
    else:
        model = train_gbdt_pure(X_train, y_train, w_train, num_rounds=8, max_depth=4, learning_rate=0.35, version=next_version)

    preds, _ = predict_model(model, X_syn)
    correct = sum(1 for p, t in zip(preds, y_syn) if p == t)
    acc = (correct / len(y_syn)) * 100.0
    print(f"Trained v{model['version']} | backend={backend_name} | trees={len(model['trees'])} | baseline_acc={acc:.2f}%")

    ok, msgs = run_safety_regression_suite(model)
    for m in msgs:
        print(m)

    if not ok:
        print("ERROR: Safety Regression Suite FAILED. Existing model untouched.", file=sys.stderr)
        return 1

    serialized = json.dumps(model, indent=2)
    tmp_path = model_path.with_suffix(".json.tmp")
    tmp_path.write_text(serialized, encoding="utf-8")
    if model_path.exists():
        shutil.copy2(model_path, prev_path)
    os.replace(tmp_path, model_path)
    print(f"Safety Regression Suite: 100% PASS ({len(msgs)}/{len(msgs)}). Wrote {model_path} ({len(serialized)} bytes).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
