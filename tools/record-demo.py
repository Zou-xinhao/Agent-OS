#!/usr/bin/env python3
"""录制真实的 xv6 串口，并生成带中文字幕的 MP4。"""
import argparse
import os
from pathlib import Path
import re
import selectors
import signal
from statistics import median
import subprocess
import textwrap
import time

from PIL import Image, ImageDraw, ImageFont
from imageio_ffmpeg import get_ffmpeg_exe

SCENES = [
    (
        "agenttests --named",
        "六轮工具调用",
        "三种工具各调用两次。每轮把摘要写入 Context，并逐条读回核对。",
        r"^agentnamed: PASS$",
    ),
    (
        "agentsysadmin",
        "自动巡检",
        "三轮由心跳、同组通知、心跳依次唤醒。处置后重新查询进程表。",
        r"^agentsysadmin: PASS$",
    ),
    (
        "memselftest",
        "配额与隔离",
        "专项覆盖配额、回溯、隔离和回收。guard OK 表示边界检查通过。",
        r"^memselftest: guard OK$",
    ),
    (
        "mem_bench paired",
        "Context 读回对比",
        "两条路径每组各读取 4,096 次。字节内容核对通过后，交替测量七组。",
        r"^contextbench: PASS$",
    ),
]


def capture(source):
    env = {**os.environ, "CPUS": "3"}
    subprocess.run(["make", "-s", "-j4", "kernel/kernel", "fs.img"],
                   cwd=source, env=env, check=True)
    proc = subprocess.Popen(
        ["make", "-s", "qemu"], cwd=source, env=env,
        stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, start_new_session=True,
    )
    chunks = []

    with selectors.DefaultSelector() as selector:
        selector.register(proc.stdout, selectors.EVENT_READ)

        def read_prompt():
            output = bytearray()
            deadline = time.monotonic() + 120
            while time.monotonic() < deadline:
                if not selector.select(1):
                    continue
                data = os.read(proc.stdout.fileno(), 8192)
                if not data:
                    raise RuntimeError("QEMU 在返回提示符前退出")
                output.extend(data)
                if output.endswith(b"$ "):
                    block = bytes(output)
                    chunks.append(block)
                    return block.decode("utf-8", errors="replace").replace("\r", "")
            raise RuntimeError("等待 xv6 提示符超时")

        try:
            boot = read_prompt()
            if "xv6 kernel is booting" not in boot:
                raise RuntimeError("串口缺少启动标记")
            blocks = []
            for command, _, _, expected in SCENES:
                proc.stdin.write((command + "\n").encode())
                proc.stdin.flush()
                block = read_prompt()
                if ": FAIL" in block or not re.search(expected, block, re.M):
                    raise RuntimeError(f"xv6 验收失败 {command}\n{block}")
                blocks.append(block)
        finally:
            try:
                os.killpg(proc.pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                os.killpg(proc.pid, signal.SIGKILL)
                proc.wait()
    return boot, blocks, b"".join(chunks)


def validate(blocks):
    named, admin, memory, bench = blocks
    if re.findall(r"^agentnamed: round (\d+)", named, re.M) != [
        str(i) for i in range(1, 7)
    ]:
        raise RuntimeError("名称调用缺少六轮完整输出")
    if re.findall(r"^agentsysadmin: round \d+ wake=(\w+)$", admin, re.M) != [
        "heartbeat", "notification", "heartbeat"
    ] or not re.search(r"^agentsysadmin: round \d+ kill-verify .*result=gone$", admin, re.M):
        raise RuntimeError("巡检唤醒或复核输出不完整")
    history = re.search(r"^agentsysadmin: history records=(\d+) verified=(\d+)$",
                        admin, re.M)
    if not history or not int(history[1]) or history[1] != history[2]:
        raise RuntimeError("Context 历史读回数量不一致")
    if "memselftest: OK" not in memory.splitlines():
        raise RuntimeError("内存专项没有完成")
    samples = re.findall(
        r"^contextbench: trial=(\d+) first=(direct|syscall) direct=([1-9]\d*) syscall=([1-9]\d*)$",
        bench, re.M,
    )
    if [(row, first) for row, first, _, _ in samples] != [
        (str(i), "direct" if i % 2 else "syscall") for i in range(1, 8)
    ]:
        raise RuntimeError("配对采样不足或测量顺序错误")
    direct = median(int(sample[2]) for sample in samples)
    syscall = median(int(sample[3]) for sample in samples)
    return direct, syscall


def render(args, revision, boot, blocks, direct, syscall):
    size, fps = (1280, 720), 12
    title_font = ImageFont.truetype(args.font, 38)
    caption_font = ImageFont.truetype(args.font, 24)
    label_font = ImageFont.truetype(args.font, 17)
    terminal_font = ImageFont.truetype(args.mono, 19)
    history = []
    destination = args.output / "agent-os-proj61.mp4"
    temporary = args.output / ".agent-os-proj61.mp4"
    encoder = subprocess.Popen([
        get_ffmpeg_exe(), "-v", "error", "-y", "-f", "rawvideo",
        "-pix_fmt", "rgb24", "-s", "1280x720", "-r", str(fps), "-i", "-",
        "-an", "-c:v", "libx264", "-preset", "veryfast", "-crf", "20",
        "-pix_fmt", "yuv420p", "-movflags", "+faststart", str(temporary),
    ], stdin=subprocess.PIPE)

    def frame(title, caption, seconds):
        panel = Image.new("RGB", size, "#101a22")
        draw = ImageDraw.Draw(panel)
        draw.text((42, 20), "Agent-OS · " + title, font=title_font, fill="#f5f8fa")
        draw.text((44, 80), f"proj61  /  QEMU RISC-V  /  3 hart  /  {revision[:12]}",
                  font=label_font, fill="#9bd9cd")
        draw.rectangle((32, 117, 1248, 596), fill="#071015")
        for row, line in enumerate(history[-18:]):
            tint = "#9de2b0" if "PASS" in line or "guard OK" in line else "#edf2f5"
            draw.text((46, 133 + 24 * row), line, font=terminal_font, fill=tint)
        for row, line in enumerate(textwrap.wrap(caption, width=43)):
            draw.text((44, 623 + 32 * row), line, font=caption_font, fill="#ffe6b4")
        pixels = panel.tobytes()
        for _ in range(round(seconds * fps)):
            encoder.stdin.write(pixels)

    def show_block(title, caption, block, leading_prompt=False):
        lines = block.splitlines()
        if leading_prompt and lines:
            lines[0] = "$ " + lines[0]
        for i, line in enumerate(lines):
            if not line.strip():
                continue
            history.extend(textwrap.wrap(line, width=101, drop_whitespace=False) or [""])
            hold = 2.8 if i == 0 or "PASS" in line or "guard OK" in line else 0.85
            frame(title, caption, hold)

    try:
        show_block("启动 xv6", "画面为本次 QEMU 串口实录，按行调整播放速度。", boot)
        for (_, title, caption, _), block in zip(SCENES, blocks):
            show_block(title, caption, block, leading_prompt=True)
        frame("三核录制实测",
              f"每组 4,096 次，中位数直读 {direct:,}，系统调用 {syscall:,}，单位 rdtime。",
              6)
    finally:
        encoder.stdin.close()
        if encoder.wait():
            raise RuntimeError("FFmpeg 编码失败")
    temporary.replace(destination)
    print(f"recorded source={revision} direct={direct} syscall={syscall} mp4={destination}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--source", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--font", required=True)
    parser.add_argument("--mono", required=True)
    args = parser.parse_args()
    revision = subprocess.check_output(["git", "rev-parse", "HEAD"],
                                       cwd=args.source, text=True).strip()
    boot, blocks, serial = capture(args.source)
    args.output.mkdir(parents=True, exist_ok=True)
    (args.output / "serial.txt").write_bytes(serial)
    direct, syscall = validate(blocks)
    render(args, revision, boot, blocks, direct, syscall)


if __name__ == "__main__":
    main()
