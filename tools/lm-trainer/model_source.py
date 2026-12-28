"""Accept a local directory or an immutable, already cached Hub snapshot."""
import re
from pathlib import Path


def model_source(source):
    path = Path(source)
    if path.is_dir():
        return path.resolve(strict=True), None
    repo, _, revision = str(source).rpartition("@")
    if not repo or not re.fullmatch(r"[0-9a-f]{40}", revision):
        raise ValueError("Expected a model directory or cached repository@full-commit-sha")
    return repo, revision
