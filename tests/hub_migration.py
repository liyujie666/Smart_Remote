"""Exercise the real Linux executable on loopback using only throwaway data."""
import contextlib
import hashlib
import hmac
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import time

PROGRAM = Path(sys.argv[1]).resolve()
LOOP = "127.0.0.1"
os.environ.pop("SMART_REMOTE_RELAY_KEY", None)


def command(*args, success=True):
    run = subprocess.run([PROGRAM, *args], capture_output=True, text=True, timeout=10)
    assert (run.returncode == 0) == success and run.returncode >= 0, run
    return run.stdout


@contextlib.contextmanager
def hub(folder, *args):
    with socket.socket() as signal, socket.socket() as relay:
        signal.bind((LOOP, 0))
        relay.bind((LOOP, 0))
        port, relay_port = signal.getsockname()[1], relay.getsockname()[1]
    log = folder / "startup.log"
    with log.open("w") as output:
        proc = subprocess.Popen([PROGRAM, "--hub", "--data", folder, "--bind", LOOP,
                                 "--signal-port", str(port), "--port", str(relay_port), *args],
                                stdout=output, stderr=output)
        try:
            deadline = time.monotonic() + 10
            while True:
                text = log.read_text()
                pin = re.search(r"^([0-9a-f]{64})$", text, re.M)
                if pin:
                    break
                assert proc.poll() is None and time.monotonic() < deadline, text
                time.sleep(0.05)
            yield port, relay_port, pin[1]
        finally:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
                raise
    assert proc.returncode == 0, log.read_text()
    assert not (folder / "accounts.json.lock").exists()


def request(name):
    return dict(op="login", user="migration", password=secrets.token_hex(16),
                name=name, installation=secrets.token_hex(32), token=secrets.token_hex(32),
                pub=secrets.token_hex(32), create=True)


@contextlib.contextmanager
def client(port, pin):
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_3
    ctx.check_hostname = False
    ctx.verify_mode = ssl.CERT_NONE
    with socket.create_connection((LOOP, port), 5) as conn, ctx.wrap_socket(conn) as tls:
        assert hashlib.sha256(tls.getpeercert(binary_form=True)).hexdigest() == pin
        with tls.makefile("rwb", buffering=0) as stream:
            yield stream


def exchange(stream, msg):
    stream.write(json.dumps(msg).encode() + b"\n")
    return json.loads(stream.readline())


def receive(sock, count):
    data = bytearray()
    while len(data) < count:
        chunk = sock.recv(count - len(data))
        assert chunk, "unexpected end of relay stream"
        data.extend(chunk)
    return bytes(data)


def test_fallback(a, b, sid, signal_port, relay_port):
    # Use both listeners of the actual process. The Qt tests exercise the
    # encrypted desktop protocol, here the relay carries opaque random bytes.
    for stream in [a, b]:
        assert json.loads(stream.readline())["op"] == "devices"
    punch = exchange(b, dict(op="next", stage="lan", sid=sid))
    assert punch["op"] == "punch" and json.loads(a.readline()) == punch
    key = bytes.fromhex(punch["key"])

    def tag(blob):
        return hmac.digest(key, blob, "sha256")[:16]

    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as host_udp, \
            socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as viewer_udp:
        for udp in [host_udp, viewer_udp]:
            udp.settimeout(3)
            udp.connect((LOOP, signal_port))
        # First registration has no partner. The next two receive peer endpoints.
        for udp, other, role in [(host_udp, None, 1), (viewer_udp, host_udp, 0),
                                 (host_udp, viewer_udp, 1)]:
            prefix = b"SRP1" + tag(b"SmartRemote/punch/1/id") + bytes([role])
            packet = prefix + b"R" + bytes(8)
            udp.send(packet + tag(packet))
            if other:
                reply = udp.recv(128)
                address = socket.inet_aton(LOOP) + struct.pack("!H", other.getsockname()[1])
                assert reply[:-16] == prefix + b"E" + bytes(8) + address
                assert reply[-16:] == tag(reply[:-16])

    offer = exchange(b, dict(op="next", stage="p2p", sid=sid))
    ticket = json.loads(a.readline())
    assert offer["op"] == "relay" and offer["port"] == relay_port and "key" not in offer
    assert ticket["room"] == offer["room"]
    room = bytes.fromhex(offer["room"])
    with socket.create_connection((LOOP, relay_port), 4) as host, \
            socket.create_connection((LOOP, relay_port), 4) as viewer:
        challenge = receive(host, 32)
        header = b"SR2/H" + room
        host.sendall(header + hmac.digest(bytes.fromhex(ticket["key"]), challenge + header, "sha256"))
        assert host.recv(1) == b"W"
        receive(viewer, 32)
        viewer.sendall(b"SR2/V" + room + bytes(32))
        assert host.recv(1) == b"S"
        host.sendall(b"R")
        assert viewer.recv(1) == b"S"
        for src, dst in [(host, viewer), (viewer, host)]:
            payload = secrets.token_bytes(32768)
            src.sendall(payload)
            assert receive(dst, len(payload)) == payload


