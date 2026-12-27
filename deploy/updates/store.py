#!/usr/bin/env python3
"""Stage immutable Smart Remote releases and atomically activate one platform.

Linux, Python >= 3.6, run as the publishing user. The publisher verifies the
manifest signature locally and passes the SHA-256 of the inventory over SSH.
This helper checks the exact bytes, layout and version, not the signing key.
"""

import argparse
import base64
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import sys
import tempfile


WINDOWS = "SmartRemote-Windows-x64.json"
ANDROID = "SmartRemote-Android.json"
HASH = re.compile(r"[0-9a-f]{64}")
VERSION = r"(?:0|[1-9][0-9]{0,4})(?:\.(?:0|[1-9][0-9]{0,4})){2}"
ANDROID_VERSION = r"[0-9]{1,5}(?:\.[0-9]{1,5}){2}(?:-[A-Za-z0-9][A-Za-z0-9.-]{0,31})?"
MAX_JSON = 32 * 1024
MAX_ASSET = 256 * 1024 * 1024


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def layout(tag):
    if re.fullmatch("v" + VERSION, tag):
        return WINDOWS, tag[1:], {"SmartRemote-Setup-x64.exe": "setup",
                                   "SmartRemote-Update-x64.exe": "patch"}
    require(re.fullmatch("android-v" + ANDROID_VERSION, tag),
            "invalid release tag")
    version = tag[len("android-v"):]
    return ANDROID, version, {"SmartRemote-Android-" + version + ".apk": "apk"}


def unique_object(pairs):
    obj = dict(pairs)
    require(len(obj) == len(pairs), "duplicate JSON field")
    return obj


def parse(raw):
    obj = json.loads(raw.decode("utf-8-sig"), object_pairs_hook=unique_object)
    require(isinstance(obj, dict), "expected JSON object")
    return obj


def directory(parent, name, create=False):
    path = parent / name
    if create and not path.exists():
        path.mkdir()
        path.chmod(0o755)
    require(stat.S_ISDIR(path.lstat().st_mode), "not a directory: " + str(path))
    return path


