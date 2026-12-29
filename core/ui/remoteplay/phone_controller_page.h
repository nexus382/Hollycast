// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <string>

namespace remoteplay {

// Inline the shared client on the two dedicated pages. Pairing should not
// require another network round trip or change the streaming client.
inline std::string phoneControllerPage(const char *html)
{
	static constexpr char profileStyle[] = R"CSS(
  .phone-profiles { margin:14px 0; padding:12px; border:1px solid #536271; border-radius:10px; }
  .phone-profiles legend { padding:0 5px; font-size:14px; font-weight:650; }
  .phone-profiles .profile-row { display:grid; grid-template-columns:minmax(0,1fr) auto; align-items:end; gap:8px; margin-bottom:8px; }
  .phone-profiles label { display:block; margin:0; font-size:13px; }
  .phone-profiles input[type="text"], .phone-profiles select {
    display:block; box-sizing:border-box; width:100%; min-height:40px; margin-top:4px;
    padding:8px; border:1px solid #536271; border-radius:8px; background:#14202a; color:#eef5fa; font:inherit;
  }
  .phone-profiles button { min-height:40px; }
  .phone-profiles button:disabled { opacity:.55; }
  .phone-profiles :focus-visible { outline:2px solid #ffe0ad; outline-offset:2px; }
  .phone-profiles [role="status"] { min-height:1.2em; margin:8px 0 0; font-size:13px; }
)CSS";
	static constexpr char client[] = R"JS(<script>
function phonePairing(status, join, reset) {
  // Keep only the current page's successful pairing in memory. Every retry
  // goes through login again and must claim the original Maple port.
  let saved, attempt, retryTimer, deadline, retries = 0;
  // A login whose upgrade failed can still reserve the port for the
  // host's ten-second join timeout. Allow a final retry after expiry.
  const delays = [300, 700, 2200, 10500];
  let wakeLock, acquiring = false;
  async function updateWakeLock() {
    if (!saved || document.hidden) {
      wakeLock?.release().catch(() => {});
      wakeLock = undefined;
    } else if (navigator.wakeLock && !wakeLock && !acquiring) {
      acquiring = true;
      try {
        const lock = await navigator.wakeLock.request("screen");
        if (!saved || document.hidden) await lock.release();
        else {
          wakeLock = lock;
          lock.addEventListener("release", () => { if (wakeLock === lock) wakeLock = undefined; });
        }
      } catch {} finally { acquiring = false; }
    }
  }
  document.addEventListener("visibilitychange", updateWakeLock);
  function cancel() {
    clearTimeout(retryTimer);
    clearTimeout(deadline);
    attempt?.abort();
    attempt = saved = undefined;
    updateWakeLock();
    retries = 0;
  }
  function lost(message, retry = true) {
    clearTimeout(deadline);
    clearTimeout(retryTimer);
    attempt?.abort();
    attempt = undefined;
    reset();
    if (!retry || !saved || retries >= delays.length) {
      cancel();
      status.textContent = message;
      return;
    }
    status.textContent = "Connection lost. Reconnecting…";
    retryTimer = setTimeout(() => {
      if (saved) connect(saved, true);
    }, delays[retries++]);
  }
  async function connect(body, retry = false) {
    if (attempt) return;
    if (!retry) cancel();
    const current = new AbortController();
    attempt = current;
    status.textContent = retry ? "Reconnecting…" : "Connecting to Hollycast…";
    deadline = setTimeout(() => {
      if (attempt === current) lost("Connection timed out. Check Hollycast and reconnect.");
    }, retry ? 3000 : 10000);
    try {
      const response = await fetch("/api/login", {method:"POST", headers:{"Content-Type":"application/json"},
        body:JSON.stringify(body), signal:current.signal});
      const result = await response.json().catch(() => ({}));
      if (attempt !== current) return;
      if (!response.ok) {
        lost(result.error || "Could not connect to Hollycast.", response.status === 409 || response.status >= 500);
        return;
      }
      join(result, () => {
        if (attempt !== current) return false;
        clearTimeout(deadline);
        saved = {pin:body.pin, player:result.player};
        updateWakeLock();
        retries = 0;
        attempt = undefined;
        status.textContent = "";
        return true;
      });
    } catch (error) {
      if (attempt === current) lost(error.message || "Could not connect to Hollycast.");
    }
  }
  return {connect, lost, cancel};
}
function phoneProfiles(get, storageKey, snapshot, apply) {
  const name = get("profile-name");
  const list = get("profile-list");
  const load = get("profile-load");
  const remove = get("profile-remove");
  const status = get("profile-status");
  const limit = 20;
  let profiles = new Map();
  try {
    const saved = JSON.parse(window.localStorage.getItem(storageKey));
    if (Array.isArray(saved)) {
      for (const entry of saved.slice(0, limit)) {
        if (typeof entry?.name === "string" && entry.name.trim() && entry.name.length <= 40 && entry.settings)
          profiles.set(entry.name, entry.settings);
      }
    }
  } catch {}
  function updateActions() {
    load.disabled = remove.disabled = !profiles.has(list.value);
  }
  function refresh(selected = "") {
    const placeholder = document.createElement("option");
    placeholder.value = "";
    placeholder.textContent = profiles.size ? "Choose a profile" : "No saved profiles";
    list.replaceChildren(placeholder);
    for (const label of profiles.keys()) {
      const option = document.createElement("option");
      option.value = option.textContent = label;
      list.appendChild(option);
    }
    list.value = selected;
    updateActions();
  }
  function persist(updated) {
    try {
      const entries = Array.from(updated, ([name, settings]) => ({name, settings}));
      window.localStorage.setItem(storageKey, JSON.stringify(entries));
      profiles = updated;
      return true;
    } catch {
      status.textContent = "This browser could not store the change.";
      return false;
    }
  }
  get("profile-save").addEventListener("click", () => {
    const label = name.value.trim();
    if (!label || label.length > 40) {
      status.textContent = "Enter a name of 1–40 characters.";
      name.focus();
      return;
    }
    if (!profiles.has(label) && profiles.size >= limit) {
      status.textContent = "Remove a profile before adding another.";
      return;
    }
    const updated = new Map(profiles).set(label, snapshot());
    if (!persist(updated)) return;
    name.value = "";
    refresh(label);
    status.textContent = "Saved " + label + ".";
  });
  list.addEventListener("change", updateActions);
  load.addEventListener("click", () => {
    const label = list.value;
    if (!profiles.has(label)) return;
    if (apply(profiles.get(label)) === false) {
      status.textContent = "This profile contains invalid settings.";
      return;
    }
    status.textContent = "Loaded " + label + ".";
  });
  remove.addEventListener("click", () => {
    const label = list.value;
    const updated = new Map(profiles);
    if (!updated.delete(label) || !persist(updated)) return;
    refresh();
    status.textContent = "Removed " + label + ".";
    list.focus();
  });
  refresh();
}
</script>
)JS";
	std::string page(html);
	page.insert(page.find("</style>"), profileStyle);
	page.insert(page.find("<script>"), client);
	return page;
}

} // namespace remoteplay