def test(tmp):
    old, new = tmp / "old", tmp / "new"
    old.mkdir()
    new.mkdir()
    dummy = "a" * 64
    command("--hub", "--data", new, "--require-pin", dummy, success=False)
    assert not list(new.iterdir())
    first, second = request("lab"), request("home")
    second.update(password=first["password"], create=False)
    with hub(old, "--register-local") as (port, _, pin):
        with client(port, pin) as a, client(port, pin) as b:
            previous = [exchange(a, first), exchange(b, second)]
            assert all(x["op"] == "welcome" and len(x["number"]) == 9 for x in previous)
            assert previous[0]["number"] != previous[1]["number"]
    for name in ["identity.pem", "accounts.sqlite3"]:
        assert not (old / name).stat().st_mode & 0o077
        shutil.copy2(old / name, new)
    args = ["--data", new, "--require-pin", pin]
    before = (new / "accounts.sqlite3").read_bytes()
    assert "accounts=1 bindings=2" in command("--verify-data", *args)
    command("--verify-data", "--data", new, "--require-pin", dummy, success=False)
    command("--hub", "--data", new, "--require-pin", dummy, success=False)
    assert (new / "accounts.sqlite3").read_bytes() == before
    with hub(new, "--require-pin", pin) as (port, relay, actual_pin):
        assert pin == actual_pin
        command("--verify-data", *args, success=False)  # live database lock
        with client(port, pin) as c:
            assert exchange(c, request("uninvited"))["op"] == "fatal"
        first["create"] = False
        with client(port, pin) as a, client(port, pin) as b:
            for current, old_reply in zip([exchange(a, first), exchange(b, second)], previous):
                assert current["op"] == "welcome" and current["updatePort"] == relay
                assert current["number"] == old_reply["number"] and current["id"] == old_reply["id"]
            assert len(json.loads(a.readline())["list"]) == 2
            assert all(row["online"] for row in json.loads(a.readline())["list"])
            assert json.loads(b.readline())["op"] == "devices"
            offer = exchange(a, dict(op="offer", enabled=True))
            assert offer["op"] == "code" and len(offer["code"]) == 6
            begin = exchange(b, dict(op="assist", code=offer["code"], number=previous[0]["number"]))
            assert begin["op"] == "begin" and begin["assist"]
            assert json.loads(a.readline())["sid"] == begin["sid"]
            test_fallback(a, b, begin["sid"], port, relay)
    (new / "accounts.sqlite3").unlink()
    command("--hub", *args, success=False)
    assert not (new / "accounts.sqlite3").exists()
    (new / "accounts.sqlite3").write_bytes(b"not a database")
    command("--verify-data", *args, success=False)
    command("--hub", *args, success=False)
    (new / "identity.pem").unlink()
    command("--verify-data", *args, success=False)
    assert not (new / "identity.pem").exists()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        test(Path(directory))
    print("Migration, device IDs, login policy, assistance, UDP rendezvous and TCP relay passed.")
