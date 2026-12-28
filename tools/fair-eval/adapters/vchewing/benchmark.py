"""Run the frozen batch C test sets through vChewingDebuggable and score them."""
import argparse
import csv
import ctypes
import datetime
import json
import subprocess
import sys
import tempfile
import time
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
FAIR = HERE.parents[1]
ROOT = FAIR.parents[1]
sys.dont_write_bytecode = True
sys.path.insert(0, str(FAIR))
from run import check_frozen, sha256, to_keys  # noqa: E402
from score import read_tsv  # noqa: E402

REQUEST_SCHEMA = "vchewing-debug-benchmark-v1"
BATCH_C_SUFFIXES = ("-written", "", "-wiki")
DEFAULT_CONDITIONS = ("primary", "context", "typed")
DEFAULT_TIMEOUT_MS = 10_000
SMOKE_SAMPLE_SIZE = 20
LONG_SENTENCE_THRESHOLD = 15
CIRCUIT_SAFE_RETRY_CHUNK = 2

# Match tools/fair-eval/mac/iso.sh: learning off, user phrases bypassed, auto-update off.
ISOLATED_PREFERENCES = {
    "FetchSuggestionsFromPerceptionOverrideModel": False,
    "UserPhrasesDatabaseBypassed": True,
    "CheckUpdateAutomatically": False,
}

# macOS libproc struct offsets (verified against <sys/resource.h> and <libproc.h>).
RUSAGE_INFO_V4 = 4
RUSAGE_BUFFER_SIZE = 512
PROC_PIDTBSDINFO = 3
BSDINFO_BUFFER_SIZE = 256
OFFSET_PBI_PPID = 16
PID_LIST_CAPACITY = 8192
PID_PATH_BUFFER_SIZE = 4096
OFFSET_RESIDENT_SIZE = 64
OFFSET_PHYS_FOOTPRINT = 72
OFFSET_LIFETIME_MAX_FOOTPRINT = 240
MEMORY_POLL_INTERVAL_SECONDS = 0.05
BYTES_PER_MIB = 1024 * 1024


def resolve_bundle_paths(path: Path) -> tuple[Path, Path, Path | None]:
    resolved = path.resolve(strict=True)
    if resolved.suffix == ".app":
        executable = resolved / "Contents/MacOS/vChewingDebuggable"
        bundle_contents = resolved / "Contents"
    else:
        executable = resolved
        bundle_contents = resolved.parents[1] if resolved.parent.name == "MacOS" else resolved.parent
    if not executable.is_file():
        raise FileNotFoundError(f"Executable not found: {executable}")
    reranker = executable.with_name("reranker")
    return executable, bundle_contents, reranker if reranker.is_file() else None


def load_batch_c_rows(testset_dir: Path, typed: bool) -> tuple[list[dict], dict[str, str]]:
    rows: list[dict] = []
    hashes: dict[str, str] = {}
    typed_tag = "-typed" if typed else ""
    for suffix in BATCH_C_SUFFIXES:
        path = testset_dir / f"fresh-2026-12-c{suffix}{typed_tag}.tsv"
        hashes[path.name] = check_frozen(path)
        rows.extend(read_tsv(path))
    return rows, hashes


def select_smoke_rows(rows: list[dict], limit: int = SMOKE_SAMPLE_SIZE) -> list[dict]:
    """Pick a deterministic subset covering short, medium, long (up to 40 chars), and contextual rows."""
    by_length_asc = sorted(rows, key=lambda row: (len(row["sentence"]), row["id"]))
    by_length_desc = sorted(rows, key=lambda row: (-len(row["sentence"]), row["id"]))
    with_context = [row for row in rows if row.get("text_before")]
    chosen: list[dict] = []
    seen: set[str] = set()

    def add_rows(pool: list[dict], count: int) -> None:
        added = 0
        for row in pool:
            if row["id"] in seen:
                continue
            seen.add(row["id"])
            chosen.append(row)
            added += 1
            if added >= count or len(chosen) >= limit:
                break

    add_rows(by_length_asc, 6)
    add_rows(with_context, 6)
    add_rows(by_length_desc, 4)
    add_rows(rows, limit - len(chosen))
    return chosen


