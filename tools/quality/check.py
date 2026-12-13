#!/usr/bin/env python3
"""Run checks on AirRounds code; SDKs and vendored skills are not lint targets."""

import argparse
import concurrent.futures
import functools
import json
import os
from pathlib import Path
import resource
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "build" / "quality"
# The UI emulator links the Flipper app and has its own runner; every other
# tests/<folder>/*_test.cpp is a host test.
EMULATOR_TEST = ROOT / "tests/flipper/ui_emulator_test.cpp"
SOURCES = sorted(source for source in (ROOT / "tests").glob("*/*_test.cpp")
                 if source != EMULATOR_TEST)
INCLUDES = [f"-I{ROOT / 'firmware/esp32' / folder}" for folder in ("storage", "session", "uart")]
# flipper_client_test drives the Flipper SessionClient, which includes <storage/storage.h>. On the
# host the stub under tests/flipper stands in for the Flipper SDK's storage API.
INCLUDES.append(f"-I{ROOT / 'tests/flipper'}")
FLAGS = ["-std=c++11", "-Wall", "-Wextra", "-Werror", "-pedantic", "-Wconversion",
         "-Wsign-conversion", "-Wshadow", "-pthread", *INCLUDES]
# serial_readback_test interposes close() through dlsym; glibc before 2.34 keeps it in libdl.
LINK = ["-ldl"] if sys.platform.startswith("linux") else []
# The analyzer runs here only. .clang-tidy leaves out clang-analyzer-*, so each file is analysed
# once. The packages below add every checker that clang-analyzer-* enabled beyond the defaults.
ANALYZER = ["--analyze", "-Xanalyzer", "-analyzer-werror",
            "-Xanalyzer", "-analyzer-checker=fuchsia,nullability,optin,osx,security,webkit",
            "-Xanalyzer", "-analyzer-disable-checker=optin.performance.Padding"]


def job_count():
    """The most commands the gate runs at once: AIRROUNDS_JOBS, or one per CPU core."""
    value = os.environ.get("AIRROUNDS_JOBS")
    if not value:
        return os.cpu_count() or 1
    try:
        count = int(value)
    except ValueError:
        count = 0
    if count < 1:
        raise SystemExit(f"AIRROUNDS_JOBS must be a positive integer, not {value!r}")
    return count


SLOTS = threading.BoundedSemaphore(job_count())
OUTPUT = threading.Lock()
# Set on the first failure; every command that has not started yet is then skipped.
FAILED = threading.Event()


def tool(name):
    variable = "CXX" if name == "clang++" else name.upper().replace("-", "_")
    override = os.environ.get(variable)
    if override:
        return override
    # Homebrew LLVM is keg-only. LLVM_BIN also supports custom/Linux installs.
    for directory in (os.environ.get("LLVM_BIN", ""), "/opt/homebrew/opt/llvm/bin",
                      "/usr/local/opt/llvm/bin"):
        candidate = Path(directory) / name
        if directory and candidate.is_file():
            return str(candidate)
    found = shutil.which(name)
    if not found:
        raise SystemExit(f"Missing {name}; see docs/quality.md")
    return found


# Every command the gate starts runs under these limits. The kernel enforces them, so a test that
# loops or writes without end dies even after the gate exits and leaves it orphaned.
TIMEOUT_SECONDS = 180
CPU_SECONDS = 300
FILE_BYTES = 1 << 30
# Every guard owns a directory; a guard started below another one puts its directory inside the
# enclosing one. Each child creates a file named after its process group in its guard's directory
# before it runs. A guard ending for any reason kills every group in its subtree, so a guard that
# had to kill an inner guard still reaches the inner guard's children.
GROUPS_ENV = "AIRROUNDS_GUARD_DIR"
STOP_SIGNALS = (signal.SIGINT, signal.SIGTERM, signal.SIGHUP, signal.SIGQUIT)
KILL_ROUNDS = 20
# A stopped command gets this long after SIGTERM to remove its temporary files.
GRACE_SECONDS = 2


