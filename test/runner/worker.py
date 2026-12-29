from __future__ import annotations

import json
import os
import queue
import shutil
import signal
import subprocess
import sys
import threading
from pathlib import Path
from typing import Any, Sequence


class WorkerError(Exception):
    pass


class WorkerTimeoutError(WorkerError):
    def __init__(self, cmd: str, timeout_ms: int, stderr: str) -> None:
        super().__init__(f"Timeout after {timeout_ms}ms on command '{cmd}'")
        self.cmd = cmd
        self.timeout_ms = timeout_ms
        self.stderr = stderr


class WorkerCrashError(WorkerError):
    def __init__(self, cmd: str, returncode: int | None, signal_name: str, stderr: str) -> None:
        super().__init__(f"Worker crashed ({signal_name}) on command '{cmd}'")
        self.cmd = cmd
        self.returncode = returncode
        self.signal_name = signal_name
        self.stderr = stderr


def _find_xmake() -> str:
    found = shutil.which("xmake")
    if found:
        return found

    candidates: list[Path] = []
    if sys.platform == "darwin":
        candidates = [Path("/opt/homebrew/bin/xmake"), Path("/usr/local/bin/xmake")]
    elif sys.platform == "win32":
        home = Path.home()
        candidates.append(home / "scoop" / "shims" / "xmake.exe")
        for env_var in ("LOCALAPPDATA", "ProgramFiles", "ProgramFiles(x86)"):
            base = os.environ.get(env_var)
            if base:
                candidates.append(Path(base) / "xmake" / "xmake.exe")
    else:
        candidates = [
            Path("/usr/local/bin/xmake"),
            Path("/usr/bin/xmake"),
            Path.home() / ".local" / "bin" / "xmake",
        ]

    for candidate in candidates:
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return str(candidate)
    raise RuntimeError("Could not find 'xmake' in PATH or standard install locations")


DEFAULT_MODES: tuple[str, ...] = ("debug", "release")


def query_xmake_target(project_root: Path | None = None) -> tuple[str, Path]:
    xmake = _find_xmake()
    cwd = str(project_root) if project_root else None
    lua = (
        "import('core.project.config'); "
        "import('core.project.project'); "
        "config.load(); "
        "print(config.mode()); "
        "print(project.target('TestWorker'):targetfile())"
    )
    res = subprocess.run(
        [xmake, "l", "-c", lua],
        cwd=cwd,
        capture_output=True,
        text=True,
        check=False,
    )
    if res.returncode != 0:
        raise RuntimeError(f"Failed to query TestWorker path from xmake:\n{res.stderr.strip()}")

    lines = [line.strip() for line in res.stdout.splitlines() if line.strip()]
    if len(lines) < 2:
        raise RuntimeError(f"Unexpected output from xmake query: {res.stdout!r}")

    current_mode = lines[-2]
    target_path = Path(lines[-1])
    if not target_path.is_absolute() and project_root is not None:
        target_path = project_root / target_path
    return current_mode, target_path


def _derive_mode_target(current_mode: str, current_path: Path, target_mode: str) -> Path:
    if target_mode == current_mode:
        return current_path
    if current_path.parent.name == current_mode:
        return current_path.parent.parent / target_mode / current_path.name
    return current_path.parent / target_mode / current_path.name


def build_worker_modes(
    modes: list[str],
    project_root: Path | None = None,
    capture_output: bool = False,
) -> dict[str, Path]:
    xmake = _find_xmake()
    cwd = str(project_root) if project_root else None
    orig_mode, orig_path = query_xmake_target(project_root=project_root)

    ordered: list[str] = []
    for m in modes:
        if m not in ordered:
            ordered.append(m)
    if orig_mode in ordered:
        ordered.remove(orig_mode)
        ordered.insert(0, orig_mode)

    built: dict[str, Path] = {}
    active_mode = orig_mode
    try:
        for m in ordered:
            if m != active_mode:
                cfg = subprocess.run(
                    [xmake, "f", "-m", m],
                    cwd=cwd,
                    capture_output=capture_output,
                    text=True,
                    check=False,
                )
                if cfg.returncode != 0:
                    detail = (cfg.stderr or cfg.stdout or "").strip() if capture_output else ""
                    raise RuntimeError(
                        f"xmake f -m {m} failed (exit {cfg.returncode})"
                        + (f":\n{detail}" if detail else "")
                    )
                active_mode = m

            proc = subprocess.run(
                [xmake, "build", "TestWorker"],
                cwd=cwd,
                capture_output=capture_output,
                text=True,
                check=False,
            )
            if proc.returncode != 0:
                detail = (proc.stderr or proc.stdout or "").strip() if capture_output else ""
                raise RuntimeError(
                    f"xmake build TestWorker ({m}) failed (exit {proc.returncode})"
                    + (f":\n{detail}" if detail else "")
                )

            built_path = _derive_mode_target(orig_mode, orig_path, m)
            if not built_path.is_file():
                raise FileNotFoundError(
                    f"Built TestWorker binary for mode '{m}' not found at '{built_path}'."
                )
            built[m] = built_path
    finally:
        if active_mode != orig_mode:
            subprocess.run(
                [xmake, "f", "-m", orig_mode],
                cwd=cwd,
                capture_output=True,
                text=True,
                check=False,
            )

    return built


