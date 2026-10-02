#pragma once

// The whole UI: one self-contained HTML+CSS+JS page embedded in the
// firmware image (no filesystem partition - see partitions.csv). Kept as
// a raw string literal in a header rather than embed_txtfiles, so the
// same source builds under both PlatformIO and plain idf.py/CMake.
static const char WEBUI_PAGE[] = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>vp-pod</title>
<style>
:root { --bg-color: #121214; --card-bg: #1a1a1e; --text-color: #e1e1e6; --accent: #3b82f6; --border: #323238; --input-bg: #202024; }
body { font-family: system-ui, -apple-system, sans-serif; background-color: var(--bg-color); color: var(--text-color); display: flex; justify-content: center; align-items: center; min-height: 100vh; margin: 0; padding: 20px; box-sizing: border-box; }
.container { background-color: var(--card-bg); padding: 24px; border-radius: 12px; box-shadow: 0 8px 24px rgba(0,0,0,0.2); width: 100%; max-width: 400px; }
h1 { margin-top: 0; margin-bottom: 25px; font-size: 2.0rem; text-align: center; color: #fff; }
h2 { margin-top: 0; margin-bottom: 20px; font-size: 1.5rem; text-align: center; color: #fff; }
.form-group { margin-bottom: 16px; }
label { display: flex; align-items: center; justify-content: space-between; font-size: 0.95rem; font-weight: 500; cursor: pointer; gap: 12px; width: 100%; color: var(--text-color); }
input[type="text"], input[type="number"] { background-color: var(--input-bg); border: 1px solid var(--border); color: var(--text-color); padding: 8px 12px; border-radius: 6px; font-size: 0.95rem; outline: none; transition: border-color 0.2s; width: 200px; box-sizing: border-box; }
input[type="text"]:focus, input[type="number"]:focus { border-color: var(--accent); }
input[type="checkbox"] { appearance: none; -webkit-appearance: none; width: 20px; height: 20px; background-color: var(--input-bg); border: 2px solid var(--border); border-radius: 4px; position: relative; cursor: pointer; outline: none; transition: background-color 0.2s, border-color 0.2s; flex-shrink: 0; }
input[type="checkbox"]:hover { border-color: #52525b; }
input[type="checkbox"]:checked { background-color: var(--accent); border-color: var(--accent); }
input[type="checkbox"]::before { content: ""; position: absolute; left: 5px; top: 1px; width: 5px; height: 10px; border: solid white; border-width: 0 2px 2px 0; transform: rotate(45deg) scale(0); transition: transform 0.2s; }
input[type="checkbox"]:checked::before { transform: rotate(45deg) scale(1); }
button { width: 100%; padding: 12px; background-color: var(--accent); border: none; border-radius: 6px; color: #0f172a; font-weight: 600; font-size: 1rem; cursor: pointer; margin-top: 8px; transition: opacity 0.2s; }
button:hover { opacity: 0.9; }
.muted { color: #9a9aa6; font-size: 0.8rem; word-break: break-all; }
.device { display: flex; align-items: center; justify-content: space-between; gap: 12px; padding: 10px 0; border-bottom: 1px solid var(--border); }
.device:last-child { border-bottom: none; }
progress { width: 100%; height: 14px; margin-top: 12px; accent-color: var(--accent); }
input[type="file"] { width: 100%; color: var(--text-color); font-size: 0.9rem; }
button:disabled { opacity: 0.4; cursor: not-allowed; }
.device button { width: auto; margin: 0; padding: 6px 14px; font-size: 0.9rem; background-color: #ef4444; color: #fff; flex-shrink: 0; }
</style>
</head>
<body>
<div class="container">
<h1>vp-pod</h1>
<p id="version" class="muted" style="text-align:center"></p>

<h2>Paired devices</h2>
<div id="devices-list">Loading...</div>
<p id="devices-status"></p>

<h2>Settings</h2>
<form id="settings-form"></form>
<button id="save-settings" type="button">Save settings</button>
<p id="settings-status"></p>

<h2>Firmware update</h2>
<p id="ota-note" class="muted"></p>
<input type="file" id="ota-file" accept=".bin" disabled>
<button id="ota-upload" type="button" disabled>Upload firmware</button>
<progress id="ota-progress" value="0" max="100" style="display:none"></progress>
<p id="ota-status"></p>

<button id="restart">Restart to normal mode</button>
<p id="restart-status"></p>
</div>

<script>
async function loadSettings() {
  const res = await fetch('/api/settings');
  const settings = await res.json();
  const form = document.getElementById('settings-form');
  form.innerHTML = '';
  for (const key in settings) {
    const value = settings[key];
    const row = document.createElement('div');
    row.className = 'form-group';
    const label = document.createElement('label');
    label.textContent = key + ': ';
    let input = document.createElement('input');
    if (typeof value === 'boolean') {
      input.type = 'checkbox';
      input.checked = value;
    } else if (typeof value === 'number') {
      input.type = 'number';
      input.value = value;
    } else {
      input.type = 'text';
      input.value = value;
    }
    input.dataset.key = key;
    input.dataset.type = typeof value;
    label.appendChild(input);
    row.appendChild(label);
    form.appendChild(row);
  }
}

function renderDevices(devices) {
  const list = document.getElementById('devices-list');
  list.textContent = '';
  if (devices.length === 0) {
    list.textContent = 'No paired devices.';
    return;
  }
  devices.forEach(function (d) {
    const row = document.createElement('div');
    row.className = 'device';
    const info = document.createElement('div');
    // textContent, never innerHTML: the name comes from the remote
    // device and is not trusted.
    const name = document.createElement('div');
    name.textContent = d.name || '(unknown device)';
    const mac = document.createElement('div');
    mac.className = 'muted';
    mac.textContent = d.mac;
    info.appendChild(name);
    info.appendChild(mac);
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.textContent = 'Forget';
    btn.addEventListener('click', function () { forgetDevice(d); });
    row.appendChild(info);
    row.appendChild(btn);
    list.appendChild(row);
  });
}

async function loadDevices() {
  try {
    const res = await fetch('/api/devices');
    if (!res.ok) throw new Error(res.status);
    renderDevices(await res.json());
  } catch (e) {
    document.getElementById('devices-list').textContent = 'Bluetooth unavailable.';
  }
}

async function forgetDevice(d) {
  if (!confirm('Forget ' + (d.name || d.mac) + '?')) return;
  const status = document.getElementById('devices-status');
  status.textContent = '';
  try {
    const res = await fetch('/api/forget', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ mac: d.mac })
    });
    if (!res.ok) throw new Error(res.status);
    renderDevices(await res.json());
  } catch (e) {
    status.textContent = 'Could not forget the device.';
    loadDevices();
  }
}

document.getElementById('save-settings').addEventListener('click', async function () {
  const form = document.getElementById('settings-form');
  const payload = {};
  form.querySelectorAll('input').forEach(function (input) {
    const key = input.dataset.key;
    if (input.dataset.type === 'boolean') payload[key] = input.checked;
    else if (input.dataset.type === 'number') payload[key] = Number(input.value);
    else payload[key] = input.value;
  });
  const res = await fetch('/api/settings', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(payload)
  });
  await res.json();
  document.getElementById('settings-status').textContent = 'Saved - restart to apply.';
  loadSettings();
});

document.getElementById('restart').addEventListener('click', function () {
  fetch('/api/restart', { method: 'POST' });
  document.getElementById('restart-status').textContent = 'Restarting...';
});

let otaSlotSize = 0;
let otaBusy = false;

async function loadInfo() {
  try {
    const res = await fetch('/api/info');
    const info = await res.json();
    otaSlotSize = info.slot_size || 0;
    if (info.version) document.getElementById('version').textContent = info.version;
    const note = document.getElementById('ota-note');
    if (info.ota) {
      note.textContent = 'Choose the firmware .bin built for this device. The device restarts into normal mode when done.';
    } else {
      note.textContent = 'Disabled while the AP password is the default (or empty / shorter than 8 characters). Set your own password in Settings, save, restart, and enter AP mode again.';
    }
    document.getElementById('ota-file').disabled = !info.ota;
    document.getElementById('ota-upload').disabled = !info.ota;
  } catch (e) {
    document.getElementById('ota-note').textContent = 'Could not read device info.';
  }
}

document.getElementById('ota-upload').addEventListener('click', function () {
  const file = document.getElementById('ota-file').files[0];
  const status = document.getElementById('ota-status');
  if (!file) { status.textContent = 'Choose a file first.'; return; }
  if (otaSlotSize && file.size > otaSlotSize) {
    status.textContent = 'File is too large for the firmware slot (' + file.size + ' > ' + otaSlotSize + ' bytes).';
    return;
  }
  if (!confirm('Flash ' + file.name + ' (' + file.size + ' bytes)? Do not power off the device during the update.')) return;

  const bar = document.getElementById('ota-progress');
  const btn = document.getElementById('ota-upload');
  bar.style.display = 'block';
  bar.value = 0;
  btn.disabled = true;
  document.getElementById('ota-file').disabled = true;
  otaBusy = true;
  status.textContent = 'Uploading...';

  function finish(msg, ok) {
    otaBusy = false;
    status.textContent = msg;
    if (!ok) {
      bar.style.display = 'none';
      btn.disabled = false;
      document.getElementById('ota-file').disabled = false;
    }
  }

  // XMLHttpRequest rather than fetch(): fetch() has no upload progress.
  // The file goes as the raw request body, not multipart.
  const xhr = new XMLHttpRequest();
  xhr.open('POST', '/api/ota');
  xhr.setRequestHeader('Content-Type', 'application/octet-stream');
  xhr.upload.onprogress = function (e) {
    if (e.lengthComputable) {
      bar.value = Math.round(e.loaded * 100 / e.total);
      status.textContent = 'Uploading... ' + bar.value + '%';
    }
  };
  xhr.upload.onload = function () { status.textContent = 'Verifying...'; };
  xhr.onload = function () {
    if (xhr.status === 200) finish('Update installed. The device is restarting - reconnect to its normal mode.', true);
    else finish('Update failed: ' + (xhr.responseText || xhr.status), false);
  };
  xhr.onerror = function () { finish('Update failed: connection lost.', false); };
  xhr.send(file);
});

// While the page is open and visible, ping the device so its AP idle
// timeout doesn't fire under someone who is still using it. A phone that
// walked away / locked its screen stops pinging, which is the point.
setInterval(function () {
  if (document.visibilityState === 'visible' && !otaBusy) fetch('/api/info').catch(function () {});
}, 30000);

loadSettings();
loadDevices();
loadInfo();
</script>
</body>
</html>
)HTML";