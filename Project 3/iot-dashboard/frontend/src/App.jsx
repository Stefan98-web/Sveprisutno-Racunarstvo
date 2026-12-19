import React, { useEffect, useState } from "react";

// The backend runs on the same host as the frontend (RPi), port 8000.
// Override with VITE_API_HOST if the backend runs elsewhere.
const API_HOST = import.meta.env.VITE_API_HOST || window.location.hostname;
const API_URL = `http://${API_HOST}:8000`;
const WS_URL = `ws://${API_HOST}:8000/ws`;

export default function App() {
  const [alert, setAlert] = useState(null);
  const [sensorData, setSensorData] = useState({});
  const [lastAlertTime, setLastAlertTime] = useState(null);
  const [now, setNow] = useState(Date.now());

  const [stopLed, setStopLed] = useState(false);

  // popup state
  const [popup, setPopup] = useState(null);

  const isMobile = window.innerWidth < 768;

  const IDLE_TIMEOUT = 4000;
  const isIdle = !lastAlertTime || now - lastAlertTime > IDLE_TIMEOUT;

  useEffect(() => {
    const t = setInterval(() => setNow(Date.now()), 500);
    return () => clearInterval(t);
  }, []);

  // WebSocket with automatic reconnect (e.g. after a backend restart)
  useEffect(() => {
    let ws;
    let retryTimer;
    let closedByUs = false;

    const connect = () => {
      ws = new WebSocket(WS_URL);

      ws.onmessage = (event) => {
        setAlert(event.data);
        setLastAlertTime(Date.now());
      };

      ws.onclose = () => {
        if (!closedByUs) retryTimer = setTimeout(connect, 2000);
      };
    };

    connect();

    return () => {
      closedByUs = true;
      clearTimeout(retryTimer);
      ws.close();
    };
  }, []);

  useEffect(() => {
    const load = async () => {
      try {
        const res = await fetch(`${API_URL}/sensors/latest`);
        if (!res.ok) return;
        const data = await res.json();
        setSensorData(data);
      } catch (e) {
        console.error(e);
      }
    };

    load();
    const interval = setInterval(load, 2000);
    return () => clearInterval(interval);
  }, []);

  const triggerAction = async () => {
    const newState = !stopLed;
    setStopLed(newState);

    try {
      const res = await fetch(`${API_URL}/action`, {
        method: "POST",
        headers: {
          "Content-Type": "application/json",
        },
        body: JSON.stringify({
          value: newState,
        }),
      });

      if (!res.ok) throw new Error(`HTTP ${res.status}`);

      setPopup({
        type: "success",
        title: "Action sent successfully",
        message: newState
          ? "LED motion detection is now DISABLED. The system will ignore movement-triggered LED activation."
          : "LED motion detection is now ENABLED. The system will react to movement events.",
      });
    } catch (e) {
      setStopLed(!newState); // revert to the previous state, the command did not go through
      setPopup({
        type: "error",
        title: "Action failed",
        message: "Something went wrong while sending command to backend.",
      });
    }
  };

  let parsedAlert = null;
  try {
    parsedAlert = alert ? JSON.parse(alert) : null;
  } catch {}

  return (
    <div
      style={{
        padding: isMobile ? 15 : 30,
        fontFamily: "Inter, Arial",
        background: "#f5f7fb",
        minHeight: "100vh",
      }}
    >
      <h1 style={{ fontSize: isMobile ? 24 : 32, marginBottom: 20 }}>
        IoT Dashboard
      </h1>

      <div style={{ display: "flex", flexDirection: "column", gap: 20 }}>

        {/* SENSOR DATA */}
        <div
          style={{
            background: "#fff",
            borderRadius: 14,
            padding: isMobile ? 15 : 25,
            border: "1px solid #eee",
          }}
        >
          <h2 style={{ fontSize: isMobile ? 18 : 22, marginBottom: 15 }}>
            Sensor Data
          </h2>

          <div
            style={{
              display: "grid",
              gridTemplateColumns: isMobile ? "1fr" : "1fr 1fr",
              gap: 12,
            }}
          >
            {Object.entries(sensorData).map(([k, v]) => (
              <div
                key={k}
                style={{
                  padding: isMobile ? 14 : 18,
                  borderRadius: 12,
                  background: "#fafafa",
                  border: "1px solid #eee",
                }}
              >
                <div style={{ fontSize: 12, color: "#777" }}>{k}</div>
                <div style={{ fontSize: isMobile ? 18 : 22, fontWeight: "bold" }}>
                  {typeof v === "number" ? v.toFixed(4) : v}
                </div>
              </div>
            ))}
          </div>
        </div>

        {/* ALERTS */}
        <div
          style={{
            background: "#fff",
            borderRadius: 14,
            padding: isMobile ? 15 : 25,
            border: "1px solid #eee",
          }}
        >
          <h2 style={{ fontSize: isMobile ? 18 : 22, marginBottom: 10 }}>
            ML Alert
          </h2>

          <div style={{ color: "#888", marginBottom: 15 }}>
            Status: {isIdle ? "IDLE" : "ACTIVE"}
          </div>

          {isIdle ? (
            <div>
              <div style={{ fontWeight: "bold", marginBottom: 6 }}>idle</div>
              <div
                style={{
                  height: 10,
                  background: "#eee",
                  borderRadius: 8,
                  overflow: "hidden",
                }}
              >
                <div
                  style={{
                    width: "100%",
                    height: "100%",
                    background: "#2ecc71",
                  }}
                />
              </div>
            </div>
          ) : !parsedAlert ? (
            <div style={{ color: "#888" }}>No alerts</div>
          ) : (
            <div style={{ display: "flex", flexDirection: "column", gap: 16 }}>
              {Object.entries(parsedAlert).map(([key, value]) => {
                const percent = value * 100;

                const color =
                  key === "violent_movement"
                    ? "#e74c3c"
                    : key === "movement"
                    ? "#f39c12"
                    : "#2ecc71";

                return (
                  <div key={key}>
                    <div
                      style={{
                        display: "flex",
                        justifyContent: "space-between",
                        marginBottom: 6,
                      }}
                    >
                      <strong style={{ fontSize: 14 }}>{key}</strong>
                      <span style={{ fontSize: 12 }}>
                        {percent.toFixed(1)}%
                      </span>
                    </div>

                    <div
                      style={{
                        height: 10,
                        background: "#eee",
                        borderRadius: 8,
                        overflow: "hidden",
                      }}
                    >
                      <div
                        style={{
                          width: `${percent}%`,
                          height: "100%",
                          background: color,
                          transition: "width 0.3s ease",
                        }}
                      />
                    </div>
                  </div>
                );
              })}
            </div>
          )}
        </div>

        {/* BUTTON */}
        <button
          onClick={triggerAction}
          style={{
            width: "100%",
            padding: isMobile ? "16px" : "18px",
            fontSize: isMobile ? 16 : 18,
            borderRadius: 12,
            border: "none",
            background: stopLed ? "#2ecc71" : "#e74c3c",
            color: "white",
            fontWeight: "bold",
            cursor: "pointer",
          }}
        >
          {stopLed
            ? "Start Emitting LED light on movement"
            : "Stop Emitting LED light on movement"}
        </button>
      </div>

      {/* POPUP */}
      {popup && (
        <div
          style={{
            position: "fixed",
            top: 0,
            left: 0,
            width: "100%",
            height: "100%",
            background: "rgba(0,0,0,0.5)",
            display: "flex",
            alignItems: "center",
            justifyContent: "center",
          }}
        >
          <div
            style={{
              background: "#fff",
              padding: 25,
              borderRadius: 14,
              width: isMobile ? "90%" : 400,
            }}
          >
            <h3 style={{ marginBottom: 10 }}>{popup.title}</h3>
            <p style={{ color: "#555", marginBottom: 20 }}>
              {popup.message}
            </p>

            <button
              onClick={() => setPopup(null)}
              style={{
                width: "100%",
                padding: 12,
                borderRadius: 10,
                border: "none",
                background: "#2d6cdf",
                color: "#fff",
                fontWeight: "bold",
                cursor: "pointer",
              }}
            >
              OK
            </button>
          </div>
        </div>
      )}
    </div>
  );
}