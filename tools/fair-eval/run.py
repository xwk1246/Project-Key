"""Types every row of a frozen test set into one input method and saves what it commits.

Usage:
  python -I run.py projectkey <testset.tsv> <out.tsv> --bin projectkey.exe --models <dir with data.txt, bigram.bin, chars.bin, sentence.bin>
  python -I run.py shanjie    <testset.tsv> <out.tsv> --bin sj-commit.exe
  python -I run.py zeroc      <testset.tsv> <out.tsv> --bin zc-eval.exe --release <0c release folder> --python <python with numpy, onnxruntime>
                                                       --worker <0c checkout>/platforms/neural/runtime/sequence_runtime.py
  python3 -I run.py mac       <testset.tsv> <out.tsv> --bin mac/imedrive.app --chat-bin mac/imedrive-chat.app --source <id>

善解 has a chat and a formal profile and its App picks one by the app being typed into; --profile register (the default)
does the same for the shanjie adapter, and --chat-bin does it for an installed input method on macOS (see README.md, "macOS 安裝版").

Every system gets the same keys: the row's reading on the standard (Daqian) layout, the space bar for the first tone, no
text before the caret, nothing chosen by hand. The test set must match the SHA-256 in its MANIFEST, so a run cannot use a
set that changed after it was frozen. Output: <out.tsv> (id, output, ms = time in key calls) and <out.tsv>.json (what ran).

mac, the secondary conditions (PROTOCOL.md 7.4): with --primary <the same system's primary-condition out.tsv>, a row whose
input is the same as in that run (the same keys, no text before the caret) is not typed again and takes that run's output.
With --probe N as well, N of the remaining rows are typed first; if every one comes out as in the primary run, the rest
take its output too. The out.tsv then has a fourth column, typed (1 = typed in this run, 0 = taken from the primary run).

mac, --commit-wait (PROTOCOL.md 7.4): after the commit key the driver waits until the text has not changed for this long,
and on every tenth row for 500 ms as well. commit_wait_check in <out.tsv>.json has the number of rows checked and the ids
of those whose text still changed; a system with any such row is typed again with --commit-wait 500.
"""
import argparse
import csv
import datetime
import hashlib
import json
import os
import random
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(HERE.parent / "corpus-evaluator"))
from evaluate import to_keys  # noqa: E402  (the key mapping every corpus run in this repo uses)


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def driver_exe(path):
    """The executable to hash: inside imedrive.app or imedrive-chat.app, the binary they launch."""
    return path / "Contents/MacOS/imedrive" if path.suffix == ".app" else path


def check_frozen(testset):
    manifest = testset.with_name("MANIFEST")
    want = dict(line.split("  ", 1)[::-1] for line in manifest.read_text(encoding="utf-8").split("\n") if "  " in line)
    got = sha256(testset)
    if want.get(testset.name) != got:
        sys.exit(f"{testset.name}: SHA-256 {got} is not the one in {manifest}")
    return got


def run(command, stdin_text, env=None):
    result = subprocess.run([str(c) for c in command], input=stdin_text.encode("utf-8"), capture_output=True, env=env)
    sys.stderr.write(result.stderr.decode("utf-8", "replace"))
    if result.returncode:
        sys.exit(f"{Path(str(command[0])).name} exited {result.returncode}")
    outputs = []
    for line in result.stdout.decode("utf-8").splitlines():
        ms, _, text = line.partition("\t")
        outputs.append((text.split("\t")[0], sum(float(x) for x in ms.split(",") if x)))
    return outputs


