"""Update the water tank controller over the network, or read its status and log.

    python tools/ota.py 192.168.1.50 update
    python tools/ota.py 192.168.1.50 status
    python tools/ota.py 192.168.1.50 log
"""
import argparse
import http.client
import json
import re
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CREDENTIALS = ROOT / "include" / "credentials.h"
FIRMWARE = ROOT / "build" / "esp32-water-tank-idf.bin"

# offset of the ELF SHA-256 in the image: image header, segment header, then its place in esp_app_desc_t
ELF_SHA256_OFFSET = 24 + 8 + 144


def read_token():
    match = re.search(r'^\s*#define\s+OTA_TOKEN\s+"([^"]+)"', CREDENTIALS.read_text(encoding="utf-8"), re.M)
    if not match:
        sys.exit(f"OTA_TOKEN is not defined in {CREDENTIALS}")
    return match[1]


def request(args, method, path, body=None, timeout=10):
    connection = http.client.HTTPConnection(args.host, args.port, timeout=timeout)
    try:
        connection.request(method, path, body=body, headers={"Authorization": f"Bearer {args.token}"})
        response = connection.getresponse()
        data = response.read()
    finally:
        connection.close()
    if response.status != 200:
        sys.exit(f"{response.status} {response.reason}: {data.decode(errors='replace').strip()}")
    return response, data


def get_status(args):
    return json.loads(request(args, "GET", "/status")[1])


def update(args):
    image = Path(args.file).read_bytes()
    if image[:1] != b"\xe9":
        sys.exit(f"{args.file} is not an ESP32 firmware")
    # without this the device could not be updated over the network any more
    if args.token.encode() not in image:
        sys.exit(f"{args.file} has no OTA support or was built with another OTA_TOKEN, rebuild the project")
    new_sha = image[ELF_SHA256_OFFSET:ELF_SHA256_OFFSET + 32].hex()

    status = get_status(args)
    print(f"running: {status['version']} ({status['sha256']}) on {status['partition']}")
    if new_sha.startswith(status["sha256"]):
        sys.exit("this firmware is already running")
    if not status["confirmed"]:
        sys.exit("the running firmware is not confirmed yet, try again in a minute")

    print(f"uploading {len(image) / 1024:.0f} KB...")
    print(request(args, "POST", "/ota", body=image, timeout=60)[1].decode().strip())

    print("waiting for the new firmware to be confirmed, this takes more than a minute...")
    deadline = time.time() + 7 * 60
    while time.time() < deadline:
        time.sleep(3)
        try:
            current = get_status(args)
        except (OSError, http.client.HTTPException):
            continue
        is_new = new_sha.startswith(current["sha256"])
        if is_new and current["confirmed"]:
            print(f"done: {current['version']} ({current['sha256']}) on {current['partition']}")
            return
        if not is_new and current["uptime"] < status["uptime"]:
            sys.exit("FAILED: the device restored the previous firmware")
    sys.exit("FAILED: the device did not confirm the new firmware in time")


def log(args):
    position = 0
    while True:
        try:
            response, data = request(args, "GET", f"/log?from={position}")
            position = int(response.getheader("X-Log-Next"))
            sys.stdout.write(data.decode("utf-8", "replace").replace("\r\n", "\n"))
            sys.stdout.flush()
        except (OSError, http.client.HTTPException) as error:
            print(f"--- no connection: {error}", file=sys.stderr)
        if args.once:
            return
        time.sleep(1)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("host", help="IP address of the device")
    parser.add_argument("command", choices=["update", "status", "log"])
    parser.add_argument("--file", default=FIRMWARE, help="firmware to upload (default: the last build)")
    parser.add_argument("--once", action="store_true", help="print the log once instead of following it")
    parser.add_argument("--port", type=int, default=80)
    args = parser.parse_args()
    args.token = read_token()
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

    try:
        if args.command == "update":
            update(args)
        elif args.command == "status":
            print(json.dumps(get_status(args), indent=2))
        else:
            log(args)
    except KeyboardInterrupt:
        pass
    except OSError as error:
        sys.exit(f"cannot reach {args.host}: {error}")


if __name__ == "__main__":
    main()
