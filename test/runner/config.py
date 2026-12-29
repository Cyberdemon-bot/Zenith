from __future__ import annotations

from dataclasses import dataclass, field
from fnmatch import fnmatchcase
from pathlib import Path
from typing import Any, Iterable

import tomllib

from .worker import DEFAULT_MODES


CONFIG_VERSION = 1
DEFAULT_CONFIG_RELATIVE_PATH = Path("test") / "runner.toml"
VALID_MODES = ("debug", "release")
VALID_UNITS = ("auto", "us", "ms")


class ConfigError(ValueError):
    pass


@dataclass(frozen=True)
class TestSelection:
    include: tuple[str, ...] = ()
    exclude: tuple[str, ...] = ()

    def skipped_reason(self, test_id: str) -> str | None:
        if self.include and not any(fnmatchcase(test_id, pattern) for pattern in self.include):
            return "not matched by any include pattern"
        for pattern in self.exclude:
            if fnmatchcase(test_id, pattern):
                return f"matched exclude pattern '{pattern}'"
        return None

    def selects(self, test_id: str) -> bool:
        return self.skipped_reason(test_id) is None

    def partition(self, test_ids: Iterable[str]) -> tuple[list[str], list[tuple[str, str]]]:
        selected: list[str] = []
        skipped: list[tuple[str, str]] = []
        for test_id in test_ids:
            reason = self.skipped_reason(test_id)
            if reason is None:
                selected.append(test_id)
            else:
                skipped.append((test_id, reason))
        return selected, skipped


@dataclass(frozen=True)
class FileConfig:
    path: Path
    selection: TestSelection = field(default_factory=TestSelection)
    modes: tuple[str, ...] | None = None
    timeout_ms: int | None = None
    unit: str | None = None


@dataclass(frozen=True)
class RunOptions:
    timeout_ms: int
    unit: str
    modes: tuple[str, ...]
    selection: TestSelection
    config_path: Path | None = None
    config_has_selection: bool = False


def _type_name(value: Any) -> str:
    if isinstance(value, bool):
        return "boolean"
    if isinstance(value, int):
        return "integer"
    if isinstance(value, str):
        return "string"
    if isinstance(value, list):
        return "array"
    if isinstance(value, dict):
        return "table"
    return type(value).__name__


def _check_keys(table: dict[str, Any], allowed: set[str], where: str, path: Path) -> None:
    unknown = sorted(set(table) - allowed)
    if unknown:
        raise ConfigError(
            f"{path}: unknown key(s) in {where}: {', '.join(unknown)}"
        )


def _string_list(value: Any, key: str, path: Path, *, allow_empty: bool) -> tuple[str, ...]:
    if not isinstance(value, list) or any(not isinstance(item, str) for item in value):
        raise ConfigError(f"{path}: '{key}' must be an array of strings")
    if any(not item for item in value):
        raise ConfigError(f"{path}: '{key}' must not contain empty patterns")
    if not allow_empty and not value:
        raise ConfigError(f"{path}: '{key}' must not be empty")
    return tuple(value)


