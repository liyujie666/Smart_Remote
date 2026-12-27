"""Offline Linux tests. Run as a normal user: python3 -B deploy/updates/test_store.py"""

import base64
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import store


def encode(value):
    return json.dumps(value, ensure_ascii=False).encode("utf-8")


def sha(data):
    return hashlib.sha256(data).hexdigest()


class StoreTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.incoming = self.root / "incoming"
        self.incoming.mkdir()
        self.public = self.root / "public/smartremote/releases"
        self.latest = self.public / "latest/download"

    def upload(self, tag="v0.12.5", code=9, change=None, files_change=None):
        manifest, version, names = store.layout(tag)
        payload = {"version": version, "notes": "说明"}
        if manifest == store.WINDOWS:
            payload.update(format="SmartRemote/windows-x64/1", runtime="a" * 64)
        else:
            payload.update(format="SmartRemote/android/1", versionCode=code)
        blobs = {}
        for name, key in names.items():
            data = name.encode() * 3
            blobs[name] = data
            payload[key] = {"size": len(data), "sha256": sha(data)}
        if change:
            change(payload)
        # Synthetic envelopes exercise the storage protocol, not signature trust.
        blobs[manifest] = encode({"payload": base64.b64encode(encode(payload)).decode(),
                                  "signature": base64.b64encode(bytes(384)).decode()})
        files = {name: sha(data) for name, data in blobs.items()}
        if files_change:
            files_change(files)
        inventory = encode({"tag": tag, "files": files})
        digest = sha(inventory)
        folder = self.incoming / digest
        folder.mkdir(exist_ok=True)
        (folder / "inventory.json").write_bytes(inventory)
        for name, data in blobs.items():
            (folder / name).write_bytes(data)
        return tag, digest

    def stage(self, job):
        store.publish("stage", self.root, *job)
        return self.public / "download" / job[0]

    def activate(self, job):
        store.publish("activate", self.root, *job)

    def test_both_platforms_and_retries(self):
        for job, platform in [(self.upload(), store.WINDOWS),
                              (self.upload("android-v0.3.6-m5"), store.ANDROID)]:
            with self.assertRaises(OSError):
                self.activate(job)
            tag = self.stage(job)
            self.assertFalse((self.latest / platform).exists())
            self.assertEqual(os.listdir(str(self.incoming / job[1])), ["inventory.json"])
            self.stage(job)
            self.activate(job)
            self.activate(job)
            self.assertEqual((tag / platform).read_bytes(), (self.latest / platform).read_bytes())
            self.assertEqual((tag / platform).stat().st_mode & 0o777, 0o644)
        self.assertEqual(set(os.listdir(str(self.latest))), {store.WINDOWS, store.ANDROID})
        self.assertFalse(list(self.public.rglob("inventory.json")))
        self.assertFalse(list(self.root.glob(".publish-*")))

    def test_corrupt_inventory_or_payload_never_staged(self):
        job = self.upload()
        directory = self.incoming / job[1]
        (directory / "inventory.json").write_bytes(b"{}")
        with self.assertRaisesRegex(ValueError, "inventory hash"):
            self.stage(job)
        for change in (lambda data: data.update(version="0.1.0"),
                       lambda data: data["setup"].update(size=1),
                       lambda data: data["patch"].update(size=True),
                       lambda data: data["setup"].update(sha256="c" * 64),
                       lambda data: data.update(format="other")):
            with self.assertRaises(ValueError):
                self.stage(self.upload(change=change))
        with self.assertRaises(ValueError):
            self.stage(self.upload(files_change=lambda files: files.update({"../foo": sha(b"x")})))
        with self.assertRaises(ValueError):
            self.stage(self.upload("android-v0.3.6-m5", code=True))
        self.assertFalse((self.public / "download" / job[0]).exists())
        self.assertFalse(list(self.root.glob(".publish-*")))

    def test_untrusted_paths_and_partial_uploads(self):
        job = self.upload()
        folder = self.incoming / job[1]
        for args in [("../v1.0.0", job[1]), ("v0.12.6", job[1]), (job[0], "../digest")]:
            with self.assertRaises(ValueError):
                self.stage(args)
        asset = folder / "SmartRemote-Update-x64.exe"
        missing = self.root / "missing"
        asset.rename(missing)
        with self.assertRaises(ValueError):
            self.stage(job)
        asset.symlink_to(missing)
        with self.assertRaises(OSError):
            self.stage(job)
        asset.unlink()
        asset.write_bytes(bytes(missing.stat().st_size))
        with self.assertRaisesRegex(ValueError, "bad asset"):
            self.stage(job)
        self.assertFalse((self.public / "download" / job[0]).exists())
        self.stage(self.upload())

    def test_release_is_immutable_and_reverified(self):
        job = self.upload()
        folder = self.stage(job)
        original = (folder / store.WINDOWS).read_bytes()
        with self.assertRaisesRegex(ValueError, "manifest hash"):
            self.stage(self.upload(change=lambda data: data.update(notes="other")))
        self.assertEqual((folder / store.WINDOWS).read_bytes(), original)
        (folder / "SmartRemote-Setup-x64.exe").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "truncated asset"):
            self.activate(job)
        self.assertFalse((self.latest / store.WINDOWS).exists())

    def test_downgrade_and_version_code_reuse(self):
        for platform, old, new in [
                (store.WINDOWS, self.upload("v0.9.9"), self.upload("v0.10.0")),
                (store.ANDROID, self.upload("android-v0.4.0", 9),
                 self.upload("android-v0.3.6-m5", 10))]:
            self.stage(old)
            current = self.stage(new)
            self.activate(old)
            self.activate(new)
            with self.assertRaisesRegex(ValueError, "downgrade"):
                self.activate(old)
            self.assertEqual((self.latest / platform).read_bytes(), (current / platform).read_bytes())
            self.assertTrue((self.public / "download" / old[0] / platform).is_file())
        reused = self.upload("android-v0.5.0", 10)
        self.stage(reused)
        with self.assertRaisesRegex(ValueError, "reused version"):
            self.activate(reused)

    def test_failed_atomic_swap_keeps_previous(self):
        old, new = self.upload("v1.0.0"), self.upload("v1.0.1")
        previous = self.stage(old)
        self.activate(old)
        self.stage(new)
        with patch("store.os.replace", side_effect=OSError("swap failed")):
            with self.assertRaisesRegex(OSError, "swap failed"):
                self.activate(new)
        self.assertEqual((self.latest / store.WINDOWS).read_bytes(),
                         (previous / store.WINDOWS).read_bytes())
        self.assertFalse(list(self.root.glob(".publish-*")))
        self.activate(new)

    def test_competing_cli_activations(self):
        jobs = [self.upload("v1.0." + str(i)) for i in range(5)]
        for job in jobs:
            highest = self.stage(job)
        processes = [subprocess.Popen([sys.executable, "-B", store.__file__, "activate",
                                      str(self.root), *job], stdout=subprocess.PIPE,
                                      stderr=subprocess.PIPE) for job in jobs]
        for proc in processes:
            _, err = proc.communicate(timeout=15)
            if proc.returncode:
                self.assertIn(b"refusing downgrade", err)
        self.assertEqual(processes[-1].returncode, 0)
        self.assertEqual((self.latest / store.WINDOWS).read_bytes(),
                         (highest / store.WINDOWS).read_bytes())


if __name__ == "__main__":
    unittest.main()