def capped(limit, soft):
    """Lower a limit to `soft`; never ask for more than the inherited hard limit allows."""
    current_soft, hard = resource.getrlimit(limit)
    if hard != resource.RLIM_INFINITY:
        soft = min(soft, hard)
    if current_soft != resource.RLIM_INFINITY:
        soft = min(soft, current_soft)
    resource.setrlimit(limit, (soft, hard))


def limit_child():
    capped(resource.RLIMIT_CPU, CPU_SECONDS)
    capped(resource.RLIMIT_FSIZE, FILE_BYTES)


class Stopped(BaseException):
    """A stop signal arrived; the guard kills its children and the gate exits."""


def stopper():
    """A handler that raises once. CPython can run a second, already caught signal inside the
    guard's cleanup; raising again there would cut the cleanup short."""
    caught = []

    def stop(number, _frame):
        if not caught:
            caught.append(number)
            raise Stopped(number)

    return stop


def signal_groups(groups, number):
    for group in groups:
        try:
            os.killpg(group, number)
        except (ProcessLookupError, PermissionError):
            pass


def registered(directory):
    """Every process group registered in a guard directory and the directories below it."""
    groups = set()
    for _root, _directories, files in os.walk(directory):
        groups.update(int(name) for name in files if name.isdigit())
    return groups


def kill_subtree(directory):
    """Kill every group in the subtree until no new group appears, then remove the subtree."""
    killed = set()
    for _ in range(KILL_ROUNDS):
        groups = registered(directory)
        if groups <= killed:
            break
        signal_groups(groups - killed, signal.SIGKILL)
        killed |= groups
        # A guard killed in the middle of a start leaves a child that registers a moment later.
        time.sleep(0.05)
    shutil.rmtree(directory, ignore_errors=True)


