#!/usr/bin/env python3
"""Create an SD manifest and optionally copy the Tuya T5 full UG image."""
import argparse
import hashlib
from pathlib import Path
import re
import struct
from urllib.parse import urlsplit

BOARDS = {
    "pocket-tank": "TUYA_T5AI_BOARD",
    "pocket-tank-tuya": "TUYA_T5AI_BOARD",
    "pocket-tank-TUYA_T5AI_BOARD": "TUYA_T5AI_BOARD",
    "pocket-tank-atk": "ATK_T5AI_MINI_BOARD",
    "pocket-tank-ATK_T5AI_MINI_BOARD": "ATK_T5AI_MINI_BOARD",
    "pocket-tank-nicemcu": "NICEMCU_T5_2_8ISP",
    "pocket-tank-NICEMCU_T5_2_8ISP": "NICEMCU_T5_2_8ISP",
    "pocket-tank-waveshare": "WAVESHARE_T5AI_TOUCH_AMOLED_1_75",
    "pocket-tank-WAVESHARE_T5AI_TOUCH_AMOLED_1_75": "WAVESHARE_T5AI_TOUCH_AMOLED_1_75",
}
SECTOR_BYTES = 4096
HEADER_BYTES = 64


def package(image: Path, output: Path, url: str | None) -> None:
    match = re.fullmatch(r"(.+)_UG_\d+\.\d+\.\d+\.bin", image.name)
    if not match or match[1] not in BOARDS:
        raise ValueError("Choose a Pocket Tank *_UG_*.bin from the corresponding build directory")
    board = BOARDS[match[1]]
    data = image.read_bytes()
    if len(data) < HEADER_BYTES or len(data) > (2040 + 288 + 1700) * 1024:
        raise ValueError("Image size is outside the T5 OTA range")
    fields = struct.unpack_from("<16I", data)
    if (
        fields[:2] != (0x4D4D4D, 0x4C5A4350)
        or fields[2] != fields[3]
        or fields[4] != fields[5]
        or not 0 < fields[4] < 4 * 1024 * 1024
        or fields[6:9] != (HEADER_BYTES, 0, len(data) - HEADER_BYTES)
        or fields[10:12] != (0, SECTOR_BYTES)
        or fields[13:] != (0, 0, 0)
    ):
        raise ValueError("Expected a standalone full compressed T5 UG image")
    sdk_sectors = (fields[8] + 28 + SECTOR_BYTES - 1) // SECTOR_BYTES
    sectors = (len(data) + SECTOR_BYTES - 1) // SECTOR_BYTES
    if sdk_sectors != sectors:
        raise ValueError("Image crosses the staging boundary of the T5 SDK. Use the QIO package")

    if url is not None:
        parsed = urlsplit(url)
        if (
            len(url) < 8 or len(url) >= 160 or not url.isascii()
            or any(ord(ch) <= 32 or ord(ch) == 127 for ch in url)
            or parsed.scheme != "http" or not parsed.hostname
            or parsed.username or parsed.password or parsed.fragment
            or len(parsed.hostname) >= 64 or len(parsed.netloc) >= 76
            or not parsed.path.startswith("/")
        ):
            raise ValueError("Use an absolute LAN HTTP URL with a file path")
        if parsed.port is not None and parsed.port == 0:
            raise ValueError("Use a nonzero HTTP port")

    output.mkdir(parents=True, exist_ok=True)
    if url is None:
        (output / "firmware.ug").write_bytes(data)
    manifest = f"TANK-UG1 {board} {len(data)} {hashlib.sha256(data).hexdigest()}"
    if url is not None:
        manifest += f" {url}"
    (output / "firmware.txt").write_text(manifest + "\n", encoding="ascii")
    print(f"{board} -> {output / 'firmware.txt'}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--url", help="LAN HTTP URL serving the UG file")
    args = parser.parse_args()
    try:
        package(args.image, args.output, args.url)
    except (ValueError, OSError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
