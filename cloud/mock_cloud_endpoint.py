from __future__ import annotations

import json
from datetime import datetime
from pathlib import Path
from typing import Any, Dict, List

from flask import Flask, jsonify, request

app = Flask(__name__)
DATA_FILE = Path("dados.json")


def load_rows() -> List[Dict[str, Any]]:
    if DATA_FILE.exists():
        return json.loads(DATA_FILE.read_text(encoding="utf-8"))
    return []


def save_rows(rows: List[Dict[str, Any]]) -> None:
    DATA_FILE.write_text(json.dumps(rows, ensure_ascii=False, indent=2), encoding="utf-8")


@app.route("/hidroponia", methods=["POST"])
def ingest() -> Any:
    payload = request.get_json(force=True)
    rows = load_rows()
    rows.append(payload)
    save_rows(rows)
    return jsonify({"success": True, "count": len(rows)})


@app.route("/hidroponia", methods=["GET"])
def history() -> Any:
    rows = load_rows()
    mode = request.args.get("mode")
    if mode != "history":
        return jsonify({"items": []})

    start_raw = request.args.get("start")
    end_raw = request.args.get("end")

    def parse_iso(value: str | None) -> datetime | None:
        if not value:
            return None
        try:
            return datetime.fromisoformat(value.replace("Z", "+00:00"))
        except ValueError:
            return None

    start = parse_iso(start_raw)
    end = parse_iso(end_raw)

    filtered: List[Dict[str, Any]] = []
    for row in rows:
        ts_raw = row.get("timestamp")
        try:
            ts = datetime.fromisoformat(str(ts_raw).replace("Z", "+00:00"))
        except ValueError:
            continue
        if start and ts < start:
            continue
        if end and ts > end:
            continue
        filtered.append(row)
    return jsonify({"items": filtered})


if __name__ == "__main__":
    app.run(host="127.0.0.1", port=5000, debug=True)
