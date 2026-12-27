# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests that run as root in a QEMU guest (README.md, "Tests")."""

load("@bedrock//test/qemu:guest_tables.bzl", "guest_tables")
load("@bedrock//test/qemu:qemu_cc_test.bzl", "qemu_cc_test")

# A disk of each file system, which is TEST_TMPDIR in the guest.
_DISKS = {
    "btrfs": ("vdb", "btrfs", "1G"),
    "ext4": ("vdb", "ext4", "1G", "-O project,quota,verity"),
    "xfs": ("vdb", "xfs", "1G"),
}

# For each test the class of its timeout, how often it was measured, the median
# and the longest time in seconds, when, and with which build. The harness wants
# the class to be twice the longest or more.
_LIMITS = {
    "//refold:%s_%s" % (test, fstype): ("short", 5, 7.0, 16.0, "2026-12-27", "plain")
    for test in ["materialize_guest_test", "materialize_root_test"]
    for fstype in _DISKS
}

def guest_test(name, skips = {}, **kwargs):
    """A cc_test that runs in a guest for each file system, as `name`_ext4.

    Args:
        name: the name without the file system.
        skips: for a file system, the tests that skip themselves there, each
            with its reason. Any other that does so fails.
        **kwargs: of a cc_test, and qemu_cc_test's own.
    """
    for fstype, disk in _DISKS.items():
        qemu_cc_test(
            name = "%s_%s" % (name, fstype),
            size = "small",
            disks = [disk],
            expected_skips = skips.get(fstype, {}),
            tables = guest_tables(limits = _LIMITS),
            **kwargs
        )