def source(path):
    fd = os.open(str(path), os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    if not stat.S_ISREG(os.fstat(fd).st_mode):
        os.close(fd)
        raise ValueError("not a regular file: " + str(path))
    return os.fdopen(fd, "rb")


def read_json(path):
    with source(path) as stream:
        raw = stream.read(MAX_JSON + 1)
    require(len(raw) <= MAX_JSON, "oversized file: " + str(path))
    return raw


def check_manifest(raw, platform):
    envelope = parse(raw)
    signature = base64.b64decode(envelope["signature"], validate=True)
    require(len(signature) == 384, "bad signature length")
    data = parse(base64.b64decode(envelope["payload"], validate=True))
    version = data["version"]
    require(isinstance(version, str), "invalid manifest version")
    notes = data["notes"]
    require(isinstance(notes, str) and len(notes.encode("utf-16-le")) <= 4096,
            "invalid release notes")
    if platform == WINDOWS:
        require(data["format"] == "SmartRemote/windows-x64/1" and
                re.fullmatch(VERSION, version) and HASH.fullmatch(data["runtime"]),
                "bad Windows manifest")
        rank = tuple(map(int, version.split(".")))
    else:
        require(re.fullmatch(ANDROID_VERSION, version), "invalid Android version")
        rank = data["versionCode"]
        require(data["format"] == "SmartRemote/android/1" and
                type(rank) is int and 0 < rank <= 2147483647, "bad Android manifest")
    return data, rank


def check_asset(path, metadata, digest, output=None):
    size = metadata["size"]
    require(type(size) is int and 0 < size <= MAX_ASSET and metadata["sha256"] == digest,
            "bad asset metadata: " + path.name)
    h = hashlib.sha256()
    with source(path) as stream:
        remaining = size
        while remaining:
            chunk = stream.read(min(1024 * 1024, remaining))
            require(chunk, "truncated asset: " + path.name)
            remaining -= len(chunk)
            h.update(chunk)
            if output is not None:
                output.write(chunk)
        require(not stream.read(1) and h.hexdigest() == digest, "bad asset: " + path.name)


def write_public(path, writer):
    with path.open("xb") as stream:
        writer(stream)
        stream.flush()
        os.fchmod(stream.fileno(), 0o644)
        os.fsync(stream.fileno())


def verify(folder, tag, files, copy_to=None):
    platform, version, assets = layout(tag)
    raw = read_json(folder / platform)
    require(hashlib.sha256(raw).hexdigest() == files[platform], "manifest hash mismatch")
    data, rank = check_manifest(raw, platform)
    require(data["version"] == version, "manifest version mismatch")
    for name, key in assets.items():
        if copy_to is None:
            check_asset(folder / name, data[key], files[name])
        else:
            write_public(copy_to / name, lambda out: check_asset(
                folder / name, data[key], files[name], out))
    if copy_to is not None:
        write_public(copy_to / platform, lambda out: out.write(raw))
    return raw, rank


def publish(action, root, tag, digest):
    require(os.geteuid() != 0, "run as the unprivileged publishing user")
    require(action in ("stage", "activate") and HASH.fullmatch(digest), "invalid action or hash")
    platform, _, assets = layout(tag)
    # Lock the stable root inode, including the check and replacement of latest.
    fd = os.open(str(root), os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX)
        incoming = directory(directory(root, "incoming"), digest)
        inventory = read_json(incoming / "inventory.json")
        require(hashlib.sha256(inventory).hexdigest() == digest, "inventory hash mismatch")
        info = parse(inventory)
        files = info["files"]
        require(set(info) == {"tag", "files"} and info["tag"] == tag and
                isinstance(files, dict) and set(files) == set(assets) | {platform} and
                all(HASH.fullmatch(value) for value in files.values()), "bad inventory")
        uploaded = set(os.listdir(str(incoming))) - {"inventory.json"}
        require(uploaded <= set(files), "unexpected upload")
        releases = root
        for part in ("public", "smartremote", "releases"):
            releases = directory(releases, part, True)
        download = directory(releases, "download", True)
        target = download / tag
        with tempfile.TemporaryDirectory(prefix=".publish-", dir=str(root)) as tmp:
            if action == "stage" and not target.exists():
                require(not target.is_symlink() and uploaded == set(files), "incomplete upload")
                # Never expose the uploader's writable files, even on interrupted SCP.
                pending = directory(Path(tmp), "release", True)
                verify(incoming, tag, files, pending)
                pending.rename(target)
            else:
                directory(download, tag)
                require(set(os.listdir(str(target))) == set(files), "unexpected release layout")
                raw, rank = verify(target, tag, files)
                if action == "activate":
                    latest = directory(directory(releases, "latest", True), "download", True)
                    current = latest / platform
                    if current.exists() or current.is_symlink():
                        previous = read_json(current)
                        if previous == raw:
                            return
                        _, old_rank = check_manifest(previous, platform)
                        require(rank > old_rank, "refusing downgrade or reused version")
                    pending = Path(tmp) / platform
                    write_public(pending, lambda out: out.write(raw))
                    os.replace(str(pending), str(current))
        if action == "stage":
            # Keep the private inventory for activation and retries. Never prune public tags.
            for name in uploaded:
                (incoming / name).unlink()
    finally:
        os.close(fd)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("stage", "activate"))
    parser.add_argument("root", type=Path)
    parser.add_argument("tag")
    parser.add_argument("digest")
    args = parser.parse_args()
    try:
        publish(args.action, args.root, args.tag, args.digest)
    except (OSError, KeyError, ValueError, TypeError, RecursionError) as exc:
        sys.exit("store: " + str(exc))
    print(args.action, args.tag, args.digest)


if __name__ == "__main__":
    main()
