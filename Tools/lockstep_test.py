#!/usr/bin/env python3
"""Checks that a lockstep multiplayer game plays out the same on every machine, by running one on this machine.

A host and the machines joining it are run as separate processes connecting over localhost, each playing random input for its own player.
Each records a trace of determinism checkpoints, and the traces all have to match: the game has to play out exactly the same on all of them.
The games also check each other's state while they run, and quit with a failure if one stops matching the host's.

It also checks that a desync gets fixed, by making one machine's simulation diverge on purpose (with CCCP_LOCKSTEP_DESYNC_AT):
the host has to catch it, and the machine has to restart, rejoin, catch up and play the game out to the end,
with its trace then matching the host's all the way through, as it has replayed the whole game.

Run this from the game's working directory. For example:
    python Tools/lockstep_test.py --exe build/CortexCommand
    python Tools/lockstep_test.py --exe build/CortexCommand --players 3 --updates 5000 --activity GAScripted "Decision Day" "Decision Day"
"""

import argparse
import os
import signal
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

sys.dont_write_bytecode = True  # Don't leave a __pycache__ in the repository from importing the other test script.
sys.path.insert(0, str(Path(__file__).resolve().parent))
from determinism_test import DEFAULT_ACTIVITIES, write_test_settings  # noqa: E402


class StderrReader:
    """Reads a process's stderr as it runs, so what it says can be waited for while it's still going."""

    def __init__(self, process):
        self.lines = []
        self.changed = threading.Condition()
        self.thread = threading.Thread(target=self._read, args=(process,), daemon=True)
        self.thread.start()

    def _read(self, process):
        for line in process.stderr:
            with self.changed:
                self.lines.append(line.rstrip("\n"))
                self.changed.notify_all()

    def wait_for(self, prefix, timeout):
        """Waits for a line starting with the prefix, and returns it, or None if there's none in time."""
        deadline = time.monotonic() + timeout
        with self.changed:
            while True:
                for line in self.lines:
                    if line.startswith(prefix):
                        return line
                remaining = deadline - time.monotonic()
                if remaining <= 0 or not self.thread.is_alive():
                    return None
                self.changed.wait(remaining)

    def text(self):
        self.thread.join()
        return "\n".join(self.lines)


def run_game(options, scenario, work_dir, port, desync_player=None, desync_at=None, real_time=False, pause_player=None, pause_at=None, join_by_address=False, rendezvous_server=None):
    """Runs a lockstep game with a process per player. Returns each player's exit code, stderr and trace path.
    With a rendezvous server, the host registers the game with it, and the others join by the game code it gets."""
    activity_type, activity, scene = scenario
    common_args = ["-headless", "-activity", activity_type, activity, scene, "-sim-updates", str(options.updates), "-lockstep-players", str(options.players)]
    processes = []
    game_code = None
    for player in range(options.players):
        settings = work_dir / f"player{player + 1}.Settings.ini"
        write_test_settings(settings)
        trace = work_dir / f"player{player + 1}.trace"
        role_args = ["-lockstep-host", str(port)] if player == 0 else ["-lockstep-join", f"127.0.0.1:{port}"]
        if rendezvous_server and player == 0:
            role_args += ["-lockstep-rendezvous", rendezvous_server]
        args = [options.exe, *common_args, *role_args, "-lockstep-fuzz-input", str(player + 1), "-determinism-record", str(trace)]
        if (join_by_address or rendezvous_server) and player != 0:
            # Only the host's address or game code, and the game asks the host what to start with.
            target_args = ["-lockstep-join-auto", game_code, "-lockstep-rendezvous", rendezvous_server] if rendezvous_server else ["-lockstep-join-auto", f"127.0.0.1:{port}"]
            args = [options.exe, "-headless", "-sim-updates", str(options.updates), *target_args, "-lockstep-fuzz-input", str(player + 1), "-determinism-record", str(trace)]
        environment = {**os.environ, "CCCP_SETTINGSPATH": str(settings)}
        if real_time:
            environment["CCCP_HEADLESS_REAL_TIME"] = "1"

        if player == desync_player:
            environment["CCCP_LOCKSTEP_DESYNC_AT"] = str(desync_at)
        if player == pause_player:
            environment["CCCP_LOCKSTEP_PAUSE_AT"] = pause_at
        process = subprocess.Popen(args, env=environment, stderr=subprocess.PIPE, stdout=subprocess.DEVNULL, text=True)
        reader = StderrReader(process)
        processes.append((process, reader, trace))
        if rendezvous_server and player == 0:
            code_line = reader.wait_for("Lockstep: game code ", 30)
            if not code_line:
                process.kill()
                return [(1, reader.text() + "\nThe host didn't get a game code from the rendezvous server.", trace)]
            game_code = code_line.removeprefix("Lockstep: game code ").rstrip(".")
        # Give the host a moment to start listening before anyone tries to join, and each machine a moment to join before the next, as the host numbers players in the order they join, and the tests count on machine N being player N.
        time.sleep(1 if player == 0 else 0.5)

    results = []
    deadline = time.monotonic() + options.timeout
    for process, reader, trace in processes:
        try:
            process.wait(timeout=max(0, deadline - time.monotonic()))
            note = ""
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
            note = f"\nIt was still going after {options.timeout} seconds."
        lines = [line for line in reader.text().splitlines() if not line.startswith("GLAD")]
        results.append((process.returncode, "\n".join(lines) + note, trace))
    return results


