#!/usr/bin/env python3
"""nini receiver three-channel LED renderer host fixture (CONFIG_NINI_LED_DAILY).

Extracts the pure renderer (statics + pattern_mask/led_compute/resolve_channel/
led_channels_apply/settings validate) and the setter/API functions from
src/system/led_nini.c, plus esb_led_sync from src/connection/esb.c, and compiles
them with stub kernel/PWM/NVS glue (test_led_nini.c).
"""
import importlib.util
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]

spec = importlib.util.spec_from_file_location("c_extract", HERE.parent / "harness/c_extract.py")
extract = importlib.util.module_from_spec(spec)
spec.loader.exec_module(extract)


def function(source, name):
    return extract.extract_block(
        source, rf"^[a-zA-Z_][\w \t*]*\b{re.escape(name)}\s*\([^;{{}}]*\)\s*\{{"
    )


def build():
    led = (ROOT / "src/system/led_nini.c").read_text()
    esb = (ROOT / "src/connection/esb.c").read_text()

    # Renderer core: from `enum led_ch` up to (not including) led_thread().
    start = led.index("enum led_ch { LED_CH_R = 0")
    end = led.index("static void led_thread(void)\n{")
    parts = [led[start:end]]
    for name in ("set_led", "led_set_tracker_count", "set_led_brightness", "get_led_brightness",
                 "set_led_binding", "get_led_binding", "reset_led_binding"):
        parts.append(function(led, name))
    parts.append("\n".join(re.findall(r"^#define NINI_SHUTDOWN_(?:QUIET|TIMEOUT)_MS .*$", esb, re.M)))
    for name in ("nini_fresh_tracker_count", "esb_led_shutdown_confirm", "esb_led_sync"):
        parts.append(function(esb, name))
    return "\n\n".join(parts) + "\n"


with tempfile.TemporaryDirectory(prefix="receiver-led-nini-") as directory:
    tmp = Path(directory)
    (tmp / "production.inc").write_text(build())
    binary = tmp / "test_led_nini"
    subprocess.run(shlex.split(os.environ.get("CC", "cc")) + [
        "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
        "-Wno-unused-parameter", "-g", "-fsanitize=address,undefined",
        "-DCONFIG_NINI_LED_DAILY=1",
        f"-I{tmp}", f"-I{ROOT / 'src'}",
        str(HERE / "test_led_nini.c"), "-o", str(binary),
    ], check=True)
    subprocess.run([str(binary)], check=True)