def start_child(directory, mask):
    """Runs in the child before exec: register the new group, then apply the limits."""

    def prepare():
        # Creating the file fails once the guard has removed its directory, so a child that
        # starts after its guard finished exits here instead of running unguarded.
        descriptor = os.open(os.path.join(directory, str(os.getpid())),
                             os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        os.close(descriptor)
        limit_child()
        signal.pthread_sigmask(signal.SIG_SETMASK, mask)

    return prepare


def stop_process(process, stopped):
    """End the command's own group: SIGTERM first when the gate is stopping, then SIGKILL."""
    if stopped and process.poll() is None:
        signal_groups([process.pid], signal.SIGTERM)
        try:
            process.wait(timeout=GRACE_SECONDS)
        except subprocess.TimeoutExpired:
            pass
    signal_groups([process.pid], signal.SIGKILL)
    process.wait()


def guarded(command, timeout=TIMEOUT_SECONDS, **kwargs):
    """Run a command under the limits; on any exit, kill its process group and every group below."""
    environment = kwargs.pop("env", None)
    environment = dict(os.environ if environment is None else environment)
    enclosing = os.environ.get(GROUPS_ENV)
    main_thread = threading.current_thread() is threading.main_thread()
    # Stop signals wait while the guard starts or cleans up, so a second signal cannot cut a
    # cleanup short. They arrive only while the command runs.
    mask = signal.pthread_sigmask(signal.SIG_BLOCK, STOP_SIGNALS) if main_thread else set()
    handlers = {}
    process = None
    directory = None
    stopped = False
    try:
        parent = enclosing if enclosing and os.path.isdir(enclosing) else None
        directory = tempfile.mkdtemp(prefix="airrounds-guard-", dir=parent)
        environment[GROUPS_ENV] = directory
        if main_thread:
            # A signal the caller ignores, as `nohup` ignores SIGHUP, stays ignored.
            stop = stopper()
            handlers = {number: signal.signal(number, stop) for number in STOP_SIGNALS
                        if signal.getsignal(number) not in (signal.SIG_IGN, None)}
        process = subprocess.Popen(command, cwd=ROOT, start_new_session=True,
                                   preexec_fn=start_child(directory, mask), env=environment,
                                   **kwargs)
        if main_thread:
            signal.pthread_sigmask(signal.SIG_SETMASK, mask)
        stdout, stderr = process.communicate(timeout=timeout)
        return subprocess.CompletedProcess(command, process.returncode, stdout, stderr)
    except BaseException:
        stopped = True
        raise
    finally:
        if main_thread:
            signal.pthread_sigmask(signal.SIG_BLOCK, STOP_SIGNALS)
        # A finished command can leave background children; a stopped one leaves its whole tree.
        if process is not None:
            stop_process(process, stopped)
            try:
                os.unlink(os.path.join(directory, str(process.pid)))
            except OSError:
                pass
        if directory:
            kill_subtree(directory)
        for number, handler in handlers.items():
            signal.signal(number, handler)
        if main_thread:
            # A stop signal that waited now reaches the caller's own handler.
            signal.pthread_sigmask(signal.SIG_SETMASK, mask)


class Cancelled(Exception):
    """Another command failed first, so the gate skips this one."""


# The gate prints at most this much of one command's output: the end, where the errors are.
OUTPUT_TAIL = 1 << 20
STATE = threading.Lock()
# The first real failure of the gate run. gate() raises it, whichever check ends first.
FIRST_FAILURE = []
# The stop signal that gate() caught. The handler only records it, because an exception raised
# at a random point inside concurrent.futures can leave a lock held; parallel() acts on it.
STOP = threading.Event()
STOP_SIGNAL = []
# The guard directory of the running gate.
GATE_DIRECTORY = []


def fail(error):
    """Record the first real failure and make every command that has not started skip."""
    with STATE:
        if not FIRST_FAILURE and not isinstance(error, Cancelled):
            FIRST_FAILURE.append(error)
    FAILED.set()


def tail(output):
    """The end of a command's output file as text that ends with a newline."""
    size = output.seek(0, os.SEEK_END)
    output.seek(max(0, size - OUTPUT_TAIL))
    text = output.read().decode(errors="replace")
    if size > OUTPUT_TAIL:
        text = f"[{size - OUTPUT_TAIL} bytes of output cut]\n" + text
    if text and not text.endswith("\n"):
        text += "\n"
    return text


def execute(command, note="", show_output=True, **kwargs):
    """Run a command in a job slot, print it, and return its result and the end of its output."""
    command = [str(arg) for arg in command]
    # A file, not a pipe: a background child that keeps a pipe open would hold the gate until the
    # timeout. The output prints in one piece after the command, so parallel commands do not mix.
    with SLOTS, tempfile.TemporaryFile() as output:
        if FAILED.is_set():
            raise Cancelled(shlex.join(command))
        try:
            result = guarded(command, stdout=output, stderr=subprocess.STDOUT, **kwargs)
        except subprocess.TimeoutExpired as error:
            fail(error)
            raise
        finally:
            text = tail(output)
            with OUTPUT:
                print("+ " + shlex.join(command) + (f"  # {note}" if note else ""), flush=True)
                if show_output:
                    print(text, end="", flush=True)
    return result, text


def run(command, **kwargs):
    result, _text = execute(command, **kwargs)
    if result.returncode != 0:
        error = subprocess.CalledProcessError(result.returncode, result.args)
        fail(error)
        raise error


def stop_all(futures, directory):
    """End every command below the gate and wait for the jobs. Each process group gets SIGTERM
    when it first appears, and SIGKILL once it has had GRACE_SECONDS to exit."""
    warned = {}
    pending = set(futures)
    while pending:
        now = time.monotonic()
        groups = registered(directory)
        fresh = groups - warned.keys()
        signal_groups(fresh, signal.SIGTERM)
        warned.update(dict.fromkeys(fresh, now))
        signal_groups([group for group in groups if now - warned[group] >= GRACE_SECONDS],
                      signal.SIGKILL)
        _done, pending = concurrent.futures.wait(pending, timeout=0.05)


def parallel(jobs):
    """Call every job at once and raise a failure once all jobs have ended."""
    jobs = list(jobs)
    pool = concurrent.futures.ThreadPoolExecutor(max_workers=max(1, len(jobs)))
    failure = None
    try:
        pending = {pool.submit(job) for job in jobs}
        while pending:
            done, pending = concurrent.futures.wait(
                pending, timeout=0.1, return_when=concurrent.futures.FIRST_COMPLETED)
            for future in done:
                error = future.exception()
                if error is not None:
                    fail(error)
                    if failure is None or isinstance(failure, Cancelled):
                        failure = error
            # Only the main thread acts on a stop; it ends the commands of every thread.
            if STOP.is_set() and GATE_DIRECTORY and \
                    threading.current_thread() is threading.main_thread():
                stop_all(pending, GATE_DIRECTORY[0])
                raise Stopped(STOP_SIGNAL[0])
    finally:
        pool.shutdown(wait=True, cancel_futures=True)
    if failure is not None:
        raise failure


ASAN_OPTIONS = "halt_on_error=1:detect_leaks=1"
LEAK_CANARY = "#include <cstdlib>\nint main() { void* volatile p = std::malloc(64); p = 0; }\n"


def leak_canary(directory, flags, environment):
    # A toolchain without LeakSanitizer would let every leak pass, so prove it reports one.
    source = directory / "leak_canary.cpp"
    binary = directory / "leak_canary"
    source.write_text(LEAK_CANARY)
    run([tool("clang++"), *flags, source, "-o", binary])
    result, text = execute([binary], note="expect a reported leak", show_output=False,
                           timeout=60, env=environment)
    if result.returncode == 0 or "LeakSanitizer: detected memory leaks" not in text:
        print(text, end="", flush=True)
        raise SystemExit("LeakSanitizer did not report the canary leak; see docs/quality.md")


def node_tests():
    scripts = sorted(path for folder in ("docs", "tests") for path in (ROOT / folder).rglob("*.test.cjs"))
    if not scripts:
        raise SystemExit("No Node tests found")
    return scripts


def unreachable_tests():
    """Return test files that the gate would not run."""
    missing = [path for path in (ROOT / "tests").rglob("*_test.cpp")
               if path not in SOURCES and path != EMULATOR_TEST]
    # unittest discovery skips a folder without __init__.py and its test modules.
    for path in (ROOT / "tests").rglob("test_*.py"):
        folder = path.parent
        while folder != ROOT and (folder / "__init__.py").is_file():
            folder = folder.parent
        if folder != ROOT:
            missing.append(path)
    return sorted(missing)


def database():
    BUILD.mkdir(parents=True, exist_ok=True)
    commands = [{"directory": str(ROOT), "file": str(source),
                 "arguments": [tool("clang++"), *FLAGS, "-c", str(source)]}
                for source in SOURCES]
    (BUILD / "compile_commands.json").write_text(json.dumps(commands, indent=2) + "\n")


def tests(mode):
    directory = BUILD / mode
    directory.mkdir(parents=True, exist_ok=True)
    flags = ["-O1", "-g", "-fno-omit-frame-pointer"]
    if mode == "asan":
        flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
    elif mode == "tsan":
        flags += ["-fsanitize=thread"]
    environment = os.environ.copy()
    if mode == "asan":
        # LeakSanitizer is off by default on macOS; enable it explicitly.
        environment["ASAN_OPTIONS"] = ASAN_OPTIONS
        environment["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
        leak_canary(directory, flags, environment)
    elif mode == "tsan":
        environment["TSAN_OPTIONS"] = "halt_on_error=1"
    captures = {
        "pcap_capture_test": ("first.pcap", []),
        "passive_session_test": ("passive.pcap", ["--bssid", "02:00:00:00:00:01"]),
        "capture_mode_test": ("eapol.pcap", ["--eapol", "--bssid", "02:00:00:00:00:01"]),
    }

    def host_test(source):
        binary = directory / source.stem
        run([tool("clang++"), *FLAGS, *flags, source, "-o", binary, *LINK])
        # Each execution needs new filenames for the exclusive-create tests.
        with tempfile.TemporaryDirectory(prefix="airrounds-test-") as temporary:
            run([binary, temporary], env=environment)
            if mode == "test" and source.stem in captures:
                filename, options = captures[source.stem]
                capture = Path(temporary) / filename
                run([tool("tcpdump"), "-nn", "-e", "-r", capture])
                run([sys.executable, ROOT / "tools/mac/check_pcap.py", capture,
                     "--receipt", Path(temporary) / (filename + ".ok"), *options])

    jobs = [functools.partial(host_test, source) for source in SOURCES]
    if mode == "test":
        # Discovery only enters packages; Python 3.12+ fails when it finds no tests.
        jobs.append(functools.partial(run, [sys.executable, "-m", "unittest", "discover",
                                            "-s", "tests", "-t", ".", "-p", "test_*.py"]))
        jobs += [functools.partial(run, [tool("node"), "--test", script])
                 for script in node_tests()]
        jobs.append(functools.partial(
            run, [sys.executable, ROOT / "tests/flipper/run_ui_emulator.py"],
            env=dict(environment, CXX=tool("clang++"), ASAN_OPTIONS=ASAN_OPTIONS)))
    parallel(jobs)


def formatting(fix=False):
    # flipper/shared holds generated vendored headers; the drift check owns them, and clang-format
    # would reorder their flattened includes, so leave them out of the formatting set.
    sources = sorted(path for folder in ("firmware", "flipper", "tests")
                     for path in (ROOT / folder).rglob("*")
                     if path.suffix in (".c", ".cpp", ".h", ".ino")
                     and not {"build", "dist", ".ufbt"}.intersection(path.relative_to(ROOT).parts)
                     and path.relative_to(ROOT).parts[:2] != ("flipper", "shared"))
    if not sources:
        raise SystemExit("No C/C++ sources found for formatting")
    run([tool("clang-format"), *(["-i"] if fix else ["--dry-run", "--Werror"]), *sources])


def tidy():
    database()
    parallel(functools.partial(run, [tool("clang-tidy"), "-p", BUILD, source])
             for source in SOURCES)


def cppcheck():
    # unix32 models ESP32/Flipper integer widths, not either board's peripherals.
    parallel(functools.partial(
        run, [tool("cppcheck"), "--std=c++11", f"--platform={platform}",
             "--enable=warning,style,performance,portability,missingInclude", "--error-exitcode=1",
             "--inline-suppr", "--suppress=missingIncludeSystem",
             # The host tests run their asserts (they undefine NDEBUG), so an assert on a
             # side-effecting call is deliberate, and an assert on a constant input is the check.
             "--suppress=assertWithSideEffect", "--suppress=knownConditionTrueFalse",
             # Cppcheck findings vary by release; the gate was tuned on 2.22.0. An older runner adds
             # false positives the tuned release does not: a non-reentrant readdir in a
             # single-threaded test directory scan, and a container bound and a descriptor leak it
             # cannot track through a test's file-descriptor reuse. unmatchedSuppression keeps these
             # harmless on 2.22.0, where the findings do not fire.
             "--suppress=unmatchedSuppression", "--suppress=readdirCalled",
             "--suppress=containerOutOfBounds:*/tests/storage/pcap_capture_test.cpp",
             "--suppress=resourceLeak:*/tests/storage/sd_writer_test.cpp",
             "--library=posix", *defines, *INCLUDES, *SOURCES])
        for platform, defines in (("native", []), ("unix32", ["-DARDUINO_ARCH_ESP32"])))


def analyze():
    BUILD.mkdir(parents=True, exist_ok=True)
    parallel(functools.partial(run, [tool("clang++"), *FLAGS, *ANALYZER, source,
                                     "-o", BUILD / (source.stem + ".plist")])
             for source in SOURCES)


def vendored():
    # The catalog builds flipper/ in isolation, so the shared protocol headers are vendored into
    # flipper/shared/. Fail if that copy has drifted from the firmware source of truth.
    run([sys.executable, ROOT / "tools/ci/vendor_flipper_shared.py", "--check"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("check", choices=("all", "format", "format-check", "test", "asan",
                                          "tsan", "tidy", "cppcheck", "analyze", "vendored"))
    selected = parser.parse_args().check
    if not SOURCES:
        raise SystemExit("No host tests found")
    skipped = unreachable_tests()
    if skipped:
        raise SystemExit("The gate would skip these tests: " +
                         ", ".join(str(path.relative_to(ROOT)) for path in skipped))
    checks = {"format": lambda: formatting(True), "format-check": formatting,
              "test": lambda: tests("test"), "asan": lambda: tests("asan"),
              "tsan": lambda: tests("tsan"), "tidy": tidy,
              "cppcheck": cppcheck, "analyze": analyze, "vendored": vendored}
    # Run the vendored drift check first under "all": a stale flipper/shared/ would otherwise make
    # the ui_emulator in "test" fail with a confusing redefinition instead of a clear drift message.
    # The other checks share no output and run at once.
    stages = ([["vendored"], ["format-check", "test", "asan", "tsan", "tidy", "cppcheck",
                              "analyze"]] if selected == "all" else [[selected]])
    gate(functools.partial(parallel, [checks[name] for name in names]) for names in stages)


def gate(stages):
    """Run the stages in order under one guard directory, so a stop signal reaches every command."""
    # As in guarded(), stop signals wait while the gate sets up or cleans up. The worker threads
    # start after the unblock, so they do not inherit the block.
    mask = signal.pthread_sigmask(signal.SIG_BLOCK, STOP_SIGNALS)
    FAILED.clear()
    STOP.clear()
    del FIRST_FAILURE[:], STOP_SIGNAL[:]
    enclosing = os.environ.get(GROUPS_ENV)
    parent = enclosing if enclosing and os.path.isdir(enclosing) else None
    directory = tempfile.mkdtemp(prefix="airrounds-guard-", dir=parent)
    os.environ[GROUPS_ENV] = directory
    GATE_DIRECTORY[:] = [directory]

    def note_stop(number, _frame):
        # A second stop signal changes nothing: the gate is already stopping.
        if not STOP.is_set():
            STOP_SIGNAL[:] = [number]
            FAILED.set()
            STOP.set()

    handlers = {number: signal.signal(number, note_stop) for number in STOP_SIGNALS
                if signal.getsignal(number) not in (signal.SIG_IGN, None)}
    try:
        signal.pthread_sigmask(signal.SIG_SETMASK, mask)
        try:
            for stage in stages:
                stage()
        except Stopped:
            raise
        except BaseException as error:
            # A stop outranks a failure: commands it ended or skipped fail as a result of it.
            if STOP.is_set():
                raise Stopped(STOP_SIGNAL[0]) from None
            # Report the command that failed first, not the check that happened to end first.
            raise (FIRST_FAILURE[0] if FIRST_FAILURE else error) from None
        if STOP.is_set():
            raise Stopped(STOP_SIGNAL[0])
    finally:
        signal.pthread_sigmask(signal.SIG_BLOCK, STOP_SIGNALS)
        kill_subtree(directory)
        GATE_DIRECTORY.clear()
        if enclosing is None:
            del os.environ[GROUPS_ENV]
        else:
            os.environ[GROUPS_ENV] = enclosing
        for number, handler in handlers.items():
            signal.signal(number, handler)
        # A stop signal that waited now reaches the caller's own handler.
        signal.pthread_sigmask(signal.SIG_SETMASK, mask)


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as error:
        print(f"Failed: {shlex.join(error.cmd)} (exit {error.returncode})", file=sys.stderr)
        raise SystemExit(error.returncode) from None
    except subprocess.TimeoutExpired as error:
        raise SystemExit(f"Check timed out: {error.cmd}") from None
    except Stopped as error:
        raise SystemExit(128 + error.args[0]) from None
