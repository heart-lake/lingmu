#!/usr/bin/env python3
# /// script
# requires-python = "==3.13.*"
# dependencies = []
# ///

"""通过真实 UART 检查 v2 command/heart；默认不发送合法非零目标。"""

import argparse
import binascii
import fcntl
import json
import math
import os
from pathlib import Path
import select
import stat
import struct
import termios
import time


def command(pan=0, tilt=0):
    """输入为千分之一度/秒；按公共串口协议编码小端 command。"""
    payload = struct.pack("<BBii", 2, 0x10, pan, tilt)
    crc = binascii.crc_hqx(payload, 0xFFFF)
    return b"\xa5\x5a" + payload + struct.pack("<H", crc)


def check_stage(fd, buffer, name, packet, expected, duration=0.5):
    """每 20 ms 发送一次；通过后半段心跳判断接纳、超时或恢复。"""
    print(f"开始：{name}", flush=True)
    started = time.monotonic()
    next_send = started
    hearts = []
    while time.monotonic() - started < duration:
        now = time.monotonic()
        if packet is not None and now >= next_send:
            if os.write(fd, packet) != len(packet):
                raise RuntimeError("UART 未能完整写出报文")
            next_send = now + 0.02
        readable, _, _ = select.select([fd], [], [], 0.002)
        if not readable:
            continue
        data = os.read(fd, 1024)
        if not data:
            raise RuntimeError("UART 已关闭")
        buffer.extend(data)
        # 诊断接收器只提取 CRC 正确的 heart，不代替 Gimbal 的协议状态机。
        while len(buffer) >= 7:
            if buffer[:4] != b"\xa5\x5a\x02\x20":
                del buffer[0]
                continue
            frame = bytes(buffer[:7])
            crc = binascii.crc_hqx(frame[2:5], 0xFFFF)
            if crc != int.from_bytes(frame[5:7], "little") or frame[4] > 5:
                del buffer[0]
                continue
            del buffer[:7]
            hearts.append((time.monotonic() - started, frame[4]))
    late = [state for elapsed, state in hearts if elapsed >= 0.25]
    observed = [(round(elapsed, 3), state) for elapsed, state in hearts]
    print(f"  heart（秒, 状态）：{observed}", flush=True)
    if not late or any(state != expected for state in late):
        raise RuntimeError(f"{name}：预期稳定心跳状态 {expected}，实际为 {late}")
    print(f"通过：{name}", flush=True)


def check_zero(fd, buffer):
    zero = command()
    invalid = [
        ("CRC 错误不刷新看门狗", zero[:-1] + bytes([zero[-1] ^ 1])),
        ("水平速度越界不刷新看门狗", command(2147483647, 0)),
        ("垂直速度越界不刷新看门狗", command(0, -2147483648)),
        ("残缺包不刷新看门狗", zero[:7]),
        ("错误版本不刷新看门狗", b"\xa5\x5a\x03" + zero[3:]),
        ("错误类型不刷新看门狗", zero[:3] + b"\x20" + zero[4:]),
    ]
    check_stage(fd, buffer, "合法零速度", zero, 2)
    for name, packet in invalid:
        check_stage(fd, buffer, name, packet, 3)
        check_stage(fd, buffer, "合法零速度恢复", zero, 2)
    check_stage(fd, buffer, "停止发送后 command 超时", None, 3)
    check_stage(fd, buffer, "噪声后完整合法包恢复", b"noise" + zero, 2)


def check_motion(fd, buffer, speed, duration):
    speed_mdeg_s = math.floor(speed * 1000 + 0.5)
    check_stage(fd, buffer, "运动前零速度", command(), 2)
    for name, pan, tilt in [
        ("水平正向", speed_mdeg_s, 0),
        ("水平反向", -speed_mdeg_s, 0),
        ("垂直正向", 0, speed_mdeg_s),
        ("垂直反向", 0, -speed_mdeg_s),
        ("双轴正向", speed_mdeg_s, speed_mdeg_s),
        ("双轴反向", -speed_mdeg_s, -speed_mdeg_s),
    ]:
        check_stage(fd, buffer, f"{name} {speed:g}°/s，持续 {duration:g} 秒",
                    command(pan, tilt), 1, duration)
        check_stage(fd, buffer, "零速度停止", command(), 2)


def check_watchdog(fd, buffer, speed, duration):
    speed_mdeg_s = math.floor(speed * 1000 + 0.5)
    check_stage(fd, buffer, "看门狗检查前零速度", command(), 2)
    for direction in (1, -1):
        target = direction * speed_mdeg_s
        check_stage(fd, buffer,
                    f"双轴{'正向' if direction > 0 else '反向'} {speed:g}°/s，持续 {duration:g} 秒",
                    command(target, target), 1, duration)
        check_stage(fd, buffer, "不发送 command，等待 C3 本地看门狗", None, 3)
    check_stage(fd, buffer, "合法零速度恢复", command(), 2)


