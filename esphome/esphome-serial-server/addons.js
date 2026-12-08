/* EFR32MG21 firmware update panel for the ESPHome web UI.
 *
 * Loaded through `web_server: js_include:` (served as /0.js). It only *adds* a
 * section to the native page: no existing element, handler or global is touched.
 */
(() => {
  const API = "/api/efr32/ota";
  const STATUS = "/api/efr32/ota/status";
  const CARD_ID = "efr32-ota-card";

  const STYLE = `
#${CARD_ID}{display:block;padding:12px 24px 16px;font-family:inherit;font-size:14px;
  line-height:1.5;color:inherit}
#${CARD_ID} .sub{opacity:.7;font-size:12px;margin-bottom:10px}
#${CARD_ID} .row{display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin-bottom:8px}
#${CARD_ID} button{padding:6px 16px;border:0;border-radius:6px;background:#1e88e5;color:#fff;
  font-family:inherit;font-size:14px;cursor:pointer}
#${CARD_ID} button:disabled{background:#9e9e9e;cursor:not-allowed}
#${CARD_ID} .bar{height:8px;border-radius:4px;background:rgba(127,127,127,.3);overflow:hidden;
  margin:8px 0}
#${CARD_ID} .bar>i{display:block;height:100%;width:0;background:#1e88e5;transition:width .2s}
#${CARD_ID} .line{min-height:20px}
#${CARD_ID} .ok{color:#2e7d32}
#${CARD_ID} .err{color:#c62828}
#${CARD_ID} .hint{opacity:.6;font-size:12px;margin-top:8px}
`;

  let polling = null;
  let busy = false;
  let card = null;
  let header = null;

  const esc = (s) =>
    String(s == null ? "" : s).replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" }[c]));

  // The native page is a Lit app rendered into <esp-app>'s shadow root, so the card
  // and its styles have to live there too; document.getElementById() cannot see them.
  function appRoot() {
    const app = document.querySelector("esp-app");
    return app && app.shadowRoot ? app.shadowRoot : document;
  }

  function byId(id) {
    const root = appRoot();
    return root.getElementById ? root.getElementById(id) : document.getElementById(id);
  }

  // Card-scoped lookup also works while the card is temporarily detached, which
  // happens when the native page replaces its columns during loading.
  function el(id) {
    const found = card ? card.querySelector("#" + id) : null;
    return found || byId(id);
  }

  function setLine(text, cls) {
    const node = el("efr32-ota-line");
    if (!node) return;
    node.className = "line" + (cls ? " " + cls : "");
    node.textContent = text;
  }

  function setBar(pct) {
    const node = el("efr32-ota-bar");
    if (node) node.style.width = Math.max(0, Math.min(100, pct)) + "%";
  }

  function setBusy(v) {
    busy = v;
    const btn = el("efr32-ota-btn");
    const input = el("efr32-ota-file");
    if (btn) btn.disabled = v;
    if (input) input.disabled = v;
  }

  const LABEL = {
    idle: "Idle",
    receiving: "Receiving firmware",
    validating: "Firmware received, validating",
    preparing: "Entering EFR32 bootloader",
    flashing: "Writing EFR32",
    rebooting: "Restarting EFR32",
    verifying: "Verifying EFR32",
    success: "Update complete",
    failed: "Update failed",
  };

  function renderStatus(st) {
    const label = LABEL[st.status] || st.status;
    if (st.status === "success") {
      setBar(100);
      setLine("Update complete: EFR32 is confirmed running the new firmware", "ok");
      setBusy(false);
      return true;
    }
    if (st.status === "failed") {
      setLine("Update failed: " + (st.message || "unknown reason"), "err");
      setBusy(false);
      return true;
    }
    if (st.status === "idle") {
      setLine("Ready");
      setBar(0);
      return false;
    }
    if (st.status === "receiving") {
      setLine(label + " (" + (st.received || 0) + " bytes)");
    } else if (st.status === "flashing") {
      setBar(st.progress || 0);
      setLine(label + " " + (st.progress || 0) + "% (" + (st.sent || 0) + " / " + (st.total || 0) + " bytes)");
    } else {
      setLine(label + "...");
    }
    return false;
  }

  function poll() {
    if (polling) return;
    polling = setInterval(async () => {
      try {
        const r = await fetch(STATUS, { cache: "no-store" });
        if (!r.ok) return;
        const st = await r.json();
        const done = renderStatus(st);
        if (done) {
          clearInterval(polling);
          polling = null;
        }
      } catch (e) {
        /* keep polling through transient errors */
      }
    }, 800);
  }

  function upload(file) {
    if (busy) return;
    if (!file) {
      setLine("Please select an EFR32 firmware file first (.gbl / .ota)", "err");
      return;
    }
    if (!/\.(gbl|ebl|ota|bin)$/i.test(file.name)) {
      if (!confirm("The file extension is not .gbl/.ebl/.ota/.bin. Upload anyway?")) return;
    }
    setBusy(true);
    setBar(0);
    setLine("Uploading " + file.name + " (" + file.size + " bytes)...");

    const form = new FormData();
    form.append("file", file, file.name);

    const xhr = new XMLHttpRequest();
    xhr.open("POST", API, true);
    xhr.upload.onprogress = (e) => {
      if (!e.lengthComputable) return;
      const pct = Math.round((e.loaded / e.total) * 100);
      setBar(pct * 0.5); // first half of the bar is the HTTP upload
      setLine("Uploading " + pct + "% (" + e.loaded + " / " + e.total + " bytes)");
    };
    xhr.onload = () => {
      let body = {};
      try {
        body = JSON.parse(xhr.responseText);
      } catch (e) {}
      if (xhr.status === 200) {
        setLine("Upload complete, starting EFR32 update...");
        poll();
      } else {
        setBusy(false);
        setBar(0);
        setLine("Upload rejected: " + (body.message || xhr.status), "err");
      }
    };
    xhr.onerror = () => {
      setBusy(false);
      setLine("Upload failed: network error (the device may be rebooting)", "err");
    };
    xhr.send(form);
  }

  function createCard() {
    header = document.createElement("div");
    header.className = "tab-header";
    header.textContent = "EFR32MG21 firmware update";

    card = document.createElement("div");
    card.id = CARD_ID;
    card.className = "tab-container";
    // The <style> lives inside the card: styles from <head> do not apply inside the
    // <esp-app> shadow root, and this way they move together with the card.
    card.innerHTML =
      "<style>" + STYLE + "</style>" +
      '<div class="sub">Zigbee radio module firmware (GBL / EBL), written through the ESP32 serial port</div>' +
      '<div class="row"><input id="efr32-ota-file" type="file" class="btn" accept=".gbl,.ebl,.ota,.bin">' +
      '<button id="efr32-ota-btn">Start update</button></div>' +
      '<div class="bar"><i id="efr32-ota-bar"></i></div>' +
      '<div class="line" id="efr32-ota-line">Ready</div>' +
      '<div class="hint">Zigbee is interrupted for 1-2 minutes during the update; disconnect Zigbee2MQTT / serialx and any other serial client first.</div>';

    card.querySelector("#efr32-ota-btn").addEventListener("click", () => {
      const input = card.querySelector("#efr32-ota-file");
      upload(input.files && input.files[0]);
    });

    // Resume the display if an upgrade is already running (page refresh).
    fetch(STATUS, { cache: "no-store" })
      .then((r) => (r.ok ? r.json() : null))
      .then((st) => {
        if (!st) return;
        if (st.status && st.status !== "idle") {
          setBusy(true);
          if (!renderStatus(st)) poll();
        }
      })
      .catch(() => {});
  }

  // The native page renders into the <esp-app> shadow root and replaces its columns
  // while loading, which drops nodes appended to them. Re-attach instead of appending
  // once; while the card is in place this is a cheap no-op.
  function attach() {
    if (!card) return false;
    const root = appRoot();
    const column = root.querySelector ? root.querySelector("#col_entities") : null;
    if (!column) return false;
    if (card.parentElement !== column || header.parentElement !== column) {
      column.appendChild(header);
      column.appendChild(card);
    }
    return true;
  }

  createCard();
  let waitedMs = 0;
  let fellBack = false;
  setInterval(() => {
    if (attach()) {
      waitedMs = 0;
      return;
    }
    waitedMs += 500;
    if (!fellBack && waitedMs >= 30000) {
      fellBack = true;
      // Last resort: keep the feature reachable if the native layout never appears.
      document.body.appendChild(header);
      document.body.appendChild(card);
    }
  }, 500);
})();
