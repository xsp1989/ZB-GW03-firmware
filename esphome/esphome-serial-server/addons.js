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
    idle: "空闲",
    receiving: "正在接收固件",
    validating: "固件已收到，正在校验",
    preparing: "正在进入 EFR32 Bootloader",
    flashing: "正在写入 EFR32",
    rebooting: "正在重启 EFR32",
    verifying: "正在验证 EFR32",
    success: "升级完成",
    failed: "升级失败",
  };

  function renderStatus(st) {
    const label = LABEL[st.status] || st.status;
    if (st.status === "success") {
      setBar(100);
      setLine("升级完成：EFR32 已确认运行新固件", "ok");
      setBusy(false);
      return true;
    }
    if (st.status === "failed") {
      setLine("升级失败：" + (st.message || "未知原因"), "err");
      setBusy(false);
      return true;
    }
    if (st.status === "idle") {
      setLine("就绪");
      setBar(0);
      return false;
    }
    if (st.status === "receiving") {
      setLine(label + "（" + (st.received || 0) + " 字节）");
    } else if (st.status === "flashing") {
      setBar(st.progress || 0);
      setLine(label + " " + (st.progress || 0) + "%（" + (st.sent || 0) + " / " + (st.total || 0) + " 字节）");
    } else {
      setLine(label + "…");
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
      setLine("请先选择 EFR32 固件文件（.gbl / .ota）", "err");
      return;
    }
    if (!/\.(gbl|ebl|ota|bin)$/i.test(file.name)) {
      if (!confirm("文件扩展名不是 .gbl/.ebl/.ota/.bin，仍要上传吗？")) return;
    }
    setBusy(true);
    setBar(0);
    setLine("正在上传 " + file.name + "（" + file.size + " 字节）…");

    const form = new FormData();
    form.append("file", file, file.name);

    const xhr = new XMLHttpRequest();
    xhr.open("POST", API, true);
    xhr.upload.onprogress = (e) => {
      if (!e.lengthComputable) return;
      const pct = Math.round((e.loaded / e.total) * 100);
      setBar(pct * 0.5); // first half of the bar is the HTTP upload
      setLine("上传中 " + pct + "%（" + e.loaded + " / " + e.total + " 字节）");
    };
    xhr.onload = () => {
      let body = {};
      try {
        body = JSON.parse(xhr.responseText);
      } catch (e) {}
      if (xhr.status === 200) {
        setLine("上传完成，正在启动 EFR32 升级…");
        poll();
      } else {
        setBusy(false);
        setBar(0);
        setLine("上传被拒绝：" + (body.message || xhr.status), "err");
      }
    };
    xhr.onerror = () => {
      setBusy(false);
      setLine("上传失败：网络错误（设备可能正在重启）", "err");
    };
    xhr.send(form);
  }

  function createCard() {
    header = document.createElement("div");
    header.className = "tab-header";
    header.textContent = "EFR32MG21 固件升级";

    card = document.createElement("div");
    card.id = CARD_ID;
    card.className = "tab-container";
    // The <style> lives inside the card: styles from <head> do not apply inside the
    // <esp-app> shadow root, and this way they move together with the card.
    card.innerHTML =
      "<style>" + STYLE + "</style>" +
      '<div class="sub">Zigbee 射频模块固件（GBL / EBL），通过 ESP32 串口写入</div>' +
      '<div class="row"><input id="efr32-ota-file" type="file" class="btn" accept=".gbl,.ebl,.ota,.bin">' +
      '<button id="efr32-ota-btn">开始升级</button></div>' +
      '<div class="bar"><i id="efr32-ota-bar"></i></div>' +
      '<div class="line" id="efr32-ota-line">就绪</div>' +
      '<div class="hint">升级期间 Zigbee 会中断 1–2 分钟；请先断开 Zigbee2MQTT / serialx 等串口客户端。</div>';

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
