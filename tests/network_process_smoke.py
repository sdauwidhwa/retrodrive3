"""One peer at a time against actual host entry points, including autosave/restart."""
import argparse
import json
import re
from pathlib import Path
import socket
import struct
import subprocess
import time
import uuid

parser = argparse.ArgumentParser()
parser.add_argument("--artifacts-directory", type=Path, default=Path(__file__).resolve().parents[1] / "build/reflection-game/artifacts/RelWithDebInfo")
build = parser.parse_args().artifacts_directory.resolve()
suffix = ".exe" if (build / "server.exe").exists() else ""
identity = subprocess.check_output([str(build / ("server" + suffix)), "--build-id"], cwd=build, text=True).strip()
profile = uuid.uuid4().bytes
cells = 32  # Fixed world-format layout, also checked by the build handshake.
output = build / "test-output/network_process"
output.mkdir(parents=True, exist_ok=True)
# Retained test output should inherit workspace permissions, including across Windows users.
folder = output / f"run_{uuid.uuid4().hex}"
folder.mkdir()


def exact(connection, count):
    data = b""
    while len(data) < count:
        part = connection.recv(count - len(data))
        if not part:
            raise RuntimeError("unexpected disconnect")
        data += part
    return data


def send(connection, payload):
    connection.sendall(struct.pack("<I", len(payload)) + payload)


def receive(connection):
    count = struct.unpack("<I", exact(connection, 4))[0]
    assert 0 < count <= 2 * 1024 * 1024
    return exact(connection, count)


def receive_terrain(connection):
    while True:
        payload = receive(connection)
        if payload[0] not in (10, 11):
            return payload


def handshake(port):
    connection = socket.create_connection(("127.0.0.1", port), timeout=5)
    try:
        send(connection, b"\0" + struct.pack("<IH", 5, len(identity)) + identity.encode() + struct.pack("<I", cells) + profile)
        revisions, player = [], None
        while True:
            payload = receive(connection)
            if payload[0] == 1:
                player = struct.unpack_from("<Q", payload, 1)[0]
                assert payload[17:] == b"\x07"  # Spectator, vessel piloting and RTS enabled.
            elif payload[0] == 4:
                revisions.append(struct.unpack_from("<Q", payload, 1)[0])
            elif payload[0] in (10, 11):
                pass  # Complete authoritative vessel snapshot.
            elif payload[0] == 2:
                assert player
                return connection, player, revisions
            else:
                raise RuntimeError(("unexpected handshake", payload))
    except BaseException:
        connection.close()
        raise


