# Smart Water Meter & Leak Detector — Backend & Dashboard 


Prepared by: **Semira Nesru** (Backend, SQLite Database & Web Dashboard)
## Preview
![Smart Water Meter & Leak Detector Dashboard](assets/dashboard.png)
## Files Included
- `main.py` — FastAPI backend server with SQLite persistence (`water_meter.db`), leak verification rules, and dashboard hosting.
- `index.html` — Interactive PC & mobile web dashboard (Chart.js live graph, solenoid valve controls, leak alerts, recent SQLite logs, and test simulator buttons).
- `requirements.txt` — Python dependencies.

## Quick Start
```bash
python3 -m venv venv
source venv/bin/activate
pip install -r requirements.txt
uvicorn main:app --host 0.0.0.0 --port 8000 --reload
```

- **Open Dashboard:** `http://127.0.0.1:8000` (or `http://<server-ip>:8000` from a phone on the same Wi-Fi/hotspot)
- **Swagger API Docs:** `http://127.0.0.1:8000/docs`

## ESP32 Firmware Integration Contract
- **Endpoint:** `POST http://<server-ip>:8000/api/telemetry`
- **Interval:** Every `2s` while water is flowing; every `10s` when idle.
- **Request JSON:**
```json
{
  "device_id": "esp32_meter_01",
  "flow_rate_lpm": 4.25,
  "total_volume_liters": 18.60,
  "valve_state": "OPEN",
  "leak_status": "NORMAL"
}
```
  - `valve_state`: `"OPEN"` or `"CLOSED"`
  - `leak_status`: `"NORMAL"`, `"WARNING"`, or `"LEAK_CONFIRMED"`
- **Response JSON:**
```json
{
  "status": "ok",
  "command_valve": "OPEN"
}
```
  - Read `command_valve` (`"OPEN"` or `"CLOSE"`) to drive the solenoid valve relay when a remote shut-off or burst spike occurs.
