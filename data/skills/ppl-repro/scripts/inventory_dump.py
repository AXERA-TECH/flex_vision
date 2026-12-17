#!/usr/bin/env python3
"""Inventory the seven normalized Step 1 proc files using Python 3.10+ only.

CLI: --dump DIRECTORY --report NEW.md [--max-file-bytes BYTES].
Exit 0 means the inventory and report were produced, including blocked inventories;
exit 2 means invalid arguments/paths or a report I/O failure. It is not acceptance.
No content decoding, topology parsing, snapshot merging, SDK or model probing occurs.
"""

import argparse
import errno
import hashlib
import json
import os
from pathlib import Path
import stat
import sys


LOGS = (
    "proc_ivps.log", "proc_ppl_topo.log", "proc_venc.log", "proc_jenc.log",
    "proc_isp.log", "proc_vin.log", "proc_pool.log",
)
REQUIRED_FILE = "proc_ivps.log"
DEFAULT_MAX_FILE_BYTES = 2 * 1024 * 1024
MAX_FILE_BYTES = 16 * 1024 * 1024
READ_CHUNK = 65536


class InventoryError(ValueError):
    """A path/argument failure with a safe, path-free diagnostic."""


def _absolute_path(path: str | os.PathLike[str]) -> Path:
    original = os.fspath(path)
    if (not original or ".." in Path(original).parts or "\\" in original
            or any(ord(char) < 32 or 127 <= ord(char) < 160 for char in original)):
        raise InventoryError("unsafe host path (paths redacted)")
    # Do not resolve(): every supplied component must undergo a no-follow open.
    return Path(os.path.abspath(original))


def _open_directory(path: Path, label: str) -> int:
    flags = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC
    descriptor = os.open("/", flags)
    try:
        for component in path.parts[1:]:
            next_descriptor = os.open(component, flags, dir_fd=descriptor)
            os.close(descriptor)
            descriptor = next_descriptor
        return descriptor
    except OSError as error:
        os.close(descriptor)
        raise InventoryError(
            label + " must exist as ordinary directories (no symlink; paths redacted)"
        ) from error


def _ordinary(info: os.stat_result) -> bool:
    # Multiple names for one inode could otherwise import an outside/private file.
    return stat.S_ISREG(info.st_mode) and info.st_nlink == 1


def _identity(info: os.stat_result) -> tuple[int, ...]:
    return (info.st_dev, info.st_ino, info.st_mode, info.st_nlink, info.st_size,
            info.st_mtime_ns, info.st_ctime_ns)


def _read_bounded(descriptor: int, limit: int) -> tuple[int, str | None]:
    """Read at most limit + 1 bytes; hash only a complete, within-budget file."""
    total = 0
    digest = hashlib.sha256()
    while total <= limit:
        content = os.read(descriptor, min(READ_CHUNK, limit + 1 - total))
        if not content:
            return total, digest.hexdigest()
        total += len(content)
        if total > limit:
            return total, None
        digest.update(content)
    return total, None


def inspect_file(directory_fd: int, name: str, max_file_bytes: int) -> dict:
    """Inspect one allowlisted name relative to a trusted directory descriptor.

    bytes is the known regular-file byte count, or null when unavailable.
    sha256 is null unless all bytes were read and the file stayed unchanged.
    Symlinks, special files, directories and multiply linked files are not read.
    Per-file failures are inventory states, not CLI failures.
    """
    if name not in LOGS:
        raise InventoryError("input name is not in the fixed inventory")
    if type(max_file_bytes) is not int or not 1 <= max_file_bytes <= MAX_FILE_BYTES:
        raise InventoryError("max-file-bytes must be between 1 and 16777216")
    entry = {"name": name, "state": "missing", "bytes": None, "sha256": None}
    try:
        observed = os.stat(name, dir_fd=directory_fd, follow_symlinks=False)
    except FileNotFoundError:
        return entry
    except OSError:
        entry["state"] = "unreadable"
        return entry
    if not _ordinary(observed):
        entry["state"] = "not_regular"
        return entry
    entry["bytes"] = observed.st_size
    if observed.st_size > max_file_bytes:
        entry["state"] = "too_large"
        return entry
    entry["state"] = "unreadable"
    flags = os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC
    try:
        descriptor = os.open(name, flags, dir_fd=directory_fd)
    except OSError as error:
        if error.errno == errno.ELOOP:
            entry.update(state="not_regular", bytes=None)
        return entry
    try:
        opened = os.fstat(descriptor)
        if not _ordinary(opened):
            entry.update(state="not_regular", bytes=None)
            return entry
        if _identity(opened) != _identity(observed):
            return entry
        total, digest = _read_bounded(descriptor, max_file_bytes)
        after = os.fstat(descriptor)
        current = os.stat(name, dir_fd=directory_fd, follow_symlinks=False)
        if not _ordinary(current):
            entry.update(state="not_regular", bytes=None)
        elif total > max_file_bytes:
            entry.update(state="too_large", bytes=after.st_size if after.st_size >= total else None)
        elif (_identity(opened) == _identity(after) == _identity(current)
              and total == opened.st_size):
            entry.update(state="present" if total else "empty", bytes=total, sha256=digest)
    except OSError:
        # Never include an exception string: it may contain paths or private data.
        pass
    finally:
        os.close(descriptor)
    return entry


