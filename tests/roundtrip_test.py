#!/usr/bin/env python3
"""Round-trip and safety tests for jpgpack/jpgrestore.

Run:
    python tests/roundtrip_test.py
    python tests/roundtrip_test.py --huge-gib 21 --huge-dir B:/large-test

The optional huge test creates a sparse zero-filled source of the requested
size, packs it, restores it, and compares SHA-256 hashes. It is intentionally
not run by default because a 21 GiB test writes and reads tens of GiB.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zlib
from pathlib import Path

try:
    from PIL import Image
except ImportError:  # Pillow is optional; it only validates the cover image.
    Image = None

REPO = Path(__file__).resolve().parents[1]
FOOTER_SIZE = 96
MAGIC = b"ALIJPACK\r\n\x1a\n\x00\x00\x00\x00"


class TestFailure(RuntimeError):
    pass


def find_binary(bin_dir: Path, name: str) -> Path:
    if os.name == "nt":
        candidates = [bin_dir / f"{name}.exe"]
    else:
        candidates = [bin_dir / name]
    candidates.append(bin_dir / f"{name}.exe")
    for candidate in candidates:
        if candidate.is_file():
            return candidate.resolve()
    raise TestFailure(f"binary not found in {bin_dir}: {name}")


def unique_work_dir(parent: Path, prefix: str) -> Path:
    parent = parent.resolve()
    parent.mkdir(parents=True, exist_ok=True)
    path = parent / f"{prefix}-{os.getpid()}-{time.time_ns()}"
    path.mkdir()
    return path


def run(tool: Path, args: list[str], cwd: Path, expect: int = 0) -> subprocess.CompletedProcess:
    result = subprocess.run(
        [str(tool), *args],
        cwd=str(cwd),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if result.returncode != expect:
        raise TestFailure(
            f"{tool.name} {' '.join(args)} returned {result.returncode}, expected {expect}\n"
            f"stdout:\n{result.stdout}\nstderr:\n{result.stderr}"
        )
    return result


def sha256_file(path: Path, chunk_size: int = 4 * 1024 * 1024) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        while True:
            chunk = handle.read(chunk_size)
            if not chunk:
                break
            digest.update(chunk)
    return digest.hexdigest()


def parse_footer(path: Path) -> dict:
    with path.open("rb") as handle:
        handle.seek(0, os.SEEK_END)
        size = handle.tell()
        if size < FOOTER_SIZE:
            raise TestFailure("packed file is smaller than a footer")
        handle.seek(-FOOTER_SIZE, os.SEEK_END)
        footer = bytearray(handle.read(FOOTER_SIZE))
        if bytes(footer[:16]) != MAGIC:
            raise TestFailure("footer magic mismatch")
        if struct.unpack_from("<I", footer, 72)[0] != (
            zlib.crc32(bytes(footer[:72])) & 0xFFFFFFFF
        ):
            raise TestFailure("footer CRC mismatch")
        version, flags, name_len, payload_size, payload_offset = struct.unpack_from(
            "<HH I Q Q", footer, 16
        )
        stored_name = b""
        if name_len:
            handle.seek(size - FOOTER_SIZE - name_len)
            stored_name = handle.read(name_len)
    return {
        "version": version,
        "flags": flags,
        "name_len": name_len,
        "payload_size": payload_size,
        "payload_offset": payload_offset,
        "stored_name": stored_name,
        "sha256": bytes(footer[40:72]),
        "file_size": size,
    }


def roundtrip_case(jpgpack: Path, jpgrestore: Path, root: Path, name: str) -> None:
    source = root / name
    payload = (b"\x00\xffJPGPACK-test\r\n" * 4096) + bytes(range(256)) * 32
    if name == "empty.bin":
        payload = b""
    source.write_bytes(payload)

    run(jpgpack, [str(source), "--no-progress", "--quiet"], cwd=root)
    packed = source.with_name(source.name + ".jpg")
    if not packed.is_file():
        raise TestFailure(f"default packed output was not created: {packed}")
    if not packed.read_bytes().startswith(b"\xff\xd8"):
        raise TestFailure("packed output is not a JPEG")
    if packed.read_bytes().endswith(b"\xff\xd9"):
        raise TestFailure("packed output appears to lack appended data")
    if Image is not None:
        with Image.open(packed) as image:
            image.verify()
            if image.format != "JPEG":
                raise TestFailure("Pillow did not detect JPEG")
    info = parse_footer(packed)
    if info["payload_size"] != len(payload):
        raise TestFailure("footer payload size mismatch")
    if info["flags"] & 1 == 0:
        raise TestFailure("default pack did not embed SHA-256")

    restored = root / ("restored-" + name)
    run(jpgrestore, [str(packed), "-o", str(restored), "--no-progress", "--quiet"], cwd=root)
    if restored.read_bytes() != payload:
        raise TestFailure(f"round-trip mismatch for {name}")


def sha_vector_case(jpgpack: Path, root: Path) -> None:
    directory = root / "sha-vectors"
    directory.mkdir()
    vectors = [
        ("empty.bin", b"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"),
        ("abc.bin", b"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"),
    ]
    for name, payload, expected in vectors:
        source = directory / name
        source.write_bytes(payload)
        run(jpgpack, [str(source), "--no-progress", "--quiet"], cwd=directory)
        info = parse_footer(source.with_name(source.name + ".jpg"))
        if info["sha256"].hex() != expected:
            raise TestFailure(f"SHA-256 test vector failed for {name}")


def default_name_case(jpgpack: Path, jpgrestore: Path, root: Path) -> None:
    directory = root / "default-name"
    directory.mkdir()
    source = directory / "only-here.dat"
    source.write_bytes(b"default name round trip" * 1000)
    run(jpgpack, ["only-here.dat", "--no-progress", "--quiet"], cwd=directory)
    packed = directory / "only-here.dat.jpg"
    source.unlink()
    run(jpgrestore, [str(packed), "--no-progress", "--quiet"], cwd=directory)
    if source.read_bytes() != b"default name round trip" * 1000:
        raise TestFailure("restore did not use the stored file name")


def corruption_case(jpgpack: Path, jpgrestore: Path, root: Path) -> None:
    directory = root / "corruption"
    directory.mkdir()
    source = directory / "payload.bin"
    source.write_bytes(b"integrity check data" * 4096)
    run(jpgpack, [str(source), "--no-progress", "--quiet"], cwd=directory)
    packed = directory / "payload.bin.jpg"
    original = packed.read_bytes()
    info = parse_footer(packed)

    damaged = bytearray(original)
    damaged[info["payload_offset"] + 16] ^= 0x01
    bad_path = directory / "damaged.jpg"
    bad_path.write_bytes(damaged)

    target = directory / "must-not-exist.bin"
    result = run(jpgrestore, [str(bad_path), "-o", str(target), "--no-progress"], cwd=directory, expect=1)
    if "SHA-256 mismatch" not in result.stderr:
        raise TestFailure("corruption was not reported as a SHA-256 mismatch")
    if target.exists():
        raise TestFailure("a failed restore left an output file")

    # --force must not destroy an existing file when verification fails.
    existing = directory / "keep.bin"
    existing.write_bytes(b"KEEP")
    run(jpgrestore, [str(bad_path), "-o", str(existing), "--force", "--no-progress"], cwd=directory, expect=1)
    if existing.read_bytes() != b"KEEP":
        raise TestFailure("--force changed the destination despite a failed restore")

    # --no-verify should extract the damaged payload but report that state.
    extracted = directory / "damaged.out"
    result = run(jpgrestore, [str(bad_path), "-o", str(extracted), "--force", "--no-verify", "--no-progress"], cwd=directory)
    if "SHA-256 verification is disabled" not in result.stderr:
        raise TestFailure("--no-verify did not warn about skipped verification")
    if extracted.read_bytes() == source.read_bytes():
        raise TestFailure("damaged payload unexpectedly matched the source")

    # A damaged footer must be rejected before any output is created.
    bad_footer = bytearray(original)
    bad_footer[-FOOTER_SIZE] ^= 0x01  # first byte of the magic
    footer_path = directory / "damaged-footer.jpg"
    footer_path.write_bytes(bad_footer)
    footer_target = directory / "footer-output.bin"
    result = run(jpgrestore, [str(footer_path), "-o", str(footer_target), "--no-progress"], cwd=directory, expect=1)
    if "magic" not in result.stderr:
        raise TestFailure("damaged footer magic was not reported")
    if footer_target.exists():
        raise TestFailure("a damaged footer produced an output file")

    leftovers = list(directory.glob(".jpgpack-tmp-*"))
    if leftovers:
        raise TestFailure(f"temporary files were left behind: {leftovers}")


def no_hash_case(jpgpack: Path, jpgrestore: Path, root: Path) -> None:
    directory = root / "no-hash"
    directory.mkdir()
    source = directory / "data.bin"
    source.write_bytes(os.urandom(256 * 1024))
    run(jpgpack, [str(source), "--no-hash", "--no-progress", "--quiet"], cwd=directory)
    packed = directory / "data.bin.jpg"
    info = parse_footer(packed)
    if info["flags"] != 0:
        raise TestFailure("--no-hash still set the SHA-256 flag")
    output = directory / "out.bin"
    result = run(jpgrestore, [str(packed), "-o", str(output), "--no-progress"], cwd=directory)
    if "no SHA-256" not in result.stderr:
        raise TestFailure("restore did not warn about a missing hash")
    if output.read_bytes() != source.read_bytes():
        raise TestFailure("--no-hash round trip failed")


def safety_case(jpgpack: Path, jpgrestore: Path, root: Path) -> None:
    directory = root / "safety"
    directory.mkdir()
    source = directory / "same.bin"
    source.write_bytes(b"do not replace me")
    result = run(jpgpack, [str(source), "-o", str(source), "--no-progress"], cwd=directory, expect=1)
    if "same file" not in result.stderr:
        raise TestFailure("packing over the source was not rejected")
    if source.read_bytes() != b"do not replace me":
        raise TestFailure("source was modified when output == input")

    # Existing output is protected unless --force is given.
    run(jpgpack, [str(source), "--no-progress", "--quiet"], cwd=directory)
    result = run(jpgpack, [str(source), "--no-progress"], cwd=directory, expect=1)
    if "already exists" not in result.stderr:
        raise TestFailure("existing output overwrite was not rejected")
    run(jpgpack, [str(source), "--force", "--no-progress", "--quiet"], cwd=directory)

    # A normal JPEG is not a JPGPACK container.
    Image.new("RGB", (8, 8), "red").save(directory / "plain.jpg", "JPEG")
    result = run(jpgrestore, [str(directory / "plain.jpg"), "--no-progress"], cwd=directory, expect=1)
    if "not a JPGPACK" not in result.stderr and "magic" not in result.stderr:
        raise TestFailure("plain JPEG was not rejected as a container")

    # A crafted stored name must not escape the output directory.
    packed = directory / "same.bin.jpg"
    data = packed.read_bytes()
    footer = bytearray(data[-FOOTER_SIZE:])
    name_len = struct.unpack_from("<I", footer, 20)[0]
    prefix = data[:-FOOTER_SIZE - name_len]
    evil_name = b"..\\..\\escaped.txt"
    struct.pack_into("<I", footer, 20, len(evil_name))
    struct.pack_into("<I", footer, 72, zlib.crc32(bytes(footer[:72])) & 0xFFFFFFFF)
    evil = directory / "evil.jpg"
    evil.write_bytes(prefix + evil_name + bytes(footer))
    extract_dir = directory / "extract"
    extract_dir.mkdir()
    result = run(jpgrestore, [str(evil), "--no-progress"], cwd=extract_dir)
    if "unsafe" not in result.stderr:
        raise TestFailure("unsafe stored name was not reported")
    if not (extract_dir / "evil.jpg.restored").is_file():
        raise TestFailure("unsafe stored name did not use the safe fallback")
    if (directory / "escaped.txt").exists() or (root / "escaped.txt").exists():
        raise TestFailure("stored name escaped the output directory")


def batch_case(jpgpack: Path, jpgrestore: Path, root: Path) -> None:
    source_dir = root / "src"
    (source_dir / "sub").mkdir(parents=True)
    payloads = {
        "a.txt": b"alpha",
        "sub/b.bin": b"bravo",
        "sub/c.txt": b"charlie",
    }
    for relative, data in payloads.items():
        (source_dir / relative).write_bytes(data)

    # A directory argument packs every file recursively, next to the source.
    run(jpgpack, [str(source_dir), "--no-progress", "--quiet"], cwd=root)
    for relative in payloads:
        packed = source_dir / (relative + ".jpg")
        if not packed.is_file():
            raise TestFailure(f"directory pack did not create {packed}")
        parse_footer(packed)

    # Packing the same directory again must not pack its own .jpg containers.
    run(jpgpack, [str(source_dir), "--force", "--no-progress", "--quiet"], cwd=root)
    if list(source_dir.rglob("*.jpg.jpg")):
        raise TestFailure("batch pack re-packed its own containers")

    # -o names an output directory; the source layout is mirrored inside it.
    packed_dir = root / "packed"
    run(jpgpack, ["-o", str(packed_dir), str(source_dir), "--no-progress", "--quiet"],
        cwd=root)
    for relative in payloads:
        if not (packed_dir / (relative + ".jpg")).is_file():
            raise TestFailure(f"-o pack did not create {relative}.jpg")

    # Several positional files are packed one by one.
    multi = root / "multi"
    multi.mkdir()
    names = ["one.txt", "two.txt", "three.txt"]
    contents = [b"one", b"two", b"three"]
    for name, data in zip(names, contents):
        (multi / name).write_bytes(data)
    run(jpgpack, [str(multi / name) for name in names] + ["--no-progress", "--quiet"],
        cwd=root)
    for name in names:
        if not (multi / (name + ".jpg")).is_file():
            raise TestFailure(f"multi-file pack did not create {name}.jpg")

    # Two files switch to batch mode only when -o is given.
    two_out = root / "two-out"
    run(jpgpack, ["-o", str(two_out), str(multi / "one.txt"), str(multi / "two.txt"),
                  "--no-progress", "--quiet"], cwd=root)
    if not (two_out / "one.txt.jpg").is_file() or not (two_out / "two.txt.jpg").is_file():
        raise TestFailure("-o with two files did not run in batch mode")

    # Legacy single-source form: the second positional is the output file.
    legacy = multi / "legacy.jpg"
    run(jpgpack, [str(multi / "three.txt"), str(legacy), "--no-progress", "--quiet"],
        cwd=root)
    if not legacy.is_file():
        raise TestFailure("legacy source+output form broke")

    # Restoring several explicit containers into an output directory.
    restored = root / "restored"
    run(jpgrestore, [str(multi / (name + ".jpg")) for name in names] +
        ["-o", str(restored), "--no-progress", "--quiet"], cwd=root)
    for name, data in zip(names, contents):
        if (restored / name).read_bytes() != data:
            raise TestFailure(f"multi-file restore mismatch for {name}")

    # Restoring a directory of containers mirrors its layout.
    restored_dir = root / "restored-dir"
    run(jpgrestore, ["-o", str(restored_dir), str(packed_dir), "--no-progress", "--quiet"],
        cwd=root)
    for relative, data in payloads.items():
        if (restored_dir / relative).read_bytes() != data:
            raise TestFailure(f"directory restore mismatch for {relative}")

    # One bad container must not stop the rest of the batch; exit code is 1.
    (packed_dir / "broken.jpg").write_bytes(b"not a container")
    mixed = root / "restored-mixed"
    result = run(jpgrestore, ["-o", str(mixed), str(packed_dir), "--no-progress", "--quiet"],
                 cwd=root, expect=1)
    if "error:" not in result.stderr:
        raise TestFailure("failed batch item was not reported")
    if not (mixed / "a.txt").is_file():
        raise TestFailure("batch restore stopped after a bad container")

    # Parallel workers: a failing item must not stop the others, and the
    # pre-existing output must be left untouched.
    fail_src = root / "fail-src"
    fail_src.mkdir()
    for name in ("a.bin", "b.bin", "c.bin"):
        (fail_src / name).write_bytes(b"payload-" + name.encode())
    fail_out = root / "fail-out"
    fail_out.mkdir()
    (fail_out / "b.bin.jpg").write_bytes(b"keep me")
    result = run(jpgpack, ["-o", str(fail_out), str(fail_src), "-j", "2",
                           "--no-progress", "--quiet"], cwd=root, expect=1)
    if "already exists" not in result.stderr:
        raise TestFailure("parallel pack did not report the existing output")
    if not (fail_out / "a.bin.jpg").is_file() or not (fail_out / "c.bin.jpg").is_file():
        raise TestFailure("parallel pack stopped after one failure")
    if (fail_out / "b.bin.jpg").read_bytes() != b"keep me":
        raise TestFailure("parallel pack overwrote a protected output")

    # A batch with --progress renders progress; per-file summaries are not
    # printed (progress uses one shared line).
    progress_out = root / "progress-out"
    result = run(jpgpack, ["-o", str(progress_out), str(multi / "one.txt"),
                           str(multi / "two.txt"), "-j", "2", "--progress"],
                 cwd=root)
    if "files" not in result.stderr:
        raise TestFailure("batch --progress did not render progress")
    if "Packed successfully" in result.stdout:
        raise TestFailure("batch mode printed per-file summaries")

    # Invalid worker counts are usage errors.
    run(jpgpack, ["--jobs", "0", str(multi / "one.txt")], cwd=root, expect=2)
    run(jpgrestore, ["--jobs", "nope", str(multi / "one.txt.jpg")], cwd=root, expect=2)


def huge_case(jpgpack: Path, jpgrestore: Path, root: Path, gib: int) -> None:
    directory = root / "huge"
    directory.mkdir()
    size = gib * 1024 * 1024 * 1024
    source = directory / "huge-zero.bin"
    with source.open("wb") as handle:
        handle.truncate(size)  # Sparse where supported; reads return zeros.

    print(f"  huge: source {size} bytes, hashing source...", flush=True)
    source_hash = sha256_file(source)
    print("  huge: packing...", flush=True)
    run(jpgpack, [str(source), "--no-progress", "--quiet"], cwd=directory)
    packed = directory / "huge-zero.bin.jpg"
    info = parse_footer(packed)
    if info["payload_size"] != size:
        raise TestFailure("huge footer payload size mismatch")
    if info["file_size"] <= (1 << 32):
        raise TestFailure("huge packed file did not cross the 4 GiB boundary")

    print("  huge: restoring...", flush=True)
    output = directory / "huge-zero.out"
    run(jpgrestore, [str(packed), "-o", str(output), "--no-progress", "--quiet"], cwd=directory)
    if output.stat().st_size != size:
        raise TestFailure("huge restored size mismatch")
    print("  huge: hashing restored...", flush=True)
    restored_hash = sha256_file(output)
    if restored_hash != source_hash:
        raise TestFailure("huge SHA-256 mismatch")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin-dir", type=Path, default=REPO / "bin")
    parser.add_argument("--work-dir", type=Path, default=None,
                        help="parent directory for small tests (default: system temp)")
    parser.add_argument("--huge-gib", type=int, default=0,
                        help="optional size in GiB for a >4 GiB round-trip test")
    parser.add_argument("--huge-dir", type=Path, default=None,
                        help="directory for the huge test (needs about 3x the size free)")
    args = parser.parse_args()

    jpgpack = find_binary(args.bin_dir, "jpgpack")
    jpgrestore = find_binary(args.bin_dir, "jpgrestore")

    tests = [
        ("empty file", lambda r: roundtrip_case(jpgpack, jpgrestore, r, "empty.bin")),
        ("small binary", lambda r: roundtrip_case(jpgpack, jpgrestore, r, "data.bin")),
        ("unicode file name", lambda r: roundtrip_case(jpgpack, jpgrestore, r, "测试 数据.bin")),
        ("default restore name", lambda r: default_name_case(jpgpack, jpgrestore, r)),
        ("sha-256 vectors", lambda r: sha_vector_case(jpgpack, r)),
        ("corruption handling", lambda r: corruption_case(jpgpack, jpgrestore, r)),
        ("no hash", lambda r: no_hash_case(jpgpack, jpgrestore, r)),
        ("safety checks", lambda r: safety_case(jpgpack, jpgrestore, r)),
        ("batch folders and file lists", lambda r: batch_case(jpgpack, jpgrestore, r)),
    ]

    work_parent = (args.work_dir if args.work_dir else Path(tempfile.gettempdir())).resolve()
    base = unique_work_dir(work_parent, "jpgpack-tests")
    huge_base: Path | None = None
    try:
        for label, test in tests:
            root = base / label.replace(" ", "-")
            root.mkdir()
            test(root)
            print(f"PASS: {label}")

        if args.huge_gib:
            huge_root = args.huge_dir
            if huge_root is None:
                raise TestFailure("--huge-dir is required for the huge test")
            huge_base = unique_work_dir(huge_root, "jpgpack-huge")
            huge_case(jpgpack, jpgrestore, huge_base, args.huge_gib)
            print(f"PASS: huge {args.huge_gib} GiB round trip")

        print("All tests passed.")
        return 0
    finally:
        shutil.rmtree(base, ignore_errors=True)
        if huge_base is not None:
            shutil.rmtree(huge_base, ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except TestFailure as error:
        print(f"FAIL: {error}", file=sys.stderr)
        sys.exit(1)
