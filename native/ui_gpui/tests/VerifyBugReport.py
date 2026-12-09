"""Verify one fresh corrupt-media run after the real player has closed."""
import argparse
import json
import re
import sys
from pathlib import Path


def check_cadence(rows, tolerance_ms=1500):
    heartbeats = [r for r in rows if (r["category"], r["event"]) == ("journal", "heartbeat")]
    if len(heartbeats) < 2:
        raise ValueError("Fewer than two heartbeat samples")
    elapsed = []
    for row in heartbeats:
        ms = row.get("elapsed_ms")
        if type(ms) is not int or ms < 0:
            raise ValueError("Invalid heartbeat elapsed_ms")
        elapsed.append(ms)
    for previous, current in zip([0] + elapsed, elapsed):
        if abs(current - previous - 10000) > tolerance_ms:
            raise ValueError(f"Unexpected heartbeat interval of {current - previous} ms")
    return elapsed


def native_failure(row, engine):
    if (row.get("category"), row.get("severity"), row.get("engine")) != ("native playback", "error", engine):
        return None
    expected = {"vlc": ("worker-launch", "win32"), "directshow": ("source-rejected", "hresult")}[engine]
    if (row.get("event"), row.get("code_domain")) != expected:
        return None
    gen, line, code = row.get("generation"), row.get("line"), row.get("evidence")
    if type(gen) is not int or gen <= 0 or type(line) is not int or line <= 0 or type(code) is not int or code == 0:
        return None
    function, source = row.get("function"), row.get("source")
    if not isinstance(function, str) or not function or not isinstance(source, str):
        return None
    source = source.replace("\\", "/")
    if not re.fullmatch(r"native/src/[\w-]+\.cpp", source):
        return None
    return {"source": source, "line": line, "function": function, "generation": gen, "domain": expected[1],
            "numeric_code": code, "display_code": f"0x{code & 0xffffffff:08X}" if expected[1] == "hresult" else str(code)}


def verify(directory, source_build, forbid, engine="directshow"):
    if not re.fullmatch(r"[a-fA-F0-9]{64}", source_build):
        raise ValueError("Invalid source build identifier")
    rows = []
    for index in range(8):
        path = directory / f"report-{index:02d}.jsonl"
        if not path.exists():
            continue
        with path.open("rb") as stream:
            data = stream.read(256 * 1024 + 1)
        if len(data) > 256 * 1024 or not data.endswith(b"\n"):
            raise ValueError("Oversized or incomplete journal segment")
        for line in data.decode("utf-8").splitlines():
            row = json.loads(line)
            if not isinstance(row, dict) or row.get("schema") != 1:
                raise ValueError("Invalid journal record")
            if forbid and forbid.casefold() in json.dumps(row, ensure_ascii=False).casefold():
                raise ValueError("A private test filename entered the report")
            rows.append(row)
    sessions = {r["session"] for r in rows if r["event"] == "session_started"
                and str(r["source_build"]).upper() == source_build.upper()}
    if len(sessions) != 1:
        raise ValueError("Expected one fresh session from the target build")
    session = sessions.pop()
    rows = [r for r in rows if r["session"] == session]
    sequences = set()
    for row in rows:
        seq = row.get("sequence")
        if type(seq) is not int or seq <= 0 or seq in sequences:
            raise ValueError("Invalid or duplicate receipt sequence")
        sequences.add(seq)
        if str(row["source_build"]).upper() != source_build.upper():
            raise ValueError("Inconsistent build within the session")
    rows.sort(key=lambda r: r["sequence"])
    times = check_cadence(rows)
    if rows[-1]["event"] != "session_ended" or rows[-1]["elapsed_ms"] < times[-1]:
        raise ValueError("Missing orderly journal shutdown")
    for row in rows:
        native = native_failure(row, engine)
        if native is not None:
            return {"session": session, "heartbeats_ms": times, "records": len(rows),
                    "native": native}
    raise ValueError("Missing the real native open failure and its source location")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("source_build")
    parser.add_argument("--forbid-text")
    parser.add_argument("--engine", choices=["vlc", "directshow"], default="directshow")
    args = parser.parse_args()
    try:
        print(json.dumps(verify(args.directory, args.source_build, args.forbid_text, args.engine)))
    except (ValueError, KeyError, TypeError, OSError) as error:
        sys.exit(f"Invalid player report: {error}")