def render_report(inventory: dict) -> str:
    """Render deterministic Markdown without paths, raw content or guessed fields."""
    observations = {
        "missing": "missing (file not found)",
        "empty": "empty (present but empty)",
        "present": "present (content unreviewed)",
        "unreadable": "unreadable (content unavailable)",
        "not_regular": "not_regular (entry exists; not a permitted regular file)",
        "too_large": "too_large (exceeds max-file-bytes; content unavailable)",
    }
    lines = [
        "# Dump inventory", "",
        "Dump directory: `<dump>` (path redacted).",
        "Readiness: `" + inventory["readiness"] + "`.",
        "Required file: `" + REQUIRED_FILE + "`.", "",
        "| Input | Observation | Byte count | sha256 |",
        "| --- | --- | ---: | --- |",
    ]
    for entry in inventory["entries"]:
        observation = observations[entry["state"]]
        if entry["name"] != REQUIRED_FILE and entry["state"] != "present":
            observation += "; nonfatal; affected Step 1 fields <TBD>"
        count = str(entry["bytes"]) if entry["bytes"] is not None else "unknown"
        digest = entry["sha256"] if entry["sha256"] is not None else "unavailable"
        lines.append(f"| `{entry['name']}` | {observation} | {count} | {digest} |")
    lines.append("")
    if inventory["readiness"] == "blocked":
        lines.append("Stop at Step 1: proc_ivps.log could not be read as a nonempty ordinary file.")
    else:
        lines.append("Continue to field parsing and content review; nonempty bytes alone do not prove topology rows.")
    lines += [
        "", "IVPS topology rows: unverified. A nonempty file may contain only headers.",
        "Unavailable nonfatal inputs leave their affected Step 1 fields <TBD>.",
        "SDK references, model availability and runtime behavior: unverified.",
        "This inventory is not full SDK, topology or runtime acceptance.",
    ]
    return "\n".join(lines) + "\n"


def _require_new_report(parent_fd: int, name: str) -> None:
    try:
        os.stat(name, dir_fd=parent_fd, follow_symlinks=False)
    except FileNotFoundError:
        return
    raise InventoryError("report must be a new .md file (no overwrite; paths redacted)")


def _write_report(parent_fd: int, name: str, text: str) -> None:
    flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC
    descriptor = os.open(name, flags, 0o600, dir_fd=parent_fd)
    try:
        if not _ordinary(os.fstat(descriptor)):
            raise InventoryError("report is not an ordinary file (paths redacted)")
        content = memoryview(text.encode("utf-8"))
        while content:
            written = os.write(descriptor, content)
            if written <= 0:
                raise InventoryError("report write failed (paths redacted)")
            content = content[written:]
    finally:
        os.close(descriptor)


def inventory_dump(dump: str | os.PathLike[str], report: str | os.PathLike[str],
                   max_file_bytes: int = DEFAULT_MAX_FILE_BYTES) -> dict:
    """Write one new .md report and return the schema_version=1 inventory.

    Both directory chains must exist without symlinks. No report is overwritten,
    no input is written, and only LOGS are inspected. A failed report write can
    leave the newly created partial file; existing entries are never unlinked.
    Only a fully read, nonempty IVPS yields content_review_required. Every other
    IVPS state yields blocked. Neither state makes a semantic readiness claim.
    """
    if type(max_file_bytes) is not int or not 1 <= max_file_bytes <= MAX_FILE_BYTES:
        raise InventoryError("max-file-bytes must be between 1 and 16777216")
    dump_path, report_path = _absolute_path(dump), _absolute_path(report)
    if report_path.suffix != ".md":
        raise InventoryError("report must name a new .md file (paths redacted)")
    dump_fd = _open_directory(dump_path, "dump directory")
    try:
        parent_fd = _open_directory(report_path.parent, "report parent")
        try:
            _require_new_report(parent_fd, report_path.name)
            entries = [inspect_file(dump_fd, name, max_file_bytes) for name in LOGS]
            result = {
                "schema_version": 1,
                "readiness": "content_review_required" if entries[0]["state"] == "present" else "blocked",
                "required_file": REQUIRED_FILE,
                "entries": entries,
            }
            _write_report(parent_fd, report_path.name, render_report(result))
            return result
        finally:
            os.close(parent_fd)
    finally:
        os.close(dump_fd)


class _Parser(argparse.ArgumentParser):
    def error(self, message: str) -> None:
        # argparse's default message echoes untrusted argument values and paths.
        self.exit(2, "inventory_dump: invalid command-line arguments (paths redacted)\n")


def main(argv: list[str] | None = None) -> int:
    parser = _Parser(description=__doc__)
    parser.add_argument("--dump", required=True, help="normalized ordinary directory")
    parser.add_argument("--report", required=True, help="new .md file; existing ordinary parents")
    parser.add_argument("--max-file-bytes", type=int, default=DEFAULT_MAX_FILE_BYTES,
                        help="per-file byte limit, 1..16777216 (default: 2097152)")
    args = parser.parse_args(argv)
    try:
        result = inventory_dump(args.dump, args.report, args.max_file_bytes)
    except InventoryError as error:
        print("inventory_dump: " + str(error), file=sys.stderr)
        return 2
    except (OSError, ValueError):
        print("inventory_dump: filesystem operation failed (paths redacted)", file=sys.stderr)
        return 2
    print(json.dumps(result, sort_keys=True, separators=(",", ":")))
    return 0


if __name__ == "__main__":
    sys.exit(main())
