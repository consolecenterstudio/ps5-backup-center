// Native save handoff uses its own API and explicit incoming-write window.
function nativeSyncCard() {
  return `<p class="actions"><button class="secondary" data-native-open>${esc(T("Native save sync"))}</button><span class="hint">${esc(T("Sync before playing"))}</span></p>`;
}

async function nativeSyncOpen() {
  const box = document.createElement("div");
  box.className = "modal native-sync";
  box.setAttribute("role", "dialog"); box.setAttribute("aria-modal", "true"); box.setAttribute("aria-label", T("Native save sync"));
  box.innerHTML = `<div class="dialog" style="max-width:min(1100px,94vw)"><h2>${esc(T("Native save sync"))}</h2><p class="hint">${esc(T("Wait for completion before launching a game. This window cannot block home-screen launches."))}</p><div data-native-body></div><div class="actions"><button class="secondary" data-native-dismiss>${esc(T("Close"))}</button></div></div>`;
  document.body.appendChild(box);
  const view = box.querySelector("[data-native-body]");
  let status = {}, prefs = {}, profiles = {}, plan = {}, polling = false;
  let ownedWindow = "";
  const request = (operation) => api("/sync/native/" + operation);
  const send = (operation, body) => post("/sync/native/" + operation, body);
  const savePrefs = (body, reviewed = prefs) => send("prefs", { ...body, ...(reviewed.prefs_revision ? { prefs_revision: reviewed.prefs_revision } : {}) });
  const userName = (consoleId, userId) => {
    const inventory = (profiles.inventories || {})[consoleId] || {};
    const user = (inventory.accounts || []).find((account) => account.user_id === userId);
    return `${inventory.name || consoleId || "PS5"} / ${(user && user.name) || userId} (${userId || "?"})`;
  };
  const destination = (row) => userName(plan.console_id || status.console_id, row.user_id);
  const source = (row) => row.repair_required || row.action === "pull" || row.pending_action === "pull" ? T("NAS depot") : T("This PS5");
  const actionable = (row) => ["pull", "publish", "confirm_baseline"].includes(row.action) && (row.action !== "pull" || (ownedWindow && status.window_open && status.window_id === ownedWindow));
  const followed = (row) => !!(prefs.follow_all || (prefs.followed_saves || {})[row.key]);
  const replacementEligible = (row) => {
    const proof = ((prefs.validated || {})[row.profile_id] || {})[row.platform] || {};
    return proof.recovery && proof.gameplay && (proof.full_set_titles || {})[row.title_id];
  };
  function render() {
    if (!box.isConnected) return;
    const rows = plan.rows || [];
    const pending = status.runtime && status.runtime.pending_uploads;
    view.innerHTML = `<p role="status"><b>${esc(T(status.sync_ready ? "Sync ready" : status.message || (status.enabled ? "Checking saves" : "Not configured")))}</b></p>` +
      `<p class="hint">${esc(T(status.sync_ready ? "NAS checked; other PS5 may have unpublished changes" : "The other PS5 may have unpublished changes even after checking the NAS."))}</p>` +
      (status.error ? `<p class="error">${esc(T(status.error))}</p>` : "") +
      `<p>${esc(T("Pending uploads"))}: ${esc(T(pending ? "Yes" : "No"))} &middot; ${esc(T("Incoming window"))}: ${esc(T(status.window_open ? "Open" : "Closed"))}</p>` +
      (status.recovery && (status.recovery.incoming_paused || status.recovery.reconciliation_required) ? `<p class="error">${esc(T("Incoming saves are paused for recovery. Verified backups remain preserved."))}</p>` : "") +
      `<div class="actions"><button class="primary" data-native-enter ${!status.enabled ? "disabled" : ""}>${esc(T("Sync before playing"))}</button><button class="secondary" data-native-refresh>${esc(T("Refresh plan"))}</button><button class="secondary" data-native-map>${esc(T("Profile mappings"))}</button><button class="secondary" data-native-setup>${esc(T("Setup"))}</button><button class="secondary" data-native-end ${!status.window_open ? "disabled" : ""}>${esc(T("Close sync window"))}</button>${prefs.remote_id ? `<button class="secondary" data-native-toggle>${esc(T(status.enabled ? "Pause backups and publishing" : "Resume backups and publishing"))}</button>` : ""}</div>` +
      `<p class="hint">${esc(T("All completed versions and both pre-transfer backups are kept indefinitely."))}</p>` +
      `<div style="overflow:auto"><table style="width:100%"><thead><tr><th>${esc(T("Apply"))}</th><th>${esc(T("Save / Profile"))}</th><th>${esc(T("Source / Planned write"))}</th><th>${esc(T("Status / Copies"))}</th></tr></thead><tbody>` +
      rows.map((row, index) => `<tr><td><input type="checkbox" data-native-row="${index}" ${actionable(row) ? "" : "disabled"} aria-label="${esc(T("Select") + " " + (row.title_id || row.user_id))}"></td><td>${esc(row.local && row.local.title || row.title_id || "")}<br><small>${esc(destination(row))}</small></td><td>${esc(source(row))}<br>${esc(T(row.replace_complete_set ? "Replace complete receiving save set" : row.action === "pull" ? row.repair_required ? "Repair local save ownership and registration" : "Install incoming save" : row.action === "publish" ? "Archive and publish" : row.action === "confirm_baseline" ? "Confirm identical content" : "No live write"))}</td><td>${esc(T(row.message || row.action || ""))}<details><summary>${esc(T("Fingerprints and safety copies"))}</summary><p>${esc(T("This PS5"))}: <code style="overflow-wrap:anywhere">${esc(row.local && row.local.fingerprint || "absent / unknown")}</code></p><p>${esc(T("NAS depot"))}: <code style="overflow-wrap:anywhere">${esc(row.depot && row.depot.fingerprint || "absent / unknown")}</code></p><p>${esc(T("Generation"))}: ${esc(String(plan.generation ?? "?"))}</p><p>${esc(T("Source archive"))}: <code style="overflow-wrap:anywhere">${esc(row.depot && row.depot.archive && row.depot.archive.path || T("A verified source archive will be created"))}</code></p><p>${esc(T("Receiving safety archive"))}: <code style="overflow-wrap:anywhere">${esc(prefs.private_root || "")}</code> &middot; ${esc(T("Created and verified before any live write"))}</p></details>` +
      (["initial_difference_review", "both_changed", "extra_slots_review"].includes(row.blocker) ? `<button class="secondary" data-native-resolve="${index}">${esc(T("Choose source"))}</button>` : "") +
      (row.blocker === "receiving_repair_review" ? `<button class="secondary" data-native-repair="${index}">${esc(T("Review save repair"))}</button>` : "") +
      (row.key ? `<button class="secondary" data-native-follow="${index}">${esc(T(followed(row) ? "Stop following this save" : "Follow this save"))}</button>` : "") +
      (replacementEligible(row) ? `<button class="secondary" data-native-replacement="${index}">${esc(T((prefs.replacement_permissions || {})[row.key] ? "Require reviewed slot replacement" : "Allow validated automatic slot replacement"))}</button>` : "") +
      `</td></tr>`).join("") + `</tbody></table></div>` +
      (!rows.length ? `<p class="hint">${esc(T("Enable the SMB destination and confirm profile mappings on both consoles. Unvalidated incoming saves remain pending."))}</p>` : "") +
      `<div class="actions"><button class="primary" data-native-start ${!rows.some(actionable) || status.command_running ? "disabled" : ""}>${esc(T("Preview selected saves"))}</button></div>`;
  }
  async function refresh(full = false) {
    if (polling || !box.isConnected) return;
    polling = true;
    try {
      const next = await request("status");
      if (ownedWindow && next.window_open && ownedWindow === next.window_id && !document.hidden) {
        try { await send("window", { action: "heartbeat", window_id: ownedWindow }); } catch (_) { ownedWindow = ""; }
      }
      const completed = (next.last_command || {}).id !== (status.last_command || {}).id || next.last_command_result !== status.last_command_result;
      if (full || completed || next.prefs_revision !== status.prefs_revision || next.plan_revision !== status.plan_revision) [prefs, profiles, plan] = await Promise.all([request("prefs"), request("profiles"), request("plan")]);
      const changed = JSON.stringify(next) !== JSON.stringify(status);
      status = next;
      if (full || changed) render();
    } catch (error) { view.innerHTML = `<p class="error">${esc(error.message)}</p>`; }
    finally { polling = false; }
  }
  const closeWindow = () => {
    if (!ownedWindow) return;
    const id = ownedWindow; ownedWindow = "";
    fetch("/api/v2/sync/native/window", { method: "POST", keepalive: true, headers: { "X-PBC-Token": state.token, "Content-Type": "application/json" }, body: JSON.stringify({ action: "close", window_id: id }) }).catch(() => {});
  };
  const finish = () => { clearInterval(timer); closeWindow(); window.removeEventListener("pagehide", closeWindow); box.remove(); };
  window.addEventListener("pagehide", closeWindow);
  box.cancel = finish;
  box.querySelector("[data-native-dismiss]").onclick = finish;
  box.onclick = async (event) => {
    const button = event.target.closest("button");
    if (!button || button.disabled || !box.contains(button)) return;
    try {
      if (button.hasAttribute("data-native-enter")) {
        if (await ask(T("Sync before playing"), `<p>${esc(T("Wait for completion before launching a game. This window cannot block home-screen launches."))}</p><p>${esc(T("The other PS5 may have unpublished changes even after checking the NAS."))}</p><p>${esc(T("If the NAS is unavailable, local play is allowed with changes kept pending."))}</p>`, T("Acknowledge and check NAS"))) ownedWindow = (await send("window", { action: "enter", acknowledge_offline_uncertainty: true })).window_id;
      } else if (button.hasAttribute("data-native-end")) { await send("window", { action: "close", window_id: ownedWindow }); ownedWindow = ""; }
      else if (button.hasAttribute("data-native-toggle")) { await savePrefs({ enabled: !status.enabled }); if (status.enabled) ownedWindow = ""; }
      else if (button.hasAttribute("data-native-refresh")) await request("plan?refresh=1");
      else if (button.hasAttribute("data-native-setup")) {
        const reviewedPrefs = prefs;
        const destinations = (state.places || []).filter((place) => place.protocol === "smb");
        if (!destinations.length) throw new Error(T("Add an authenticated SMB backup destination first."));
        const html = `<p>${esc(T("Use the existing private archive folder. The shared native-save-sync folder stays separate. All completed versions are retained; incoming saves still require validation."))}</p><label>${esc(T("SMB destination"))}<select id="native-remote"><option value="">${esc(T("Choose a destination"))}</option>${destinations.map((place) => `<option value="${esc(place.id)}">${esc(place.label || place.id)}</option>`).join("")}</select></label><label><input id="native-publish" type="checkbox" ${prefs.publish_enabled !== false ? "checked" : ""}> ${esc(T("Automatic publishing"))}</label><label><input id="native-follow-all" type="checkbox" ${prefs.follow_all !== false ? "checked" : ""}> ${esc(T("Follow all mapped saves"))}</label>`;
        if (await ask(T("Setup native save sync"), html, T("Enable backups and publishing"))) {
          const remote = document.querySelector("#native-remote").value;
          if (!remote) throw new Error(T("Choose a destination"));
          await savePrefs({ enabled: true, remote_id: remote, publish_enabled: document.querySelector("#native-publish").checked, follow_all: document.querySelector("#native-follow-all").checked }, reviewedPrefs);
        }
      } else if (button.hasAttribute("data-native-map")) {
        const current = await request("profiles"), inventories = Object.entries(current.inventories || {});
        if (inventories.length < 2) throw new Error(T("Both consoles must publish an account inventory before profiles can be paired."));
        const options = inventories.flatMap(([consoleId, inventory]) => (inventory.accounts || []).map((account) => ({ consoleId, account, label: `${inventory.name || consoleId} / ${account.name || account.user_id} (${account.user_id})` })));
        const choices = options.map((entry, index) => `<option value="${index}">${esc(entry.label)}</option>`).join("");
        const existing = (current.profiles || []).map((profile) => `<li>${(profile.members || []).map((member) => esc(userName(member.console_id, member.user_id))).join(" &harr; ")}</li>`).join("");
        const html = `<ul>${existing}</ul><p>${esc(T("Choose the same person on each console. Names and zero account IDs do not prove a pairing."))}</p><label>${esc(T("First profile"))}<select id="native-first"><option value="">${esc(T("Choose a profile"))}</option>${choices}</select></label><label>${esc(T("Second profile"))}<select id="native-second"><option value="">${esc(T("Choose a profile"))}</option>${choices}</select></label>`;
        if (await ask(T("Confirm profile pairing"), html, T("Confirm selected pair"))) {
          const first = document.querySelector("#native-first").value, second = document.querySelector("#native-second").value;
          if (first === "" || second === "" || options[first].consoleId === options[second].consoleId) throw new Error(T("Choose one explicit profile from each console."));
          const members = [options[first], options[second]].map((entry) => ({ console_id: entry.consoleId, user_id: entry.account.user_id }));
          await send("profiles", { generation: current.generation, profiles: [...(current.profiles || []), { id: current.new_profile_id, confirmed: true, members }] });
        }
      } else if (button.hasAttribute("data-native-repair")) {
        const reviewedPrefs = prefs, row = plan.rows[Number(button.dataset.nativeRepair)], generation = plan.generation;
        const note = `<p>${esc(row.title_id)} &middot; ${esc(destination(row))}</p><p>${esc(T("Local ownership or database registration is not verified. Repair uses the NAS copy after safety backups and compatibility checks. Both versions are retained."))}</p><p><code style="overflow-wrap:anywhere">${esc(row.depot && row.depot.fingerprint || "")}</code></p>`;
        if (await ask(T("Review save repair"), note, T("Use NAS copy to repair"))) {
          const decisions = { ...(reviewedPrefs.decisions || {}), [row.key]: { generation, source: "depot", repair: true, local_fingerprint: row.local && row.local.fingerprint || "", depot_fingerprint: row.depot && row.depot.fingerprint || "" } };
          await savePrefs({ decisions }, reviewedPrefs);
        }
      } else if (button.hasAttribute("data-native-resolve")) {
        const reviewedPrefs = prefs, row = plan.rows[Number(button.dataset.nativeResolve)], generation = plan.generation;
        const note = `<p>${esc(row.title_id)} &middot; ${esc(destination(row))}</p><p>${esc(T("Both versions are retained. Choose a source for this title only."))}</p><label>${esc(T("Source"))}<select id="native-source"><option value="">${esc(T("Choose a source"))}</option><option value="local">${esc(T("This PS5"))}</option><option value="depot">${esc(T("NAS depot"))}</option></select></label><p><code style="overflow-wrap:anywhere">${esc(row.local && row.local.fingerprint || "")}</code><br><code style="overflow-wrap:anywhere">${esc(row.depot && row.depot.fingerprint || "")}</code></p><label><input id="native-replace" type="checkbox"> ${esc(T("Allow reviewed replacement of the complete receiving save set, retaining both backups"))}</label>`;
        if (await ask(T("Review save source"), note, T("Save this choice"))) {
          const selected = document.querySelector("#native-source").value;
          if (!selected) throw new Error(T("Choose a source"));
          const decisions = { ...(reviewedPrefs.decisions || {}), [row.key]: { generation, source: selected, local_fingerprint: row.local && row.local.fingerprint || "", depot_fingerprint: row.depot && row.depot.fingerprint || "", reviewed_replacement: document.querySelector("#native-replace").checked } };
          await savePrefs({ decisions }, reviewedPrefs);
        }
      } else if (button.hasAttribute("data-native-follow")) {
        const row = plan.rows[Number(button.dataset.nativeFollow)], saves = { ...(prefs.followed_saves || {}) };
        if (prefs.follow_all) for (const candidate of plan.rows) if (candidate.key) saves[candidate.key] = true;
        saves[row.key] = !followed(row); await savePrefs({ follow_all: false, followed_saves: saves });
      } else if (button.hasAttribute("data-native-replacement")) {
        const reviewedPrefs = prefs, row = plan.rows[Number(button.dataset.nativeReplacement)], permissions = { ...(reviewedPrefs.replacement_permissions || {}) };
        const allow = !permissions[row.key];
        if (!allow || await ask(T("Allow validated automatic slot replacement"), `<p>${esc(row.title_id)} / ${esc(destination(row))}</p><p>${esc(T("Both pre-transfer backups are retained indefinitely"))}</p>`, T("Allow for this profile and title"))) {
          permissions[row.key] = allow; await savePrefs({ replacement_permissions: permissions }, reviewedPrefs);
        }
      } else if (button.hasAttribute("data-native-start")) {
        const selected = [...view.querySelectorAll("[data-native-row]:checked")].map((input) => plan.rows[Number(input.dataset.nativeRow)]);
        if (!selected.length) throw new Error(T("Select at least one eligible save."));
        const reviewed = { revision: plan.revision, generation: plan.generation, keys: selected.map((row) => row.key), window_id: ownedWindow };
        const summary = selected.map((row) => `<li>${esc(row.title_id)} &middot; ${esc(source(row))} &rarr; ${esc(destination(row))}${row.repair_required ? `<br>${esc(T("Repair local save ownership and registration"))}` : ""}<br><code style="overflow-wrap:anywhere">${esc(row.action === "pull" ? row.depot.fingerprint : row.local.fingerprint)}</code></li>`).join("");
        if (await ask(T("Apply reviewed saves"), `<ul>${summary}</ul><p>${esc(T("Verified receiving safety copies are created before any live write. Keep this window open and wait before launching a game."))}</p>`, T("Apply selected saves"))) await send("start", reviewed);
      }
      await refresh(true);
    } catch (error) { toast(error.message); await refresh(true); }
  };
  const timer = setInterval(() => { if (box.isConnected) refresh(); else clearInterval(timer); }, 1500);
  await refresh(true);
}

document.addEventListener("click", (event) => { if (event.target.closest("[data-native-open]")) nativeSyncOpen(); });