def interleave_by_length(rows: list[dict], use_context: bool) -> list[dict]:
    """Spread long sentences among short ones to avoid tripping 3-in-a-row timeout circuit breakers."""
    def effective_len(row: dict) -> int:
        ctx_len = min(64, len(row["text_before"])) if (use_context and row.get("text_before")) else 0
        return ctx_len + len(row["sentence"])

    short_rows = [row for row in rows if effective_len(row) < LONG_SENTENCE_THRESHOLD]
    long_rows = [row for row in rows if effective_len(row) >= LONG_SENTENCE_THRESHOLD]
    if not short_rows or not long_rows:
        return list(rows)

    ordered: list[dict] = []
    short_index = 0
    long_index = 0
    ratio = max(1, len(short_rows) // len(long_rows))
    while short_index < len(short_rows) or long_index < len(long_rows):
        for _ in range(ratio):
            if short_index < len(short_rows):
                ordered.append(short_rows[short_index])
                short_index += 1
        if long_index < len(long_rows):
            ordered.append(long_rows[long_index])
            long_index += 1
    return ordered


def build_benchmark_request(
    rows: list[dict],
    name: str,
    use_context: bool,
    manifest_path: Path | None,
    timeout_ms: int,
) -> dict:
    cases = []
    for row in rows:
        case = {
            "id": row["id"],
            "group": row["register"],
            "expected": row["sentence"],
            "keys": to_keys(row["zhuyin"]),
        }
        if use_context and row.get("text_before"):
            case["context"] = row["text_before"]
        cases.append(case)

    request = {
        "schema": REQUEST_SCHEMA,
        "name": name,
        "language": "zh-Hant",
        "keyboardParser": 0,
        "furiousTyping": "off",
        "useExternalReranker": manifest_path is not None,
        "rerankTimeoutMilliseconds": timeout_ms,
        "preferences": ISOLATED_PREFERENCES,
        "cases": cases,
    }
    if manifest_path is not None:
        request["manifestPath"] = str(manifest_path.resolve(strict=True))
    return request


def read_process_memory(
    pid: int,
    libproc: ctypes.CDLL,
    usage_buf: ctypes.Array,
) -> tuple[int, int, int] | None:
    if libproc.proc_pid_rusage(pid, RUSAGE_INFO_V4, usage_buf) != 0:
        return None
    raw = usage_buf.raw
    rss = int.from_bytes(raw[OFFSET_RESIDENT_SIZE : OFFSET_RESIDENT_SIZE + 8], "little")
    footprint = int.from_bytes(raw[OFFSET_PHYS_FOOTPRINT : OFFSET_PHYS_FOOTPRINT + 8], "little")
    lifetime_max = int.from_bytes(
        raw[OFFSET_LIFETIME_MAX_FOOTPRINT : OFFSET_LIFETIME_MAX_FOOTPRINT + 8],
        "little",
    )
    return rss, footprint, lifetime_max


def list_process_tree_pids(
    root_pid: int,
    root_name: str,
    libproc: ctypes.CDLL,
    bundle_prefix: str,
    pids_buf: ctypes.Array,
    path_buf: ctypes.Array,
    bsd_buf: ctypes.Array,
) -> list[tuple[str, int]]:
    """Return root_pid and direct child processes launched from inside the same app bundle."""
    matches: list[tuple[str, int]] = [(root_name, root_pid)]
    byte_count = libproc.proc_listallpids(pids_buf, ctypes.sizeof(pids_buf))
    if byte_count <= 0:
        return matches
    count = min(byte_count // ctypes.sizeof(ctypes.c_int), PID_LIST_CAPACITY)
    for index in range(count):
        pid = pids_buf[index]
        if pid <= 0 or pid == root_pid:
            continue
        if libproc.proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, bsd_buf, BSDINFO_BUFFER_SIZE) <= 0:
            continue
        ppid = int.from_bytes(bsd_buf.raw[OFFSET_PBI_PPID : OFFSET_PBI_PPID + 4], "little")
        if ppid != root_pid:
            continue
        if libproc.proc_pidpath(pid, path_buf, len(path_buf)) <= 0:
            continue
        exe_path = path_buf.value.decode("utf-8", "replace")
        if exe_path.startswith(bundle_prefix):
            matches.append((exe_path.rsplit("/", 1)[-1], pid))
    return matches


def run_debuggable_once(
    executable: Path,
    bundle_contents: Path,
    request_path: Path,
    report_path: Path,
    log_path: Path,
) -> tuple[dict, dict]:
    libproc = ctypes.CDLL("/usr/lib/libproc.dylib")
    pids_buf = (ctypes.c_int * PID_LIST_CAPACITY)()
    path_buf = ctypes.create_string_buffer(PID_PATH_BUFFER_SIZE)
    bsd_buf = ctypes.create_string_buffer(BSDINFO_BUFFER_SIZE)
    usage_buf = ctypes.create_string_buffer(RUSAGE_BUFFER_SIZE)
    bundle_prefix = str(bundle_contents.resolve()) + "/"
    # Per (process_name, pid): [peak_rss, peak_footprint, lifetime_max_footprint, samples]
    process_peaks: dict[tuple[str, int], list[int]] = {}

    started = time.monotonic()
    with log_path.open("wb") as log_file:
        proc = subprocess.Popen(
            [
                str(executable),
                "--cli",
                "benchmark",
                "--request",
                str(request_path),
                "--output",
                str(report_path),
            ],
            stdout=subprocess.DEVNULL,
            stderr=log_file,
        )
        while proc.poll() is None:
            targets = list_process_tree_pids(
                proc.pid, executable.name, libproc, bundle_prefix, pids_buf, path_buf, bsd_buf
            )
            for proc_name, pid in targets:
                mem = read_process_memory(pid, libproc, usage_buf)
                if mem is None:
                    continue
                rss, footprint, lifetime_max = mem
                entry = process_peaks.setdefault((proc_name, pid), [0, 0, 0, 0])
                entry[0] = max(entry[0], rss)
                entry[1] = max(entry[1], footprint)
                entry[2] = max(entry[2], lifetime_max)
                entry[3] += 1
            time.sleep(MEMORY_POLL_INTERVAL_SECONDS)
        returncode = proc.wait()
    wall_seconds = time.monotonic() - started

    if returncode != 0:
        stderr_preview = log_path.read_text(encoding="utf-8", errors="replace")[-2000:]
        raise RuntimeError(
            f"vChewingDebuggable exited {returncode} for {request_path.name}:\n{stderr_preview}"
        )

    # Aggregate per process name (max across any restarted child helper PIDs in one invocation).
    by_name: dict[str, list[int]] = {}
    for (proc_name, _), (rss, footprint, lifetime_max, samples) in process_peaks.items():
        entry = by_name.setdefault(proc_name, [0, 0, 0, 0])
        entry[0] = max(entry[0], rss)
        entry[1] = max(entry[1], footprint)
        entry[2] = max(entry[2], lifetime_max)
        entry[3] += samples

    processes = [
        {
            "process": proc_name,
            "peak_rss_mb": round(rss / BYTES_PER_MIB, 2),
            "peak_footprint_mb": round(footprint / BYTES_PER_MIB, 2),
            "lifetime_max_footprint_mb": round(lifetime_max / BYTES_PER_MIB, 2),
            "samples": samples,
        }
        for proc_name, (rss, footprint, lifetime_max, samples) in sorted(by_name.items())
    ]
    memory = {
        "total_peak_rss_mb": round(sum(p["peak_rss_mb"] for p in processes), 2),
        "total_peak_footprint_mb": round(sum(p["peak_footprint_mb"] for p in processes), 2),
        "total_lifetime_max_footprint_mb": round(
            sum(p["lifetime_max_footprint_mb"] for p in processes), 2
        ),
        "processes": processes,
        "wall_seconds": round(wall_seconds, 2),
    }
    report = json.loads(report_path.read_text(encoding="utf-8"))
    return report, memory


def validate_cases(rows: list[dict], cases_by_id: dict[str, dict], environment: dict, expect_reranker: bool) -> None:
    if not environment.get("coreLexiconVisible"):
        raise RuntimeError("vChewing core lexicon was not loaded")
    if expect_reranker and not environment.get("manifest"):
        raise RuntimeError("External reranker manifest was not loaded")
    for row in rows:
        case = cases_by_id.get(row["id"])
        if case is None:
            raise RuntimeError(f"Missing case output for {row['id']}")
        if case.get("error") is not None:
            raise RuntimeError(f"Case {row['id']} failed: {case['error']}")
        text = case.get("evaluatedText", "")
        if not text:
            raise RuntimeError(f"Empty evaluatedText for {row['id']}")
        if "\t" in text or "\n" in text:
            raise RuntimeError(f"Control character in evaluatedText for {row['id']}: {text!r}")


def execute_batches(
    batches: list[list[dict]],
    executable: Path,
    bundle_contents: Path,
    work_dir: Path,
    name_prefix: str,
    use_context: bool,
    manifest_path: Path | None,
    timeout_ms: int,
    workers: int,
) -> tuple[dict[str, dict], dict, dict, list[dict]]:
    work_dir.mkdir(parents=True, exist_ok=True)

    def run_one(idx_batch: tuple[int, list[dict]]) -> tuple[dict, dict]:
        batch_idx, batch_rows = idx_batch
        req_path = work_dir / f"req-{batch_idx:04d}.json"
        rep_path = work_dir / f"rep-{batch_idx:04d}.json"
        log_path = work_dir / f"log-{batch_idx:04d}.log"
        payload = build_benchmark_request(
            rows=batch_rows,
            name=f"{name_prefix}-b{batch_idx:04d}",
            use_context=use_context,
            manifest_path=manifest_path,
            timeout_ms=timeout_ms,
        )
        req_path.write_text(json.dumps(payload, ensure_ascii=False), encoding="utf-8")
        return run_debuggable_once(executable, bundle_contents, req_path, rep_path, log_path)

    cases_by_id: dict[str, dict] = {}
    memories: list[dict] = []
    first_env: dict = {}
    first_req: dict = {}

    if workers <= 1 or len(batches) <= 1:
        results = [run_one((i, batch)) for i, batch in enumerate(batches)]
    else:
        with ThreadPoolExecutor(max_workers=min(workers, len(batches))) as pool:
            results = list(pool.map(run_one, enumerate(batches)))

    for report, memory in results:
        if not first_env:
            first_env = report["environment"]
            first_req = report["request"]
        if report["summary"].get("errors", 0) != 0:
            raise RuntimeError(f"Batch reported {report['summary']['errors']} errors")
        if report["summary"].get("rerankTimedOutCases", 0) != 0:
            raise RuntimeError(f"Batch reported {report['summary']['rerankTimedOutCases']} wait timeouts")
        for case in report["cases"]:
            cases_by_id[case["id"]] = case
        memories.append(memory)

    return cases_by_id, first_env, first_req, memories


def shard_rows(rows: list[dict], workers: int, isolate_circuit: bool, use_context: bool) -> list[list[dict]]:
    if workers <= 1:
        return [interleave_by_length(rows, use_context=use_context) if isolate_circuit else list(rows)]
    # Distribute rows across shards first, then interleave each shard independently so modulo alignment
    # cannot concentrate long sentences into a single shard.
    shards: list[list[dict]] = [[] for _ in range(workers)]
    for idx, row in enumerate(rows):
        shards[idx % workers].append(row)
    non_empty = [shard for shard in shards if shard]
    if not isolate_circuit:
        return non_empty
    return [interleave_by_length(shard, use_context=use_context) for shard in non_empty]


def summarize_memory(memories: list[dict], wall_seconds: float) -> dict:
    if not memories:
        return {
            "total_peak_rss_mb": 0.0,
            "total_peak_footprint_mb": 0.0,
            "total_lifetime_max_footprint_mb": 0.0,
            "processes": [],
            "wall_seconds": round(wall_seconds, 2),
        }
    peak_mem = max(memories, key=lambda m: m["total_lifetime_max_footprint_mb"])
    return {
        "total_peak_rss_mb": max(m["total_peak_rss_mb"] for m in memories),
        "total_peak_footprint_mb": max(m["total_peak_footprint_mb"] for m in memories),
        "total_lifetime_max_footprint_mb": peak_mem["total_lifetime_max_footprint_mb"],
        "processes": peak_mem["processes"],
        "invocations": len(memories),
        "wall_seconds": round(wall_seconds, 2),
    }


def load_reusable_primary(
    primary_dir: Path,
    system_code: str,
    testset_dir: Path,
) -> tuple[dict[str, dict], dict[str, str]]:
    primary_rows, _ = load_batch_c_rows(testset_dir, typed=False)
    primary_keys = {row["id"]: to_keys(row["zhuyin"]) for row in primary_rows}
    cases_path = primary_dir / f"{system_code}.cases.jsonl"
    if not cases_path.is_file():
        raise FileNotFoundError(f"Primary cases file not found: {cases_path}")
    primary_cases = {}
    for line in cases_path.read_text(encoding="utf-8").splitlines():
        if line.strip():
            item = json.loads(line)
            primary_cases[item["id"]] = item
    return primary_cases, primary_keys


def write_outputs(
    rows: list[dict],
    cases_by_id: dict[str, dict],
    out_dir: Path,
    system_code: str,
) -> Path:
    out_dir.mkdir(parents=True, exist_ok=True)
    tsv_path = out_dir / f"{system_code}.tsv"
    dp_tsv_path = out_dir / f"{system_code}.dp.tsv"
    cases_jsonl_path = out_dir / f"{system_code}.cases.jsonl"

    lines = ["id\toutput\tms\n"]
    dp_lines = ["id\toutput\tms\n"]
    case_records = []
    for row in rows:
        case = cases_by_id[row["id"]]
        text = case["evaluatedText"]
        dp_text = case["committedText"] + case["dpText"]
        ms = float(case["totalMilliseconds"])
        input_ms = float(case["inputMilliseconds"])
        lines.append(f"{row['id']}\t{text}\t{ms:.3f}\n")
        dp_lines.append(f"{row['id']}\t{dp_text}\t{input_ms:.3f}\n")
        # Compact case record (omit verbose per-segment float arrays to keep file size reasonable).
        compact = {k: v for k, v in case.items() if k != "rerankDiagnostics"}
        case_records.append(json.dumps(compact, ensure_ascii=False) + "\n")

    tsv_path.write_text("".join(lines), encoding="utf-8")
    dp_tsv_path.write_text("".join(dp_lines), encoding="utf-8")
    cases_jsonl_path.write_text("".join(case_records), encoding="utf-8")
    return tsv_path


def write_combined_testset(rows: list[dict], path: Path) -> None:
    with path.open("w", encoding="utf-8", newline="") as handle:
        writer = csv.DictWriter(
            handle,
            fieldnames=list(rows[0]),
            delimiter="\t",
            quoting=csv.QUOTE_NONE,
            quotechar=None,
        )
        writer.writeheader()
        writer.writerows(rows)


def run_score(rows: list[dict], score_dir: Path, variants_path: Path | None) -> None:
    with tempfile.TemporaryDirectory() as tmp:
        combined = Path(tmp) / "batch-c.tsv"
        write_combined_testset(rows, combined)
        cmd = [
            sys.executable,
            "-I",
            str(FAIR / "score.py"),
            str(combined),
            str(score_dir),
        ]
        if variants_path is not None:
            cmd.extend(["--variants", str(variants_path)])
        subprocess.run(cmd, check=True)


def collect_hashes(
    testset_hashes: dict[str, str],
    executable: Path,
    reranker_executable: Path | None,
    variants_path: Path | None,
    manifest_path: Path | None,
) -> dict[str, str]:
    hashes = dict(testset_hashes)
    hashes[executable.name] = sha256(executable)
    if reranker_executable is not None:
        hashes[reranker_executable.name] = sha256(reranker_executable)
    if variants_path is not None:
        hashes[variants_path.name] = sha256(variants_path)
    if manifest_path is not None:
        resolved_manifest = manifest_path.resolve(strict=True)
        hashes[resolved_manifest.name] = sha256(resolved_manifest)
        manifest_data = json.loads(resolved_manifest.read_text(encoding="utf-8"))
        model_rel = manifest_data.get("model")
        if model_rel:
            model_path = (resolved_manifest.parent / model_rel).resolve(strict=True)
            hashes[model_path.name] = sha256(model_path)
    return hashes


def summarize_cases(rows: list[dict], cases_by_id: dict[str, dict]) -> dict:
    cases = [cases_by_id[row["id"]] for row in rows]
    outcomes = Counter(case.get("rerankOutcome") or "none" for case in cases)
    applied = sum(1 for case in cases if (case.get("rerankOutcome") or "").startswith("applied("))
    return {
        "total": len(cases),
        "dpCorrect": sum(1 for c in cases if c.get("dpCorrect")),
        "correct": sum(1 for c in cases if c.get("correct")),
        "changedFromDP": sum(1 for c in cases if c.get("changedFromDP")),
        "correctedByRerank": sum(1 for c in cases if c.get("correctedByRerank")),
        "regressedByRerank": sum(1 for c in cases if c.get("regressedByRerank")),
        "rerankScheduledCases": sum(1 for c in cases if c.get("rerankScheduled")),
        "rerankAppliedCases": applied,
        "rerankTimeoutCases": outcomes.get("failed(timeout)", 0),
        "rerankCircuitOpenCases": outcomes.get("failed(notPrepared)", 0),
        "outcomeCounts": dict(sorted(outcomes.items())),
        "meanInputMilliseconds": round(sum(c["inputMilliseconds"] for c in cases) / len(cases), 2),
        "meanTotalMilliseconds": round(sum(c["totalMilliseconds"] for c in cases) / len(cases), 2),
        "maxTotalMilliseconds": round(max(c["totalMilliseconds"] for c in cases), 2),
    }


def run_condition(
    condition: str,
    executable: Path,
    bundle_contents: Path,
    reranker_executable: Path | None,
    variants_path: Path | None,
    out_root: Path,
    system_code: str,
    manifest_path: Path | None,
    timeout_ms: int,
    workers: int,
    isolate_circuit: bool,
    reuse_primary_dir: Path | None,
    smoke: bool,
) -> dict:
    testset_dir = ROOT / "tests/fair"
    use_context = condition == "context"
    use_typed = condition == "typed"
    rows, testset_hashes = load_batch_c_rows(testset_dir, typed=use_typed)
    if smoke:
        rows = select_smoke_rows(rows)

    cond_dir = out_root / condition
    cond_dir.mkdir(parents=True, exist_ok=True)
    score_dir = cond_dir / "score"
    score_dir.mkdir(parents=True, exist_ok=True)

    reused_cases: dict[str, dict] = {}
    rows_to_run: list[dict] = rows
    if reuse_primary_dir is not None and condition != "primary":
        primary_cases, primary_keys = load_reusable_primary(reuse_primary_dir, system_code, testset_dir)
        rows_to_run = []
        for row in rows:
            has_ctx = use_context and bool(row.get("text_before"))
            same_keys = to_keys(row["zhuyin"]) == primary_keys.get(row["id"])
            if not has_ctx and same_keys and row["id"] in primary_cases:
                reused_cases[row["id"]] = primary_cases[row["id"]]
            else:
                rows_to_run.append(row)

    started_iso = datetime.datetime.now().astimezone().isoformat(timespec="seconds")
    wall_start = time.monotonic()

    cases_by_id: dict[str, dict] = dict(reused_cases)
    all_memories: list[dict] = []
    environment: dict = {}
    request_summary: dict = {}

    if rows_to_run:
        batches = shard_rows(
            rows_to_run,
            workers=workers,
            isolate_circuit=isolate_circuit,
            use_context=use_context,
        )
        run_cases, environment, request_summary, memories = execute_batches(
            batches=batches,
            executable=executable,
            bundle_contents=bundle_contents,
            work_dir=cond_dir / "batches",
            name_prefix=f"{system_code}-{condition}",
            use_context=use_context,
            manifest_path=manifest_path,
            timeout_ms=timeout_ms,
            workers=workers,
        )
        cases_by_id.update(run_cases)
        all_memories.extend(memories)

        # If either backend circuit breaker (failed(notPrepared)) or coordinator circuit breaker
        # (rerankScheduled == False) tripped on any row, retry those rows in safe fresh batches.
        if isolate_circuit and manifest_path is not None:
            poisoned_ids = [
                row["id"]
                for row in rows_to_run
                if cases_by_id[row["id"]].get("rerankOutcome") == "failed(notPrepared)"
                or not cases_by_id[row["id"]].get("rerankScheduled", False)
            ]
            if poisoned_ids:
                row_lookup = {row["id"]: row for row in rows_to_run}
                retry_rows = [row_lookup[row_id] for row_id in poisoned_ids]
                retry_batches = [
                    retry_rows[i : i + CIRCUIT_SAFE_RETRY_CHUNK]
                    for i in range(0, len(retry_rows), CIRCUIT_SAFE_RETRY_CHUNK)
                ]
                retried_cases, _, _, retry_memories = execute_batches(
                    batches=retry_batches,
                    executable=executable,
                    bundle_contents=bundle_contents,
                    work_dir=cond_dir / "retry-batches",
                    name_prefix=f"{system_code}-{condition}-retry",
                    use_context=use_context,
                    manifest_path=manifest_path,
                    timeout_ms=timeout_ms,
                    workers=workers,
                )
                cases_by_id.update(retried_cases)
                all_memories.extend(retry_memories)

    wall_seconds = time.monotonic() - wall_start
    finished_iso = datetime.datetime.now().astimezone().isoformat(timespec="seconds")

    if not environment and reuse_primary_dir is not None:
        primary_meta = json.loads((reuse_primary_dir / f"{system_code}.tsv.json").read_text(encoding="utf-8"))
        environment = primary_meta["environment"]
        request_summary = primary_meta["request_summary"]

    validate_cases(rows, cases_by_id, environment, expect_reranker=manifest_path is not None)

    tsv_path = write_outputs(rows, cases_by_id, cond_dir, system_code)
    (score_dir / f"{system_code}.tsv").write_text(
        tsv_path.read_text(encoding="utf-8"),
        encoding="utf-8",
    )
    run_score(rows, score_dir, variants_path)

    memory = summarize_memory(all_memories, wall_seconds)
    case_summary = summarize_cases(rows, cases_by_id)
    meta = {
        "system": system_code,
        "condition": condition,
        "smoke": smoke,
        "workers": workers,
        "isolate_circuit_breaker": isolate_circuit,
        "rows": len(rows),
        "reused_from_primary": len(reused_cases),
        "executed_rows": len(rows_to_run),
        "started": started_iso,
        "finished": finished_iso,
        "memory": memory,
        "environment": environment,
        "request_summary": request_summary,
        "debuggable_summary": case_summary,
        "sha256": collect_hashes(
            testset_hashes, executable, reranker_executable, variants_path, manifest_path
        ),
    }
    (cond_dir / f"{system_code}.tsv.json").write_text(
        json.dumps(meta, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    return meta


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "executable",
        type=Path,
        help="Path to vChewingDebuggable.app or its Mach-O binary",
    )
    parser.add_argument("out", type=Path, help="Output directory")
    parser.add_argument(
        "--variants",
        type=Path,
        default=None,
        help="Optional variants.tsv path (omit to match the mac-c default scoring rules)",
    )
    parser.add_argument(
        "--system-code",
        default="vchewing-5.2.3",
        help="System stem used for output TSV and score.py",
    )
    parser.add_argument(
        "--manifest",
        type=Path,
        default=None,
        help="Path to DOTF manifest.json (omit for stock factory dictionary)",
    )
    parser.add_argument(
        "--conditions",
        nargs="+",
        choices=DEFAULT_CONDITIONS,
        default=list(DEFAULT_CONDITIONS),
        help="Conditions to execute",
    )
    parser.add_argument(
        "--timeout-ms",
        type=int,
        default=DEFAULT_TIMEOUT_MS,
        help="Per-sentence rerank wait timeout in milliseconds",
    )
    parser.add_argument(
        "--workers",
        type=int,
        default=1,
        help="Number of parallel vChewingDebuggable worker processes",
    )
    parser.add_argument(
        "--isolate-circuit-breaker",
        action="store_true",
        help="Interleave long sentences and retry any circuit-breaker-skipped rows in fresh 2-case batches",
    )
    parser.add_argument(
        "--reuse-primary",
        type=Path,
        default=None,
        help="Reuse identical (keys, empty context) rows from an existing primary output directory",
    )
    parser.add_argument(
        "--smoke",
        action="store_true",
        help="Run a 20-sentence smoke harness before full evaluation",
    )
    return parser.parse_args()


def main() -> None:
    args = parse_args()
    executable, bundle_contents, reranker_executable = resolve_bundle_paths(args.executable)
    variants_path = args.variants.resolve(strict=True) if args.variants is not None else None
    args.out.mkdir(parents=True, exist_ok=True)

    summary = {}
    for condition in args.conditions:
        reuse_dir = args.reuse_primary
        if reuse_dir is None and condition != "primary" and (args.out / "primary" / f"{args.system_code}.cases.jsonl").is_file():
            reuse_dir = args.out / "primary"
        meta = run_condition(
            condition=condition,
            executable=executable,
            bundle_contents=bundle_contents,
            reranker_executable=reranker_executable,
            variants_path=variants_path,
            out_root=args.out,
            system_code=args.system_code,
            manifest_path=args.manifest,
            timeout_ms=args.timeout_ms,
            workers=args.workers,
            isolate_circuit=args.isolate_circuit_breaker,
            reuse_primary_dir=reuse_dir,
            smoke=args.smoke,
        )
        summary[condition] = {
            "rows": meta["rows"],
            "reused_from_primary": meta["reused_from_primary"],
            "memory": meta["memory"],
            "debuggable_summary": meta["debuggable_summary"],
        }
        ds = meta["debuggable_summary"]
        print(
            f"[{args.system_code}:{condition}] rows={meta['rows']} "
            f"wall={meta['memory']['wall_seconds']}s "
            f"footprint_max={meta['memory']['total_lifetime_max_footprint_mb']}MB "
            f"rss_peak={meta['memory']['total_peak_rss_mb']}MB "
            f"applied={ds['rerankAppliedCases']} timeout={ds['rerankTimeoutCases']} "
            f"circuit={ds['rerankCircuitOpenCases']} changed={ds['changedFromDP']}"
        )

    (args.out / "run-summary.json").write_text(
        json.dumps(summary, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )


if __name__ == "__main__":
    main()
