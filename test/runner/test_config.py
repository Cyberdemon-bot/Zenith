from __future__ import annotations

import contextlib
import io
import tempfile
import unittest
from pathlib import Path

from test.runner.__main__ import main, parse_args
from test.runner.config import (
    ConfigError,
    TestSelection,
    load_config_file,
    resolve_run_options,
)


class SelectionTests(unittest.TestCase):
    def test_empty_selection_selects_everything(self) -> None:
        selection = TestSelection()
        self.assertTrue(selection.selects("parser_if_expr"))

    def test_include_and_exclude_globs(self) -> None:
        selection = TestSelection(include=("parser_*", "tc_*"), exclude=("parser_err_*",))
        selected, skipped = selection.partition(
            ["parser_if_expr", "parser_err_if_else", "tc_tuples", "e2e_control_flow"]
        )
        self.assertEqual(selected, ["parser_if_expr", "tc_tuples"])
        self.assertEqual(
            [name for name, _ in skipped],
            ["parser_err_if_else", "e2e_control_flow"],
        )
        self.assertIn("exclude pattern", dict(skipped)["parser_err_if_else"])
        self.assertIn("include", dict(skipped)["e2e_control_flow"])

    def test_exclude_wins_over_include(self) -> None:
        selection = TestSelection(include=("parser_*",), exclude=("parser_*",))
        self.assertFalse(selection.selects("parser_if_expr"))


class ConfigLoadingTests(unittest.TestCase):
    def _write(self, tmp: str, text: str) -> Path:
        path = Path(tmp) / "runner.toml"
        path.write_text(text, encoding="utf-8")
        return path

    def test_load_valid_config(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = self._write(
                tmp,
                'version = 1\n'
                '[selection]\ninclude = ["parser_*"]\nexclude = ["parser_err_*"]\n'
                '[run]\nmodes = ["release"]\ntimeout_ms = 0\n'
                '[output]\nunit = "us"\n',
            )
            cfg = load_config_file(path)
            self.assertEqual(cfg.selection.include, ("parser_*",))
            self.assertEqual(cfg.selection.exclude, ("parser_err_*",))
            self.assertEqual(cfg.modes, ("release",))
            self.assertEqual(cfg.timeout_ms, 0)
            self.assertEqual(cfg.unit, "us")

    def test_unknown_key_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = self._write(tmp, 'version = 1\n[run]\ntimeout = 5\n')
            with self.assertRaisesRegex(ConfigError, "unknown key"):
                load_config_file(path)

    def test_version_is_required_and_must_match(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = self._write(tmp, "[selection]\ninclude = []\n")
            with self.assertRaisesRegex(ConfigError, "missing required 'version'"):
                load_config_file(path)
            path = self._write(tmp, "version = 2\n")
            with self.assertRaisesRegex(ConfigError, "unsupported config version"):
                load_config_file(path)

    def test_invalid_values_are_rejected(self) -> None:
        cases = [
            'version = 1\n[selection]\ninclude = "parser_*"\n',
            'version = 1\n[selection]\ninclude = [""]\n',
            'version = 1\n[run]\nmodes = []\n',
            'version = 1\n[run]\nmodes = ["fast"]\n',
            'version = 1\n[run]\nmodes = ["release", "release"]\n',
            'version = 1\n[run]\ntimeout_ms = -1\n',
            'version = 1\n[run]\ntimeout_ms = true\n',
            'version = 1\n[output]\nunit = "seconds"\n',
            'version = 1\n[run]\nunknown = 1\n',
        ]
        with tempfile.TemporaryDirectory() as tmp:
            for body in cases:
                path = self._write(tmp, body)
                with self.assertRaises(ConfigError, msg=body):
                    load_config_file(path)

    def test_invalid_toml_reports_path(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = self._write(tmp, "version = [\n")
            with self.assertRaisesRegex(ConfigError, "invalid TOML"):
                load_config_file(path)


class ConfigResolutionTests(unittest.TestCase):
    def test_default_config_is_loaded_from_project_root(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cfg = root / "test" / "runner.toml"
            cfg.parent.mkdir(parents=True)
            cfg.write_text(
                'version = 1\n[run]\nmodes = ["release"]\ntimeout_ms = 123\n'
                '[output]\nunit = "ms"\n',
                encoding="utf-8",
            )
            args = parse_args(["--no-ui"])
            opts = resolve_run_options(args, root)
            self.assertEqual(opts.config_path, cfg)
            self.assertEqual(opts.modes, ("release",))
            self.assertEqual(opts.timeout_ms, 123)
            self.assertEqual(opts.unit, "ms")

    def test_cli_overrides_config_but_absent_cli_uses_defaults(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cfg = root / "test" / "runner.toml"
            cfg.parent.mkdir(parents=True)
            cfg.write_text(
                'version = 1\n[run]\nmodes = ["release"]\ntimeout_ms = 123\n'
                '[output]\nunit = "ms"\n',
                encoding="utf-8",
            )
            args = parse_args(
                ["--no-ui", "-t", "999", "--unit", "us", "--no-config"]
            )
            opts = resolve_run_options(args, root)
            self.assertIsNone(opts.config_path)
            self.assertEqual(opts.modes, ("debug", "release"))
            self.assertEqual(opts.timeout_ms, 999)
            self.assertEqual(opts.unit, "us")

    def test_cli_timeout_overrides_loaded_config(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cfg = root / "test" / "runner.toml"
            cfg.parent.mkdir(parents=True)
            cfg.write_text(
                'version = 1\n[run]\nmodes = ["release"]\ntimeout_ms = 123\n',
                encoding="utf-8",
            )
            args = parse_args(["--no-ui", "-t", "999", "--unit", "us"])
            opts = resolve_run_options(args, root)
            self.assertEqual(opts.config_path, cfg)
            self.assertEqual(opts.modes, ("release",))
            self.assertEqual(opts.timeout_ms, 999)
            self.assertEqual(opts.unit, "us")

    def test_filter_overrides_config_selection(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cfg = root / "test" / "runner.toml"
            cfg.parent.mkdir(parents=True)
            cfg.write_text(
                'version = 1\n[selection]\nexclude = ["parser_*"]\n',
                encoding="utf-8",
            )
            args = parse_args(["--no-ui", "-f", "parser_if_expr"])
            opts = resolve_run_options(args, root)
            self.assertFalse(opts.selection.include)
            self.assertFalse(opts.selection.exclude)
            self.assertFalse(opts.config_has_selection)
            self.assertEqual(opts.config_path, cfg)

    def test_config_and_no_config_are_mutually_exclusive(self) -> None:
        with contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as ctx:
                parse_args(["--no-ui", "--config", "a.toml", "--no-config"])
        self.assertEqual(ctx.exception.code, 2)

    def test_explicit_missing_config_is_error(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            args = parse_args(["--no-ui", "--config", str(Path(tmp) / "missing.toml")])
            with self.assertRaisesRegex(ConfigError, "Cannot read config file"):
                resolve_run_options(args, Path(tmp))

    def test_invalid_config_selecting_zero_tests_fails_before_run(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            cfg = Path(tmp) / "empty-selection.toml"
            cfg.write_text(
                'version = 1\n[selection]\ninclude = ["definitely_no_such_test_*"]\n',
                encoding="utf-8",
            )
            stdout = io.StringIO()
            stderr = io.StringIO()
            with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
                code = main(["--no-ui", "--config", str(cfg)])
            self.assertEqual(code, 2)
            self.assertIn("matched no tests", stderr.getvalue())


if __name__ == "__main__":
    unittest.main()