def test_matching(options, scenario, work_dir, port):
    """Runs a game and checks that every machine played it out the same."""
    name = f"{scenario[1]} on {scenario[2]}, {options.players} players"
    print(f"{name}: playing...", flush=True)
    results = run_game(options, scenario, work_dir, port)
    for player, (returncode, stderr, _) in enumerate(results):
        if returncode != 0:
            print(f"{name}: FAILED, player {player + 1}'s game exited with code {returncode}.\n{stderr}", flush=True)
            return False
    host_trace = results[0][2].read_bytes()
    for player, (_, _, trace) in enumerate(results[1:], start=2):
        if trace.read_bytes() != host_trace:
            print(f"{name}: FAILED, player {player}'s game played out differently from the host's, but the games didn't notice.", flush=True)
            return False
    print(f"{name}: passed, all {options.players} machines played it out the same.", flush=True)
    return True


def test_join_by_address(options, scenario, work_dir, port):
    """Joins with only the host's address, as the menu does, and checks the game asks the host what to start with and plays it out the same."""
    name = f"{scenario[1]} on {scenario[2]}, {options.players} players joining by address"
    print(f"{name}: playing...", flush=True)
    results = run_game(options, scenario, work_dir, port, join_by_address=True)
    for player, (returncode, stderr, _) in enumerate(results):
        if returncode != 0:
            print(f"{name}: FAILED, player {player + 1}'s game exited with code {returncode}.\n{stderr}", flush=True)
            return False
    host_trace = results[0][2].read_bytes()
    for player, (_, _, trace) in enumerate(results[1:], start=2):
        if trace.read_bytes() != host_trace:
            print(f"{name}: FAILED, player {player}'s game played out differently from the host's.", flush=True)
            return False
    print(f"{name}: passed, they started the same game from just the address.", flush=True)
    return True


