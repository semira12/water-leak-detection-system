import sqlite3
from datetime import datetime
from pathlib import Path
from typing import Literal, Optional

from fastapi import FastAPI
from fastapi.middleware.cors import CORSMiddleware
from fastapi.responses import FileResponse
from pydantic import BaseModel

BASE_DIR = Path(__file__).resolve().parent
DB_PATH = BASE_DIR / "water_meter.db"
INDEX_HTML = BASE_DIR / "index.html"

app = FastAPI(title="Smart Water Meter API - Group 90")

# Allow browser dashboard (PC/mobile) to call the API without CORS errors
app.add_middleware(
    CORSMiddleware,
    allow_origins=["*"],
    allow_credentials=True,
    allow_methods=["*"],
    allow_headers=["*"],
)

# In-memory target valve state sent back to ESP32 on every telemetry POST
current_valve_command = "OPEN"

# Track start time of continuous low flow / burst spikes (seconds)
low_flow_start: Optional[float] = None
burst_flow_start: Optional[float] = None


def get_conn():
    conn = sqlite3.connect(str(DB_PATH))
    conn.row_factory = sqlite3.Row
    return conn


def init_db():
    conn = get_conn()
    cur = conn.cursor()
    cur.execute("""
        CREATE TABLE IF NOT EXISTS consumption_logs (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            timestamp DATETIME DEFAULT CURRENT_TIMESTAMP,
            flow_rate_lpm REAL NOT NULL,
            total_volume_liters REAL NOT NULL,
            valve_state TEXT DEFAULT 'OPEN',
            leak_status TEXT DEFAULT 'NORMAL'
        );
    """)
    cur.execute("""
        CREATE TABLE IF NOT EXISTS leak_alerts (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            timestamp DATETIME DEFAULT CURRENT_TIMESTAMP,
            alert_type TEXT NOT NULL,
            flow_rate_at_trigger REAL NOT NULL,
            auto_shutoff_triggered BOOLEAN DEFAULT 0,
            is_resolved BOOLEAN DEFAULT 0
        );
    """)
    conn.commit()
    conn.close()


init_db()


class TelemetryPayload(BaseModel):
    device_id: str
    flow_rate_lpm: float
    total_volume_liters: float
    valve_state: Literal["OPEN", "CLOSED"]
    leak_status: Literal["NORMAL", "WARNING", "LEAK_CONFIRMED"]


class ValveCommand(BaseModel):
    command: Literal["OPEN", "CLOSE"]


def check_and_log_leaks(flow_rate: float, conn: sqlite3.Connection):
    """Applies the two backend leak verification rules from the design doc."""
    global low_flow_start, burst_flow_start, current_valve_command
    now = datetime.now().timestamp()
    cur = conn.cursor()

    # Rule 1: Continuous Low Flow (Seepage): 0.15 to 1.50 L/min for > 180 seconds
    if 0.15 <= flow_rate <= 1.50:
        if low_flow_start is None:
            low_flow_start = now
        elif (now - low_flow_start) > 180:
            cur.execute(
                """
                INSERT INTO leak_alerts (alert_type, flow_rate_at_trigger, auto_shutoff_triggered)
                VALUES (?, ?, ?)
                """,
                ("CONTINUOUS_LOW_FLOW", flow_rate, 0),
            )
            low_flow_start = now
    else:
        low_flow_start = None

    # Rule 2: Sudden Flow Spike (Burst): > 12.0 L/min for > 5 seconds
    if flow_rate > 12.0:
        if burst_flow_start is None:
            burst_flow_start = now
        elif (now - burst_flow_start) > 5:
            cur.execute(
                """
                INSERT INTO leak_alerts (alert_type, flow_rate_at_trigger, auto_shutoff_triggered)
                VALUES (?, ?, ?)
                """,
                ("BURST_SPIKE", flow_rate, 1),
            )
            current_valve_command = "CLOSE"
            burst_flow_start = now
    else:
        burst_flow_start = None


@app.get("/")
def serve_dashboard():
    """Serves the interactive web dashboard directly from FastAPI."""
    return FileResponse(str(INDEX_HTML))


@app.post("/api/telemetry")
def ingest_telemetry(payload: TelemetryPayload):
    conn = get_conn()
    cur = conn.cursor()

    cur.execute(
        """
        INSERT INTO consumption_logs (flow_rate_lpm, total_volume_liters, valve_state, leak_status)
        VALUES (?, ?, ?, ?)
        """,
        (
            payload.flow_rate_lpm,
            payload.total_volume_liters,
            payload.valve_state,
            payload.leak_status,
        ),
    )

    check_and_log_leaks(payload.flow_rate_lpm, conn)
    conn.commit()
    conn.close()

    return {
        "status": "ok",
        "command_valve": current_valve_command,
    }


@app.get("/api/dashboard")
def get_dashboard():
    conn = get_conn()
    cur = conn.cursor()

    latest = cur.execute(
        "SELECT * FROM consumption_logs ORDER BY id DESC LIMIT 1"
    ).fetchone()

    history = cur.execute(
        "SELECT timestamp, flow_rate_lpm, total_volume_liters, valve_state, leak_status "
        "FROM consumption_logs ORDER BY id DESC LIMIT 50"
    ).fetchall()

    alerts = cur.execute(
        "SELECT * FROM leak_alerts ORDER BY id DESC LIMIT 20"
    ).fetchall()

    conn.close()

    return {
        "latest": dict(latest) if latest else None,
        "command_valve": current_valve_command,
        "history": [dict(row) for row in reversed(history)],
        "alerts": [dict(row) for row in alerts],
    }


@app.post("/api/valve")
def set_valve(body: ValveCommand):
    global current_valve_command
    current_valve_command = body.command
    return {"status": "ok", "command_valve": current_valve_command}