def load_config_file(path: Path) -> FileConfig:
    try:
        raw = path.read_bytes()
    except OSError as exc:
        raise ConfigError(f"Cannot read config file {path}: {exc}") from exc

    try:
        data = tomllib.loads(raw.decode("utf-8"))
    except UnicodeDecodeError as exc:
        raise ConfigError(f"{path}: config file is not valid UTF-8: {exc}") from exc
    except tomllib.TOMLDecodeError as exc:
        raise ConfigError(f"{path}: invalid TOML: {exc}") from exc

    if not isinstance(data, dict):
        raise ConfigError(f"{path}: config root must be a table")

    _check_keys(data, {"version", "selection", "run", "output"}, "root", path)
    if "version" not in data:
        raise ConfigError(f"{path}: missing required 'version'")
    version = data["version"]
    if isinstance(version, bool) or not isinstance(version, int):
        raise ConfigError(f"{path}: 'version' must be an integer")
    if version != CONFIG_VERSION:
        raise ConfigError(
            f"{path}: unsupported config version {version} (expected {CONFIG_VERSION})"
        )

    selection = TestSelection()
    modes: tuple[str, ...] | None = None
    timeout_ms: int | None = None
    unit: str | None = None

    selection_data = data.get("selection", {})
    if not isinstance(selection_data, dict):
        raise ConfigError(
            f"{path}: 'selection' must be a table (got {_type_name(selection_data)})"
        )
    _check_keys(selection_data, {"include", "exclude"}, "selection", path)
    include = (
        _string_list(selection_data["include"], "selection.include", path, allow_empty=True)
        if "include" in selection_data
        else ()
    )
    exclude = (
        _string_list(selection_data["exclude"], "selection.exclude", path, allow_empty=True)
        if "exclude" in selection_data
        else ()
    )
    selection = TestSelection(include=include, exclude=exclude)

    run_data = data.get("run", {})
    if not isinstance(run_data, dict):
        raise ConfigError(f"{path}: 'run' must be a table (got {_type_name(run_data)})")
    _check_keys(run_data, {"modes", "timeout_ms"}, "run", path)
    if "modes" in run_data:
        modes = _string_list(run_data["modes"], "run.modes", path, allow_empty=False)
        bad_modes = [mode for mode in modes if mode not in VALID_MODES]
        if bad_modes:
            raise ConfigError(
                f"{path}: unsupported run mode(s): {', '.join(bad_modes)}"
            )
        if len(set(modes)) != len(modes):
            raise ConfigError(f"{path}: 'run.modes' must not contain duplicates")
    if "timeout_ms" in run_data:
        timeout = run_data["timeout_ms"]
        if isinstance(timeout, bool) or not isinstance(timeout, int):
            raise ConfigError(f"{path}: 'run.timeout_ms' must be an integer")
        if timeout < 0:
            raise ConfigError(f"{path}: 'run.timeout_ms' must be >= 0")
        timeout_ms = timeout

    output_data = data.get("output", {})
    if not isinstance(output_data, dict):
        raise ConfigError(f"{path}: 'output' must be a table (got {_type_name(output_data)})")
    _check_keys(output_data, {"unit"}, "output", path)
    if "unit" in output_data:
        value = output_data["unit"]
        if not isinstance(value, str) or value not in VALID_UNITS:
            raise ConfigError(
                f"{path}: 'output.unit' must be one of: {', '.join(VALID_UNITS)}"
            )
        unit = value

    return FileConfig(
        path=path,
        selection=selection,
        modes=modes,
        timeout_ms=timeout_ms,
        unit=unit,
    )


def resolve_run_options(args: Any, project_root: Path) -> RunOptions:
    config: FileConfig | None = None
    if not args.no_config:
        explicit = args.config is not None
        path = Path(args.config) if explicit else project_root / DEFAULT_CONFIG_RELATIVE_PATH
        if explicit or path.is_file():
            config = load_config_file(path)

    timeout_ms = args.timeout
    if timeout_ms is None:
        timeout_ms = config.timeout_ms if config and config.timeout_ms is not None else 2000
    if timeout_ms < 0:
        raise ConfigError("timeout must be >= 0")

    unit = args.unit
    if unit is None:
        unit = config.unit if config and config.unit is not None else "auto"

    modes = config.modes if config and config.modes is not None else DEFAULT_MODES

    selection = config.selection if config is not None else TestSelection()
    has_selection = bool(selection.include or selection.exclude)
    if getattr(args, "filter", None) is not None:
        selection = TestSelection()
        has_selection = False

    return RunOptions(
        timeout_ms=timeout_ms,
        unit=unit,
        modes=tuple(modes),
        selection=selection,
        config_path=config.path if config is not None else None,
        config_has_selection=has_selection,
    )