def check_break(fd, buffer):
    check_stage(fd, buffer, "BREAK 检查前零速度", command(), 2)
    # 等待之前的零速度报文发完，再制造接收异常，避免后续合法包立即清除状态 5。
    termios.tcdrain(fd)
    print("发送 BREAK，期间不发送 command", flush=True)
    termios.tcsendbreak(fd, 0)
    check_stage(fd, buffer, "BREAK 导致 UART 接收异常", None, 5)
    check_stage(fd, buffer, "BREAK 后合法零速度恢复", command(), 2)


def run(device, motion, watchdog, break_check, speed, duration):
    if not stat.S_ISCHR(os.stat(device).st_mode):
        raise RuntimeError(f"不是字符设备：{device}")
    fd = os.open(device, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    saved = None
    exclusive = False
    configured = False
    try:
        saved = termios.tcgetattr(fd)
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        fcntl.ioctl(fd, termios.TIOCEXCL)
        exclusive = True
        raw = termios.tcgetattr(fd)
        raw[0] = raw[1] = raw[3] = 0
        raw[2] = termios.CS8 | termios.CLOCAL | termios.CREAD
        raw[4] = raw[5] = termios.B115200
        raw[6][termios.VMIN] = raw[6][termios.VTIME] = 0
        termios.tcsetattr(fd, termios.TCSANOW, raw)
        configured = True
        termios.tcflush(fd, termios.TCIOFLUSH)
        print(f"设备：{device}；115200、8N1；Ctrl+C 结束", flush=True)
        buffer = bytearray()
        if break_check:
            check_break(fd, buffer)
        elif watchdog:
            check_watchdog(fd, buffer, speed, duration)
        elif motion:
            check_motion(fd, buffer, speed, duration)
        else:
            check_zero(fd, buffer)
        print("协议状态检查通过；运动检查中的实际转动与停止须现场确认。", flush=True)
    finally:
        try:
            if configured:
                # 正常完成、检查失败和 Ctrl+C 均尽量发送零速度后退出。
                for _ in range(5):
                    if os.write(fd, command()) != 14:
                        raise RuntimeError("退出时零速度报文未完整写出")
                    time.sleep(0.02)
        finally:
            try:
                if saved is not None:
                    termios.tcsetattr(fd, termios.TCSANOW, saved)
            finally:
                try:
                    if exclusive:
                        fcntl.ioctl(fd, termios.TIOCNXCL)
                finally:
                    os.close(fd)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--device", help="覆盖 config/edge.json 中 controller 的串口节点")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--motion", action="store_true",
                      help="实际驱动两轴正反转，间隔发送零速度；默认 1°/s、每次 1 秒")
    mode.add_argument("--watchdog", action="store_true",
                      help="双轴正反转后停发 command，检查 C3 本地看门狗；实际停止须现场观察")
    mode.add_argument("--break-check", action="store_true",
                      help="保持零速度，用 BREAK 检查 UART 接收异常状态及合法包恢复")
    parser.add_argument("--speed-deg-s", type=float, default=1.0,
                        help="运动检查速度，范围 (0, 10] 度/秒，默认 1")
    parser.add_argument("--duration-s", type=float, default=1.0,
                        help="每段运动时长，范围 [0.5, 3] 秒，默认 1")
    args = parser.parse_args()
    if not math.isfinite(args.speed_deg_s) or not 0 < args.speed_deg_s <= 10:
        parser.error("--speed-deg-s 须为 (0, 10] 内的有限数值")
    if math.floor(args.speed_deg_s * 1000 + 0.5) == 0:
        parser.error("运动检查速度换算后不能为零")
    if not math.isfinite(args.duration_s) or not 0.5 <= args.duration_s <= 3:
        parser.error("--duration-s 须为 [0.5, 3] 内的有限数值")
    if not (args.motion or args.watchdog) and (args.speed_deg_s != 1 or args.duration_s != 1):
        parser.error("运动速度和时长参数须配合 --motion 或 --watchdog 使用")
    try:
        device = args.device
        if device is None:
            gimbal = json.loads(Path("config/edge.json").read_text())["controller"]["gimbal"]
            if gimbal["baud_rate"] != 115200:
                raise ValueError("诊断工具仅支持协议约定的 115200 波特率")
            device = gimbal["device"]
        run(device, args.motion, args.watchdog, args.break_check,
            args.speed_deg_s, args.duration_s)
    except KeyboardInterrupt:
        parser.exit(130, "\n检查已中断，已尝试发送零速度。\n")
    except (OSError, RuntimeError, ValueError, KeyError, termios.error) as error:
        parser.exit(1, f"检查失败：{error}\n")


if __name__ == "__main__":
    main()