def resolve_worker_binaries(
    explicit_path: str | None = None,
    build_first: bool = False,
    project_root: Path | None = None,
    modes: Sequence[str] = DEFAULT_MODES,
) -> list[tuple[str, Path]]:
    if explicit_path:
        path = Path(explicit_path)
        if not path.is_file():
            raise FileNotFoundError(f"TestWorker binary not found: {path}")
        return [("custom", path)]

    requested = list(modes)

    if build_first:
        built = build_worker_modes(requested, project_root=project_root, capture_output=False)
        return [(m, built[m]) for m in requested]

    orig_mode, orig_path = query_xmake_target(project_root=project_root)
    resolved: list[tuple[str, Path]] = []
    missing: list[tuple[str, Path]] = []
    for m in requested:
        target_path = _derive_mode_target(orig_mode, orig_path, m)
        if not target_path.is_file():
            missing.append((m, target_path))
        else:
            resolved.append((m, target_path))

    if missing:
        missing_desc = "\n".join(f"  - {m}: {p}" for m, p in missing)
        raise FileNotFoundError(
            f"Missing TestWorker binary(ies):\n{missing_desc}\n"
            "Pass --build to build the requested TestWorker binaries."
        )
    return resolved


def build_explicit_worker(
    explicit_path: str | Path,
    project_root: Path | None = None,
    capture_output: bool = True,
) -> Path:
    xmake = _find_xmake()
    cwd = str(project_root) if project_root else None
    proc = subprocess.run(
        [xmake, "build", "TestWorker"],
        cwd=cwd,
        capture_output=capture_output,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        detail = (proc.stderr or proc.stdout or "").strip() if capture_output else ""
        raise RuntimeError(
            f"xmake build TestWorker failed (exit {proc.returncode})"
            + (f":\n{detail}" if detail else "")
        )
    bin_path = Path(explicit_path)
    if not bin_path.is_file():
        raise FileNotFoundError(f"TestWorker binary not found: {bin_path}")
    return bin_path


_WIN_NTSTATUS: dict[int, str] = {
    0xC0000005: "STATUS_ACCESS_VIOLATION",
    0xC00000FD: "STATUS_STACK_OVERFLOW",
    0xC0000094: "STATUS_INTEGER_DIVIDE_BY_ZERO",
    0xC000001D: "STATUS_ILLEGAL_INSTRUCTION",
    0x80000003: "STATUS_BREAKPOINT",
}


def _describe_returncode(rc: int | None) -> str:
    if rc is None:
        return "unknown"
    if rc < 0:
        sig_num = -rc
        try:
            name = signal.Signals(sig_num).name
            return f"{name} (exit {rc})"
        except ValueError:
            return f"signal {sig_num} (exit {rc})"
    if sys.platform == "win32":
        code = rc & 0xFFFFFFFF
        if code in _WIN_NTSTATUS:
            return f"{_WIN_NTSTATUS[code]} (0x{code:08X})"
        if code >= 0x80000000:
            return f"0x{code:08X}"
    return f"exit {rc}"


class WorkerClient:
    def __init__(self, binary_path: Path, cwd: Path | None = None) -> None:
        self.binary_path = binary_path
        self.cwd = cwd
        self._proc: subprocess.Popen[bytes] | None = None
        self._stdout_q: queue.Queue[bytes | None] = queue.Queue()
        self._stdout_thread: threading.Thread | None = None
        self._stderr_thread: threading.Thread | None = None
        self._stderr_lock = threading.Lock()
        self._stderr_chunks: list[bytes] = []
        self._session_open: bool = False
        self._start()

    def __enter__(self) -> WorkerClient:
        return self

    def __exit__(self, *_: object) -> None:
        self.close()

    def _start(self) -> None:
        self._stdout_q = queue.Queue()
        self._session_open = False
        stderr_chunks: list[bytes] = []
        with self._stderr_lock:
            self._stderr_chunks = stderr_chunks

        self._proc = subprocess.Popen(
            [str(self.binary_path)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            cwd=str(self.cwd) if self.cwd else None,
        )

        stdout_pipe = self._proc.stdout
        stderr_pipe = self._proc.stderr
        out_q = self._stdout_q

        def _read_stdout() -> None:
            assert stdout_pipe is not None
            try:
                while True:
                    line = stdout_pipe.readline()
                    if not line:
                        break
                    out_q.put(line)
            except (OSError, ValueError):
                pass
            finally:
                out_q.put(None)

        def _read_stderr() -> None:
            assert stderr_pipe is not None
            try:
                while True:
                    chunk = stderr_pipe.read(4096)
                    if not chunk:
                        break
                    with self._stderr_lock:
                        stderr_chunks.append(chunk)
            except (OSError, ValueError):
                pass

        self._stdout_thread = threading.Thread(target=_read_stdout, daemon=True)
        self._stderr_thread = threading.Thread(target=_read_stderr, daemon=True)
        self._stdout_thread.start()
        self._stderr_thread.start()

    def drain_stderr(self) -> str:
        with self._stderr_lock:
            if not self._stderr_chunks:
                return ""
            raw = b"".join(self._stderr_chunks)
            self._stderr_chunks.clear()
        return raw.decode("utf-8", errors="replace").strip()

    def _close_pipes(self, proc: subprocess.Popen[bytes]) -> None:
        for pipe in (proc.stdin, proc.stdout, proc.stderr):
            if pipe is not None:
                try:
                    pipe.close()
                except Exception:
                    pass

    def _kill_process(self) -> tuple[int | None, str]:
        proc = self._proc
        stdout_t = self._stdout_thread
        stderr_t = self._stderr_thread
        with self._stderr_lock:
            stderr_chunks = self._stderr_chunks
            self._stderr_chunks = []

        self._proc = None
        self._stdout_thread = None
        self._stderr_thread = None
        self._session_open = False

        if proc is None:
            return None, ""

        rc: int | None = None
        try:
            if proc.stdin is not None:
                try:
                    proc.stdin.close()
                except Exception:
                    pass
            if proc.poll() is None:
                proc.kill()
            rc = proc.wait(timeout=2.0)
        except Exception:
            rc = proc.poll()
        finally:
            if stderr_t is not None:
                stderr_t.join(timeout=0.5)
            if stdout_t is not None:
                stdout_t.join(timeout=0.5)
            self._close_pipes(proc)

        with self._stderr_lock:
            stderr_text = b"".join(stderr_chunks).decode("utf-8", errors="replace").strip()
        return rc, stderr_text

    def restart(self, binary_path: Path | None = None) -> None:
        if binary_path is not None:
            self.binary_path = binary_path
        self._kill_process()
        self._start()

    def ensure_session(self, timeout_ms: int = 2000) -> dict[str, Any]:
        if self._proc is not None and self._proc.poll() is None and self._session_open:
            return {"ok": True}
        if self._proc is not None and self._proc.poll() is not None:
            self._kill_process()
        reply = self.send("BEGIN", timeout_ms=timeout_ms)
        if reply.get("ok"):
            self._session_open = True
        return reply

    def send(self, command_line: str, payload: bytes = b"", timeout_ms: int = 2000) -> dict[str, Any]:
        if self._proc is None:
            self._start()

        assert self._proc is not None and self._proc.stdin is not None
        wire = (command_line + "\n").encode("utf-8") + payload
        try:
            self._proc.stdin.write(wire)
            self._proc.stdin.flush()
        except (BrokenPipeError, OSError):
            rc, stderr_text = self._kill_process()
            raise WorkerCrashError(command_line, rc, _describe_returncode(rc), stderr_text)

        timeout_s: float | None = None if timeout_ms <= 0 else timeout_ms / 1000.0
        try:
            raw_line = self._stdout_q.get(timeout=timeout_s)
        except queue.Empty:
            _, stderr_text = self._kill_process()
            raise WorkerTimeoutError(command_line, timeout_ms, stderr_text)

        if raw_line is None:
            rc, stderr_text = self._kill_process()
            raise WorkerCrashError(command_line, rc, _describe_returncode(rc), stderr_text)

        text = raw_line.decode("utf-8", errors="replace").strip()
        try:
            data = json.loads(text)
        except json.JSONDecodeError as exc:
            pre_rc = self._proc.poll() if self._proc is not None else None
            _, stderr_text = self._kill_process()
            detail = f"Malformed JSON from worker: {text!r} ({exc})"
            if stderr_text:
                detail = f"{detail}\n{stderr_text}"
            sig = _describe_returncode(pre_rc) if pre_rc is not None else "protocol error"
            raise WorkerCrashError(command_line, pre_rc, sig, detail)
        if not isinstance(data, dict):
            pre_rc = self._proc.poll() if self._proc is not None else None
            _, stderr_text = self._kill_process()
            detail = f"Expected JSON object from worker, got {type(data).__name__}: {text!r}"
            if stderr_text:
                detail = f"{detail}\n{stderr_text}"
            sig = _describe_returncode(pre_rc) if pre_rc is not None else "protocol error"
            raise WorkerCrashError(command_line, pre_rc, sig, detail)
        return data

    def close(self) -> None:
        proc = self._proc
        stdout_t = self._stdout_thread
        stderr_t = self._stderr_thread
        self._proc = None
        self._stdout_thread = None
        self._stderr_thread = None
        self._session_open = False
        if proc is None:
            return
        try:
            if proc.poll() is None and proc.stdin is not None:
                proc.stdin.write(b"QUIT\n")
                proc.stdin.flush()
                proc.stdin.close()
                proc.wait(timeout=1.0)
        except Exception:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=1.0)
        finally:
            if stderr_t is not None:
                stderr_t.join(timeout=0.5)
            if stdout_t is not None:
                stdout_t.join(timeout=0.5)
            self._close_pipes(proc)
