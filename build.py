#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
把 src/*.js 编成词典笔能加载的 .bin，再打成 .amr

用法：
    python3 build.py

依赖：qjsc（QuickJS 2020-07-05，关闭 bignum）。默认去 ../../tools/qjsc 找，
也可以用环境变量 QJSC 指定。
"""

import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import zipfile
import zlib
from datetime import datetime

BUILD_TS = datetime.now().strftime("%Y-%m-%d %H:%M")

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "src")
OUT = os.path.join(HERE, "dist")
APPID = (os.environ.get("APPID") or "").strip()
APPNAME = "Whalyn"
VERSION = "0.1.0-beta"      # 版本号只在这里改；app.js 里的 __BUILD_VER__ 由本脚本注入

QJSC = os.environ.get("QJSC") or os.path.join(HERE, "..", "tools", "qjsc")


# ---------------------------------------------------------------- 图标

def make_icon(path, size=128):
    """画一个简单的图标：深底 + 紫色圆 + 白点。"""
    bg = (15, 17, 22)
    fg = (124, 77, 255)
    wt = (240, 242, 250)
    cx = cy = (size - 1) / 2.0
    r = size * 0.34
    raw = bytearray()
    for y in range(size):
        raw.append(0)  # filter: none
        for x in range(size):
            dx, dy = x - cx, y - cy
            d = (dx * dx + dy * dy) ** 0.5
            if d <= r * 0.28:
                raw += bytes(wt)
            elif d <= r:
                raw += bytes(fg)
            else:
                raw += bytes(bg)

    def chunk(tag, data):
        body = tag + data
        return struct.pack(">I", len(data)) + body + \
            struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

    ihdr = struct.pack(">IIBBBBB", size, size, 8, 2, 0, 0, 0)
    png = (b"\x89PNG\r\n\x1a\n"
           + chunk(b"IHDR", ihdr)
           + chunk(b"IDAT", zlib.compress(bytes(raw), 9))
           + chunk(b"IEND", b""))
    with open(path, "wb") as f:
        f.write(png)


# ---------------------------------------------------------------- 编译

def compile_js(src_file, dst_file, extra=None):
    """qjsc -m -c 生成 C 文件，再把字节数组抠出来写成 .bin。"""
    tmp_c = dst_file + ".c"
    injected = None
    orig_text = open(src_file, encoding="utf-8").read()
    src_text = orig_text.replace("__BUILD_TS__", BUILD_TS) \
                        .replace("__BUILD_VER__", VERSION) \
                        .replace("__BUILD_APPID__", APPID)
    if extra:
        for k, v in extra.items():
            src_text = src_text.replace(k, v)
    if src_text != orig_text:
        injected = os.path.join(os.path.dirname(src_file), "_injected_" + os.path.basename(src_file))
        with open(injected, "w", encoding="utf-8") as f:
            f.write(src_text)
        src_file = injected
    cmd = [QJSC, "-m", "-c", "-o", tmp_c, os.path.basename(src_file)]
    r = subprocess.run(cmd, capture_output=True, text=True, cwd=os.path.dirname(src_file))
    if injected and os.path.exists(injected):
        os.unlink(injected)
    if r.returncode != 0:
        raise RuntimeError("qjsc 失败: %s\n%s" % (src_file, r.stderr))
    src = open(tmp_c, "r", encoding="utf-8", errors="replace").read()
    os.unlink(tmp_c)

    m = re.search(r"const uint8_t \w+\[\d*\] = \{(.*?)\};", src, re.S)
    if not m:
        raise RuntimeError("C 文件里找不到字节数组: %s" % src_file)
    data = bytes(int(t, 16) for t in re.findall(r"0x([0-9a-fA-F]{2})", m.group(1)))
    if not data:
        raise RuntimeError("字节数组为空: %s" % src_file)
    if data[0] != 0x01:
        raise RuntimeError(
            "字节码版本是 0x%02x，笔上要的是 0x01。"
            "说明 qjsc 是带 bignum 编的，重新编 quickjs 时关掉 CONFIG_BIGNUM。" % data[0])
    with open(dst_file, "wb") as f:
        f.write(data)
    return len(data)


# ---------------------------------------------------------------- 主流程

def fmt_size(n):
    if n >= 1048576:
        return "%.1f MB" % (n / 1048576.0)
    if n >= 1024:
        return "%d KB" % int(round(n / 1024.0))
    return "%d B" % n


def md5_file(path):
    h = hashlib.md5()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    if not APPID:
        sys.exit("没设 APPID：用 APPID=你的16位appid python3 build.py 指定")
    if not os.path.exists(QJSC):
        sys.exit("找不到 qjsc: %s（用 QJSC=... 指定）" % QJSC)

    # 先查历史包：同名已存在就退出，别先把 dist 和当前包冲掉再报错
    rel_dir = os.path.join(HERE, "releases")
    rel_path = os.path.join(rel_dir, "whalyn-v%s.amr" % VERSION)
    if os.path.exists(rel_path):
        sys.exit("releases/%s 已经存在：先把 VERSION 往上加，别覆盖历史版本"
                 % os.path.basename(rel_path))

    if os.path.isdir(OUT):
        shutil.rmtree(OUT)
    os.makedirs(OUT)

    js_files = sorted(f for f in os.listdir(SRC)
                      if f.endswith(".js") and not f.startswith("_"))
    if not js_files:
        sys.exit("src/ 里没有 .js")

    for name in js_files:
        n = compile_js(os.path.join(SRC, name), os.path.join(OUT, name + ".bin"))
        print("  编译 %-10s -> %s.bin  %d 字节" % (name, name, n))

    # 关于页「包体」要显示真实大小：先编一遍拿到 app.js.bin 的大小，再把数字注入重编一次
    def dir_size(d):
        tot = 0
        if os.path.isdir(d):
            for f in os.listdir(d):
                fp = os.path.join(d, f)
                if os.path.isfile(fp):
                    tot += os.path.getsize(fp)
        return tot
    appjs_size = sum(os.path.getsize(os.path.join(OUT, f))
                     for f in os.listdir(OUT) if f.endswith(".js.bin"))
    libs_total = dir_size(os.path.join(HERE, "libs"))
    pre_total = dir_size(os.path.join(HERE, "prebuilt"))
    extra = {
        "__PKG_TOTAL__": fmt_size(appjs_size + libs_total + pre_total),
        "__PKG_APPJS__": fmt_size(appjs_size),
        "__PKG_LIBS__": fmt_size(libs_total),
    }
    for name in js_files:
        compile_js(os.path.join(SRC, name), os.path.join(OUT, name + ".bin"), extra)

    # 原生库：如果项目根有 libs/，整个复制进去（运行时会加载）
    libs_src = os.path.join(HERE, "libs")
    lib_entries = []
    if os.path.isdir(libs_src):
        dst_libs = os.path.join(OUT, "libs")
        os.makedirs(dst_libs, exist_ok=True)
        for name in sorted(os.listdir(libs_src)):
            sp = os.path.join(libs_src, name)
            if not os.path.isfile(sp):
                continue
            shutil.copy2(sp, os.path.join(dst_libs, name))
            lib_entries.append("libs/" + name)
            print("  原生库 libs/%-20s %d 字节" % (name, os.path.getsize(sp)))

    # 预编译模块：prebuilt/*.js.bin 原样放进包（不算源码）
    prebuilt_entries = []
    pre = os.path.join(HERE, "prebuilt")
    if os.path.isdir(pre):
        for name in sorted(os.listdir(pre)):
            if not name.endswith(".bin"):
                continue
            shutil.copy2(os.path.join(pre, name), os.path.join(OUT, name))
            prebuilt_entries.append(name)
            print("  预置模块 %-24s %d 字节" % (name, os.path.getsize(os.path.join(pre, name))))

    icon_path = os.path.join(OUT, "icon.png")
    make_icon(icon_path)
    print("  图标 icon.png  %d 字节" % os.path.getsize(icon_path))

    # manifest 带 cert：每个 .js.bin 的 size + md5
    cert = {}
    for name in js_files:
        p = os.path.join(OUT, name + ".bin")
        cert[name + ".bin"] = {"size": os.path.getsize(p), "md5": md5_file(p)}
    for rel in lib_entries:
        p = os.path.join(OUT, rel)
        cert[rel] = {"size": os.path.getsize(p), "md5": md5_file(p)}
    for name in prebuilt_entries:
        p = os.path.join(OUT, name)
        cert[name] = {"size": os.path.getsize(p), "md5": md5_file(p)}

    manifest = {
        "appName": APPNAME,
        "version": VERSION.split("-")[0],   # manifest 只用数字段（系统那套 version 都是 x.y.z）
        "appid": APPID,
        "icon": "icon.png",
        "quickjs": {"version": "20200705", "bigNum": False},
        "cert": cert,
    }
    with open(os.path.join(OUT, "manifest.json"), "w", encoding="utf-8") as f:
        json.dump(manifest, f, ensure_ascii=False, indent=2)

    amr = os.path.join(HERE, "%s.amr" % APPID)
    if os.path.exists(amr):
        os.unlink(amr)
    with zipfile.ZipFile(amr, "w", zipfile.ZIP_DEFLATED) as z:
        for root, dirs, files in os.walk(OUT):
            for name in sorted(files):
                full = os.path.join(root, name)
                rel = os.path.relpath(full, OUT).replace(os.sep, "/")
                z.write(full, rel)

    # 历史版本：每次构建都留一份带版本号的，别让旧包被覆盖掉
    os.makedirs(rel_dir, exist_ok=True)
    shutil.copy2(amr, rel_path)

    print()
    print("打包完成: %s  (%d 字节)" % (amr, os.path.getsize(amr)))
    print("归档历史版本: %s" % rel_path)
    with zipfile.ZipFile(amr) as z:
        for i in z.infolist():
            print("  %-16s %6d 字节" % (i.filename, i.file_size))
    print()
    print("安装（容器读 a/，别用 miniapp_cli install）：")
    print("  adb push %s /tmp/whalyn.amr" % os.path.basename(amr))
    print("  adb shell \"unzip -o /tmp/whalyn.amr -d /userdisk/secondary/miniapp/data/mini_app/pkg/%s/a\"" % APPID)
    print("  adb shell \"md5sum /userdisk/secondary/miniapp/data/mini_app/pkg/%s/a/app.js.bin\"" % APPID)
    print("  adb shell \"miniapp_cli start %s main\"" % APPID)


if __name__ == "__main__":
    main()
