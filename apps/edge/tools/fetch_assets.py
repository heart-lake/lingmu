#!/usr/bin/env python3
# /// script
# requires-python = "==3.13.*"
# dependencies = []
# ///

"""按 assets/manifest.json 下载并校验模型和固定图片。"""

import hashlib
import json
from pathlib import Path
import shutil
import sys
from tempfile import TemporaryDirectory
from urllib.request import urlopen


PROJECT_ROOT = Path(__file__).resolve().parents[1]
# 每次处理 1 MiB，避免将整个模型读入内存。
CHUNK_SIZE = 1024 * 1024


def file_sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        while True:
            chunk = stream.read(CHUNK_SIZE)
            if not chunk:
                break
            digest.update(chunk)
    return digest.hexdigest()


def fetch_asset(asset: dict) -> None:
    destination = PROJECT_ROOT / asset["path"]
    expected_sha256 = asset["sha256"]
    if destination.is_file() and file_sha256(destination) == expected_sha256:
        print(f"skip: {asset['path']} (SHA-256 verified)")
        return

    destination.parent.mkdir(parents=True, exist_ok=True)
    print(f"download: {asset['path']}", flush=True)
    # 临时目录与目标文件位于同一文件系统；失败时自动清理临时内容。
    with TemporaryDirectory(prefix=".fetch-", dir=destination.parent) as directory:
        temporary = Path(directory) / destination.name
        # 每次网络等待最多 30 秒，避免连接一直没有响应。
        with urlopen(asset["download_url"], timeout=30) as response:
            with temporary.open("wb") as output:
                shutil.copyfileobj(response, output, length=CHUNK_SIZE)

        actual_sha256 = file_sha256(temporary)
        if actual_sha256 != expected_sha256:
            raise RuntimeError(
                f"{asset['path']}: SHA-256 mismatch "
                f"(expected {expected_sha256}, got {actual_sha256})"
            )
        # 校验通过后再替换正式文件，原文件在此之前保持不变。
        temporary.replace(destination)
    print(f"ready: {asset['path']} (SHA-256 verified)")


def main() -> None:
    with (PROJECT_ROOT / "assets/manifest.json").open(encoding="utf-8") as stream:
        manifest = json.load(stream)
    # rknn 尚未转换，由后续转换步骤生成。
    for name in ("onnx", "test_image"):
        fetch_asset(manifest[name])


if __name__ == "__main__":
    try:
        main()
    except Exception as error:
        print(f"fetch_assets: {error}", file=sys.stderr)
        sys.exit(1)
