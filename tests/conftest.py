# SPDX-License-Identifier: MPL-2.0
"""Harald's test suite on emu68-common's harness (tests/README.md)."""
from __future__ import annotations

import sys
from pathlib import Path

import pytest

TESTS = Path(__file__).resolve().parent
ROOT = TESTS.parent
sys.path.insert(0, str(TESTS))
pytest.register_assert_rewrite("emu68test")

from emu68test import plugin  # noqa: E402


class HaraldSuite(plugin.Suite):
    """Harald is a repository of its own, not a component of the driver stack: the checkout that the
    build container mounts is the repository's root."""

    @property
    def stack_dir(self) -> Path:
        return ROOT


plugin.configure(HaraldSuite(name="Harald", component="", tests_dir=TESTS, ram="RAM:hr"))
pytest_plugins = ["emu68test.plugin"]
