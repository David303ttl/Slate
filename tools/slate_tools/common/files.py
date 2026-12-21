# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Atomic file replacement, UTF-8 JSON and SHA-256 operations."""

import hashlib
import json
import os
from pathlib import Path
import tempfile

JSON_INDENT_SPACES = 2
JSON_CANONICAL_SEPARATORS = (",", ":")
HASH_ALGORITHM_SHA256 = "sha256"
HASH_DIGEST_BYTES = hashlib.new(HASH_ALGORITHM_SHA256).digest_size
HASH_HEX_DIGITS = HASH_DIGEST_BYTES * 2
FILE_HASH_CHUNK_BYTES = 1024 * 1024


def _fsync_directory(path):
    if os.name == "nt":
        return
    try:
        descriptor = os.open(path, os.O_RDONLY)
        try:
            os.fsync(descriptor)
        finally:
            os.close(descriptor)
    except OSError:
        pass


def unique_json_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON key {key!r}")
        result[key] = value
    return result


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique_json_object)


def write_json(path, value):
    """Replace a JSON document atomically after its contents reach disk."""
    write_bytes(path, (json.dumps(value, indent=JSON_INDENT_SPACES) + "\n").encode("utf-8"))


def write_bytes(path, data):
    """Flush the complete image before replacing a library or metadata file."""
    destination = Path(path)
    descriptor, name = tempfile.mkstemp(
        prefix=f".{destination.name}.", suffix=".tmp", dir=destination.parent)
    try:
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(name, destination)
        _fsync_directory(destination.parent)
    except BaseException:
        Path(name).unlink(missing_ok=True)
        raise


def append_jsonl(path, value):
    """Append one complete, flushed JSON observation record."""
    destination = Path(path)
    encoded = json.dumps(value, separators=JSON_CANONICAL_SEPARATORS,
                         ensure_ascii=False) + "\n"
    with destination.open("a", encoding="utf-8", newline="\n") as stream:
        stream.write(encoded)
        stream.flush()
        os.fsync(stream.fileno())


class JsonlEvidence:
    """Store one immutable campaign header, flushed observations, and a final summary."""

    def __init__(self, directory, stem, metadata):
        directory = Path(directory)
        self.metadata_path = directory / f"{stem}-metadata.json"
        self.observations_path = directory / f"{stem}-observations.jsonl"
        self.summary_path = directory / f"{stem}.json"
        self._finished = False
        self.record_count = 0

        created = False
        try:
            descriptor = os.open(self.observations_path, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o666)
            created = True
            try:
                os.fsync(descriptor)
            finally:
                os.close(descriptor)
            _fsync_directory(directory)
            write_json(self.metadata_path, metadata)
        except BaseException:
            if created:
                try:
                    self.observations_path.unlink()
                except FileNotFoundError:
                    pass
            raise

    def append(self, observation):
        if self._finished:
            raise RuntimeError("campaign evidence is already finalized")
        append_jsonl(self.observations_path, observation)
        self.record_count += 1

    def finish(self, summary):
        if self._finished:
            raise RuntimeError("campaign evidence is already finalized")
        write_json(self.summary_path, summary)
        self._finished = True


def canonical_json_bytes(value):
    """Encode stable compact JSON for identities and other hash inputs."""
    text = json.dumps(value, sort_keys=True, separators=JSON_CANONICAL_SEPARATORS,
                      ensure_ascii=True)
    return text.encode("utf-8")


def sha256_bytes(data):
    return hashlib.new(HASH_ALGORITHM_SHA256, data).hexdigest()


def sha256_file(path):
    digest = hashlib.new(HASH_ALGORITHM_SHA256)
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(FILE_HASH_CHUNK_BYTES), b""):
            digest.update(chunk)
    return digest.hexdigest()