def profile_of(row):
    """chat or formal: the kind of app the row is typed in. The first sets have no profile column; their chat register is chat."""
    return row.get("profile") or ("chat" if row["register"] == "chat" else "formal")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("system", choices=["projectkey", "shanjie", "zeroc", "mac"])
    p.add_argument("--source", help="mac: the input source id (imedrive --list)")
    p.add_argument("--key-delay", type=int, default=25, help="mac: milliseconds after each key")
    p.add_argument("--commit-wait", type=int, default=200, help="mac: milliseconds the text has to stay unchanged after the commit key; "
                   "every tenth row is checked against a wait of 500 (PROTOCOL.md section 7.4)")
    p.add_argument("testset", type=Path)
    p.add_argument("out", type=Path)
    p.add_argument("--bin", type=Path, required=True, help="the driver; for mac, imedrive.app from mac/build.sh (or a bare imedrive binary)")
    p.add_argument("--chat-bin", type=Path, help="mac: imedrive-chat.app from mac/build.sh; chat rows are typed through it, so an input "
                   "method that picks its settings by app sees them coming from a chat app (see README.md, section macOS 安裝版)")
    p.add_argument("--profile", choices=["register", "chat", "formal"], default="register",
                   help="shanjie: 善解's profile; register (default) types each row with its profile column (sets without one: chat rows "
                        "with chat, the rest with formal), as its App does in a chat app and in other apps; chat or formal uses one profile for every row")
    p.add_argument("--models", type=Path)
    p.add_argument("--release", type=Path)
    p.add_argument("--python", type=Path)
    p.add_argument("--worker", type=Path)
    p.add_argument("--context", action="store_true", help="give each row its text_before as the text before the caret")
    p.add_argument("--primary", type=Path, help="mac: this system's finished primary-condition out.tsv; rows with the same input take its output")
    p.add_argument("--probe", type=int, default=0, help="mac, with --primary: type this many of the other rows first, and the rest only if one differs")
    a = p.parse_args()
    a.bin = a.bin.resolve(strict=True)
    if a.chat_bin:
        a.chat_bin = a.chat_bin.resolve(strict=True)

    testset_sha = check_frozen(a.testset)
    with a.testset.open(encoding="utf-8", newline="") as f:
        rows = list(csv.DictReader(f, delimiter="\t", quoting=csv.QUOTE_NONE))
    meta = {"system": a.system, "testset": a.testset.name, "testset_sha256": testset_sha, "context": a.context,
            "binary": a.bin.name, "binary_sha256": sha256(driver_exe(a.bin)), "started": datetime.datetime.now().astimezone().isoformat(timespec="seconds")}
    before = [r["text_before"] if a.context else "" for r in rows]
    # "<text before the caret>\t<keys>" for the Project Key and 0c drivers, plain keys without context.
    stdin = "".join((f"{b}\t" if b else "") + to_keys(r["zhuyin"]) + "\n" for b, r in zip(before, rows))

    if a.system == "projectkey":
        files = {name: a.models / name for name in ("data.txt", "bigram.bin", "chars.bin", "sentence.bin")}
        meta["models"] = {name: sha256(path) for name, path in files.items()}
        env = {k: v for k, v in os.environ.items() if not k.startswith("PK_")}
        env["PK_DEFER"] = "1"  # rerank after each key, as the front ends do (Composer::refine)
        outputs = run([a.bin, files["data.txt"], files["bigram.bin"]], stdin, env)
    elif a.system == "shanjie":
        meta["profile"] = a.profile
        profiles = [a.profile if a.profile != "register" else profile_of(r) for r in rows]
        outputs = [None] * len(rows)
        with tempfile.TemporaryDirectory() as tmp:
            for profile in ("chat", "formal"):
                picked = [i for i, x in enumerate(profiles) if x == profile]
                if not picked:
                    continue
                rows_file = Path(tmp) / f"rows-{profile}.txt"
                # context|sentence|reading; the sentence is only used by 善解's own judge, which sj-commit does not print.
                rows_file.write_text("".join(f"{before[i]}|{rows[i]['sentence']}|{rows[i]['zhuyin']}\n" for i in picked), encoding="utf-8")
                got = run([a.bin, rows_file, profile], "")
                if len(got) != len(picked):
                    sys.exit(f"sj-commit {profile}: {len(got)} outputs for {len(picked)} rows")
                for i, o in zip(picked, got):
                    outputs[i] = o
    elif a.system == "mac":  # an installed macOS input method, typed into a text view by mac/imedrive
        meta["source"], meta["commit_wait_ms"] = a.source, a.commit_wait
        got = Path(str(a.out) + ".partial.tsv")  # imedrive resumes from the rows a stopped run left here
        got.parent.mkdir(parents=True, exist_ok=True)
        if a.chat_bin:
            meta["chat_binary"], meta["chat_binary_sha256"] = a.chat_bin.name, sha256(driver_exe(a.chat_bin))
        # A rerun resumes from the partial file only under the settings that wrote it: otherwise rows typed through another
        # driver, input source or context setting would be kept and recorded as this run's.
        run_settings = {k: meta.get(k) for k in ("testset_sha256", "source", "context", "binary_sha256", "chat_binary_sha256", "commit_wait_ms")}
        settings_file = Path(str(a.out) + ".partial.json")
        if got.exists():
            if not settings_file.exists() or json.loads(settings_file.read_text(encoding="utf-8")) != run_settings:
                sys.exit(f"{got} was written with other settings, or with no record of them; delete it to start over")
        else:
            settings_file.write_text(json.dumps(run_settings) + "\n", encoding="utf-8")
        # Without --chat-bin every row goes through --bin; with it, chat-profile rows go through --chat-bin and the rest through --bin.
        # Both write to the same partial file, which imedrive appends to and skips the ids already in.
        runs = [(a.bin, rows)] if not a.chat_bin else [(a.chat_bin, [r for r in rows if profile_of(r) == "chat"]),
                                                       (a.bin, [r for r in rows if profile_of(r) != "chat"])]
        typed_before = dict(zip((r["id"] for r in rows), before))
        first, need = {}, [r["id"] for r in rows]  # the primary run's outputs, and the rows this run has to type
        if a.primary:
            was = json.loads(Path(str(a.primary) + ".json").read_text(encoding="utf-8"))
            if was["context"] or any(was.get(k) != meta.get(k) for k in ("source", "binary_sha256", "chat_binary_sha256")):
                sys.exit(f"{a.primary} is not a primary-condition run of this input source through these drivers")
            check_frozen(a.testset.with_name(was["testset"]))
            with a.testset.with_name(was["testset"]).open(encoding="utf-8", newline="") as f:
                first_keys = {r["id"]: to_keys(r["zhuyin"]) for r in csv.DictReader(f, delimiter="\t", quoting=csv.QUOTE_NONE)}
            first = {x["id"]: x for x in csv.DictReader(a.primary.open(encoding="utf-8", newline=""), delimiter="\t", quoting=csv.QUOTE_NONE)}
            if set(first) != set(need) or set(first_keys) != set(need):
                sys.exit(f"{a.primary} does not have the rows of {a.testset.name}")
            need = [r["id"] for r in rows if typed_before[r["id"]] or to_keys(r["zhuyin"]) != first_keys[r["id"]]]
            meta["primary"] = {"file": a.primary.name, "sha256": sha256(a.primary)}

        def read_typed():
            if not got.exists():
                return {}
            return {x["id"]: x for x in csv.DictReader(got.open(encoding="utf-8", newline=""), delimiter="\t", quoting=csv.QUOTE_NONE)}

        def type_rows(ids, tmp):
            done = read_typed()
            for n, (driver, part) in enumerate(runs):
                part = [r for r in part if r["id"] in ids and r["id"] not in done]
                if not part:
                    continue
                keys = Path(tmp) / f"keys-{n}.tsv"
                keys.write_text("".join(f"{r['id']}\t{typed_before[r['id']]}\t{to_keys(r['zhuyin'])}\n" for r in part), encoding="utf-8")
                args = ["--source", a.source, "--rows", keys, "--out", got.resolve(), "--key-delay", str(a.key_delay), "--commit-wait", str(a.commit_wait)]
                args += ["--context"] if a.context else []
                if driver.suffix == ".app":
                    # imedrive.app (mac/build.sh), launched through LaunchServices so input methods see its bundle identifier;
                    # `open` does not pass imedrive's exit status on, so a stopped run shows up as missing rows below
                    command = ["/usr/bin/open", "-W", "-n", driver, "--args"] + args
                else:
                    command = [driver] + args
                result = subprocess.run([str(c) for c in command])
                if result.returncode:
                    sys.exit(f"imedrive exited {result.returncode}")
            typed = read_typed()
            missing = [r["id"] for r in rows if r["id"] in ids and r["id"] not in typed]
            if missing:
                sys.exit(f"imedrive left {len(missing)} rows untyped (first: {missing[0]}); rerun to resume"
                         + ("" if typed else "; it wrote no output at all: for imedrive.app check that the app started"))
            return typed

        with tempfile.TemporaryDirectory() as tmp:
            if a.primary and 0 < a.probe < len(need):
                probe = random.Random(20261208).sample(need, a.probe)
                typed = type_rows(set(probe), tmp)
                differ = sum(typed[i]["output"] != first[i]["output"] for i in probe)
                meta["probe"] = {"rows": a.probe, "differing": differ}
                if not differ:
                    need = []
            typed = type_rows(set(need), tmp)
        # a row typed in this run keeps what was typed, also one a stopped run typed before the rows to type were narrowed
        outputs = [(x["output"], float(x["ms"])) for x in (typed.get(r["id"]) or first[r["id"]] for r in rows)]
        if a.primary:
            meta["typed_rows"] = sum(r["id"] in typed for r in rows)
        checked = [x for x in typed.values() if x.get("late")]  # imedrive's check on the commit wait
        meta["commit_wait_check"] = {"rows": len(checked), "changed": [x["id"] for x in checked if x["late"] == "1"]}
    else:
        settings = Path(tempfile.mkdtemp())  # an empty folder: 0c's fresh-install settings
        meta["models"] = {"select/model.onnx": sha256(a.release / "models/select/model.onnx")}
        outputs = run([a.bin, "-data", a.release / "assets/data", "-settings-dir", settings, "-package", a.release / "models/select",
                       "-python", a.python, "-worker", a.worker], stdin)

    if len(outputs) != len(rows):
        sys.exit(f"{len(outputs)} outputs for {len(rows)} rows")
    a.out.parent.mkdir(parents=True, exist_ok=True)
    with a.out.open("w", encoding="utf-8", newline="\n") as f:
        f.write("id\toutput\tms" + ("\ttyped" if a.primary else "") + "\n")
        for r, (text, ms) in zip(rows, outputs):
            if not ("\t" not in text and "\n" not in text):
                raise AssertionError("Failed check: '\\t' not in text and '\\n' not in text")
            f.write(f"{r['id']}\t{text}\t{ms:.3f}" + (f"\t{int(r['id'] in typed)}" if a.primary else "") + "\n")
    meta["finished"] = datetime.datetime.now().astimezone().isoformat(timespec="seconds")
    meta["rows"] = len(rows)
    Path(str(a.out) + ".json").write_text(json.dumps(meta, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    if a.system == "mac":
        got.unlink(missing_ok=True)  # no partial file when every row took the primary run's output
        settings_file.unlink()
    print(f"{a.system}: {len(rows)} rows -> {a.out}")


if __name__ == "__main__":
    main()
