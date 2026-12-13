import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "shared" / "python"))

from a3ds_protocol.semver import semver_cmp, is_newer  # noqa: E402


def test_equal_with_v_prefix():
    assert semver_cmp("0.1.0", "v0.1.0") == 0
    assert semver_cmp("v0.1.0", "0.1.0") == 0


def test_ordering():
    assert semver_cmp("0.1.0", "0.1.1") < 0
    assert semver_cmp("0.2.0", "0.1.9") > 0
    assert semver_cmp("1.0.0", "0.9.9") > 0


def test_is_newer_for_updater():
    assert is_newer("v0.1.1", "0.1.0")
    assert not is_newer("v0.1.0", "0.1.0")
    assert not is_newer("0.0.9", "0.1.0")
