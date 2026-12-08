#!/usr/bin/env python3
# /// script
# requires-python = ">=3.10"
# dependencies = []
# ///

"""启动 Edge 和前端 Server：uv run start.py；Ctrl+C 停止所有子进程。"""

import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import time


ROOT = Path(__file__).resolve().parent


def signal_group(process, signum):
    try:
        os.killpg(process.pid, signum)
        return True
    except ProcessLookupError:
        return False


def stop_processes(processes):
    for _, process in reversed(processes):
        signal_group(process, signal.SIGTERM)

    # Edge 内部最多等待 5 秒；这里给整个进程组留出 8 秒。
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        for _, process in processes:
            process.poll()
        if not any(signal_group(process, 0) for _, process in processes):
            break
        time.sleep(0.1)

    for _, process in reversed(processes):
        signal_group(process, signal.SIGKILL)
        process.wait()


def main():
    edge_directory = ROOT / "apps" / "edge"
    edge = edge_directory / "build" / "release" / "edge"
    if not edge.is_file():
        edge = edge_directory / "build" / "lingmu" / "edge"
    pnpm = shutil.which("pnpm")
    if not edge.is_file() or not os.access(edge, os.X_OK):
        print("请先在 apps/edge 执行 cmake --preset release 和 cmake --build --preset release",
              file=sys.stderr)
        return 1
    if pnpm is None:
        print("找不到 pnpm，请先安装并加入 PATH。", file=sys.stderr)
        return 1

    stop_requested = False

    def request_stop(signum, frame):
        nonlocal stop_requested
        stop_requested = True

    for signum in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        signal.signal(signum, request_stop)

    processes = []
    try:
        services = (
            ("前端 Server", [pnpm, "run", "dev:browser"], ROOT / "apps" / "frontend"),
            ("Edge", [str(edge)], edge_directory),
        )
        for name, command, directory in services:
            if stop_requested:
                break
            process = subprocess.Popen(command, cwd=directory, start_new_session=True)
            processes.append((name, process))
            print(f"已启动 {name}（PID {process.pid}）", flush=True)

        print("按 Ctrl+C 停止 Edge 和前端 Server。", flush=True)
        while not stop_requested:
            for name, process in processes:
                code = process.poll()
                if code is not None:
                    print(f"{name} 已退出（{code}），正在停止其他进程。", flush=True)
                    return code if code >= 0 else 128 - code
            time.sleep(0.2)
        return 0
    except OSError as error:
        print(f"启动失败：{error}", file=sys.stderr)
        return 1
    finally:
        stop_processes(processes)


if __name__ == "__main__":
    sys.exit(main())