def test_join_by_code(options, scenario, work_dir, port):
    """Hosts with a rendezvous server and joins with only the game code it gives, as the menu does, getting through NATs with the server's help."""
    name = f"{scenario[1]} on {scenario[2]}, {options.players} players joining by game code"
    rendezvous_exe = Path(options.exe).with_name("LockstepRendezvous" + Path(options.exe).suffix)
    if not rendezvous_exe.exists():
        print(f"{name}: skipped, there's no rendezvous server at {rendezvous_exe}.", flush=True)
        return True
    print(f"{name}: playing...", flush=True)
    rendezvous_port = port + 100
    server = subprocess.Popen([str(rendezvous_exe), str(rendezvous_port)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    try:
        if not server.stdout.readline().startswith("Cortex Command lockstep rendezvous server"):
            print(f"{name}: FAILED, the rendezvous server didn't start.", flush=True)
            return False
        results = run_game(options, scenario, work_dir, port, rendezvous_server=f"127.0.0.1:{rendezvous_port}")
    finally:
        server.terminate()
        server.wait()
    for player, (returncode, stderr, _) in enumerate(results):
        if returncode != 0:
            print(f"{name}: FAILED, player {player + 1}'s game exited with code {returncode}.\n{stderr}", flush=True)
            return False
    host_trace = results[0][2].read_bytes()
    for player, (_, _, trace) in enumerate(results[1:], start=2):
        if trace.read_bytes() != host_trace:
            print(f"{name}: FAILED, player {player}'s game played out differently from the host's.", flush=True)
            return False
    print(f"{name}: passed, they got through to the host and started the same game from just the game code.", flush=True)
    return True


def test_desync_recovered(options, scenario, work_dir, port):
    """Makes the last player's machine desync on purpose, and checks that it gets back in sync and the game plays out the same everywhere."""
    desync_at = min(options.updates // 2, 500)
    desynced_player = options.players - 1
    name = f"{scenario[1]} on {scenario[2]}, desync of player {desynced_player + 1} at sim update {desync_at}"
    print(f"{name}: playing...", flush=True)
    # The game runs in real time here, as it would when played, so the restarted machine can catch up with the others while they play on.
    results = run_game(options, scenario, work_dir, port, desync_player=desynced_player, desync_at=desync_at, real_time=True)
    for player, (returncode, stderr, _) in enumerate(results):
        if returncode != 0:
            print(f"{name}: FAILED, player {player + 1}'s game exited with code {returncode}.\n{stderr}", flush=True)
            return False
    host_stderr = results[0][1]
    desynced_stderr = results[desynced_player][1]
    if f"desynced at sim update {desync_at}" not in host_stderr:
        print(f"{name}: FAILED, the host didn't catch the desync.\n{host_stderr}", flush=True)
        return False
    if "restarting to catch up" not in desynced_stderr or "caught up at sim update" not in desynced_stderr:
        print(f"{name}: FAILED, player {desynced_player + 1}'s game didn't restart and catch up.\n{desynced_stderr}", flush=True)
        return False
    host_trace = results[0][2].read_bytes()
    for player, (_, _, trace) in enumerate(results[1:], start=2):
        if trace.read_bytes() != host_trace:
            print(f"{name}: FAILED, player {player}'s game played out differently from the host's after catching up.", flush=True)
            return False
    print(f"{name}: passed, it caught up and played the game out the same as everyone.", flush=True)
    return True


def test_pause_recovered(options, scenario, work_dir, port):
    """Pauses the last player's machine for a while, and checks that the others play on, and it catches up afterwards and plays the game out the same."""
    pause_at = min(options.updates // 3, 400)
    paused_player = options.players - 1
    name = f"{scenario[1]} on {scenario[2]}, player {paused_player + 1} pausing at sim update {pause_at}"
    print(f"{name}: playing...", flush=True)
    results = run_game(options, scenario, work_dir, port, real_time=True, pause_player=paused_player, pause_at=f"{pause_at}:5")
    for player, (returncode, stderr, _) in enumerate(results):
        if returncode != 0:
            print(f"{name}: FAILED, player {player + 1}'s game exited with code {returncode}.\n{stderr}", flush=True)
            return False
    if f"player {paused_player + 1} paused" not in results[0][1] or f"player {paused_player + 1} caught up" not in results[0][1]:
        print(f"{name}: FAILED, the host didn't play on and take the player back.\n{results[0][1]}", flush=True)
        return False
    if "unpaused, catching up" not in results[paused_player][1] or "caught up at sim update" not in results[paused_player][1]:
        print(f"{name}: FAILED, player {paused_player + 1}'s game didn't catch up after unpausing.\n{results[paused_player][1]}", flush=True)
        return False
    host_trace = results[0][2].read_bytes()
    for player, (_, _, trace) in enumerate(results[1:], start=2):
        if trace.read_bytes() != host_trace:
            print(f"{name}: FAILED, player {player}'s game played out differently from the host's.", flush=True)
            return False
    print(f"{name}: passed, the others played on, and it caught up and played the game out the same.", flush=True)
    return True


def test_crash_rejoin(options, scenario, work_dir, port):
    """Kills the last player's machine partway through, starts it again the same way, and checks that it rejoins, catches up, and plays the game out the same."""
    activity_type, activity, scene = scenario
    crashed_player = options.players - 1
    name = f"{activity} on {scene}, player {crashed_player + 1} crashing and starting again"
    print(f"{name}: playing...", flush=True)
    common_args = ["-headless", "-activity", activity_type, activity, scene, "-sim-updates", str(options.updates), "-lockstep-players", str(options.players)]

    def start(player):
        settings = work_dir / f"player{player + 1}.Settings.ini"
        trace = work_dir / f"player{player + 1}.trace"
        role_args = ["-lockstep-host", str(port)] if player == 0 else ["-lockstep-join", f"127.0.0.1:{port}"]
        args = [options.exe, *common_args, *role_args, "-lockstep-fuzz-input", str(player + 1), "-determinism-record", str(trace)]
        environment = {**os.environ, "CCCP_SETTINGSPATH": str(settings), "CCCP_HEADLESS_REAL_TIME": "1"}
        return subprocess.Popen(args, env=environment, stderr=subprocess.PIPE, stdout=subprocess.DEVNULL, text=True), trace

    processes = []
    for player in range(options.players):
        settings = work_dir / f"player{player + 1}.Settings.ini"
        write_test_settings(settings)
        # A token kept from an earlier test isn't this game's.
        Path(str(settings) + ".LockstepRejoinToken.txt").unlink(missing_ok=True)
        processes.append(start(player))
        time.sleep(1 if player == 0 else 0.5)

    # Crash it a while into the game, the hard way, and start it again the same way, which has to get it back in.
    time.sleep(8)
    processes[crashed_player][0].send_signal(signal.SIGKILL)
    processes[crashed_player][0].communicate()
    time.sleep(1)
    processes[crashed_player] = start(crashed_player)

    results = []
    for process, trace in processes:
        try:
            _, stderr = process.communicate(timeout=options.timeout)
        except subprocess.TimeoutExpired:
            process.kill()
            _, stderr = process.communicate()
        results.append((process.returncode, "\n".join(line for line in stderr.splitlines() if not line.startswith("GLAD")), trace))
    for player, (returncode, stderr, _) in enumerate(results):
        if returncode != 0:
            print(f"{name}: FAILED, player {player + 1}'s game exited with code {returncode}.\n{stderr}", flush=True)
            return False
    if "caught up at sim update" not in results[crashed_player][1]:
        print(f"{name}: FAILED, player {crashed_player + 1}'s game didn't rejoin and catch up.\n{results[crashed_player][1]}", flush=True)
        return False
    host_trace = results[0][2].read_bytes()
    for player, (_, _, trace) in enumerate(results[1:], start=2):
        if trace.read_bytes() != host_trace:
            print(f"{name}: FAILED, player {player}'s game played out differently from the host's.", flush=True)
            return False
    print(f"{name}: passed, it rejoined, caught up and played the game out the same.", flush=True)
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--exe", default="Cortex Command.exe", help="the game executable to test (default: %(default)s)")
    parser.add_argument("--players", type=int, default=2, help="how many players, each on a machine of its own (default: %(default)s)")
    parser.add_argument("--updates", type=int, default=3000, help="how many sim updates to run each game for (default: %(default)s)")
    parser.add_argument("--activity", action="append", default=[], nargs=3, metavar=("TYPE", "ACTIVITY", "SCENE"), help="an Activity and Scene to run, can be given several times")
    parser.add_argument("--port", type=int, default=27460, help="the port the host listens on (default: %(default)s)")
    parser.add_argument("--work-dir", type=Path, help="where to keep the traces, instead of a temporary directory")
    parser.add_argument("--timeout", type=int, default=1800, help="how many seconds a single game can take before it is given up on (default: %(default)s)")
    options = parser.parse_args()

    scenarios = [tuple(activity) for activity in options.activity] or DEFAULT_ACTIVITIES
    passed = 0
    total = 0
    with tempfile.TemporaryDirectory() as temp_dir:
        work_dir = options.work_dir or Path(temp_dir)
        work_dir.mkdir(parents=True, exist_ok=True)
        for scenario in scenarios:
            for test in (test_matching, test_join_by_address, test_join_by_code, test_desync_recovered, test_pause_recovered, test_crash_rejoin):
                total += 1
                passed += test(options, scenario, work_dir, options.port)

    print(f"\n{passed} of {total} lockstep tests passed.")
    sys.exit(0 if passed == total else 1)


if __name__ == "__main__":
    main()