results = []
for binary in ("server", "client"):
    executable = build / (binary + suffix)
    if not executable.exists():
        continue
    slot = folder / binary / "save"
    slot.mkdir(parents=True)

    def start(label):
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            port = probe.getsockname()[1]
        out = open(slot.parent / (label + ".stdout.txt"), "wb")
        err = open(slot.parent / (label + ".stderr.txt"), "wb")
        process = subprocess.Popen(
            [str(executable), "--headless-server", str(port), str(slot), "--path-logs", str(slot.parent / "logs")],
            cwd=build, stdout=out, stderr=err, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        try:
            deadline = time.monotonic() + 10
            while True:
                if process.poll() is not None:
                    raise RuntimeError(("host exited", binary, process.returncode))
                try:
                    connection, player, revisions = handshake(port)
                    return process, connection, player, revisions, out, err
                except (ConnectionRefusedError, TimeoutError):
                    if time.monotonic() > deadline:
                        raise
                    time.sleep(.02)
        except BaseException:
            process.terminate()
            process.wait(timeout=10)
            out.close()
            err.close()
            raise

    process, connection, player, revisions, out, err = start("initial")
    initial_pid = process.pid
    try:
        assert revisions == []
        center = cells * .25 / 2
        # Carve a cavity then add an island: guarantees a surface payload for either base content.
        for sequence, (operation, radius) in enumerate(((1, 1.5), (0, .5)), 1):
            send(connection, struct.pack("<BQBddddBB", 7, sequence, 0, center, center, center, radius, operation, 0))
            seen = set()
            while not {4, 8, 9} <= seen:
                payload = receive(connection)
                seen.add(payload[0])
                if payload[0] == 8:
                    assert payload[9] == 0  # queued
                if payload[0] == 4:
                    assert struct.unpack_from("<Q", payload, 1)[0] == sequence
                if payload[0] == 9:
                    assert payload[33] == 1  # applied
        send(connection, struct.pack("<BBqqq", 5, 0, 0, 0, 0))
        snapshot = receive_terrain(connection)
        assert snapshot[0] == 6 and snapshot[50] == 2
        assert len(snapshot) == 51 + 2 * (cells + 1)**3 + cells**3
        # Header, two CSG records, empty vessel checkpoint, and checksum.
        expected_checkpoint_bytes = 32 + len(identity) + 2 * 34 + 60 + 8
        deadline = time.monotonic() + 5
        while True:
            try:
                if (slot / "terrain.bin").stat().st_size >= expected_checkpoint_bytes:
                    break
            except FileNotFoundError:  # The first autosave may still be pending.
                pass
            assert time.monotonic() < deadline, "autosave did not persist the edits"
            time.sleep(.05)
        # Exercise the same vessel command path in each real host executable, with one client.
        send(connection, struct.pack("<BQBddd", 7, 3, 2, 0, 10, 0))
        vessel_id = None
        spawned_pose = False
        while vessel_id is None or not spawned_pose:
            payload = receive(connection)
            if payload[0] == 9:
                assert payload[33] == 1
                vessel_id = struct.unpack_from("<Q", payload, 43)[0]
                assert vessel_id
            elif payload[0] == 10 and struct.unpack_from("<H", payload, 17)[0]:
                spawned_pose = True
        # Weld a centered engine to the starter frame and wait for its reliable layout.
        send(connection, struct.pack("<BQBQIIIB7d", 7, 4, 5, vessel_id, 1, 0, 1, 1, 0, 0, 1.55, 1, 0, 0, 0))
        while True:
            payload = receive(connection)
            if payload[0] == 11 and struct.unpack_from("<I", payload, 9)[0] == 2:
                break
        send(connection, struct.pack("<BQBQd", 7, 5, 4, vessel_id, 1))
        while True:
            payload = receive(connection)
            if payload[0] == 10 and struct.unpack_from("<H", payload, 17)[0]:
                # Vessel header 19; id+owner+position+rotation = 72 bytes; velocity.z at +88.
                if struct.unpack_from("<d", payload, 107)[0] < 0:
                    break
        # Read the independently specified little-endian save layout, then kill the host.
        # A successful check requires an autosave after construction and after thrust.
        deadline = time.monotonic() + 8
        while True:
            saved = (slot / "terrain.bin").read_bytes()
            world_offset = 32 + len(identity) + 2 * 34
            vessel_offset = world_offset + struct.calcsize("<QQQd3dI")
            if len(saved) >= vessel_offset + 96 and struct.unpack_from("<I", saved, vessel_offset - 4)[0] == 1:
                saved_id, saved_owner, key = struct.unpack_from("<QQ16s", saved, vessel_offset)
                if struct.unpack_from("<3f", saved, vessel_offset + 32 + 24 + 16)[2] < 0:
                    assert (saved_id, saved_owner, key) == (vessel_id, player, profile)
                    break
            assert time.monotonic() < deadline, "host did not autosave the flying vessel"
            time.sleep(.05)
        original_player = player
    finally:
        connection.close()
        process.terminate()
        process.wait(timeout=10)
        out.close()
        err.close()
    process, connection, player, revisions, out, err = start("restored")
    restored_pid = process.pid
    try:
        assert revisions == [1, 2] and player == original_player
        send(connection, struct.pack("<BQBQ", 7, 1, 3, vessel_id))
        while True:
            payload = receive(connection)
            if payload[0] == 9:
                assert payload[33] == 1, "returning player could not control the restored vessel"
                break
        send(connection, struct.pack("<BBqqq", 5, 0, 0, 0, 0))
        assert receive_terrain(connection) == snapshot, "restart changed authoritative chunk data"
        results.append({"host": binary, "chunk_cells": cells, "snapshot_bytes": len(snapshot)})
    finally:
        connection.close()
        process.terminate()
        process.wait(timeout=10)
        out.close()
        err.close()
    log_files = list((slot.parent / "logs").glob("*.log"))
    log_runs = [re.fullmatch(r"process_(\d+)_(\d+)_thread_(\d+)\.log", path.name) for path in log_files]
    assert log_runs and all(log_runs), "log filenames lack a process/run identity"
    assert {initial_pid, restored_pid} <= {int(match[1]) for match in log_runs}, "host restart overwrote an earlier process log"
(folder / "result.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
print("PASS: actual host entry points, fixed-tick commands, surface snapshots, autosave and restart; one peer at a time")
print(folder)
