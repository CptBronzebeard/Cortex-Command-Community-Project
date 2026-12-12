#!/usr/bin/env python3
"""Checks that recorded input plays back to the same simulation, by recording replays of random input and playing them back.

For each scenario and input seed, the game is run once with random input for the human players, recording the input to a replay
and a trace of determinism checkpoints. Then it is run again playing the replay back, verifying against the trace.
A playback that doesn't match reports the first checkpoint it diverged at, the same way as determinism_test.py.

Run this from the game's working directory. For example:
    python Tools/replay_test.py --exe build/CortexCommand
    python Tools/replay_test.py --exe build/CortexCommand --input-seeds 1 2 3 --updates 5000 --jobs 3
"""

import argparse
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.dont_write_bytecode = True  # Don't leave a __pycache__ in the repository from importing the other test script.
sys.path.insert(0, str(Path(__file__).resolve().parent))
from determinism_test import DEFAULT_ACTIVITIES, run_game, write_test_settings  # noqa: E402


def test_scenario(name, scenario_args, input_seed, options, work_dir):
    """Records a replay of random input, and verifies that playing it back matches. Returns whether it did."""
    file_name = f"{name}_input{input_seed}".replace(" ", "_").replace("/", "_")
    replay = work_dir / (file_name + ".ccreplay")
    trace = work_dir / (file_name + ".trace")
    settings = work_dir / (file_name + ".Settings.ini")
    write_test_settings(settings)

    label = f"{name}, input seed {input_seed}"
    print(f"{label}: recording...", flush=True)
    finished, report = run_game(options.exe, scenario_args, ["-replay-record", str(replay), "-replay-fuzz-input", str(input_seed), "-determinism-record", str(trace)], not options.windowed, settings, options.timeout)
    if not finished:
        print(f"{label}: FAILED while recording.\n{report}", flush=True)
        return False

    print(f"{label}: playing back...", flush=True)
    finished, report = run_game(options.exe, scenario_args, ["-replay-play", str(replay), "-determinism-verify", str(trace)], not options.windowed, settings, options.timeout)
    if not finished:
        print(f"{label}: FAILED, the playback didn't match the recording.\n{report}", flush=True)
        return False

    print(f"{label}: passed", flush=True)
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--exe", default="Cortex Command.exe", help="the game executable to test (default: %(default)s)")
    parser.add_argument("--updates", type=int, default=3000, help="how many sim updates to run each scenario for (default: %(default)s)")
    parser.add_argument("--input-seeds", type=int, nargs="+", default=[1], metavar="SEED", help="the seeds of the random input to record (default: 1)")
    parser.add_argument("--activity", action="append", default=[], nargs=3, metavar=("TYPE", "ACTIVITY", "SCENE"), help="an Activity and Scene to run, can be given several times")
    parser.add_argument("--jobs", type=int, default=1, help="how many scenarios to run at the same time (default: %(default)s)")
    parser.add_argument("--windowed", action="store_true", help="do the runs with the game window, audio and real time pacing, instead of headless")
    parser.add_argument("--work-dir", type=Path, help="where to keep the replays and traces, instead of a temporary directory")
    parser.add_argument("--timeout", type=int, default=1800, help="how many seconds a single run can take before it is given up on (default: %(default)s)")
    options = parser.parse_args()

    activities = [tuple(activity) for activity in options.activity] or DEFAULT_ACTIVITIES
    scenarios = []
    for activity_type, activity, scene in activities:
        for input_seed in options.input_seeds:
            scenario_args = ["-activity", activity_type, activity, scene, "-sim-updates", str(options.updates)]
            scenarios.append((f"{activity} on {scene}", scenario_args, input_seed))

    with tempfile.TemporaryDirectory() as temp_dir:
        work_dir = options.work_dir or Path(temp_dir)
        work_dir.mkdir(parents=True, exist_ok=True)
        with ThreadPoolExecutor(max_workers=options.jobs) as executor:
            results = list(executor.map(lambda scenario: test_scenario(*scenario, options, work_dir), scenarios))

    passed = sum(results)
    print(f"\n{passed} of {len(results)} replays played back the same.")
    sys.exit(0 if passed == len(results) else 1)


if __name__ == "__main__":
    main()
