// PS5 Backup Center — interface web servie par le moteur. Tout vient de l'API /api/v2 :
// affichage immédiat de l'état connu, mise à jour quand la révision du moteur change.
// Mêmes onglets que l'application télé (docs/SPEC-decoupage.md) : Accueil, Bibliothèque, Parties, Backups, Transferts, Appareils,
// Tâches (+ Paramètres), et la même règle de sélection partout (case, case « Tout », barre d'actions, menu « ⋯ »).
"use strict";
// Texte à traduire, marqué pour la liste des textes : défini avant tout le reste (une liste au niveau du fichier qui
// l'utilise plus haut que sa définition arrêtait tout le script au chargement, 3.2.30).
const N_ = (x) => x;
const $ = (s, r = document) => r.querySelector(s);
const $$ = (s, r = document) => [...r.querySelectorAll(s)];
const esc = (s) => String(s ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c]);
const KINDS = { game_ps5: "PS5", game_ps4: "PS4", app: T("Application"), rom: "ROM" };
const PARTS = { game: T("Jeu"), update: T("Mise à jour"), dlc: T("DLC"), save: T("Sauvegarde"), state: T("États"), config: T("Configuration"), app: T("Application") };
const STATES = { queued: T("En attente"), running: T("En cours"), paused: T("En pause"), done: T("Terminée"), failed: T("Échec"), cancelled: T("Annulée") };
const TASK_KINDS = { transfer: T("Transfert"), link_send: T("Envoi vers une autre PS5"), compress: T("Compression"), uncompress: T("Décompression"), full_backup: T("Sauvegarde complète"), make_image: T("Création d'image"), make_pkg: T("Création d'un paquet .pkg"),
  extract_image: T("Extraction d'image"), validate_image: T("Vérification d'image"), read_speed_test: T("Test de vitesse"), build_ampr_index: T("Index AMPR"),
  set_read_only: T("Lecture seule"), backup: T("Sauvegarde"), restore: T("Restauration"), restore_save: T("Restauration"), import_switch: T("Synchro Switch"), export_switch: T("Synchro Switch"),
  files_copy: T("Fichiers · copie"), files_move: T("Fichiers · déplacement"), files_delete: T("Fichiers · suppression"), game_uninstall: T("Désinstallation"), install_job: T("Installation") };
// Thèmes : mêmes palettes que la télé (app/src/gfx.cpp) ; les couleurs vivent dans app.css ([data-theme=…]).
// Aperçu : fond haut / bas, carte, texte, accent, accent 2.
const THEMES = [
  ["nuit", T("Nuit"), "#0a1e3a", "#06101d", "#0f1f35", "#e8f1fb", "#7cc4ff", "#3d8bff"],
  ["oled", T("Minuit OLED"), "#000000", "#000000", "#0d0f15", "#eef1f6", "#7cc4ff", "#3d8bff"],
  ["playstation", "PlayStation", "#062a6e", "#020816", "#0c1f45", "#ffffff", "#ffffff", "#0070d1"],
  ["aurore", T("Aurore"), "#1e1240", "#0a0818", "#1c1638", "#f0ecfc", "#5eead4", "#8b5cf6"],
  ["foret", T("Forêt"), "#0e2a1e", "#06100c", "#12261e", "#e6f2e8", "#86e0a0", "#2ea064"],
  ["sakura", T("Sakura"), "#34182e", "#140a12", "#301c2e", "#fcecf4", "#ffaacd", "#ec6096"],
  ["clair", T("Clair"), "#f6f9fd", "#dce6f2", "#ffffff", "#101c2e", "#0062cc", "#0070e0"],
  ["contraste", T("Contraste élevé"), "#000000", "#000000", "#0e0e0e", "#ffffff", "#ffdd00", "#00c8ff"],
];
function applyTheme(id) {
  if (!THEMES.some((t) => t[0] === id)) id = "nuit";
  document.documentElement.dataset.theme = id;
  try { localStorage.setItem("pbc-theme", id); } catch (e) {}
}
try { applyTheme(localStorage.getItem("pbc-theme") || "nuit"); } catch (e) { applyTheme("nuit"); }
function themeSwatch([id, name, top, bottom, panel, text, accent, accent2]) {
  return `<button class="theme-pick ${document.documentElement.dataset.theme === id ? "active" : ""}" data-theme-pick="${id}">
    <span class="sw" style="background:linear-gradient(${top}, ${bottom})">
      <i style="left:10px;right:10px;top:10px;height:26px;background:${panel}"></i><i style="left:18px;top:19px;width:34%;height:8px;background:${text}"></i>
      <i style="left:10px;bottom:10px;width:46%;height:24px;border-radius:12px;background:${accent}"></i><i style="left:58%;bottom:13px;width:18px;height:18px;border-radius:9px;background:${accent2}"></i>
    </span>${esc(name)}</button>`;
}

const SPIN = '<span class="spinner"></span>';
const loading = (text) => `<div class="loading">${SPIN}${esc(text)}</div>`;

const state = { tab: "home", token: localStorage.getItem("pbc-token") || "", status: null, items: [], places: [], tasks: [], remotes: [], loaded: false,
  emulators: [], settings: {}, devices: [], filter: { kind: "", app: "", place: "", q: "" }, taskFilter: "active", settingsSection: "general",
  revision: -1, party: { player: "", view: "all", sel: new Set() }, edenProfiles: null, devicesAt: 0, hero: 0, overview: null, overviewAt: 0, images: null, imagesAt: 0,
  tr: { screen: "main", from: "ps5", to: "", action: 0, cat: 0, sel: new Set(), compress: false, saves: true, verify: true,
    fullOff: new Set(["images", "system"]), fullMode: 0, fullTo: "", full: null, fullAt: 0, backups: null, syncA: "", syncB: "" } };

function size(b) {
  const u = [T("o"), T("Ko"), T("Mo"), T("Go"), T("To")]; let i = 0;
  if (!b) return `0 ${u[0]}`;
  while (b >= 1000 && i < u.length - 1) { b /= 1000; i++; }
  return `${b < 10 && i ? b.toFixed(1) : Math.round(b)} ${u[i]}`.replace(".", I18N.decimal);
}
function duration(s) {
  if (!isFinite(s) || s <= 0) return "";
  if (s < 60) return `${Math.ceil(s)} s`;
  if (s < 3600) return `${Math.floor(s / 60)} min ${Math.round(s % 60)} s`;
  return `${Math.floor(s / 3600)} h ${Math.round((s % 3600) / 60)} min`;
}
// Arabe (page de droite à gauche) : une flèche dit un sens (« 3.2.15 → 3.2.20 », « Paramètres → Mises à jour ») ;
// le navigateur ne la retourne pas : on la retourne à l'affichage, comme la télé (même règle que PS5 Center).
const BIDI_FLIP = { "→": "←", "←": "→", "⇒": "⇐", "⇐": "⇒", "⟶": "⟵", "⟵": "⟶" };
function bidiArrows(root) {
  if (!root || !I18N.rtl) return;
  const w = document.createTreeWalker(root, NodeFilter.SHOW_TEXT);
  for (let n = w.nextNode(); n; n = w.nextNode()) {
    if (!/[→←⇒⇐⟶⟵]/.test(n.nodeValue) || (n.parentElement && n.parentElement.closest("[dir=ltr]"))) continue;
    n.nodeValue = n.nodeValue.replace(/[→←⇒⇐⟶⟵]/g, (m) => BIDI_FLIP[m]);
  }
}
// Lot 74 : un seul point commun pour la page. Tout texte ajouté dans #view, par render(), par un redessin direct après
// un clic (synchroDraw(), library()…) ou par une lecture qui arrive plus tard, a ses flèches retournées une fois, avant
// d'être affiché. Un texte déjà retourné est retenu, et n'est jamais retourné une seconde fois, même déplacé.
// En français (gauche à droite), rien n'est fait.
const BIDI_DONE = new WeakSet();
function bidiFlip(n) {
  if (BIDI_DONE.has(n) || !/[→←⇒⇐⟶⟵]/.test(n.nodeValue) || (n.parentElement && n.parentElement.closest("[dir=ltr]"))) return;
  BIDI_DONE.add(n);
  n.nodeValue = n.nodeValue.replace(/[→←⇒⇐⟶⟵]/g, (m) => BIDI_FLIP[m]);
}
{
  const v = document.getElementById("view");
  if (v) new MutationObserver((ms) => {
    if (!I18N.rtl) return;
    for (const m of ms) for (const a of m.addedNodes) {
      if (a.nodeType === 3) { bidiFlip(a); continue; }
      if (a.nodeType !== 1) continue;
      const w = document.createTreeWalker(a, NodeFilter.SHOW_TEXT);
      for (let n = w.nextNode(); n; n = w.nextNode()) bidiFlip(n);
    }
  }).observe(v, { childList: true, subtree: true });
}
function toast(msg) {
  const t = $("#toast"); t.textContent = msg; bidiArrows(t); t.classList.remove("hidden");
  clearTimeout(toast.timer); toast.timer = setTimeout(() => t.classList.add("hidden"), 4000);  // E14 : 4 s, comme la télé et PS5 Center
}
// Titre sans les parenthèses de région ni les crochets : « Aladdin (Europe) » → « Aladdin ».
const cleanTitle = (t) => (t || "").replace(/\s*[([][^)\]]*[)\]]/g, "").trim() || t || "";

async function api(path, opts = {}) {
  // Comme la télé : un délai large (celui de ses demandes lentes), et un message traduit si la console ne répond pas,
  // plutôt que le texte brut du navigateur (« Failed to fetch »).
  const ctl = typeof AbortController !== "undefined" && !opts.signal ? new AbortController() : null;
  const timer = ctl ? setTimeout(() => ctl.abort(), path.startsWith("/sync/") ? 90000 : 60000) : 0;
  let r;
  try { r = await fetch("/api/v2" + path, { ...opts, ...(ctl ? { signal: ctl.signal } : {}), headers: { "X-PBC-Token": state.token, ...(opts.body ? { "Content-Type": "application/json" } : {}) } }); }
  catch (e) { throw new Error(T("l'appareil ne répond pas (délai dépassé)")); }
  finally { clearTimeout(timer); }
  if (r.status === 401) {  // jeton refusé (appareil oublié) : on repart sur l'appairage
    state.token = ""; try { localStorage.removeItem("pbc-token"); } catch (e) {}
    showPair(); throw new Error(T("non associé"));
  }
  const ct = r.headers.get("Content-Type") || "";
  let data = null;
  if (ct.includes("json")) { try { data = await r.json(); } catch (e) { if (r.ok) throw new Error(T("Réponse illisible")); } }
  if (!r.ok) {  // refus du moteur : traduit s'il est au catalogue ; son texte fixe et ses paramètres suivent (error_key / error_args)
    const err = new Error((data && data.error && T(data.error)) || T("erreur %d", r.status));
    if (data && data.error_key) { err.key = data.error_key; err.args = data.error_args || []; }
    throw err;
  }
  return data;
}
const post = (path, body = {}) => api(path, { method: "POST", body: JSON.stringify(body) });

// Petite fenêtre de confirmation, dans le style de l'app (pas de confirm() du navigateur).
function ask(title, html, ok = T("Continuer"), cancel = T("Annuler")) {
  return new Promise((resolve) => {
    const box = document.createElement("div");
    box.className = "modal";
    box.innerHTML = `<div class="dialog"><h2>${esc(title)}</h2>${html}<div class="actions">${cancel ? `<button class="secondary" data-r="0">${esc(cancel)}</button>` : ""}<button class="primary" data-r="1">${esc(ok)}</button></div></div>`;  // charte : « Annuler » d'abord
    box.setAttribute("role", "dialog"); box.setAttribute("aria-modal", "true"); box.setAttribute("aria-label", title);
    const before = document.activeElement;  // le focus revient au bouton d'origine à la fermeture
    // La réponse d'abord, la fenêtre retirée juste après : le code qui attend la réponse lit encore ses champs (#id).
    const done = (v) => { resolve(v); setTimeout(() => { box.remove(); if (before && before.focus) before.focus({ preventScroll: true }); }, 0); };
    box.cancel = () => done(false);  // Échap passe par la même annulation que le bouton « Annuler » (audit Codex)
    document.body.appendChild(box);
    box.querySelectorAll("[data-r]").forEach((b) => b.onclick = () => done(b.dataset.r === "1"));
    box.onclick = (e) => { if (e.target === box) done(false); };
    const first = box.querySelector("[data-r='0']") || box.querySelector("[data-r='1']");  // le focus sur « Annuler » : Entrée ne lance rien par mégarde
    if (first) first.focus({ preventScroll: true });
  });
}

// Supprimer la sauvegarde d'un jeu sur la console : choix du compte s'il y en a plusieurs, puis confirmation. Le moteur
// refuse sans copie à jour dans Backups et fait une copie de sécurité juste avant.
const hasConsoleSave = (tid) => !!tid && entries().some((e) => e.title_id === tid && e.console);
async function deleteConsoleSave(anchor, tid, title, done) {
  const accs = entries().filter((e) => e.title_id === tid && e.console).map((e) => {
    const a = ((state.overview && state.overview.accounts) || []).find((x) => x.key === e.account);
    return { uid: e.account.split(":")[1], name: (a && a.name) || e.account.split(":")[1], status: e.status };
  });
  if (!accs.length) { toast(T("Aucune sauvegarde de ce jeu sur la console")); return; }
  const go = async (a) => {
    let force = false;
    if (a.status !== "up_to_date" && a.status !== "backup_newer") {
      // Sans copie à jour : possible quand même, en deux confirmations (comme la télé).
      if (!(await ask(T("Supprimer la sauvegarde de « %s » ?", title), `<p>${esc(a.status === "console_newer"
        ? T("La partie active est plus récente que vos sauvegardes : sauvegardez-la d'abord (fiche › Sauvegarder), puis supprimez.")
        : T("Aucune copie dans Sauvegardes : sauvegardez-la d'abord (fiche › Sauvegarder), puis supprimez."))}</p>`, T("Supprimer quand même…")))) return;
      if (!(await holdAsk(T("Supprimer définitivement la sauvegarde de « %s » (%s) ?", title, a.name),
        `<p>${esc(T("C'est la partie active sur la console, pas une copie de l'onglet Sauvegardes."))} ${esc(T("Aucune sauvegarde à jour ne pourra la remettre. Seule une copie de sécurité brute est gardée sur la console (dossier de l'application)."))}</p>`,
        T("Maintenir 5 s pour supprimer")))) return;
      force = true;
    } else {
      const note = `<p>${esc(T("C'est la partie active sur la console, pas une copie de l'onglet Sauvegardes."))} ${esc(T("Une copie à jour reste dans Sauvegardes : vous pourrez la restaurer. Une copie de sécurité est aussi faite juste avant."))}</p>`;
      if (!(await ask(T("Supprimer la sauvegarde de « %s » (%s) ?", title, a.name), note, T("Supprimer de la console…")))) return;
      if (!(await holdAsk(T("Supprimer la sauvegarde de « %s » (%s) ?", title, a.name), note, T("Maintenir 5 s pour supprimer")))) return;
    }
    try { await post("/saves/delete", { title_id: tid, user_id: a.uid, force }); toast(T("Sauvegarde de « %s » supprimée de la console", title)); state.overview = null; if (done) done(); }
    catch (e) { toast(e.message); }
  };
  if (accs.length === 1) return go(accs[0]);
  setTimeout(() => openMenu(anchor, accs.map((a) => ({ label: a.name, hint: T("Supprimer la sauvegarde de « %s » : quel compte ?", title), run: () => go(a) }))), 0);
}

// Dernière étape d'une action sans retour : maintenir le bouton 5 s (souris ou doigt) ; relâcher avant = rien.
function holdAsk(title, html, label) {
  return new Promise((resolve) => {
    const box = document.createElement("div");
    box.className = "modal";
    box.innerHTML = `<div class="dialog hold"><h2 class="bad">${esc(title)}</h2>${html}
      <button class="danger hold-btn" type="button"><span class="hold-fill"></span><span class="hold-txt">${esc(label)}</span></button>
      <div class="actions"><button class="secondary" data-r="0">${esc(T("Annuler"))}</button></div></div>`;
    document.body.appendChild(box);
    const btn = box.querySelector(".hold-btn"), fill = box.querySelector(".hold-fill"), txt = box.querySelector(".hold-txt");
    let t0 = 0, raf = 0;
    const stop = () => { t0 = 0; cancelAnimationFrame(raf); fill.style.width = "0%"; txt.textContent = label; };
    const tick = () => {
      if (!t0) return;
      const ms = performance.now() - t0;
      fill.style.width = Math.min(100, ms / 50) + "%";
      txt.textContent = T("Encore %d s…", Math.max(1, Math.ceil((5000 - ms) / 1000)));
      if (ms >= 5000) { box.remove(); resolve(true); return; }
      raf = requestAnimationFrame(tick);
    };
    btn.onpointerdown = (e) => { e.preventDefault(); t0 = performance.now(); raf = requestAnimationFrame(tick); };
    btn.onpointerup = btn.onpointerleave = btn.onpointercancel = stop;
    box.querySelector("[data-r]").onclick = () => { stop(); box.remove(); resolve(false); };
    box.cancel = () => { stop(); box.remove(); resolve(false); };  // Échap = Annuler (comme ask())
    box.onclick = (e) => { if (e.target === box) { stop(); box.remove(); resolve(false); } };
  });
}

// ---- Règle unique de sélection (comme la télé, docs/SPEC-decoupage.md) ----------------------
// Case à cocher sur chaque ligne / jaquette, case « Tout » en tête de liste ; dès qu'un élément est coché, barre d'actions
// collante « N sélectionnés · Supprimer… · Ignorer… · Protéger · Copier vers… · Annuler » (seulement les actions qui ont
// un sens sur l'écran) ; menu « ⋯ » par ligne pour agir sur un seul élément.
const ckHtml = (attrs, on) => `<input type="checkbox" class="ck" ${attrs} ${on ? "checked" : ""} aria-label="${esc(T("Cocher"))}">`;
const allBoxHtml = (id, n, total) => `<label class="sel-all"><input type="checkbox" class="ck" id="${id}" ${total && n >= total ? "checked" : ""} ${total ? "" : "disabled"}>${T("Tout")}</label>`;
function setAllBox(el, n, total) { if (el) { el.checked = !!total && n >= total; el.indeterminate = n > 0 && n < total; } }
const moreBtn = (attrs) => `<button class="more" type="button" ${attrs} title="${esc(T("Actions"))}" aria-label="${esc(T("Actions"))}">⋯</button>`;
// Barre d'actions : actions = [{ label, run, cls }] ; n = 0 la retire. Une seule à la fois, sous la page.
function selBar(n, actions = [], cancel = null, info = "") {
  let bar = $("#selbar");
  if (!n) { if (bar) bar.remove(); document.body.classList.remove("has-selbar"); return; }
  if (!bar) { bar = document.createElement("div"); bar.id = "selbar"; bar.className = "selbar"; document.body.appendChild(bar); }
  bar.innerHTML = `<span class="selbar-n"><b>${esc(n > 1 ? T("%d sélectionnés", n) : T("%d sélectionné", n))}</b>${info ? `<span class="hint">${esc(info)}</span>` : ""}</span>
    ${actions.map((a, i) => `<button class="${a.cls || "secondary"}" data-sa="${i}">${esc(a.label)}</button>`).join("")}<button class="link" data-sa="x">${T("Annuler")}</button>`;
  $$("[data-sa]", bar).forEach((b) => b.onclick = () => (b.dataset.sa === "x" ? cancel && cancel() : actions[+b.dataset.sa].run()));
  document.body.classList.add("has-selbar");
}
// Menu « ⋯ » : petite liste d'actions sous le bouton (au-dessus s'il manque de place).
// Compatibilité (constat, pas un verdict — le minimum déclaré n'est qu'un indice), comme sur la télé.
function compatStateText(c) {
  const who = c.console || T("cette console");
  // Les vrais chiffres quand ils comptent : SDK des exécutables (ou du backport) face au système de la console (comme la télé).
  const rs = c.reasons || [], exe = rs.find((r) => r.code === "exe_sdk"), need = rs.find((r) => r.code === "needs_system"), decl = rs.find((r) => r.code === "declared");
  const label = c.state === "backport_insufficient" ? T("Ne se lancera pas : backport fait pour le SDK %s, trop récent", need ? need.sdk : "")
    : c.state === "no_backport" && exe && exe.fits === false ? T("Ne se lancera pas : jeu en SDK %s, aucun backport", exe.sdk)
    : c.state === "no_backport" && decl ? T("Risque de ne pas fonctionner : le jeu demande le système %s, aucun backport", decl.declared)
    : { system_ok: T("Compatible : système suffisant"), verified: T("Compatibilité vérifiée"), backport_present: T("Backport nécessaire : présent"),
    no_backport: T("Risque de ne pas fonctionner : aucun backport"), incompatible_known: T("Incompatibilité connue") }[c.state] || T("Informations insuffisantes");
  return c.firmware ? T("%s (%s, système %s)", label, who, c.firmware) : T("%s (%s)", label, who);
}
function compatReasons(c) {
  return (c.reasons || []).map((r) => ({
    declared: () => T("le jeu déclare le système %s", r.declared),
    exe_sdk: () => T("exécutables : SDK %s", r.sdk),
    exe_signed: () => T("%d exécutable(s) signé(s), SDK non lisible", r.count),
    own_libs: () => r.sdk ? T("backport du jeu (fakelib) : %d bibliothèque(s), SDK %s", r.count, r.sdk) : T("backport du jeu (fakelib) : %d bibliothèque(s)", r.count),
    backport: () => T("backport ShadowMountPlus sur la console : %d fichier(s)", r.count),
    smp_fakelib: () => r.on ? T("backport fakelib activé dans ShadowMountPlus") : T("backport fakelib désactivé dans ShadowMountPlus"),
    format_failed: () => T(".%s ne s'est pas monté sur cette console : image non compressée conseillée", r.ext),
    unreadable: () => T("image non lisible ici"),
    no_firmware: () => T("système de la console inconnu"),
    needs_system: () => T("backport en SDK %s, système %s trop ancien", r.sdk, r.firmware),
  }[r.code] || (() => ""))()).filter(Boolean);
}
function compatClass(c) { return { system_ok: "ok", verified: "ok", backport_present: "warn", no_backport: "bad", backport_insufficient: "bad", incompatible_known: "bad" }[c.state] || "muted"; }
function compatBackportText(c) {
  const bp = c.backport || {}, n = (bp.game_libs || []).length;
  const parts = n ? [bp.game_libs_sdk ? T("fakelib du jeu, %d bibliothèque(s), SDK %s", n, bp.game_libs_sdk) : T("fakelib du jeu, %d bibliothèque(s)", n)] : [];
  (bp.console || []).forEach((b) => parts.push(T("backport ShadowMountPlus sur la console : %d fichier(s)", (b.files || []).length)));
  if (bp.apr) parts.push(bp.apr.index ? T("APR-EMU (index présent)") : T("APR-EMU (sans index)"));
  return parts.join(" · ");
}
// Avant d'envoyer / d'installer : si le système déclaré n'est pas atteint, on montre le constat et ses preuves.
async function systemOk(path, body, title) {
  let j;
  try { j = await post(path, body); } catch (e) { return true; }  // inconnu : on n'empêche rien
  if (!j || j.ok !== false) return true;
  const who = j.console || T("cette console");
  let note = T("« %s » demande le système %s ; %s est en %s.", title, j.required, who, j.firmware);
  if (j.state === "backport_present") note += " " + T("Il faut un backport, et il existe : %s.", compatBackportText(j));
  else if (j.state === "no_backport") note += " " + T("Aucun backport trouvé : le jeu risque de ne pas fonctionner. PS5 Center pourra aider (fonctions expérimentales de backport).");
  else if (j.state === "backport_insufficient") note += " " + T("Le backport trouvé est fait pour un système plus récent que celui de cette console : le jeu ne se lancera pas.");
  return ask(compatStateText(j), `<p class="hint">${esc(note)}</p>`, T("Continuer quand même"));
}

// Format d'un jeu installé (envoi à une PS5, installation depuis une copie), comme sur la télé.
function chooseFormat(anchor, then, title) {
  setTimeout(() => openMenu(anchor, [
    { label: T("Automatique (selon le système de la console)"), run: () => then("auto") },
    { label: T("Compressé (.ffpfsc) · prend moins de place"), run: () => then("ffpfsc") },
    { label: T("Image non compressée (.exfat) · pour les anciens systèmes"), run: () => then("exfat") },
    { label: T("Tel quel (comme la copie)"), run: () => then("keep") },
  ], "", title), 0);
}

// title : la ligne en haut du menu (« Envoyer « … » à… »), comme le titre des menus de la télé ;
// note : la phrase sous le menu, comme celle des menus de la télé (popup_note_).
function openMenu(anchor, actions, note, title) {
  closeMenu();
  if (!actions.length) return;
  // Même rangement que la télé (charte §4.6) : ce qui efface en bas, en rouge, après un trait ; l'ordre des autres est gardé.
  const erases = (a) => a.cls === "bad" || a.cls === "danger";
  actions = [...actions.filter((a) => !erases(a)), ...actions.filter(erases)];
  const firstBad = actions.findIndex(erases);
  const m = document.createElement("div");
  m.className = "popmenu"; m.id = "popmenu"; m.setAttribute("role", "menu");
  m.innerHTML = (title ? `<p class="mi-title">${esc(title)}</p>` : "") + actions.map((a, i) => `${i === firstBad && i > 0 ? '<hr class="mi-sep">' : ""}<button role="menuitem" data-mi="${i}" class="${erases(a) ? "bad" : a.cls || ""}" ${a.disabled ? "disabled" : ""}>${esc(a.label)}${a.hint ? `<small class="mi-hint">${esc(a.hint)}</small>` : ""}</button>`).join("") + (note ? `<p class="mi-note">${esc(note)}</p>` : "");
  document.body.appendChild(m);
  const r = anchor.getBoundingClientRect(), w = m.offsetWidth, h = m.offsetHeight;
  m.style.left = (document.dir === "rtl" ? Math.max(8, Math.min(r.left, innerWidth - w - 8)) : Math.max(8, Math.min(r.right - w, innerWidth - w - 8))) + "px";  // aligné sur le bord du bouton, du côté de la lecture
  m.style.top = (r.bottom + 6 + h > innerHeight - 8 ? Math.max(8, r.top - h - 6) : r.bottom + 6) + "px";
  $$("[data-mi]", m).forEach((b) => b.onclick = (e) => { e.stopPropagation(); closeMenu(); actions[+b.dataset.mi].run(); });
  const first = $("button:not(:disabled)", m);
  if (first) first.focus({ preventScroll: true });
}
function closeMenu() { const m = $("#popmenu"); if (m) m.remove(); }
document.addEventListener("pointerdown", (e) => { const m = $("#popmenu"); if (m && !m.contains(e.target)) m.remove(); }, true);
window.addEventListener("scroll", closeMenu, true);
window.addEventListener("resize", closeMenu);

// ---- Appairage --------------------------------------------------------------------
// Le panneau n'est préparé (focus sur le code) qu'à sa première apparition : tant qu'il est affiché,
// plus aucun appel au moteur, et rien ne vient voler le focus du champ en cours de saisie.
function showPair() {
  const p = $("#pair");
  if (!p.classList.contains("hidden")) return;
  p.classList.remove("hidden");
  $("#pair-error").textContent = "";
  $("#pair-code").focus();
}
$("#pair-go").onclick = async () => {
  const code = $("#pair-code").value.replace(/\D/g, ""), name = $("#pair-name").value.trim() || navigator.platform || T("Navigateur");
  if (code.length !== 6) { $("#pair-error").textContent = T("Le code a 6 chiffres."); $("#pair-code").focus(); return; }
  $("#pair-go").disabled = true;
  try {
    const r = await fetch("/api/v2/pair", { method: "POST", body: JSON.stringify({ code, name }) });
    const d = await r.json();
    if (!r.ok) throw new Error(d.error || T("erreur %d", r.status));
    state.token = d.token; localStorage.setItem("pbc-token", d.token);
    $("#pair").classList.add("hidden"); refresh(true);
  } catch (e) { $("#pair-error").textContent = e.message; }
  $("#pair-go").disabled = false;
};
$("#pair-code").addEventListener("keydown", (e) => { if (e.key === "Enter") $("#pair-name").focus(); });
$("#pair-name").addEventListener("keydown", (e) => { if (e.key === "Enter") $("#pair-go").click(); });

// ---- Données ------------------------------------------------------------------------
// Lot 75 : rythme des relectures. Au repos (rien qui tourne : aucune tâche, ni synchro, ni copie de fichiers, ni
// relevé, ni mise à jour, ni torrent actif sur Téléchargements), l'état du moteur est relu toutes les 5 s au lieu de
// chaque seconde. Dès qu'une tâche tourne, c'est de nouveau chaque seconde. Un clic, une touche ou le retour sur
// l'onglet relit tout de suite et garde le rythme rapide 30 s.
const REFRESH_FULL_MS = 15000;  // pendant un transfert : tout est relu au plus tard toutes les 15 s
const REFRESH_IDLE_MS = 5000, REFRESH_WAKE_MS = 30000;
function engineBusy() {
  const st = state.status;
  if (!st || !state.loaded) return true;
  if (st.scanning || (st.files_stage && st.files_stage.stage)) return true;
  const u = st.update || {};
  if (u.state === "downloading" || u.state === "installing") return true;
  if ((state.tasks || []).some((t) => t.state === "queued" || t.state === "running" || t.state === "paused")) return true;
  if (typeof syncState !== "undefined" && syncState.status.state === "running") return true;
  if (state.tab === "downloads" && ((state.torrents || {}).torrents || []).some((t) => !t.paused && t.state !== "complete" && t.state !== "stopped")) return true;
  return false;
}
function refreshWake(e) {
  if (e && e.isTrusted === false) return;  // seulement une vraie action de l'utilisateur (pas un événement créé par la page)
  const asleep = Date.now() > (refresh.wakeUntil || 0);
  refresh.wakeUntil = Date.now() + REFRESH_WAKE_MS;
  if (asleep && Date.now() - (refresh.at || 0) >= 1000) refresh();
}
function tasksCount() {
  const active = state.tasks.filter((t) => ["queued", "running", "paused"].includes(t.state)).length;
  $("#tasks-count").textContent = active || "";
}
async function refresh(force = false) {
  if (!$("#pair").classList.contains("hidden")) return;  // en attente d'appairage : pas d'appels
  if (force) state.revision = -1;
  // Onglet du navigateur caché : l'état du moteur toutes les 30 s seulement (au lieu de chaque seconde) ; tout est relu
  // dès que l'onglet revient (visibilitychange plus bas).
  if (!force && document.visibilityState === "hidden") {
    if (Date.now() - (refresh.hiddenAt || 0) < 30000) return;
    refresh.hiddenAt = Date.now();
  }
  // Au repos : une relecture toutes les 5 s seulement (voir engineBusy).
  if (!force && document.visibilityState !== "hidden" && Date.now() > (refresh.wakeUntil || 0) && Date.now() - (refresh.at || 0) < REFRESH_IDLE_MS - 500 && !engineBusy()) return;  // - 500 : la minuterie d'une seconde tombe juste
  if (refresh.busy) { if (force) refresh.again = true; return; }
  refresh.busy = true;
  refresh.at = Date.now();
  try {
    const st = await (await fetch("/api/v2/status")).json();
    state.status = st;
    if (state.tab === "downloads" && !document.querySelector(".modal, .popmenu")) {  // torrents : débit et avancement en direct
      const before = JSON.stringify(state.torrents || {});
      await loadTorrents();
      if (JSON.stringify(state.torrents) !== before) render();
    }
    const eng = $("#engine-state");
    eng.className = "engine ok";
    // Mise à jour installée pendant que la page est ouverte : on recharge (sinon on garde l'ancienne page).
    // Si une fenêtre est ouverte (saisie en cours), on attend qu'elle soit fermée.
    if (st.version) {
      if (!window.pbcVersion) window.pbcVersion = st.version;
      else if (window.pbcVersion !== st.version && !document.querySelector(".modal")) {
        try { sessionStorage.setItem("pbcUpdatedAt", String(Date.now())); } catch (e) {}  // pastille verte une minute après le rechargement
        location.reload(); return;
      }
    }
    eng.querySelector(".label").textContent = st.scanning ? T("Actualisation…") : `v${st.version}`;
    eng.title = T("Moteur %s", st.version);
    if (!state.token) { showPair(); return; }
    if (st.revision === state.revision) return;
    const rev = st.revision;
    // Seul l'avancement a bougé (copie, téléchargement) : les tâches suffisent. Moteur plus ancien : base_revision absente, tout est relu.
    if (st.base_revision !== undefined && st.base_revision === state.baseRevision && state.loaded && state.revision !== -1 && Date.now() - (refresh.fullAt || 0) < REFRESH_FULL_MS) {
      state.tasks = (await api("/tasks")).tasks;
      if (state.revision !== -1) state.revision = rev;
      tasksCount();
      render();
      return;
    }
    const fullAt = Date.now();
    const [items, places, tasks, emulators, settings, remotes] = await Promise.all([api("/items"), api("/places"), api("/tasks"), api("/emulators"), api("/settings"),
      api("/remotes").catch(() => state.remotes)]);
    for (const p of places) p.label = engineLabel(p.label);
    for (const i of items) for (const c of i.components || []) c.label = engineLabel(c.label);
    Object.assign(state, { items, places, tasks: tasks.tasks, emulators, settings, remotes, loaded: true });
    if (settings.theme) applyTheme(settings.theme);
    // La langue choisie sur la télé (ou une autre page) suit ici aussi, sans attendre un rechargement manuel.
    const lang = settings.language || "auto";
    if (I18N.setting && lang !== I18N.setting && !document.querySelector(".modal")) {
      try { localStorage.setItem("pbc-lang", lang); } catch (e) {}
      location.reload();
      return;
    }
    state.revision = rev;
    state.baseRevision = st.base_revision;
    refresh.fullAt = fullAt;
    tasksCount();
    render();
  } catch (e) {
    if (e.message === T("non associé")) return;
    const eng = $("#engine-state"); eng.className = "engine down"; eng.querySelector(".label").textContent = T("Moteur injoignable");
  } finally { refresh.busy = false; if (refresh.again) { refresh.again = false; refresh(true); } }
}
setInterval(() => refresh(), 1000);
document.addEventListener("visibilitychange", () => { if (document.visibilityState === "visible") { refresh.wakeUntil = Date.now() + REFRESH_WAKE_MS; refresh(); } });
for (const ev of ["pointerdown", "keydown"]) document.addEventListener(ev, refreshWake, true);  // un clic, une touche : rythme rapide

// ---- Navigation -----------------------------------------------------------------------
// Recherche sans majuscules ni accents (« pokemon » trouve « Pokémon »).
const fold = (s) => (s || "").normalize("NFD").replace(/[\u0300-\u036f]/g, "").toLowerCase();
// Loupe de l'en-tête : ouvre la Bibliothèque avec le champ de recherche (aussi la touche « / »).
function openSearch() { setTab("library"); setTimeout(() => { const q = $("#f-q"); if (q) { q.focus(); q.select(); } }, 50); }
document.addEventListener("keydown", (e) => { if (e.key === "/" && !/INPUT|TEXTAREA|SELECT/.test(document.activeElement.tagName)) { e.preventDefault(); openSearch(); } });
// « 12,3 Mo sur 27 Mo · fichier 5 sur 23 · 1,2 Mo/s · reste 10 s » (comme la télé).
function updateProgress(u) {
  let t = T("%s sur %s", size(u.bytes_done), size(u.bytes_total));
  if (u.file_index && u.files) t += " · " + T("fichier %d sur %d", u.file_index, u.files);
  if (u.bytes_per_second) t += " · " + size(u.bytes_per_second) + "/s";
  if (u.eta_seconds) t += " · " + T("reste") + " " + duration(u.eta_seconds);
  return t;
}
// Mises à jour : recherche à l'ouverture de la page et à chaque entrée dans Paramètres (le moteur ignore si la
// dernière date de moins d'une minute, ou si « Rechercher automatiquement » est à Non).
function autoCheckUpdates() { if (state.token) post("/update/check", { auto: true }).catch(() => {}); }
function setTab(tab) {
  if (tab === "settings" && state.tab !== "settings") { autoCheckUpdates(); state.prevTab = state.tab; }  // fermer y ramène (comme la télé)
  if (tab !== "transfers" && state.tr && state.tr.fromBackups) { state.tr.fromBackups = false; state.tr.screen = "main"; }  // B22 : Transferts comme avant
  state.tab = tab;
  if (tab === "home" && state.first && state.first.hold) setTimeout(firstOpen, 0);  // 2/12 : l'écran de départ revient sur l'Accueil
  $$("[data-tab]").forEach((x) => x.classList.toggle("active", x.dataset.tab === tab));
  const b = $(`#tabs [data-tab=${tab}]`);
  if (b) b.scrollIntoView({ block: "nearest", inline: "nearest" });
  window.scrollTo(0, 0);
  render(true);
}
$$("[data-tab]").forEach((b) => b.onclick = () => {
  mg.back = "";
  if (b.dataset.tab === state.tab && state.tab === "backups") mg.game = "";
  if (b.dataset.tab === "settings" && state.tab === "settings") return closeSettings();  // la roue, de nouveau : on referme
  setTab(b.dataset.tab);
});
// Fermer les Paramètres ramène à l'onglet d'avant (comme Rond à la télé).
function closeSettings() { setTab(state.prevTab && state.prevTab !== "settings" ? state.prevTab : "home"); }
$("#search-btn").onclick = openSearch;
// Lot 73 : une vue redessinée avec exactement le même HTML que celui affiché ne reconstruit rien. Pendant le dessin,
// chaque « innerHTML = … » dans #view (la vue entière ou une de ses parties, comme #party-main) est comparé au HTML
// que cet élément a reçu la dernière fois ; s'il est le même et que l'élément n'a pas été changé depuis, rien n'est
// recréé : les boutons gardent leur place, les images ne se rechargent pas. La vue repose ses écouteurs (onclick)
// comme avant, sur les mêmes éléments. Un clic ou une saisie dans la vue force une vraie reconstruction au dessin
// suivant, pour qu'une case cochée ou un bouton désactivé suive l'état. Le sens des flèches (arabe) : bidiFlip, sur
// tout texte ajouté dans #view (lot 74).
const RD = { touched: false, wired: false, built: 0, skipped: 0 };
const IH = Object.getOwnPropertyDescriptor(Element.prototype, "innerHTML");
function drawSame(fn, force = false) {
  const view = $("#view");
  if (!RD.wired) {
    RD.wired = true;
    for (const ev of ["click", "input", "change"]) document.addEventListener(ev, (e) => { const v = $("#view"); if (v && v.contains(e.target)) RD.touched = true; }, true);
  }
  const skip = !force && !RD.touched;
  RD.touched = false;
  Object.defineProperty(Element.prototype, "innerHTML", { configurable: true, enumerable: IH.enumerable, get: IH.get, set(html) {
    if (this !== view && !view.contains(this)) { IH.set.call(this, html); return; }
    html = String(html);
    if (skip && this.__html === html && this.__first === this.firstChild && this.__last === this.lastChild) { RD.skipped++; return; }
    IH.set.call(this, html);
    this.__html = html; this.__first = this.firstChild; this.__last = this.lastChild;
    RD.built++;
  } });
  try { fn(); } finally { Object.defineProperty(Element.prototype, "innerHTML", IH); }
}
function render(force = false) {
  // Ne pas effacer un champ en cours de saisie quand le moteur change d'état.
  const a = document.activeElement;
  if (!force && $("#popmenu")) return;  // un menu « ⋯ » ouvert n'est pas refermé par une mise à jour du moteur
  if (!force && a && ((a.tagName === "INPUT" && !["checkbox", "radio", "button"].includes(a.type)) || a.tagName === "SELECT" || a.tagName === "TEXTAREA") && $("#view").contains(a)) return;
  if (!state.loaded && state.tab !== "settings") { $("#view").innerHTML = loading(T("Chargement de votre collection…")); return; }
  // Les rangées défilantes gardent leur position quand la page est redessinée.
  const scrolls = {};
  $$("[data-scroll]").forEach((el) => { scrolls[el.dataset.scroll] = el.scrollLeft; });
  closeMenu();
  selBar(0);  // chaque écran remet sa barre d'actions s'il a une sélection
  drawSame(({ home, library, saves: partiesView, backups: backupsTab, synchro: synchroView, transfers, downloads: downloadsView, devices: devicesView, tasks, settings })[state.tab], force);
  dlNotify();
  $$("[data-scroll]").forEach((el) => { if (scrolls[el.dataset.scroll]) el.scrollLeft = scrolls[el.dataset.scroll]; });
}

// ---- Jaquettes ----------------------------------------------------------------------
// Libellés écrits en français par le moteur (composants, stockage interne) : traduits à l'affichage.
function engineLabel(l) {
  if (typeof l !== "string") return l;
  if (l.startsWith("Sauvegarde · ")) return T("Sauvegarde") + " · " + l.slice(13);
  const m = /^Jeu \(image (.*)\)$/.exec(l);
  if (m) return T("Jeu (image %s)", m[1]);
  return { Jeu: T("Jeu"), "Jeu installé": T("Jeu installé"), Application: T("Application"), Configuration: T("Configuration"), Interne: T("Interne"), "Sauvegarde (comptes Switch)": T("Sauvegarde (comptes Switch)") }[l] || l;
}
// « cette PS5 · Interne », « PS5 du salon · Interne » : noms d'endroits venus du moteur ; seuls ces deux mots sont traduits.
const placeText = (s) => String(s || "").split(" · ").map((x) => (x === "Interne" || x === "cette PS5" ? T(x) : x)).join(" · ");
function placeLabel(id) { const p = state.places.find((x) => x.id === id); return p ? p.label : T("Disque absent"); }
function placeholderHtml(it) {
  // Pas de jaquette : une carte bleu-violet, la même pour toutes les consoles, avec le titre.
  return `<div class="placeholder" style="background:linear-gradient(160deg, #5b4fd0, #2f5fc4 55%, #142a5e)"><span>${esc(cleanTitle(it.title || "?"))}</span></div>`;
}
const coverUrl = (it, px) => `/api/v2/cover?key=${encodeURIComponent(it.key)}&size=${px}&token=${encodeURIComponent(state.token)}`;
function kindLabel(it) { return it.kind === "rom" ? it.platform : KINDS[it.kind] || it.kind; }
const SHORTS = { "Nintendo 64": "N64", "Mega Drive": "MD", Genesis: "MD", PlayStation: "PS1", "PlayStation 2": "PS2", "PlayStation 3": "PS3", "Super Nintendo": "SNES", SNES: "SNES",
  NES: "NES", "Game Boy": "GB", "Game Boy Color": "GBC", "Game Boy Advance": "GBA", "Nintendo DS": "DS", "Nintendo 3DS": "3DS", GameCube: "GC", Wii: "Wii", "Wii U": "Wii U",
  Dreamcast: "DC", Saturn: "Saturn", "Master System": "SMS", "PC Engine": "PCE", "PC Engine CD": "PCE CD", "Atari 2600": "2600", Arcade: "Arcade", "Neo Geo": "Neo Geo",
  Switch: "Switch", "Switch 2": "Switch 2", "Xbox 360": "X360", WonderSwan: "WS", "WonderSwan Color": "WSC" };
// Couleur de la famille : bleu PlayStation, rouge Nintendo, turquoise Sega, violet appli, ambre le reste.
function familyBadge(it) {
  if (it.kind === "app") return ["App", "#7c5ce6"];
  if (it.kind === "game_ps4") return ["PS4", "#00439c"];
  if (it.kind !== "rom") return ["PS5", "#0070d1"];
  const p = it.platform || "";
  const nintendo = p.includes("Nintendo") || ["SNES", "NES", "GameCube"].includes(p) || p.startsWith("Switch") || p.startsWith("Game Boy") || p.startsWith("Wii");
  const sega = ["Mega Drive", "Genesis", "Dreamcast", "Saturn", "Master System", "Game Gear"].includes(p);
  const sony = p.startsWith("PlayStation") || p === "PSP";
  return [SHORTS[p] || p || "ROM", nintendo ? "#e4000f" : sega ? "#0096aa" : sony ? "#005ab4" : "#d68414"];
}
function coverHtml(it, big = false) {
  const ph = placeholderHtml(it).replace(/'/g, "&#39;");
  const img = it.has_cover ? `<img loading="lazy" src="${coverUrl(it, big ? 512 : 384)}" onerror="this.outerHTML='${ph.replace(/"/g, "&quot;")}'">` : placeholderHtml(it);
  const [short, tone] = familyBadge(it);
  // Arrivé par Orbit / BlackBox (étape 3) : une pastille de plus, à leur couleur.
  const via = it.via ? `<span class="badge" style="background:${it.via.app === "blackbox" ? "#1a6aa8" : "#b4561a"}">${esc(it.via.app_name)}</span>` : "";
  const badges = big ? "" : `<div class="badges"><span class="badge" style="background:${tone}">${esc(short)}</span>${via}</div>`;
  return `<div class="cover">${img}${badges}</div>`;
}
// Jaquette : un clic ouvre la fiche ; avec « sel » (Bibliothèque), une case à cocher et un menu « ⋯ » sur la jaquette.
// « menu » (Accueil) : seulement le menu « ⋯ » (Ouvrir la fiche, Toutes les versions, Ignorer…), sans case à cocher.
const tileHtml = (it, sel = null, menu = false) => { const on = !!sel && sel.has(it.key);
  return `<div class="tile${it.ignored ? " ignored" : ""}${on ? " marked" : ""}${sel ? " selectable" : ""}" data-key="${esc(it.key)}" tabindex="0" role="button">${coverHtml(it)}${it.ignored ? `<span class="ign-badge">${T("Ignoré")}</span>` : ""}
  ${sel ? `<span class="tile-ck">${ckHtml(`data-tk="${esc(it.key)}"`, on)}</span>${moreBtn(`data-tm="${esc(it.key)}"`)}` : menu ? moreBtn(`data-tm="${esc(it.key)}"`) : ""}
  <div class="name">${esc(cleanTitle(it.title))}</div><div class="meta">${esc(placeLabel(it.place))}${it.apps.length ? " · " + esc(it.apps.join(", ")) : ""}</div></div>`; };
function bindTiles(root = document) {
  $$(".tile[data-key]", root).forEach((t) => {
    const open = (e) => {
      if (e.target.closest(".ck, .more, .tile-ck")) return;
      const it = state.items.find((i) => i.key === t.dataset.key);
      if (it) openItem(it);
    };
    t.onclick = open;
    t.onkeydown = (e) => { if (e.key === "Enter" && e.target === t) open(e); };
  });
}

// ---- Accueil ----------------------------------------------------------------------------
// Comme la télé : un carrousel des jeux à sauvegarder (jamais sauvegardés, ou joués depuis), puis des rangées.
async function loadOverview(force = false) {
  if (!force && state.overview && Date.now() - state.overviewAt < 15000) return state.overview;
  if (loadOverview.p) return loadOverview.p;
  // changed : le contenu diffère de celui déjà affiché (les écrans ne se redessinent que dans ce cas).
  loadOverview.p = api("/saves/overview").then((o) => { const t = JSON.stringify(o); loadOverview.changed = t !== loadOverview.last; loadOverview.last = t; state.overview = o; }).catch(() => { state.overview = state.overview || { accounts: [], entries: [] }; })
    .finally(() => { state.overviewAt = Date.now(); loadOverview.p = null; });
  await loadOverview.p;
  return state.overview;
}
const entries = () => (state.overview && state.overview.entries) || [];
// 3.2.64 : « à sauvegarder » décidé par le moteur (même source pour le nombre et la liste) ; un ancien moteur : l'état.
const toSave = (e) => ("to_save" in e ? !!e.to_save : e.status === "console_newer" || e.status === "not_backed_up");
function heroItems() {
  const out = [], add = (it) => { if (it && it.has_cover && !it.ignored && out.length < 5 && !out.includes(it)) out.push(it); };
  const find = (k) => state.items.find((i) => i.key === k);
  for (const want of ["console_newer", "not_backed_up"])
    for (const e of entries()) if (e.status === want && toSave(e)) { const it = find(e.item); if (it && it.kind.startsWith("game")) add(it); }
  for (const i of state.items) if (i.kind.startsWith("game")) add(i);
  for (const i of state.items) add(i);
  return out;
}
// « À faire » : cartes illustrées (doublons à libérer → Backups ; copies à vérifier → Backups, vue À vérifier ;
// tâche en cours → Tâches). Jamais d'élément ignoré.
function homeTodo() {
  const cards = [], s = mg.sum;
  const ignored = (key) => { const it = state.items.find((i) => i.key === key); return !!(it && it.ignored); };
  const goBackups = (view) => () => { mg.place = ""; mg.view = view; mg.game = ""; mg.back = ""; setTab("backups"); };
  // À sauvegarder (comme la télé) : les jeux de la console joués depuis le dernier backup, ou jamais sauvegardés.
  const ov = state.overview, me = ov && (ov.accounts || []).find((a) => a.on_console && a.platform === "PS5");
  // Centre de notifications : une bulle par sorte de chose à faire, avec le nombre ; la jaquette et le nom des jeux
  // concernés défilent dans la bulle (toutes les 3 s). Mêmes bulles que la télé.
  {  // « Commencer » (comme la télé) : tant qu'une étape manque, la prochaine en clair
    if (!state.startAt || Date.now() - state.startAt > 30000) loadStart();
    const sp = state.start;
    if (sp && sp.left > 0 && !sp.hidden) {
      const nx = (sp.steps || []).find((x) => x.id === sp.next);
      cards.push({ eyebrow: T("COMMENCER"), title: T("Encore %d étape(s)", sp.left), tone: "info", games: [{ item: "", logo: true, title: nx ? T("Prochaine : %s", startText(nx)[0]) : "" }],
        go: () => { state.settingsSection = "start"; setTab("settings"); } });
    }
  }
  {  // E13 (charte commune avec PS5 Center) : les notifications non lues
    if (!state.noticesAt || Date.now() - state.noticesAt > 30000) {
      state.noticesAt = Date.now();
      api("/notices").then((j) => { const before = (state.notices || {}).unread; state.notices = j; if (j.unread !== before && state.tab === "home") render(); }).catch(() => {});
    }
    const n = state.notices;
    if (n && n.unread > 0) {
      const un = (n.items || []).filter((e) => !e.read), grave = un.filter((e) => e.grave).length;
      cards.push({ eyebrow: T("NOTIFICATIONS"), title: T("%d non lue(s)", n.unread) + (grave ? " · " + T("dont %d grave(s)", grave) : ""), tone: grave ? "warn" : "info", games: un.slice(0, 6).map((e) => ({ item: "", logo: true, title: e.title })),
        go: () => { state.settingsSection = "notices"; state.noticesAt = 0; setTab("settings"); } });
    }
  }
  {  // 29/11 (propriétaire, comme la télé) : la tuile de l'appli sœur ; absente, « Activer » la télécharge et l'installe
    const cv = ((state.status || {}).suite || {}).PPSA99951, cu = (state.status || {}).center_update || {};
    const upd = cv && cu.state === "available" && cu.available && cu.available !== cv;
    if (!cv || upd) cards.push({ eyebrow: T("PS5 CENTER"), title: cv ? T("Mise à jour %s disponible", cu.available) : T("Activer PS5 Center"), tone: "info",
      games: [{ item: cv ? "title:PPSA99951" : "", logo: !cv, title: cv ? T("Version %s installée", cv) : T("Téléchargé et installé en un geste") }],
      go: async () => {
        if (cv) { state.settingsSection = "updates"; setTab("settings"); return; }
        if (!await ask(T("Installer PS5 Center ?"), `<p class="hint">${esc(T("Jamais pendant une partie. Rien n'est changé dans Backup Center."))}</p>`, T("Confirmer"))) return;
        try { await post("/apps/install", { tid: "PPSA99951" }); toast(T("PS5 Center : recherche puis installation…")); } catch (e) { toast(e.message); }
      } });
  }
  const goSave = () => { state.party.player = ""; state.party.view = "todo"; state.party.sel.clear(); setTab("saves"); };
  const save = me ? ov.entries.filter((e) => e.account === me.key && toSave(e) && !ignored(e.item)).map((e) => ({ item: e.item, title: e.title })) : [];
  if (save.length) cards.push({ eyebrow: T("À SAUVEGARDER"), title: T("%d jeu(x)", save.length), tone: "warn", games: save, go: goSave });
  {  // Orbit / BlackBox (étape 3, comme la télé) : des jeux amenés, pas encore sauvegardés
    const ar = state.arrivals || {}, un = (ar.items || []).filter((a) => !a.later);
    if (!state.arrivalsAt || Date.now() - state.arrivalsAt > 30000) loadArrivals();
    if (ar.new_count > 0 && un.length) {
      const apps = [...new Set(un.map((a) => a.app_name))], who = apps.length === 1 ? apps[0] : "Orbit / BlackBox";
      cards.push({ eyebrow: T("ARRIVÉS PAR %s", who.toUpperCase()), title: T("%d nouveau(x) jeu(x)", un.length), tone: "warn",
        games: un.map((a) => ({ item: a.item || "title:" + a.title_id, title_id: a.title_id, title: [a.title, T(a.place_label || "")].concat(a.pkg ? [".pkg"] : []).join(" · ") })), go: (b) => openArrivals(b) });
    }
  }
  // Copie plus récente que la partie sur la console (jouée ailleurs) : à restaurer ? (comme la télé)
  const onAcc = ov ? (ov.accounts || []).filter((a) => a.on_console).map((a) => a.key) : [];
  const newer = ov ? ov.entries.filter((e) => onAcc.includes(e.account) && e.status === "backup_newer" && !ignored(e.item)).map((e) => ({ item: e.item, title: e.title })) : [];
  if (newer.length) cards.push({ eyebrow: T("COPIE PLUS RÉCENTE"), title: T("%d jeu(x) à restaurer ?", newer.length), tone: "info", games: newer,
    go: () => { state.party.player = ""; state.party.view = "backup_newer"; state.party.sel.clear(); setTab("saves"); } });
  if (s) {
    const st = mgStats(""), live = s.games.filter((x) => !ignored(x.item));
    if (st.dup) cards.push({ eyebrow: T("SAUVEGARDES · DOUBLONS"), title: T("%s à libérer", size(st.freed)), tone: "ok",
      games: live.filter((x) => (x.remove || []).length).sort((a, b) => (b.freed_bytes || 0) - (a.freed_bytes || 0)), go: goBackups(1) });
    if (st.cmp) cards.push({ eyebrow: T("SAUVEGARDES · PAS ENCORE COMPARÉES"), title: T("%d jeu(x)", st.cmp), tone: "info", games: live.filter((x) => !x.compared && !x.full), go: goBackups(2) });
    if (st.chk) cards.push({ eyebrow: T("SAUVEGARDES · À VÉRIFIER"), title: T("%d copie(s) à vérifier", st.chk), tone: "bad", games: live.filter((x) => x.copies.some(mgSuspect)), go: goBackups(3) });
  }
  {  // Mise à jour de Backup Center (comme la télé) : en cours, ou installée mais pas encore en marche
    const u = (state.status || {}).update || {}, from = u.received_from ? T("reçue de %s", u.received_from) : "";
    if (u.state === "downloading" || u.state === "installing")
      cards.push({ eyebrow: T("MISE À JOUR"), title: u.state === "downloading" && u.bytes_total ? T("Téléchargement… %d %%", Math.min(100, Math.floor((u.bytes_done * 100) / u.bytes_total))) : u.state === "downloading" ? T("Téléchargement…") : T("Installation…"), tone: "info",
        games: [{ item: "", logo: true, title: u.state === "downloading" && u.bytes_total ? updateProgress(u) : from || T("Backup Center se met à jour") }], go: () => setTab("settings") });
    else if (u.state === "available" && u.available)  // trouvée par la recherche automatique ou manuelle
      cards.push({ eyebrow: T("MISE À JOUR"), title: T("%s disponible", u.available), tone: "info", games: [{ item: "", logo: true, title: T("Cliquer pour installer") }],
        go: async () => { try { await post("/update/install", {}); toast(T("Téléchargement de la mise à jour…")); refresh(true); } catch (e) { toast(e.message); } } });
    else if (u.engine_restart_needed && u.installed)
      cards.push({ eyebrow: T("MISE À JOUR"), title: T("%s installée", u.installed), tone: "ok", games: [{ item: "", logo: true, title: (from ? from + " · " : "") + T("Relancer le moteur") }],
        go: async () => {
          // Comme la télé : dire ce qui tourne, vers quoi, et que rien n'est perdu, avant de relancer.
          if (!await ask(T("Mise à jour %s installée", u.installed), `<p class="hint">${esc(T("Le moteur tourne encore en %s. Il se relance en quelques secondes pour passer en %s ; rien n'est perdu, le jeu en cours n'est pas touché.", (state.status || {}).version || "—", u.installed))}</p>`,
            T("Relancer le moteur maintenant"), T("Plus tard"))) return;
          try { await post("/update/restart-engine", {}); toast(T("Relance du moteur…")); } catch (e) { toast(T("Relance refusée : %s — la nouvelle version sera active au prochain démarrage de la console", e.message)); } } });
  }
  // Synchro des copies (comme la télé) : en cours, sinon l'état avec chaque autre PS5.
  if (typeof syncState !== "undefined") {
    const ss = syncState.status;
    if (ss.state === "running") cards.push({ eyebrow: T("SYNCHRO DES SAUVEGARDES"), title: T("%d / %d copie(s)", ss.done || 0, ss.total || 0), tone: "task-move",
      games: [{ item: "", title: ss.current || ss.name || "", progress: ss.total ? Math.floor(((ss.done || 0) * 1000) / ss.total) : -1, eta: "" }], go: () => setTab("backups") });
    else if (syncState.plans.length && !syncHidden()) {  // une seule carte Synchro : à mettre à niveau d'abord, puis au même niveau, puis une ligne pour les autres
      let need = 0, first = null, sameFirst = null;
      const games = [], same = [], idle = [], autos = [], acked = syncAcked();
      for (const p of syncState.plans) {
        const pp = (SY.parties || {})[p.plan.peer];  // synchro automatique des dernières 24 h : en premier dans la bulle
        if (pp && pp.auto_last && pp.auto_last.at > Date.now() / 1000 - 86400) autos.push({ item: "", dev: String(p.plan.peer || "").startsWith("remote:") ? "nas" : "ps5", title: partiesAutoLine(pp.auto_last, p.name) });
        const titles = p.plan.titles || [], chosen = titles.filter((t) => t.followed).length, n = titles.filter(syNeeds);
        if (!chosen) { idle.push({ item: "", dev: String(p.plan.peer || "").startsWith("remote:") ? "nas" : "ps5", title: T("%s · aucun jeu choisi", p.name) }); continue; }
        if (n.length) { need += n.length; first = first || p; for (const t of n) if (games.length < 12) games.push({ item: "title:" + t.title_id, title_id: t.title_id, title: (acked.size && !acked.has(syncTitleKey(p.plan.peer, t)) ? T("nouveau") + " · " : "") + (t.state === "pull" ? "↓ " : "↑ ") + t.title + " · " + p.name }); continue; }
        same.push({ item: "", dev: String(p.plan.peer || "").startsWith("remote:") ? "nas" : "ps5", title: T("%s : les mêmes sauvegardes des deux côtés", p.name) });
        sameFirst = sameFirst || p;
      }
      const idleLine = idle;  // chaque appareil défile avec son image
      const head = syncState.plans.length > 1 ? T("SYNCHRO · %d cibles disponibles", syncState.plans.length) : T("SYNCHRO");
      const open = (p) => () => { if (p) SY.dev = p.plan.peer; SY.pick = null; setTab("synchro"); };
      if (need) cards.push({ eyebrow: head, title: T("%d jeu(x) à mettre à niveau", need), tone: "warn", games: [...autos, ...games, ...idleLine], go: open(first), ack: true });
      else if (same.length) cards.push({ eyebrow: head, title: T("Tout est au même niveau"), tone: "ok", games: [...autos, ...same, ...idleLine], go: open(sameFirst), ack: true });
      else cards.push({ eyebrow: head, title: T("Aucun jeu choisi"), tone: "info", games: idleLine, go: open(syncState.plans[0]), ack: true });
    }
  }
  // Tâches : une bulle par sorte (compression, transfert, décompression…), en cours d'abord, avec l'avancement.
  const live = state.tasks.filter((t) => t.state === "running" || t.state === "queued" || t.state === "paused");
  for (const kind of [...new Set(live.map((t) => TASK_KINDS[t.type] || T("Tâche")))]) {
    const mine = live.filter((t) => (TASK_KINDS[t.type] || T("Tâche")) === kind), run = mine.filter((t) => t.state === "running"), wait = mine.filter((t) => t.state !== "running");
    const ty = mine[0].type, fam = ["transfer", "import_switch", "export_switch", "link_send"].includes(ty) ? "task-move" : ["compress", "uncompress", "make_image", "make_pkg", "extract_image", "validate_image"].includes(ty) ? "task-pack" : "task";
    cards.push({ eyebrow: kind, title: !run.length ? T("%d en attente", wait.length) : wait.length ? T("%d en cours", run.length) + " · " + T("%d en attente", wait.length) : T("%d en cours", run.length), tone: fam,
      // Téléchargement depuis un lien reçu : le logo de son service (MEGA, Google Drive…), comme la télé.
      games: [...run, ...wait].map((t) => ({ item: t.item || "", svc: t.item ? "" : ((state.places.find((p) => p.id === t.from_place && p.readonly) || {}).service || ""), title: cleanTitle((t.title || "").split(" · ").pop()) || kind,
        progress: taskPhase(t) ? Math.floor(taskPhase(t).f * 1000) : t.state === "running" && t.progress && t.progress.bytes_total ? Math.floor((Math.min(t.progress.bytes_done, t.progress.bytes_total) * 1000) / t.progress.bytes_total) : -1,
        phase: taskPhase(t) ? taskPhase(t).text : "",
        eta: taskPhase(t) ? "" : t.state === "running" && t.bytes_per_second > 0 && t.progress && t.progress.bytes_total ? duration((t.progress.bytes_total - t.progress.bytes_done) / t.bytes_per_second) : "" })),
      go: () => setTab("tasks") });
  }
  {  // 29/11 (propriétaire, comme la télé) : une tuile masquée revient seule quand ce qu'elle montre change
    for (let k = cards.length - 1; k >= 0; k--) if (!cards[k].ack && homeHidden(homeSig(cards[k]))) cards.splice(k, 1);
  }
  return cards;
}
const todoName = (g) => ("progress" in g ? g.phase ? g.phase + " · " : (g.progress >= 0 ? `${Math.floor(g.progress / 10)} % · ` + (g.eta ? T("reste") + " " + g.eta + " · " : "") : T("En attente") + " · ") : "") + cleanTitle(g.title);
const todoBar = (g) => ("progress" in g ? `<span class="todo-bar"><i style="width:${Math.max(2, g.progress / 10)}%"></i></span>` : "");
const todoImg = (g) => (g.logo ? `<span class="logo big" aria-hidden="true"></span>` : g.item ? mgCover(g) : g.svc ? `<span class="dev-ico">${cloudIcon(g.svc)}</span>` : `<span class="dev-ico">${g.dev === "nas" ? ICONS.nas : ICONS.ps5}</span>`);  // mise à jour : notre logo
const todoDots = (n, at) => (n > 1 ? `<span class="todo-dots">${Array.from({ length: Math.min(n, 8) }, (_, d) => `<i class="${d === at % 8 ? "on" : ""}"></i>`).join("")}</span>` : "");
// Empreinte de la liste « À faire » (lot 73) : ce que seule home() sait dessiner (les cartes, leur sorte, leur menu,
// et la bulle d'une carte à un seul élément). Le titre, le nom, la barre et les points, la bulle les suit seule.
const todoSig = (cards) => cards.map((c) => [c.eyebrow, c.tone, c.ack ? 1 : 0, "progress" in c.games[0] ? 1 : 0, c.games.length > 1 ? 1 : 0,
  c.games.length > 1 || "progress" in c.games[0] ? "" : c.games[0].item + "|" + c.games[0].title].join("\u0001")).join("\u0002");
const setText = (el, s) => { if (el && el.textContent !== s) el.textContent = s; };
// Toutes les 3 s : chaque bulle « À faire » passe au jeu suivant (jaquette, nom, points), sans redessiner la page.
// Seul ce qui change est écrit (lot 73) : le nom, la largeur de la barre, la classe du point allumé.
setInterval(() => {
  if (state.tab !== "home" || !state.todo) return;
  // Synchro des copies en cours : l'avancement de la bulle suit (relu toutes les 2 s par loadSyncState). L'Accueil
  // n'est redessiné que si la liste des cartes a changé.
  if (typeof syncState !== "undefined" && syncState.status.state === "running")
    loadSyncState().then(() => { if (state.tab === "home" && todoSig(homeTodo()) !== state.todoSig) render(); });
  const fresh = homeTodo();  // avancement des tâches à jour
  if (fresh.length === state.todo.length) state.todo = fresh;
  const tick = Math.floor(Date.now() / 3000);
  $$("[data-todo]").forEach((b) => {
    const c = state.todo[+b.dataset.todo];
    if (!c || !c.games) return;
    setText(b.querySelector(".grow > b"), c.title);  // « 3 / 12 copie(s) » pendant une synchro
    if (c.games.length < 2 && !("progress" in c.games[0])) return;
    const at = tick % c.games.length, g = c.games[at];
    if (b.dataset.shown !== g.item + "|" + g.title) { b.dataset.shown = g.item + "|" + g.title; b.querySelector(".todo-img").innerHTML = todoImg(g); }  // jaquette : seulement si le jeu change
    setText(b.querySelector(".todo-name"), todoName(g));
    const bar = b.querySelector(".todo-bar"), fill = bar && bar.firstElementChild;
    if (fill && "progress" in g) { const w = `${Math.max(2, g.progress / 10)}%`; if (fill.style.width !== w) fill.style.width = w; }
    else if (bar) bar.outerHTML = todoBar(g);
    const dots = b.querySelector(".todo-dots");
    if (dots && dots.children.length === Math.min(c.games.length, 8)) [...dots.children].forEach((d, k) => d.classList.toggle("on", k === at % 8));
    else if (dots) dots.outerHTML = todoDots(c.games.length, at);
  });
}, 3000);
// Rangées par catégorie de l'Accueil (comme avant le nouveau découpage, mêmes rangées que la télé) : jeux, une rangée
// par console rétro, applications, jeux dont il ne reste que la sauvegarde.
function categoryShelves() {
  const games = { title: T("Jeux PS5"), items: [] }, games4 = { title: T("Jeux PS4"), items: [] }, apps = { title: T("Applications"), items: [] }, orphans = { title: T("Sauvegardes sans le jeu"), items: [] };
  const retro = new Map();
  for (const i of state.items) {
    if (i.ignored) continue;
    if (i.key.startsWith("save:")) { if (i.kind !== "app") orphans.items.push(i); continue; }
    if (i.kind === "game_ps4") games4.items.push(i);
    else if (i.kind.startsWith("game")) games.items.push(i);
    else if (i.kind === "app") apps.items.push(i);
    else if (i.kind === "rom") { if (!retro.has(i.platform)) retro.set(i.platform, { title: i.platform, items: [] }); retro.get(i.platform).items.push(i); }
  }
  const later = [...[...retro.values()].sort((a, b) => b.items.length - a.items.length), apps].map((x) => ({ ...x, later: true }));
  return [games, games4, orphans, ...later].filter((s) => s.items.length);
}
// Jeux installés sur les PS5 jumelées et absents d'ici (comme la télé) : relus toutes les 30 s.
let peerGames = [], peerGamesAt = 0;
async function loadPeerGames() {
  if (Date.now() - peerGamesAt < 30000) return;
  peerGamesAt = Date.now();
  try {
    const before = peerGames.map((p) => p.instance).join(",");
    peerGames = await api("/link/peer-games");
    // Lot 74 : les plans de synchro lus avant cette liste (au chargement, depuis l'Accueil) n'ont que les NAS ; dès que
    // la liste des autres PS5 arrive ou change, ils sont relus au prochain passage, sans attendre 60 s.
    if (typeof syncState !== "undefined" && peerGames.map((p) => p.instance).join(",") !== before) syncState.plansAt = 0;
    if (state.tab === "home") render();
    if (state.tab === "synchro") { syncState.plansAt = 0; loadSyncState().then(() => { if (state.tab === "synchro" && !SY.pick) drawSame(synchroDraw); }); }
  } catch (e) { /* liaison absente : rien */ }
}
// Recevoir ici un jeu de l'autre PS5 : disque d'ici, format, compte (comme la télé).
function receivePeerGame(anchor, peer, g) {
  const disks = state.places.filter((p) => p.type === "internal" || p.type === "usb");
  if (!disks.length) { toast(T("Aucun disque pour recevoir ce jeu")); return; }
  openMenu(anchor, disks.map((p) => ({ label: T("Recevoir sur %s · %s libres", p.type === "internal" ? T("Interne") : p.label, size(p.free)),
    hint: T("Installé sur %s, %s. Il sera copié ici et installé ; sa sauvegarde suit, sur le compte choisi.", peer.name, size(g.bytes || 0)),
    run: () => chooseFormat(anchor, (format) => pickAccount(anchor, "", T("cette console"), async (uid) => {
      try { await post("/link/pull-game", { peer: peer.instance, item: g.key, place: p.id, format, user_id: uid }); toast(T("« %s » arrive de %s (suivi dans Tâches) ; le jeu apparaît sur l'accueil une fois l'application fermée", g.title, peer.name)); }
      catch (e) { toast(e.message); }
    }), T("Format de « %s » sur %s", g.title, p.type === "internal" ? T("Interne") : p.label)) })));
}
// ---- Onglet Synchro (comme la télé) ----
// À gauche les appareils ; à droite où on en est et UN bouton « Mettre à niveau » ; dessous des sections séparées
// (Sauvegardes active ; Parties, Applis, DLC, Réglages bientôt). « Choisir les jeux » : un interrupteur par jeu.
const SY = { dev: "", pick: null, filter: 0, sort: 0, versions: false, vsel: new Set() };
// Un jeu choisi a-t-il quelque chose à échanger ? (sauvegardes, ou le jeu entier une seule fois s'il est demandé)
// Carte Synchro de l'Accueil acquittée (« Pas maintenant ») : ce qu'elle montrait, gardé par la console (comme la télé).
// Elle reste cachée tant qu'elle ne montre rien de plus ; une synchro en cours s'affiche toujours.
const syncTitleKey = (peer, t) => peer + "|" + t.title_id + "|" + t.state + "|" + Math.max(t.here_at || 0, t.there_at || 0);
function syncCardKeys() {
  const out = [];
  for (const p of (typeof syncState !== "undefined" ? syncState.plans : [])) {
    const titles = p.plan.titles || [], n = titles.filter(syNeeds);
    for (const t of n) out.push(syncTitleKey(p.plan.peer, t));
    if (!titles.some((t) => t.followed)) out.push(p.plan.peer + "|idle");
    else if (!n.length) out.push(p.plan.peer + "|same");
  }
  return out;
}
const homeSig = (c) => (c.eyebrow + "|" + c.title + "|" + ((c.games && c.games[0] && c.games[0].title) || "")).slice(0, 200);
// 1/12 (propriétaire : « si le joueur veut, ça se réaffiche plus tard ») : « signature » = masquée jusqu'au prochain
// changement ; « signature@T » = masquée jusqu'à l'heure T (Unix), même format que la télé et PS5 Center.
function homeHidden(sig) {
  const now = Math.floor(Date.now() / 1000);
  return (((state.settings || {}).home_ack || {}).bc_home || []).some((k) => k === sig || (k.startsWith(sig + "@") && +k.slice(sig.length + 1) > now));
}
async function homeHide(c, until) {
  const now = Math.floor(Date.now() / 1000);
  const keys = (((state.settings || {}).home_ack || {}).bc_home || []).filter((k) => !k.startsWith(c.eyebrow + "|") && !(k.includes("@") && +k.slice(k.lastIndexOf("@") + 1) <= now));
  keys.push(until ? homeSig(c) + "@" + until : homeSig(c));
  try { await post("/home-ack", { card: "bc_home", keys }); state.settings = await api("/settings"); toast(until ? T("Revient demain") : T("Masquée jusqu'au prochain changement")); render(); } catch (e) { toast(e.message); }
}
const syncAcked = () => new Set(((state.settings || {}).home_ack || {}).sync || []);
function syncHidden() { const a = syncAcked(); return a.size > 0 && syncCardKeys().every((k) => a.has(k)); }
async function syncAck(on) {
  try {
    await post("/home-ack", { card: "sync", keys: on ? syncCardKeys() : [] });  // seulement cette carte (avant : /settings effaçait les autres)
    state.settings = await api("/settings");
    toast(on ? T("Synchro masquée sur l'Accueil : elle reviendra s'il y a du nouveau") : T("Carte Synchro réaffichée sur l'Accueil"));
    render();
  } catch (e) { toast(e.message); }
}
const syNeeds = (t) => t.followed && (t.pull || t.push || (t.send_full && (t.full_push_bytes || t.full_pull_bytes)));
function syDay(ts) {
  if (!ts) return "";
  const d = new Date(ts * 1000), now = new Date(), hm = d.toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" });
  const day = (x) => Math.floor((x - new Date(x).getTimezoneOffset() * 60000) / 86400000);
  if (day(d) === day(now)) return T("aujourd'hui %s", hm);
  if (day(d) + 1 === day(now)) return T("hier %s", hm);
  return d.toLocaleDateString([], { day: "2-digit", month: "2-digit" }) + " " + hm;
}
const syPlay = (s) => (s >= 3600 ? T("%d h de jeu", Math.floor(s / 3600)) : s >= 60 ? T("%d min de jeu", Math.floor(s / 60)) : "");
function synchroView() {
  loadPeerGames();
  loadSyncState().then(() => { if (state.tab === "synchro" && !SY.pick) drawSame(synchroDraw); });
  synchroDraw();
}
// Deux synchros sur le même NAS (deux entrées du même nom) : « NAS (WebDAV) », et le dossier si le protocole est le même.
function nasSyncName(p) {
  const proto = (x) => ({ gdrive: "Google Drive", onedrive: "OneDrive", dropbox: "Dropbox", s3: "S3", webdav: "WebDAV", smb: "SMB" })[x.protocol] || "FTP";
  const twins = state.places.filter((o) => o.id !== p.id && o.type === "ftp" && o.use !== "backups" && !o.same_as && o.label === p.label);
  if (!twins.length) return p.label;
  const folder = (p.mount.match(/^\w+:\/\/[^/]*(\/.*)$/) || [, "/"])[1];
  return `${p.label} (${proto(p)})` + (twins.some((o) => proto(o) === proto(p)) ? " · " + folder : "");
}

function synchroDevices() {
  // PS5 jumelées : celles déjà lues, et celles dont on connaît les disques (présentes même avant la première lecture).
  const ps5 = peerGames.map((p) => ({ kind: "ps5", id: p.instance, name: p.name }));
  for (const pl of state.places.filter((x) => x.type === "peer")) {
    const inst = pl.id.slice(5).split(":")[0];
    if (!ps5.some((d) => d.id === inst)) ps5.push({ kind: "ps5", id: inst, name: pl.label.split(" (")[0].split(" · ")[0] });
  }
  return [...ps5,
    ...state.remotes.filter((r) => r.type === "switch").map((r) => ({ kind: "switch", id: r.id, name: r.name })),
    ...state.places.filter((p) => p.type === "ftp" && p.use !== "backups" && !p.same_as).map((p) => ({ kind: "nas", id: p.id, name: nasSyncName(p) }))];  // NAS qui sert à la synchro (un dossier une fois)
}
const syPlanOf = (id) => (syncState.plans.find((p) => p.plan.peer === id) || {}).plan;
async function syPrefs(body, ok) {
  try { await post("/sync/copies/prefs", body); if (ok) toast(ok); } catch (e) { toast(e.message); }
  syncState.plansAt = 0;
  if (SY.pick) await synchroOpenPick(body.peer); else { await loadSyncState(); if (state.tab === "synchro") synchroDraw(); }
}
async function syStart(peer, name, extra) {
  try { await post("/sync/copies/start", { peer, include_full: true, ...extra }); toast(T("Mise à niveau avec %s lancée (suivie sur l'accueil)", name)); syncState.at = 0; loadSyncState(); }
  catch (e) { toast(e.message); }
}
function synchroDraw() {
  if (SY.pp) { partiesDraw(); return; }
  if (SY.pick) { synchroPickDraw(); return; }
  const devs = synchroDevices();
  const head = `<h1>${T("Synchro")}</h1><p class="hint tab-help">${esc(T("Vos appareils au même niveau, sans jamais rien recopier deux fois."))}</p>` + nativeSyncCard() +
    (syncAcked().size ? `<p class="hint sy-acked">${esc(T("Carte de l'Accueil masquée : elle reviendra s'il y a du nouveau"))} <button class="link" id="sy-unack">${esc(T("Réafficher la carte Synchro sur l'Accueil"))}</button></p>` : "");
  if (!devs.length) { $("#view").innerHTML = head + `<p class="hint">${esc(T("Aucun appareil avec qui se synchroniser : jumelez une autre PS5 (Appareils) ou ajoutez une Switch."))}</p>`; return; }
  if (!devs.some((d) => d.id === SY.dev)) SY.dev = devs[0].id;
  const d = devs.find((x) => x.id === SY.dev);
  const count = (pl) => { const t = (pl && pl.titles) || []; return { chosen: t.filter((x) => x.followed).length, need: t.filter(syNeeds) }; };
  // Comme la télé : les services du nuage regroupés dans une carte « Nuage · N › », ouverte d'un clic (ou si l'un est choisi).
  const placeOf = (id) => state.places.find((p) => p.id === id) || {};
  const isCloud = (x) => x.kind === "nas" && ["s3", "gdrive", "onedrive", "dropbox", "mega"].includes(placeOf(x.id).protocol);
  // Comme la télé (sy_devices) : plusieurs Switch, plusieurs NAS ou plusieurs services du nuage se regroupent chacun
  // dans une carte de famille « … N › », ouverte d'un clic (ou d'office si l'un des siens est choisi).
  const famOf = (x) => x.kind === "switch" ? "switch" : isCloud(x) ? "cloud" : x.kind === "nas" ? "nas" : "";
  const famSize = {};
  for (const x of devs) { const f = famOf(x); if (f) famSize[f] = (famSize[f] || 0) + 1; }
  SY.famOpen = SY.famOpen || {};
  // Comme la télé : à la première ouverture, si le premier appareil fait partie d'une famille (2 Switch, 2 NAS…), la carte de
  // la famille est choisie, fermée, et le panneau dit ce qu'elle contient ; un appareil choisi ensuite garde sa famille ouverte.
  if (SY.famSel === undefined) SY.famSel = famOf(d) && famSize[famOf(d)] > 1 ? famOf(d) : "";
  if (!SY.famSel && SY.famFor !== d.id) { SY.famFor = d.id; if (famOf(d)) SY.famOpen[famOf(d)] = true; }  // l'appareil choisi reste visible
  const devIcon = (x) => x.kind === "switch" ? ICONS.switch : isCloud(x) ? cloudIcon(placeOf(x.id).protocol, placeOf(x.id).service) : x.kind === "nas" ? ICONS.nas : ICONS.ps5;
  const groupBtn = (f) => `<button class="sy-dev sy-group ${SY.famOpen[f] ? "open" : ""}" data-sy-fam="${f}" title="${esc(f === "cloud" ? T("Voir les services et choisir celui à synchroniser ›") : T("Voir les appareils et choisir celui à synchroniser ›"))}"><span class="dev-ico">${f === "switch" ? ICONS.switch : f === "cloud" ? ICONS.cloud : ICONS.nas}</span><span class="grow"><b>${esc(f === "switch" ? "Switch" : f === "cloud" ? T("Nuage") : "NAS")} <span class="fam-n">${famSize[f]} ›</span></b><span class="hint accent">${esc(f === "cloud" ? T("Voir les services ›") : T("Voir les appareils ›"))}</span></span></button>`;
  const shownFam = new Set();
  const list = devs.map((x) => {
    const f = famOf(x);
    if (!f || famSize[f] < 2) return syDevBtn(x);
    const lead = shownFam.has(f) ? "" : (shownFam.add(f), groupBtn(f));  // la carte de famille à la place de son premier élément
    return lead + (SY.famOpen[f] ? syDevBtn(x) : "");
  }).join("") + `<button class="sy-card" id="sy-games"><b>${esc(T("Jeux entiers ›"))}</b><p class="hint">${esc(T("Copier, compresser, envoyer un jeu : c'est l'onglet Transferts."))}</p></button>`
    + `<button class="sy-card" id="sy-full"><b>${esc(T("Sauvegarde complète ›"))}</b><p class="hint">${esc(T("Toute la PS5 : c'est l'onglet Sauvegardes."))}</p></button>`;  // B22
  function syDevBtn(x) {
    let sub = T("Switch · avec Eden"), tone = "";
    if (x.kind === "nas" && !syPlanOf(x.id)) sub = T("NAS · lecture…");
    if (x.kind !== "switch") { const pl = syPlanOf(x.id); if (!pl) sub = x.kind === "nas" ? T("NAS · lecture…") : T("lecture…"); else { const c = count(pl); sub = !c.chosen ? T("aucun jeu choisi") : c.need.length ? T("%d à mettre à jour", c.need.length) : T("au même niveau"); tone = !c.chosen ? "" : c.need.length ? "warn" : "ok"; } }
    return `<button class="sy-dev ${x.id === SY.dev ? "chosen" : ""}" data-sy="${esc(x.id)}"><span class="dev-ico">${devIcon(x)}</span><span class="grow"><b>${esc(x.name)}</b><span class="hint ${tone}">${esc(sub)}</span></span></button>`;
  }
  // Où on en est, et un bouton
  let eyebrow = T("AVEC %s", d.name), title = "", sub = "", btn = T("Mettre à niveau"), last = "", tone = "";
  const st = syncState.status, running = d.kind !== "switch" && st.peer === d.id && st.state === "running";
  const pl = d.kind !== "switch" ? syPlanOf(d.id) : null, c = count(pl);
  if (d.kind === "switch") { eyebrow = T("AVEC EDEN SUR CETTE PS5"); title = T("Les parties de la Switch et d'Eden"); sub = T("La plus récente gagne, jeu par jeu : la synchro Switch, ouverte d'ici."); btn = T("Ouvrir"); }
  else if (!pl) { title = d.kind === "nas" ? T("Lecture du NAS…") : T("Lecture de l'autre PS5…"); sub = d.kind === "nas" ? T("Il doit être allumé et joignable.") : T("Elle doit être allumée, sur le même réseau."); btn = ""; }
  else if (running) { title = T("Mise à niveau en cours : %lld / %lld", st.done || 0, st.total || 0); sub = st.current || ""; btn = ""; }
  else if (!c.chosen) { title = T("Aucun jeu choisi"); sub = d.kind === "nas" ? T("Choisissez les jeux dont les sauvegardes sont aussi gardées sur le NAS (et inversement).") : T("Choisissez les jeux dont les sauvegardes sont copiées sur les deux PS5."); btn = T("Choisir les jeux"); tone = "muted"; }
  else if (!c.need.length) { title = T("Tout est au même niveau"); sub = T("%d jeu(x) choisi(s) : les mêmes sauvegardes des deux côtés.", c.chosen); tone = "ok"; }
  else {
    const bytes = c.need.reduce((a, t) => a + (t.bytes || 0) + (t.send_full ? (t.full_push_bytes || 0) + (t.full_pull_bytes || 0) : 0), 0);
    title = T("%d jeu(x) à mettre à jour", c.need.length);
    sub = c.need.slice(0, 3).map((t) => t.title).join(", ") + (c.need.length > 3 ? "…" : "") + " · " + size(bytes);
  }
  if (d.kind !== "switch" && st.peer === d.id && !running && st.state)
    last = st.state === "done" ? T("Dernière fois : %s · tout s'est bien passé", syDay(st.finished)) : T("Dernière fois : %s · %lld erreur(s)", syDay(st.finished), (st.errors || []).length);
  const hero = `<div class="sy-hero"><div class="sy-pair"><span><span class="dev-ico big">${ICONS.ps5}</span><small>${esc(T("Cette PS5"))}</small></span><span class="sy-arrow">⇄</span>
      <span><span class="dev-ico big">${d.kind === "switch" ? ICONS.switch : d.kind === "nas" ? ICONS.nas : ICONS.ps5}</span><small>${esc(d.name)}</small></span></div>
    <div class="grow"><div class="sy-eb">${esc(eyebrow)}</div><h2 class="${tone}">${esc(title)}</h2><p class="hint">${esc(sub)}</p>
      ${running && st.total ? `<span class="todo-bar"><i style="width:${Math.floor(((st.done || 0) * 100) / st.total)}%"></i></span>` : ""}</div>
    <div class="sy-go">${btn ? `<button class="primary big" id="sy-main">${esc(btn)}</button>` : ""}${last ? `<small class="hint">${esc(last)}</small>` : ""}</div></div>`;
  let secs = "";
  if (d.kind === "switch") secs = `<div class="sy-grid one"><div class="sy-card soon" data-soon="${esc(T("Bientôt : Switch ↔ Switch (les parties passent par Eden sur cette PS5, la plus récente gagne)."))}"><div class="sy-h"><i style="--c:#aab9cd"></i><b>${esc(T("Switch ↔ Switch"))}</b><span class="sy-chip">${esc(T("Bientôt"))}</span></div><p class="hint">${esc(T("Deux Switch au même niveau, en passant par Eden sur cette PS5."))}</p></div></div>`;
  else {
    const titles = (pl && pl.titles) || [], shown = [...titles.filter(syNeeds), ...titles.filter((t) => t.followed && !syNeeds(t))];
    const badge = (t) => !syNeeds(t) ? `<em class="ok">✓</em>` : `<em>${t.state === "pull" ? "↓" : t.state === "both" ? "↕" : "↑"}</em>`;
    const chip = !pl ? "" : !c.chosen ? `<span class="sy-chip">${esc(T("aucun jeu choisi"))}</span>` : c.need.length ? `<span class="sy-chip warn">${esc(T("%d à mettre à jour", c.need.length))}</span>` : `<span class="sy-chip ok">${esc(T("au même niveau"))}</span>`;
    const soon = [[T("Parties actives"), T("Reprenez votre partie sur l'autre PS5 : la plus récente arrive, l'ancienne est gardée."), "#5fb2ff", T("Bientôt : reprenez votre partie sur l'autre PS5 ; la plus récente arrive, l'ancienne est gardée.")],
      [T("Applis"), T("Une appli mise à jour ici l'est aussi là-bas. Jamais de retour en arrière."), "#9b7cff", T("Bientôt : une appli mise à jour ici l'est aussi là-bas, jamais de retour en arrière.")],
      [T("DLC"), T("Seulement les extensions qui manquent de l'autre côté, rien d'autre."), "#ffb44d", T("Bientôt : seulement les extensions qui manquent de l'autre côté.")],
      [T("Réglages"), T("La configuration de certaines applis, au cas par cas."), "#aab9cd", T("Bientôt : la configuration de certaines applis, au cas par cas.")],
      [T("Émulateurs"), T("La progression la plus récente de ProsperoEden et d'Églantine arrive sur l'autre PS5."), "#4fd1be", ""]];
    const order = [0, 4, 1, 3, 2];  // ligne 1 : Parties, Émulateurs ; ligne 2 : Applis, Réglages ; ligne 3 : DLC (toute la largeur)
    secs = `<div class="sy-grid"><button class="sy-card big" id="sy-saves"><div class="sy-h"><i style="--c:var(--ok)"></i><b>${esc(T("Sauvegardes"))}</b>${chip}</div>
        <p class="hint">${esc((d.kind === "nas" ? T("Des copies de vos parties (onglet Sauvegardes), gardées sur cette PS5 et sur le NAS. Pas jouables telles quelles : on en restaure une pour jouer.") : T("Des copies de vos parties (onglet Sauvegardes), rangées sur les deux PS5. Pas jouables telles quelles : on en restaure une pour jouer. Ne touche pas aux parties actives.")))}</p>
        <div class="sy-covers">${shown.slice(0, 6).map((t) => `<span>${mgCover({ item: "title:" + t.title_id, title_id: t.title_id, title: t.title, kind: t.kind })}${badge(t)}</span>`).join("")}${shown.length > 6 ? `<span class="more">+${shown.length - 6}</span>` : ""}${pl && !shown.length ? `<span class="hint">${esc(T("Aucun jeu choisi pour l'instant."))}</span>` : ""}</div>
        <div class="sy-row"><span class="sy-chip info">${esc(T("%d jeu(x) choisi(s)", c.chosen))}</span><span class="sy-link">${esc(T("Choisir les jeux ›"))}</span></div>
        <p class="hint small">${esc((d.kind === "nas" ? T("↑ part vers le NAS · ↓ arrive ici · ✓ déjà au même niveau") : T("↑ part vers l'autre PS5 · ↓ arrive ici · ✓ déjà au même niveau")))}</p></button>
      ${order.map((i) => [...soon[i], i]).map(([n, txt, col, msg, i]) => d.kind === "nas" && i >= 2 ? `<div class="sy-card soon" data-soon="${esc(T("Cette section se synchronise avec une autre PS5, pas avec un NAS."))}"><div class="sy-h"><i style="--c:${col}"></i><b>${esc(n)}</b><span class="sy-chip">${esc(T("Entre deux PS5"))}</span></div><p class="hint">${esc(T("Cette section se synchronise avec une autre PS5, pas avec un NAS."))}</p></div>`
        : i === 4 ? partiesCard(d, n, col, 3) : i === 3 ? configCard(d, n, col) : i === 2 ? dlcCard(d, n, col) : i <= 1 ? partiesCard(d, n, col, i) : `<div class="sy-card soon" data-soon="${esc(msg)}"><div class="sy-h"><i style="--c:${col}"></i><b>${esc(n)}</b><span class="sy-chip">${esc(T("Bientôt"))}</span></div><p class="hint">${esc(txt)}</p></div>`).join("")}</div>`;
  }
  // Famille choisie et fermée : son résumé à la place du panneau d'un appareil (« Switch · 2 cibles », les noms, l'invite).
  const fsel = SY.famSel && !SY.famOpen[SY.famSel] ? SY.famSel : "";
  const famPanel = fsel ? `<div class="sy-hero sy-fam-panel"><div class="grow"><h2>${esc(T("%s · %d cibles", fsel === "switch" ? "Switch" : fsel === "cloud" ? T("Nuage") : "NAS", famSize[fsel]))}</h2>
      <p class="hint">${esc(devs.filter((x) => famOf(x) === fsel).map((x) => x.name).join(" · "))}</p>
      <p class="accent">${esc(fsel === "cloud" ? T("Voir les services et choisir celui à synchroniser ›") : T("Voir les appareils et choisir celui à synchroniser ›"))}</p></div></div>` : "";
  $("#view").innerHTML = head + `<div class="sy-page"><div class="sy-devs">${list}</div><div class="sy-main">${famPanel || hero + secs}</div></div>`;
  if (fsel) { const g = $(`[data-sy-fam="${fsel}"]`); if (g) g.classList.add("chosen"); }
  $$("[data-sy]").forEach((b) => b.onclick = () => { SY.dev = b.dataset.sy; SY.pick = null; SY.famSel = ""; synchroDraw(); });
  $$("[data-sy-fam]").forEach((b) => b.onclick = () => {
    const f = b.dataset.syFam;
    if (SY.famSel === f && !SY.famOpen[f]) { SY.famOpen[f] = true; SY.famSel = ""; }  // choisie : un clic l'ouvre
    else if (SY.famOpen[f]) { SY.famOpen[f] = false; SY.famSel = f; }               // ouverte : un clic la referme (résumé)
    else SY.famSel = f;                                                               // autre famille : on la choisit
    synchroDraw();
  });
  if ($("#sy-unack")) $("#sy-unack").onclick = async () => { await syncAck(false); synchroDraw(); };
  $$("[data-soon]").forEach((b) => b.onclick = () => toast(b.dataset.soon));
  if ($("#sy-saves")) $("#sy-saves").onclick = () => synchroOpenPick(d.id);
  if ($("#sy-parties")) $("#sy-parties").onclick = () => partiesOpen(d.id, 0);
  if ($("#sy-apps")) $("#sy-apps").onclick = () => partiesOpen(d.id, 1);
  if ($("#sy-dlc")) $("#sy-dlc").onclick = () => partiesOpen(d.id, 2);
  if ($("#sy-emu")) $("#sy-emu").onclick = () => partiesOpen(d.id, 3);
  if ($("#sy-config")) $("#sy-config").onclick = () => { SY.pf = 6; partiesOpen(d.id, 1, true); };
  const pErr = ["parties", "apps", "dlc", "emu"].some((k) => ((SY[k] || {})[d.id] || {}).error);  // pas de réponse : nouvel essai au bout de 20 s
  if ((d.kind === "ps5" || d.kind === "nas") && (!(SY.parties || {})[d.id] || (pErr && Date.now() - (SY.partiesAt || 0) > 20000))) loadParties(d.id, d.kind === "nas");
  if ($("#sy-main")) $("#sy-main").onclick = () => {
    if (d.kind === "switch") { state.party.player = "switch:" + d.id; setTab("saves"); return; }
    if (!c.chosen) { synchroOpenPick(d.id); return; }
    if (!c.need.length) { toast(T("Tout est déjà au même niveau.")); return; }
    syStartFollowed(d, $("#sy-main"));
  };
  if ($("#sy-games")) $("#sy-games").onclick = () => setTab("transfers");
  if ($("#sy-full")) $("#sy-full").onclick = () => { mg.place = "full"; setTab("backups"); };  // B22
}
// « Mettre à niveau » : où ranger les sauvegardes ? Plusieurs disques (là-bas ou ici) → on demande (comme la télé).
async function syStartFollowed(d, anchor) {
  const pl = syPlanOf(d.id) || {}, need = (pl.titles || []).filter(syNeeds);
  // Le bouton propose, il ne lance pas d'un coup (charte §1), comme la télé.
  const up = need.filter((t) => t.push > 0).length, down = need.filter((t) => t.pull > 0).length;
  if (!await ask(T("Mettre à niveau avec %s ?", d.name), `<p class="hint">${esc(T("%d jeu(x) : %d vers %s, %d vers cette PS5. Rien n'est jamais recopié deux fois.", need.length, up, d.name, down))}</p>`, T("Mettre à niveau"))) return;
  const toPeer = need.some((t) => t.push || (t.send_full && t.full_push_bytes)), toHere = need.some((t) => t.pull || (t.send_full && t.full_pull_bytes));
  const first = (list, id) => [...list.filter((p) => p.id === id), ...list.filter((p) => p.id !== id)];
  const there = first(state.places.filter((p) => p.type === "peer" && p.id.startsWith("peer:" + d.id + ":")), pl.peer_place);
  const here = first(state.places.filter((p) => p.type === "internal" || p.type === "usb"), pl.here_place);
  const lbl = (p) => (p.type === "internal" ? T("Interne") : p.label.includes(" · ") ? p.label.split(" · ").slice(1).join(" · ") : p.label);
  const go = (hid, tid) => syStart(d.id, d.name, { followed: true, ...(hid ? { here_place: hid } : {}), ...(tid ? { peer_place: tid } : {}) });
  const askHere = (tid) => {
    if (!toHere || here.length <= 1) { go(here[0] && here[0].id, tid); return; }
    openMenu(anchor, here.map((p) => ({ label: T("%s · %s libres", lbl(p), size(p.free)), hint: T("Où ranger ici les sauvegardes qui arrivent ?"), run: () => go(p.id, tid) })));
  };
  if (!toPeer || there.length <= 1) { askHere(there[0] && there[0].id); return; }
  openMenu(anchor, there.map((p) => ({ label: T("%s · %s libres", lbl(p), size(p.free)), hint: T("Où ranger les sauvegardes sur %s ?", d.name), run: () => setTimeout(() => askHere(p.id), 0) })));
}
// ---- Parties actives (comme la télé) : la plus récente gagne, celle qu'elle remplace est d'abord sauvegardée ----
async function loadParties(peer, nas) {
  SY.partiesAt = Date.now();
  SY.parties = SY.parties || {};
  SY.parties[peer] = { loading: true };
  try { SY.parties[peer] = await api(`/sync/parties/plan?peer=${encodeURIComponent(peer)}`); } catch (e) { SY.parties[peer] = { error: e.message || T("réponse illisible") }; }
  SY.apps = SY.apps || {};
  try { SY.apps[peer] = await api(`/sync/apps/plan?peer=${encodeURIComponent(peer)}`); } catch (e) { SY.apps[peer] = { error: e.message || T("réponse illisible") }; }
  SY.dlc = SY.dlc || {};
  if (!nas) try { SY.dlc[peer] = await api(`/sync/dlc/plan?peer=${encodeURIComponent(peer)}`); } catch (e) { SY.dlc[peer] = { error: e.message || T("réponse illisible") }; }  // DLC : entre deux PS5
  SY.emu = SY.emu || {};
  if (!nas) try { SY.emu[peer] = await api(`/sync/emu/plan?peer=${encodeURIComponent(peer)}`); } catch (e) { SY.emu[peer] = { error: e.message || T("réponse illisible") }; }  // émulateurs : entre deux PS5
  try { SY.pstatus = await api("/sync/parties/status"); } catch (e) { /* rien */ }
  if (state.tab === "synchro" && !SY.pick && !SY.pp) drawSame(synchroDraw);
}
// Réglages : les applis qui ont des réglages (même écran que Applis, filtre « Avec réglages »).
function configCard(d, n, col) {
  const ap = (SY.apps || {})[d.id], t = (ap && ap.titles) || [];
  const withCfg = t.filter((x) => x.config_state && x.config_state !== "undefined"), moving = withCfg.filter((x) => x.followed && x.config_moves).length;
  const line = !ap || ap.loading ? T("lecture…") : ap.error ? T("autre PS5 injoignable") : moving ? T("%d à mettre à niveau", moving) : T("%d appli(s) avec réglages", withCfg.length);
  return `<button class="sy-card" id="sy-config"><div class="sy-h"><i style="--c:${col}"></i><b>${esc(n)}</b><span class="sy-chip ${moving ? "warn" : ""}">${esc(line)}</span></div>
    <p class="hint">${esc(T("Les réglages des applis : appli + réglages ou réglages seuls, selon un profil par appli."))}</p></button>`;
}
// DLC : ce qui manque d'un côté (lecture seule pour l'instant, comme la télé).
function dlcCard(d, n, col) {
  const dp = (SY.dlc || {})[d.id], sm = (dp && dp.summary) || {}, k = (sm.to_complete_here || 0) + (sm.to_complete_there || 0);
  const ps = SY.pstatus || {}, run = ps.state === "running" && ps.peer === d.id && ps.section === "dlc";
  const line = run ? T("En cours : %lld / %lld", ps.done || 0, ps.total || 0) : !dp ? T("lecture…") : dp.error ? T("autre PS5 injoignable") : k ? T("%lld jeu(x) à compléter", k) : T("rien ne manque");
  return `<button class="sy-card" id="sy-dlc"><div class="sy-h"><i style="--c:${col}"></i><b>${esc(n)}</b><span class="sy-chip ${dp && (dp.error || k) ? "warn" : dp ? "ok" : ""}">${esc(line)}</span></div>
    <p class="hint">${esc(T("Les extensions et mises à jour qui manquent d'un côté, sans jamais renvoyer le jeu entier."))}</p></button>`;
}
function dlcDraw() {
  const p = SY.pp, d = synchroDevices().find((x) => x.id === p.peer) || { name: "" }, name = d.name, pl = p.plan, titles = (pl && pl.titles) || [], sm = (pl && pl.summary) || {};
  const H = (t) => t.state === "missing_here" || t.state === "both", U = (t) => t.state === "missing_there" || t.state === "both", G = (t) => String(t.state).startsWith("game_missing");
  const filt = [[T("Tous · %d", titles.length), () => true], [T("↓ À compléter ici · %d", titles.filter(H).length), H], [T("↑ À compléter sur %s · %d", name, titles.filter(U).length), U],
    [T("Jeu absent · %d", titles.filter(G).length), G], [T("Pareil · %d", titles.filter((t) => t.state === "same").length), (t) => t.state === "same"]];
  if (!(SY.pf < filt.length)) SY.pf = 0;
  const what = (dlc, upd, bytes) => [dlc ? T("%d DLC", dlc) : "", upd ? T("mise à jour") : ""].filter(Boolean).join(" + ") + (bytes > 0 && (dlc || upd) ? " · " + size(bytes) : "");
  const lbl = (x) => { const m = /\[DLC ([^\]]+)\]/.exec(x.file || ""); return m ? m[1] : x.file || x.id; };
  const row = (t) => {
    const kind = t.kind === "switch" ? "Switch" : t.kind === "ps4" ? "PS4" : "PS5";
    const det = T("Ici : %d DLC", t.here || 0) + (t.here_version ? " · " + t.here_version : "") + " · " + T("Sur %s : %d DLC", name, t.there || 0) + (t.there_version ? " · " + t.there_version : "") + " · " + kind;
    let chip;
    if (t.state === "game_missing_there") chip = `<span class="sy-chip">${esc(T("jeu absent sur %s : Transferts", name))}</span>`;
    else if (t.state === "game_missing_here") chip = `<span class="sy-chip">${esc(T("jeu absent ici : Transferts"))}</span>`;
    else if (t.state === "same") chip = `<span class="sy-chip ok">${esc(T("✓ pareil des deux côtés"))}</span>`;
    else {
      const dn = what(t.missing_here || 0, t.update === "there_newer", t.bytes_missing_here || 0), up = what(t.missing_there || 0, t.update === "here_newer", t.bytes_missing_there || 0);
      chip = `<span class="sy-chip warn">${esc([dn ? "↓ " + dn : "", up ? "↑ " + up : ""].filter(Boolean).join("   "))}</span>`;
    }
    const miss = [...(t.missing_here_list || []).map((x) => T("Manque ici : %s", lbl(x))), ...(t.missing_there_list || []).map((x) => T("Manque sur %s : %s", name, lbl(x)))];
    // Comme la télé : la ligne dit combien de paquets et où ; la suivante (le détail de la télé) donne chacun avec son endroit, sa taille
    // et son type (4 au plus, puis « … et N autre(s) »).
    const lib = t.library || [], pkg = (x) => `${x.file} (${x.place}, ${size(x.bytes || 0)}, ${x.kind === "dlc" ? T("DLC") : x.kind === "game_or_update" ? T("jeu ou mise à jour") : T("type inconnu")})`;
    const libtxt = lib.length ? T("Paquets rangés ici : %d (%s)", lib.length, [...new Set(lib.map((x) => x.place))].join(", ")) : "";
    const libdet = lib.length ? T("Paquets rangés ici : %s.", lib.slice(0, 4).map(pkg).join(" · ") + (lib.length > 4 ? " · " + T("… et %d autre(s)", lib.length - 4) : "")) : "";
    if (t.state === "same" && lib.length) chip = `<span class="sy-chip info">${esc(T("paquet rangé ici : pour l'installeur"))}</span>`;
    return `<div class="sy-item"><div class="thumb">${mgCover({ item: "title:" + t.title_id, title_id: t.title_id, title: t.title })}</div>
      <div class="grow"><b>${esc(t.title)}</b><div class="hint">${esc(det)}</div>${miss.length ? `<div class="hint small">${esc(miss.slice(0, 6).join(" · ") + (miss.length > 6 ? " · " + T("… et %d autre(s)", miss.length - 6) : ""))}</div>` : ""}${libtxt ? `<div class="hint small accent">${esc(libtxt)}</div><div class="hint small">${esc(libdet)}</div>` : ""}</div>${chip}</div>`;
  };
  const stores = ((pl && pl.stores) || []).map((x) => x.label).join(", ");
  $("#view").innerHTML = `<div class="sy-top"><h1>${esc(T("DLC et mises à jour"))}</h1><span class="hint">${esc(T("avec %s", name))}</span>
      ${pl && !pl.error ? `<span class="hint sy-count">${esc(T("%lld à compléter ici · %lld sur %s", sm.to_complete_here || 0, sm.to_complete_there || 0, name))}</span>` : ""}</div>
    <p class="hint">${esc(T("Les extensions et mises à jour de chaque jeu, des deux côtés. Seul ce qui manque est copié, jamais le jeu entier (lui passe par Transferts). Switch : copie directe ; PS5 / PS4 : par l'installeur (prochaine étape)."))}</p>
    ${pl && !pl.error ? `<p class="${stores ? "hint" : "warn"}">${esc(stores ? T("Points de stockage pour les paquets : %s", stores) : T("Pour installer plus tard, il faudra un point de stockage : une clé USB sur la console ou un NAS."))}</p>` : ""}
    <div class="actions">${filt.map(([l], i) => `<button class="${i === SY.pf ? "primary" : "secondary"} small" data-ppf="${i}">${esc(l)}</button>`).join("")}</div>
    <div class="actions"><button class="primary" id="dl-go">${esc(T("Compléter…"))}</button><button class="secondary" id="pp-back">${esc(T("Retour à Synchro"))}</button></div>
    ${!pl ? `<p class="hint">${esc(T("Lecture…"))}</p>` : pl.error ? `<p class="bad">${esc(pl.error)}</p>` : !titles.length ? `<p class="hint">${esc(T("Aucun DLC ni aucune mise à jour différente entre les deux consoles."))}</p>` : `<div class="sy-list">${titles.filter(filt[SY.pf][1]).map(row).join("") || `<p class="hint">${esc(T("Rien à afficher avec ce filtre."))}</p>`}</div>`}`;
  $("#pp-back").onclick = () => { SY.pp = null; synchroDraw(); };
  $$("[data-ppf]").forEach((b) => b.onclick = () => { SY.pf = +b.dataset.ppf; dlcDraw(); });
  $("#dl-go").onclick = async () => {
    const sw = titles.filter((t) => t.kind === "switch"), ps = titles.filter((t) => t.kind !== "switch" && (H(t) || U(t))).length;
    const h = sw.filter(H), u = sw.filter(U), bh = h.reduce((a, t) => a + (t.bytes_missing_here || 0), 0), bu = u.reduce((a, t) => a + (t.bytes_missing_there || 0), 0);
    if (!h.length && !u.length) { toast(ps ? T("Jeux PS5 / PS4 : leurs DLC s'installeront par l'installeur (prochaine étape).") : T("Rien à compléter.")); return; }
    const note = T("Jeux Switch : seuls les fichiers qui manquent sont copiés dans le dossier du jeu. Rien n'est écrasé ni supprimé ; jamais pendant qu'Eden est ouvert.") + (ps ? " " + T("Jeux PS5 / PS4 : leurs DLC s'installeront par l'installeur (prochaine étape).") : "");
    const run = async (dir) => { try { await post("/sync/dlc/start", { peer: p.peer, direction: dir }); toast(dir === "here" ? T("DLC : copie vers cette PS5 lancée") : T("DLC : copie vers %s lancée", name)); } catch (e) { toast(e.message); } };
    if (h.length && await ask(T("Compléter les DLC et mises à jour ?"), `<p class="hint">${esc(note)}</p>`, T("Compléter ici · %lld jeu(x) · %s", h.length, size(bh)))) await run("here");
    if (u.length && await ask(T("Compléter les DLC et mises à jour ?"), `<p class="hint">${esc(note)}</p>`, T("Compléter sur %s · %lld jeu(x) · %s", name, u.length, size(bu)))) await run("there");
  };
}
// Synchro automatique des parties (maquette docs/maquettes/synchro-auto.html), comme la télé.
const partiesAutoLabel = (a) => a === "close" ? T("À la fermeture d'un jeu") : a === "close_night" ? T("À la fermeture et chaque nuit à 4 h") : T("Non");
function partiesAutoLine(last, name) {
  if (!last || !last.at) return "";
  const age = Math.max(0, Math.floor(Date.now() / 1000) - last.at);
  const ago = age < 3600 ? T("il y a %d min", Math.floor(age / 60)) : age < 86400 ? T("il y a %d h", Math.floor(age / 3600)) : syDay(last.at);
  if (last.error) return T("Synchro automatique vers %s : %s", name, last.error) + " · " + ago;
  const ts = last.titles || [];
  return T("Mis à niveau automatiquement : %s ↔ %s", ts.length === 1 ? ts[0] : T("%d jeu(x)", ts.length), name) + " · " + ago;
}
function partiesCard(d, n, col, sec) {
  const pp = (sec === 3 ? SY.emu || {} : sec ? SY.apps || {} : SY.parties || {})[d.id], ps = SY.pstatus || {};
  let line = T("lecture…"), tone = "";
  if (ps.state === "running" && ps.peer === d.id && (ps.section || "") === (sec === 3 ? "emu" : sec ? "apps" : "")) { line = T("En cours : %lld / %lld", ps.done || 0, ps.total || 0); tone = "info"; }
  else if (pp && pp.error) { line = d.kind === "nas" ? T("NAS injoignable") : T("autre PS5 injoignable"); tone = "warn"; }
  else if (pp && !pp.loading) { line = !pp.chosen ? (sec ? T("aucune appli choisie") : T("aucun jeu choisi")) : pp.need ? T("%lld à mettre à niveau", pp.need) : T("au même niveau"); tone = !pp.chosen ? "" : pp.need ? "warn" : "ok"; }
  if (sec === 3) return `<button class="sy-card" id="sy-emu"><div class="sy-h"><i style="--c:${col}"></i><b>${esc(n)}</b><span class="sy-chip ${tone}">${esc(line)}</span></div>
    <p class="hint">${esc(T("La sauvegarde la plus récente de ProsperoEden ou d'Églantine arrive sur l'autre PS5 ; l'ancienne est gardée."))}</p></button>`;
  return `<button class="sy-card" id="${sec ? "sy-apps" : "sy-parties"}"><div class="sy-h"><i style="--c:${col}"></i><b>${esc(n)}</b><span class="sy-chip ${tone}">${esc(line)}</span></div>
    <p class="hint">${esc(d.kind === "nas" ? (sec ? T("Le NAS garde la dernière version de chaque appli choisie ; une PS5 en retard l'installe depuis le NAS.") : T("Le NAS garde la partie la plus récente ; une PS5 en retard la récupère, la sienne d'abord sauvegardée."))
      : sec ? T("La version la plus récente d'une appli remplace l'ancienne de l'autre côté. Même version : rien.") : T("La partie la plus récente arrive sur l'autre PS5 ; celle qu'elle remplace est d'abord sauvegardée."))}</p></button>`;
}
async function partiesOpen(peer, sec, keepFilter) {
  if (sec === undefined) sec = SY.pp ? SY.pp.sec : 0;
  if (!keepFilter && (!SY.pp || SY.pp.sec !== sec)) SY.pf = 0;
  SY.pp = { peer, plan: null, sec };
  partiesDraw();
  try { SY.pp.plan = await api(`/sync/${sec === 3 ? "emu" : sec === 2 ? "dlc" : sec ? "apps" : "parties"}/plan?peer=${encodeURIComponent(peer)}`); } catch (e) { if (SY.pp) SY.pp.plan = { error: e.message || T("réponse illisible") }; }
  if (SY.pp) partiesDraw();
}
function partiesDraw() {
  if (SY.pp.sec === 2) { dlcDraw(); return; }
  const p = SY.pp, d = synchroDevices().find((x) => x.id === p.peer) || { name: "" }, name = d.name, pl = p.plan, apps = p.sec === 1, emu = p.sec === 3;
  const moving = (t) => apps ? !!(t.app_moves || t.config_moves) : t.state !== "same" && t.state !== "conflict" && t.state !== "unknown" && t.state !== "manual" && t.state !== "no_profile";
  const titles = (pl && pl.titles) || [], chosen = titles.filter((t) => t.followed).length, need = titles.filter((t) => t.followed && moving(t)).length;
  const sw = (on, attr) => `<button class="sy-switch ${on ? "on" : ""}" ${attr}><i></i></button>`;
  // Filtres (comme la télé) : tous, choisis, à mettre à jour, à trancher, vers là-bas, vers ici
  const isUp = (t) => t.state === "here_newer" || t.state === "only_here", isDown = (t) => t.state === "there_newer" || t.state === "only_there";
  const filt = [[T("Tous · %d", titles.length), () => true], [T("Choisis · %d", chosen), (t) => t.followed],
    [T("À mettre à jour · %d", need), (t) => t.followed && moving(t)],
    apps ? [T("Par Transferts · %d", titles.filter((t) => t.state === "unknown" || t.state === "manual").length), (t) => t.state === "unknown" || t.state === "manual"] : [T("À trancher · %d", titles.filter((t) => t.conflict).length), (t) => t.conflict],
    [T("↑ Vers %s · %d", name, titles.filter(isUp).length), isUp], [T("↓ Vers ici · %d", titles.filter(isDown).length), isDown],
    ...(apps ? [[T("Avec réglages · %d", titles.filter((t) => t.config_state && t.config_state !== "undefined").length), (t) => t.config_state && t.config_state !== "undefined"]] : [])];
  if (SY.pf >= filt.length) SY.pf = 0;
  SY.pf = SY.pf || 0;
  const why = (t) => ({ more_play_time: T("plus de temps de jeu"), played_here: T("rejouée ici"), played_there: T("rejouée là-bas"), both_played: T("votre choix") })[t.reason] || "";
  const row = (t) => {
    const cs = t.config_state || "", cfg = !apps || !t.mode || t.mode === "app" || !cs ? "" : " · " + (cs === "same" ? T("réglages identiques") : cs === "here_newer" ? T("réglages : ↑ à envoyer") : cs === "there_newer" ? T("réglages : ↓ à recevoir")
      : cs === "conflict" ? T("réglages modifiés des deux côtés") : cs === "version_differs" ? T("réglages : versions différentes") : T("réglages : dossier inconnu"));
    const det = apps ? (t.here_key ? T("Ici : v%s", t.here_version || "?") : T("Pas installée ici")) + " · " + (t.there_key ? T("Sur %s", name) + " : v" + (t.there_version || "?") : pl.nas ? T("Pas encore dans le dépôt") : T("Pas installée sur %s", name)) + cfg
      : (t.detail ? t.detail + " · " : "") + (t.here_at ? T("Ici : %s", syDay(t.here_at)) : T("Pas de partie ici")) + " · " + (t.there_at ? T("Sur %s", name) + " : " + syDay(t.there_at) : T("Pas de partie sur %s", name));
    const up = t.state === "here_newer" || t.state === "only_here";
    const chip = t.running ? `<span class="sy-chip warn">${esc(T("en cours de jeu"))}</span>`
      : t.state === "conflict" ? `<span class="sy-chip warn">${esc(apps ? T("même version, fichiers différents : R2") : T("Jouée des deux côtés : laquelle garder ?"))}</span><button class="secondary small" data-ppr="${esc(t.title_id)}" data-k="${apps ? "apps_resolve" : "resolve"}" data-v="here">${esc(T("Celle d'ici"))}</button><button class="secondary small" data-ppr="${esc(t.title_id)}" data-k="${apps ? "apps_resolve" : "resolve"}" data-v="there">${esc(T("Celle de %s", name))}</button>`
      : apps && t.mode !== "app" && cs === "conflict" ? `<span class="sy-chip warn">${esc(T("réglages modifiés des deux côtés"))}</span><button class="secondary small" data-ppr="${esc(t.title_id)}" data-k="config_resolve" data-v="here">${esc(T("Celle d'ici"))}</button><button class="secondary small" data-ppr="${esc(t.title_id)}" data-k="config_resolve" data-v="there">${esc(T("Celle de %s", name))}</button>`
      : t.state === "no_profile" ? `<span class="sy-chip">${esc(T("aucun profil de ce nom ici"))}</span>`
      : t.state === "manual" ? `<span class="sy-chip">${esc(T("en image : par Transferts"))}</span>` : t.state === "unknown" ? `<span class="sy-chip">${esc(T("version inconnue"))}</span>`
      : !t.followed ? `<span class="sy-chip">${esc(T("pas choisi"))}</span>`
      : apps && t.state === "only_here" ? `<span class="sy-chip warn">${esc(T("↑ à installer sur %s", name))}</span>` : apps && t.state === "only_there" ? `<span class="sy-chip warn">${esc(T("↓ à installer ici"))}</span>`
      : t.state === "same" ? `<span class="sy-chip ok">${esc(T("✓ au même niveau"))}</span>` : `<span class="sy-chip warn">${esc((up ? T("↑ la plus récente est ici → %s", name) : T("↓ la plus récente est sur %s", name)) + (why(t) ? " · " + why(t) : ""))}</span>`;
    return `<div class="sy-item ${t.followed ? "" : "off"}"><div class="thumb">${mgCover({ item: "title:" + (t.game_id || t.title_id), title_id: t.game_id || t.title_id, title: t.title, kind: apps ? "app" : undefined })}</div>
      <div class="grow"><b>${esc(t.title)}</b><div class="hint">${esc(det)}</div></div>${apps ? `<select data-ppm="${esc(t.title_id)}">${[["app", T("Appli seule")], ["app_config", T("Appli + réglages")], ["config", T("Réglages seuls")]].map(([v, l]) => `<option value="${v}" ${(t.mode || "app") === v ? "selected" : ""}>${esc(l)}</option>`).join("")}</select>` : ""}${chip}${sw(t.followed, `data-ppk="${esc(t.title_id)}"`)}</div>`;
  };
  $("#view").innerHTML = `<div class="sy-top"><h1>${esc(apps ? T("Applis à garder au même niveau") : emu ? T("Émulateurs : progression à garder au même niveau") : T("Parties actives à garder au même niveau"))}</h1><span class="hint">${esc(T("avec %s", name))}</span>
      <span class="hint sy-count">${esc((apps ? T("%d appli(s) choisie(s) sur %d", chosen, titles.length) : T("%d jeu(x) choisi(s) sur %d", chosen, titles.length)) + (need ? " · " + T("%lld à mettre à niveau", need) : ""))}</span></div>
    <p class="hint">${esc(pl && pl.nas ? (apps ? T("Le NAS sert de dépôt : il garde la dernière version de chaque appli choisie. Plus récente ici : elle y est déposée ; plus récente sur le NAS : elle est installée ici, à la place de l'ancienne. Jamais de retour en arrière.")
        : T("Le NAS sert de dépôt : il garde la partie la plus récente de chaque jeu choisi. Plus récente ici : une copie y part ; plus récente sur le NAS : elle est restaurée ici, celle d'ici d'abord sauvegardée. Jamais pendant que le jeu tourne."))
      : emu ? T("Les sauvegardes de ProsperoEden et d'Églantine, profil par profil (associés par leur nom). La plus récente gagne ; celle qu'elle remplace est d'abord copiée. Jamais pendant que l'émulateur est ouvert.")
      : apps ? T("Les applis installées sur chaque PS5. Même version : rien. Plus récente d'un côté : elle remplace l'ancienne de l'autre côté — jamais deux versions, jamais de retour en arrière. Une appli en image (.ffpkg, .exfat) se met à jour par Transferts.")
      : T("Les parties qui sont SUR les consoles, celles que vous reprenez en lançant le jeu. La plus récente gagne ; celle qu'elle remplace est d'abord sauvegardée. Jamais pendant que le jeu tourne."))}</p>
    ${pl && !pl.error && !apps && pl.nas ? `<p class="hint">${esc(T("Compte : la partie de chaque compte de cette PS5 est comparée à sa dernière copie sur le NAS."))}</p>` : ""}
    ${pl && !pl.error && !apps && !emu ? `<div class="actions"><span class="hint">${esc(T("Automatique"))}</span><select id="pp-auto">${["off", "close", "close_night"].map((a) => `<option value="${a}" ${(pl.auto || "off") === a ? "selected" : ""}>${esc(partiesAutoLabel(a))}</option>`).join("")}</select>
      <span class="hint">${esc(T("À la fermeture d'un jeu suivi, la partie qu'on vient de jouer part 1 min après. La nuit : tous les jeux suivis, dans les deux sens, si aucun n'est ouvert. La partie remplacée est toujours sauvegardée avant ; un conflit attend votre choix."))}</span>
      ${partiesAutoLine(pl.auto_last, name) ? `<span class="hint">${esc(partiesAutoLine(pl.auto_last, name))}</span>` : ""}</div>` : ""}
    ${pl && !pl.error && !apps && !emu && !pl.nas ? `<div class="actions"><span class="hint">${esc(T("Compte ici :"))}</span><select id="pp-here"><option value="">${esc(T("le même compte PSN des deux côtés (automatique)"))}</option>${(pl.here_accounts || []).map((a) => `<option value="${esc(a.key)}" ${a.key === pl.here_account ? "selected" : ""}>${esc(a.name + " (" + a.user_id + ")")}</option>`).join("")}</select>
      <span class="hint">${esc(T("Compte sur %s :", name))}</span><select id="pp-there"><option value="">${esc(T("automatique"))}</option>${(pl.there_accounts || []).map((a) => `<option value="${esc(a.key)}" ${a.key === pl.there_account ? "selected" : ""}>${esc(a.name + " (" + a.user_id + ")")}</option>`).join("")}</select></div>` : ""}
    <div class="actions">${filt.map(([lbl], i) => `<button class="${i === SY.pf ? "primary" : "secondary"} small" data-ppf="${i}">${esc(lbl)}</button>`).join("")}</div>
    <div class="actions"><button class="primary" id="pp-go" ${need ? "" : "disabled"}>${esc(need ? T("Mettre à niveau…") : T("Rien à mettre à niveau"))}</button>
      <button class="secondary small" id="pp-all">${esc(T("Tout choisir / tout retirer"))}</button><button class="secondary" id="pp-back">${esc(T("Retour à Synchro"))}</button></div>
    ${!pl ? `<p class="hint">${esc(T("Lecture…"))}</p>` : pl.error ? `<p class="bad">${esc(pl.error)}</p>` : !titles.length ? `<p class="hint">${esc(apps ? T("Aucune appli à comparer.") : pl.nas ? T("Aucune partie à comparer : il faut des parties sur cette PS5, ou des copies sur le NAS d'un compte présent ici.") : T("Aucune partie à comparer : il faut le même compte PSN sur les deux PS5, et des parties sur au moins l'une d'elles."))}</p>` : `<div class="sy-list">${titles.filter(filt[SY.pf][1]).map(row).join("") || `<p class="hint">${esc(T("Rien à afficher avec ce filtre."))}</p>`}</div>`}`;
  const prefs = async (b) => { try { await post("/sync/parties/prefs", { peer: p.peer, ...(apps ? { section: "apps" } : emu ? { section: "emu" } : {}), ...b }); } catch (e) { toast(e.message); } if (SY.parties) SY.parties[p.peer] = null; partiesOpen(p.peer, p.sec); };
  $("#pp-back").onclick = () => { SY.pp = null; synchroDraw(); };
  $$("[data-ppf]").forEach((b) => b.onclick = () => { SY.pf = +b.dataset.ppf; partiesDraw(); });
  $$("[data-ppr]").forEach((b) => b.onclick = () => prefs({ [b.dataset.k || "resolve"]: { [b.dataset.ppr]: b.dataset.v } }));
  $$("[data-ppm]").forEach((c) => c.onchange = () => prefs({ apps_mode: { [c.dataset.ppm]: c.value } }));
  const acc = () => { const h = $("#pp-here").value, t = $("#pp-there").value; if ((h && t) || (!h && !t)) prefs({ here_account: h, there_account: t }); };
  if ($("#pp-here")) { $("#pp-here").onchange = acc; $("#pp-there").onchange = acc; }
  if ($("#pp-auto")) $("#pp-auto").onchange = () => { const v = $("#pp-auto").value; prefs({ auto: v }); toast(T("Automatique : %s", partiesAutoLabel(v))); };
  $("#pp-all").onclick = () => prefs({ follow_all: !(titles.length && titles.every((t) => t.followed)) });
  $$("[data-ppk]").forEach((b) => b.onclick = () => { const t = titles.find((x) => x.title_id === b.dataset.ppk); prefs({ follow: { [t.title_id]: !t.followed } }); });
  $("#pp-go").onclick = async () => {
    const todo = titles.filter((t) => t.followed && moving(t));
    const run = todo.find((t) => t.running);
    if (run) { toast(T("« %s » est lancé : fermez le jeu d'abord.", run.title)); return; }
    const up = (t) => t.state === "here_newer" || t.state === "only_here";
    const what = (t) => !apps ? (up(t) ? T("la partie d'ici remplace celle de %s", name) : T("la partie de %s remplace celle d'ici", name))
      : !t.app_moves ? (t.config_state === "here_newer" ? T("réglages d'ici → %s", name) : T("réglages de %s → ici", name))
      : up(t) ? (t.there_version ? T("v%s d'ici remplace v%s sur %s", t.here_version, t.there_version, name) : T("installée sur %s (v%s)", name, t.here_version))
      : (t.here_version ? T("v%s de %s remplace v%s d'ici", t.there_version, name, t.here_version) : T("installée ici (v%s)", t.there_version));
    const list = todo.map((t) => `<li>${esc(t.title)}${t.detail ? " (" + esc(t.detail) + ")" : ""} : ${esc(what(t))}</li>`).join("");
    const note = emu ? T("Avant de remplacer une sauvegarde d'émulateur, une copie de sécurité est faite. Jamais pendant que l'émulateur est ouvert.") : apps ? T("L'ancienne version n'est retirée qu'une fois la nouvelle installée, vérifiée et ses droits relus ; sinon elle reste en place.") : T("Avant de remplacer une partie, elle est sauvegardée (onglet Sauvegardes). Jamais pendant que le jeu tourne.");
    if (!(await ask(apps ? T("Mettre à niveau les applis ?") : T("Mettre à niveau les parties actives ?"), `<ul>${list}</ul><p class="hint">${esc(note)}</p>`, apps ? T("Mettre à niveau %d appli(s)", todo.length) : T("Mettre à niveau %d partie(s)", todo.length)))) return;
    try { await post(emu ? "/sync/emu/start" : apps ? "/sync/apps/start" : "/sync/parties/start", { peer: p.peer }); toast(apps ? T("Applis : mise à niveau avec %s lancée", name) : T("Parties : mise à niveau avec %s lancée", name)); SY.pp = null; if (SY.parties) SY.parties[p.peer] = null; synchroDraw(); } catch (e) { toast(e.message); }
  };
}
async function synchroOpenPick(peer) {
  SY.pick = SY.pick && SY.pick.peer === peer ? SY.pick : { peer, loading: true };
  try { const p = await api(`/sync/copies/plan?peer=${encodeURIComponent(peer)}&full=1`); SY.pick = p; const sp = syncState.plans.find((x) => x.plan.peer === peer); if (sp) sp.plan = p; }
  catch (e) { toast(e.message); SY.pick = null; }
  if (state.tab === "synchro") synchroDraw();
}
function synchroPickRows() {
  const f = SY.filter;
  const up = (t) => t.push || t.full_push_bytes, down = (t) => t.pull || t.full_pull_bytes;  // filtres de direction (comme la télé)
  const rows = (SY.pick.titles || []).filter((t) => !(f === 1 && !t.followed) && !(f === 2 && !syNeeds(t)) && !(f === 3 && t.followed) && !(f === 4 && !up(t)) && !(f === 5 && !down(t)));
  const at = (t) => Math.max(t.here_at || 0, t.there_at || 0);
  return rows.sort((a, b) => SY.sort === 1 ? at(b) - at(a) : String(a.title).localeCompare(String(b.title)));
}
function synchroPickDraw() {
  const p = SY.pick, d = synchroDevices().find((x) => x.id === p.peer) || { name: p.name || "" }, name = d.name;
  if (p.loading) { $("#view").innerHTML = `<h1>${esc(T("Sauvegardes à garder au même niveau"))}</h1><p class="hint">${esc(T("Lecture…"))}</p>`; return; }
  if (SY.versions) { synchroVersionsDraw(name); return; }
  const titles = p.titles || [], chosen = titles.filter((t) => t.followed).length, need = titles.filter(syNeeds);
  const bytes = need.reduce((a, t) => a + (t.bytes || 0) + (t.send_full ? (t.full_push_bytes || 0) + (t.full_pull_bytes || 0) : 0), 0);
  const fl = [T("Tous · %d", titles.length), T("Choisis · %d", chosen), T("À mettre à jour · %d", need.length), T("Pas choisis · %d", titles.length - chosen),
    T("↑ Vers %s · %d", name, titles.filter((t) => t.push || t.full_push_bytes).length), T("↓ Vers ici · %d", titles.filter((t) => t.pull || t.full_pull_bytes).length)];
  const sw = (on, attr) => `<button class="sy-switch ${on ? "on" : ""}" ${attr}><i></i></button>`;
  const row = (t) => {
    const ha = t.here_at || 0, ta = t.there_at || 0;
    let det = ha && ta && ha === ta ? T("Ici et %s : %s", name, syDay(ha)) : ha && ta ? T("Ici : %s", syDay(ha)) + " · " + T("Sur %s", name) + " : " + syDay(ta) : ha ? T("Seulement ici : %s", syDay(ha)) : ta ? T("Seulement sur %s : %s", name, syDay(ta)) : "";
    const pt = syPlay(Math.max(t.here_play || 0, t.there_play || 0)); if (pt) det += " · " + pt;
    const chip = !t.followed ? `<span class="sy-chip">${esc(T("pas choisi"))}</span>` : !syNeeds(t) ? `<span class="sy-chip ok">${esc(T("✓ au même niveau"))}</span>`
      : `<span class="sy-chip warn">${esc(t.state === "push" ? T("↑ part vers %s", name) : t.state === "pull" ? T("↓ arrive ici") : t.state === "both" ? T("↕ des deux côtés") : t.full_push_bytes ? T("↑ le jeu part vers %s", name) : T("↓ le jeu arrive ici"))}</span>`;
    const full = t.followed && (t.full_push_bytes || t.full_pull_bytes);
    const extra = full ? `<label class="sy-extra"><input type="checkbox" data-syfull="${esc(t.title_id)}" ${t.send_full ? "checked" : ""}> ${esc(t.full_push_bytes
        ? T("Le jeu n'est pas sur %s : l'envoyer aussi, une seule fois (%s). Ensuite, seule la sauvegarde suit.", name, size(t.full_push_bytes))
        : T("Le jeu n'est pas ici : le recevoir aussi, une seule fois (%s). Ensuite, seule la sauvegarde suit.", size(t.full_pull_bytes)))}</label>` : "";
    return `<div class="sy-item ${t.followed ? "" : "off"}"><div class="thumb">${mgCover({ item: "title:" + t.title_id, title_id: t.title_id, title: t.title, kind: t.kind })}</div>
      <div class="grow"><b>${esc(t.title)}</b><div class="hint">${esc(det)}</div>${extra}</div>${chip}${sw(t.followed, `data-syk="${esc(t.title_id)}"`)}</div>`;
  };
  const rows = synchroPickRows();
  $("#view").innerHTML = `<div class="sy-top"><h1>${esc(T("Sauvegardes à garder au même niveau"))}</h1><span class="hint">${esc(T("avec %s", name))}</span>
      <span class="hint sy-count">${esc(T("%d jeu(x) choisi(s) sur %d", chosen, titles.length) + (need.length ? " · " + T("%s à échanger", size(bytes)) : ""))}</span></div>
    <div class="sy-item sy-auto"><div class="grow"><b>${esc(T("Ajouter aussi les nouveaux jeux automatiquement"))}</b><div class="hint">${esc(T("Un jeu sauvegardé pour la première fois est choisi tout seul. Vous pouvez toujours le retirer."))}</div></div>${sw(p.auto_new, 'id="sy-auto"')}</div>
    <div class="actions">${fl.map((x, i) => `<button class="${i === SY.filter ? "primary" : "secondary"} small" data-syf="${i}">${esc(x)}</button>`).join("")}
      <button class="secondary small" id="sy-sort">${esc(SY.sort === 1 ? T("Trier par nom") : T("Trier par date"))}</button>
      <button class="secondary small" id="sy-all">${esc(T("Tout choisir / tout retirer"))}</button>
      <button class="secondary small" id="sy-vers">${esc(T("Anciennes versions"))}</button></div>
    <div class="sy-list">${rows.map(row).join("") || `<p class="hint">${esc(T("Rien à afficher avec ce filtre."))}</p>`}</div>
    <div class="actions"><button class="secondary" id="sy-back">${esc(T("Retour à Synchro"))}</button></div>`;
  $$("[data-syf]").forEach((b) => b.onclick = () => { SY.filter = +b.dataset.syf; synchroDraw(); });
  $("#sy-sort").onclick = () => { SY.sort = SY.sort === 1 ? 0 : 1; synchroDraw(); };
  $("#sy-back").onclick = () => { SY.pick = null; synchroDraw(); };
  $("#sy-vers").onclick = () => { SY.versions = true; SY.vsel = new Set(); synchroDraw(); };
  $("#sy-auto").onclick = () => syPrefs({ peer: p.peer, auto_new: !p.auto_new }, !p.auto_new ? T("Les nouveaux jeux seront choisis tout seuls") : T("Les nouveaux jeux seront à choisir"));
  $("#sy-all").onclick = () => { const all = titles.length && titles.every((t) => t.followed); syPrefs({ peer: p.peer, follow_all: !all }, all ? T("Plus aucun jeu choisi : rien ne se synchronise") : T("Tous les jeux sont choisis")); };
  $$("[data-syk]").forEach((b) => b.onclick = () => { const t = titles.find((x) => x.title_id === b.dataset.syk); t.followed = !t.followed; synchroDraw(); syPrefs({ peer: p.peer, follow: { [t.title_id]: t.followed } }); });
  $$("[data-syfull]").forEach((c) => c.onchange = () => syPrefs({ peer: p.peer, send_full: { [c.dataset.syfull]: c.checked } }));
}
// Anciennes versions : chaque sauvegarde qui manque d'un côté, pour en envoyer aussi de plus vieilles.
function synchroVersionsDraw(name) {
  const p = SY.pick;
  const rows = [...(p.pull || []).map((c) => [c, true]), ...(p.push || []).map((c) => [c, false])].filter(([c]) => !c.full)
    .sort(([a], [b]) => String(a.title).localeCompare(String(b.title)) || (b.created_unix || 0) - (a.created_unix || 0));
  $("#view").innerHTML = `<h1>${esc(T("Anciennes versions"))}</h1><p class="hint">${esc(T("Chaque sauvegarde qui manque d'un côté, avec %s : cochez celles à envoyer, une par une, sans choisir tout le jeu.", name))}</p>
    <div class="sy-list">${rows.map(([c, here]) => `<label class="sy-item"><input type="checkbox" data-syv="${esc(c.bundle)}" ${SY.vsel.has(c.bundle) ? "checked" : ""}>
      <div class="thumb">${mgCover({ item: "title:" + c.title_id, title_id: c.title_id, title: c.title, kind: c.kind })}</div>
      <div class="grow"><b>${esc(c.title)}</b><div class="hint">${esc((here ? T("↓ arrive ici") : T("↑ part vers %s", name)) + " · " + T("copie du %s", syDay(c.created_unix)) + (syPlay(c.play_time || 0) ? " · " + syPlay(c.play_time) : ""))}</div></div>
      <span class="hint">${esc(size(c.bytes || 0))}</span></label>`).join("") || `<p class="hint">${esc(T("Rien à afficher : aucune ancienne version ne manque."))}</p>`}</div>
    <div class="actions"><button class="primary" id="sy-vgo" ${SY.vsel.size ? "" : "disabled"}>${esc(T("Envoyer (%d)", SY.vsel.size))}</button><button class="secondary" id="sy-vback">${esc(T("Retour"))}</button></div>`;
  $$("[data-syv]").forEach((c) => c.onchange = () => { if (c.checked) SY.vsel.add(c.dataset.syv); else SY.vsel.delete(c.dataset.syv); synchroDraw(); });
  $("#sy-vback").onclick = () => { SY.versions = false; synchroDraw(); };
  $("#sy-vgo").onclick = () => { syStart(p.peer, name, { bundles: [...SY.vsel] }); SY.versions = false; SY.pick = null; synchroDraw(); };
}
// Backups disponibles (comme la télé) : des copies existent (ici, NAS, autre PS5) mais le jeu ou sa sauvegarde n'est pas
// sur cette console. Un clic : leurs versions, pour restaurer ou récupérer.
// Les endroits qui ont vraiment une de ces sauvegardes : « Ici », « NAS », le nom de l'autre PS5 (comme la télé).
// Stockage dans le nuage (Google Drive, Backblaze…) : son nom de service, pas « NAS » (comme la télé).
function cloudName(place) {
  const p = state.places.find((x) => x.id === place && ["s3", "gdrive", "onedrive", "dropbox", "mega", "share"].includes(x.protocol));
  return p ? p.label : "";
}
function bkWhere(list) {
  let here = false, nas = false, cloud = false;
  const peers = [];
  for (const g of list) for (const c of g.copies || []) {
    if (c.on_peer) { if (c.peer_name && !peers.includes(c.peer_name)) peers.push(c.peer_name); }
    else if (String(c.place || "").startsWith("remote:")) { if (cloudName(c.place)) cloud = true; else nas = true; }
    else here = true;
  }
  return [...(here ? [T("Ici")] : []), ...(nas ? ["NAS"] : []), ...(cloud ? [T("Nuage")] : []), ...peers].join(" · ");
}
// « Dans le nuage » (comme la télé) : tout ce qui a une copie complète sur un stockage dans le nuage, installé ici ou
// non, avec la liste de ses services.
function cloudShelf() {
  const sum = (typeof mg !== "undefined" && mg.sum) || null, games = [], services = [];
  for (const g of (sum && sum.games) || []) {
    if (g.other_account || games.length >= 24) continue;
    let inCloud = false;
    for (const c of g.copies || []) {
      const n = c.on_peer ? "" : cloudName(c.place);
      if (!n || c.complete === false) continue;
      inCloud = true;
      if (!services.includes(n)) services.push(n);
    }
    if (inCloud) games.push(g);
  }
  return { games, away: services.join(" · ") };
}
function backupsAvailable() {
  const sum = (typeof mg !== "undefined" && mg.sum) || null;
  if (!sum || !sum.games) return [];
  const ignored = (tid) => state.items.some((i) => i.ignored && i.title_id && i.title_id === tid);
  return sum.games.filter((g) => g.copies && g.copies.length && !g.other_account && !ignored(g.title_id) &&
      (g.full ? !state.items.some((i) => i.title_id === g.title_id && !i.key.startsWith("save:")) : !g.console))
    .map((g) => [Math.max(0, ...g.copies.filter((c) => c.complete !== false).map((c) => c.created_unix || 0)), g])
    .filter(([t]) => t > 0).sort((a, b) => b[0] - a[0]).slice(0, 16).map(([, g]) => g);
}
// Backups rangés sur chaque autre PS5 (même pour des jeux présents ici), comme la télé.
function peerBackups() {
  const sum = (typeof mg !== "undefined" && mg.sum) || null, per = new Map();
  for (const g of (sum && sum.games) || []) {
    const seen = new Set();
    for (const c of g.copies) if (c.on_peer && !seen.has(c.peer)) {
      seen.add(c.peer);
      if (!per.has(c.peer)) per.set(c.peer, { instance: c.peer, name: c.peer_name, games: [] });
      per.get(c.peer).games.push(g);
    }
  }
  return [...per.values()];
}
// Récemment joués : les jeux de la console, de la partie la plus récente à la plus ancienne.
function recentPlayed() {
  const seen = new Set();
  return entries().filter((e) => e.console && e.console.mtime).sort((a, b) => b.console.mtime - a.console.mtime)
    .map((e) => state.items.find((i) => i.key === e.item)).filter((it) => it && !it.ignored && !seen.has(it.key) && seen.add(it.key)).slice(0, 16);
}
function heroHtml() {
  const hero = heroItems();
  if (!hero.length) return heroHtml.last = "";
  state.hero = Math.min(state.hero, hero.length - 1);
  const it = hero[state.hero];
  let why = T("DANS VOTRE COLLECTION"), tone = "info", last = "";
  const e = entries().find((x) => x.item === it.key);
  if (e) {
    if (e.status === "console_newer") { why = T("À SAUVEGARDER · JOUÉ DEPUIS LA DERNIÈRE SAUVEGARDE"); tone = "warn"; }
    else if (e.status === "not_backed_up") { why = T("À SAUVEGARDER · JAMAIS SAUVEGARDÉ"); tone = "warn"; }
    else if (e.status === "up_to_date") { why = T("SAUVEGARDE À JOUR"); tone = "ok"; }
    const b = (e.backups || []).slice().sort((x, y) => y.created_unix - x.created_unix)[0];
    if (b) last = T("Dernière sauvegarde : %s", mgDate(b.created_unix, false)) + ` · ${b.place_label}`;
  }
  const go = it.kind === "app" ? T("Sauvegarder l'application…") : it.kind === "rom" ? T("Sauvegarder la ROM…") : T("Sauvegarder le jeu…");
  return heroHtml.last = `<section class="hero" id="hero">
    <div class="hero-bg" style="background-image:url('${coverUrl(it, 512)}')"></div>
    <div class="hero-text">
      <span class="why ${tone}">${esc(why)}</span>
      <h1 class="hero-title">${esc(cleanTitle(it.title))}</h1>
      <div class="chips">${[kindLabel(it), placeLabel(it.place), last].filter(Boolean).map((c) => `<span class="chip">${esc(c)}</span>`).join("")}</div>
      <div class="actions"><button class="primary" id="hero-go">${esc(go)}</button><button class="secondary" id="hero-search">${T("Rechercher")}</button></div>
      <div class="dots">${hero.map((_, i) => `<button data-hero="${i}" class="${i === state.hero ? "on" : ""}" aria-label="${esc(T("Élément %d", i + 1))}"></button>`).join("")}</div>
    </div>
    <button class="hero-cover" id="hero-cover" aria-label="${esc(T("Ouvrir la fiche"))}">${coverHtml(it, true)}</button>
    <button class="hero-nav prev" data-step="-1" aria-label="${esc(T("Précédent"))}">‹</button><button class="hero-nav next" data-step="1" aria-label="${esc(T("Suivant"))}">›</button>
  </section>`;
}
// Écouteurs posés une fois par carrousel dessiné (lot 73) : ils lisent l'élément affiché au moment du clic.
function bindHero() {
  const h = $("#hero");
  if (!h) return;
  const cur = () => heroItems()[state.hero];
  $("#hero-go").onclick = () => { const it = cur(); if (it) openItem(it); };
  $("#hero-cover").onclick = () => { const it = cur(); if (it) openItem(it); };
  $("#hero-search").onclick = openSearch;
  $(".dots", h).onclick = (e) => { const b = e.target.closest("[data-hero]"); if (!b) return; state.hero = +b.dataset.hero; state.heroAt = Date.now(); updateHero(); };
  $$("[data-step]", h).forEach((b) => b.onclick = () => { const n = heroItems().length; if (!n) return; state.hero = (state.hero + +b.dataset.step + n) % n; state.heroAt = Date.now(); updateHero(); });
}
// Élément suivant (lot 73) : la structure reste ; seuls le bandeau, le titre, les puces, le bouton, les deux images
// (fond flou et jaquette) et les points changent, et seulement s'ils diffèrent. Le HTML retenu par l'Accueil suit,
// pour que le prochain dessin de l'Accueil reconnaisse la page affichée.
function updateHero() {
  const h = $("#hero");
  if (!h) return;
  const old = heroHtml.last || "", html = heroHtml();
  const tpl = document.createElement("template");
  tpl.innerHTML = html;
  const nu = tpl.content.firstElementChild;
  const parts = [".hero-bg", ".why", ".hero-title", ".chips", "#hero-go", ".dots", "#hero-cover"].map((s) => [$(s, h), nu && $(s, nu)]);
  if (!nu || parts.some(([a, b]) => !a || !b)) { h.outerHTML = html; bindHero(); return; }  // carrousel vide, ou autre forme : comme avant
  const [[bg, bg2], [why, why2], [title, title2], [chips, chips2], [go, go2], [dots, dots2], [cover, cover2]] = parts;
  if (bg.getAttribute("style") !== bg2.getAttribute("style")) bg.setAttribute("style", bg2.getAttribute("style"));
  if (why.className !== why2.className) why.className = why2.className;
  setText(why, why2.textContent);
  setText(title, title2.textContent);
  if (chips.innerHTML !== chips2.innerHTML) chips.innerHTML = chips2.innerHTML;
  setText(go, go2.textContent);
  // Les points sont refaits (8 petits boutons) : gardés, leur « transition: width » animerait le point allumé à chaque
  // élément, ce que la page n'a jamais fait, et coûterait une mise en page par image pendant 0,2 s.
  if (dots.innerHTML !== dots2.innerHTML) dots.innerHTML = dots2.innerHTML;
  if (cover.innerHTML !== cover2.innerHTML) cover.innerHTML = cover2.innerHTML;
  const v = $("#view");
  if (v && v.__html && old && v.__html.startsWith(old)) v.__html = html + v.__html.slice(old.length);
}
// Défilement automatique toutes les 8 s, sauf si une fiche ou une fenêtre est ouverte ou si la souris est sur le carrousel.
setInterval(() => {
  if (state.tab !== "home" || !$("#sheet").classList.contains("hidden") || $(".modal") || $("#hero:hover")) return;
  if (Date.now() - (state.heroAt || 0) < 8000) return;
  const n = heroItems().length;
  if (n > 1) { state.hero = (state.hero + 1) % n; state.heroAt = Date.now(); updateHero(); }
}, 1000);
function home() {
  if (!state.overview || Date.now() - state.overviewAt > 15000) loadOverview().then(() => { if (loadOverview.changed && state.tab === "home") render(); });
  if (state.overview && !mg.sum && !mg.loadP && !mg.error) mgReady();  // « À faire » : doublons et copies à vérifier
  if (!state.items.length) { $("#view").innerHTML = `<div class="empty"><div class="icon">⌕</div>${T("Votre collection apparaît ici dès le premier relevé.")}</div>`; return; }
  const todo = homeTodo(), recent = recentPlayed(), bkAvail = backupsAvailable(), inCloud = cloudShelf();
  loadGamelib(() => { if (state.tab === "home") render(); });
  const glMiss = gamelibMissing();
  const todoHtml = todo.length ? todo.map((c, i) => `<button class="todo ${c.tone}" data-todo="${i}" data-shown="${esc(c.games[0].item + "|" + c.games[0].title)}"><span class="todo-img">${todoImg(c.games[0])}</span>
      <span class="grow"><span class="eyebrow">${esc(c.eyebrow)}</span><b>${esc(c.title)}</b><span class="hint todo-name">${esc(todoName(c.games[0]))}</span>${todoBar(c.games[0])}${"progress" in c.games[0] ? "" : todoDots(c.games.length, 0)}</span><span class="todo-more" data-todo-ack="${i}" role="button" tabindex="0" title="${esc(T("Actions"))}">⋯</span></button>`).join("")
    : mg.sum ? `<div class="todo ok done"><span class="todo-img"><span class="dev-ico">${ICONS.ps5}</span></span><span class="grow"><b>${T("Rien à faire : tout est en ordre")}</b><span class="hint">${T("Pas de doublon, pas de copie à vérifier, aucune tâche en cours.")}</span></span></div>`
    : `<div class="loading small">${SPIN}${T("Lecture des sauvegardes…")}</div>`;
  $("#view").innerHTML = heroHtml() + (state.overview ? "" : `<div class="loading small">${SPIN}${T("Lecture de l'état des sauvegardes…")}</div>`) +
    `<section class="shelf"><div class="shelf-head"><h2>${T("À faire")} <span class="n">${todo.length || ""}</span></h2></div><div class="todo-row" data-scroll="home-todo">${todoHtml}</div></section>` +
    (recent.length ? `<section class="shelf"><div class="shelf-head"><h2>${T("Récemment joués")} <span class="n">${recent.length}</span></h2>
      <button class="link" id="home-parties">${T("Tout voir")}</button></div>
      <div class="shelf-row" data-scroll="home-recent">${recent.map((it) => tileHtml(it, null, true)).join("")}</div></section>` : "") +
    categoryShelves().filter((x) => !x.later).map((s, i) => `<section class="shelf"><div class="shelf-head"><h2>${esc(s.title)} <span class="n">${s.items.length}</span></h2></div>
      <div class="shelf-row" data-scroll="home-cat-${i}">${s.items.map((it) => tileHtml(it, null, true)).join("")}</div></section>`).join("") +
    (bkAvail.length ? `<section class="shelf"><div class="shelf-head"><h2>${T("Sauvegardes disponibles")} <span class="n">${bkAvail.length}</span> ${bkWhere(bkAvail) ? `<span class="tag info away">${esc(bkWhere(bkAvail))}</span>` : ""}</h2></div>
      <div class="shelf-row" data-scroll="home-bk">${bkAvail.map((g, i) => `<div class="tile" data-bk="${i}" tabindex="0" role="button">${mgCover(g)}<div class="name">${esc(cleanTitle(g.title))}</div>
        <div class="meta">${esc(mgPlaces(g))}</div></div>`).join("")}</div></section>` : "") +
    (inCloud.games.length ? `<section class="shelf"><div class="shelf-head"><h2>${T("Dans le nuage")} <span class="n">${inCloud.games.length}</span> ${inCloud.away ? `<span class="tag info away">${esc(inCloud.away)}</span>` : ""}</h2></div>
      <div class="shelf-row" data-scroll="home-cloud">${inCloud.games.map((g, i) => `<div class="tile" data-cl="${i}" tabindex="0" role="button">${mgCover(g)}<div class="name">${esc(cleanTitle(g.title))}</div>
        <div class="meta">${esc(mgPlaces(g))}</div></div>`).join("")}</div></section>` : "") +
    (glMiss.length ? `<section class="shelf"><div class="shelf-head"><h2>${T("À installer")} <span class="n">${glMiss.length}</span> <span class="tag info away">${esc([...new Set(glMiss.map((g) => g.place_label))].join(" · "))}</span></h2></div>
      <div class="shelf-row" data-scroll="home-gl">${glMiss.slice(0, 24).map(gamelibTile).join("")}</div></section>` : "") +
    peerGames.filter((p) => p.games && p.games.length).map((p, pi) => `<section class="shelf"><div class="shelf-head"><h2>${esc(T("%s · jeux installés", p.name))} <span class="n">${p.games.length}</span> <span class="tag info away">${esc(T("sur l'autre PS5"))}</span></h2></div>
      <div class="shelf-row" data-scroll="home-peer-${pi}">${p.games.slice(0, 24).map((g, gi) => `<div class="tile" data-pg="${pi}:${gi}" tabindex="0" role="button">${mgCover({ item: (g.kind === "game_ps4" ? "tid:ps4:" : "tid:ps5:") + g.title_id, title_id: g.title_id, title: g.title, kind: g.kind })}<div class="name">${esc(cleanTitle(g.title))}</div>
        <div class="meta">${esc(size(g.bytes || 0))}</div></div>`).join("")}</div></section>`).join("") +
    peerBackups().map((p, pi) => `<section class="shelf"><div class="shelf-head"><h2>${esc(T("%s · sauvegardes", p.name))} <span class="n">${p.games.length}</span> <span class="tag info away">${esc(T("sur l'autre PS5"))}</span></h2></div>
      <div class="shelf-row" data-scroll="home-pbk-${pi}">${p.games.slice(0, 24).map((g, gi) => `<div class="tile" data-pbk="${pi}:${gi}" tabindex="0" role="button">${mgCover(g)}<div class="name">${esc(cleanTitle(g.title))}</div>
        <div class="meta">${esc(T("%d copie(s)", g.copies.filter((c) => c.on_peer && c.peer === p.instance).length))}</div></div>`).join("")}</div></section>`).join("") +
    categoryShelves().filter((x) => x.later).map((s, i) => `<section class="shelf"><div class="shelf-head"><h2>${esc(s.title)} <span class="n">${s.items.length}</span></h2></div>
      <div class="shelf-row" data-scroll="home-later-${i}">${s.items.map((it) => tileHtml(it, null, true)).join("")}</div></section>`).join("");
  bindHero();
  bindTiles($("#view"));
  const peersShown = peerGames.filter((p) => p.games && p.games.length);
  $$("[data-pg]", $("#view")).forEach((t) => t.onclick = () => { const [pi, gi] = t.dataset.pg.split(":").map(Number); const p = peersShown[pi]; if (p && p.games[gi]) openRemoteItem(p.instance, p.name, { ...p.games[gi], here: "missing" }, true); });
  loadPeerGames();
  loadSyncState().then(() => { if (state.tab === "home" && JSON.stringify(state.todo && state.todo.map((c) => c.title)) !== JSON.stringify(homeTodo().map((c) => c.title))) render(); });
  const pbk = peerBackups();
  $$("[data-pbk]", $("#view")).forEach((t) => t.onclick = () => { const [pi, gi] = t.dataset.pbk.split(":").map(Number); const g = pbk[pi] && pbk[pi].games[gi]; if (g) openVersions({ key: g.item, title_id: g.title_id }); });
  $$("[data-bk]", $("#view")).forEach((t) => t.onclick = () => { const g = bkAvail[+t.dataset.bk]; if (g) openVersions({ key: g.item, title_id: g.title_id }); });
  $$("[data-cl]", $("#view")).forEach((t) => t.onclick = () => { const g = inCloud.games[+t.dataset.cl]; if (g) openVersions({ key: g.item, title_id: g.title_id }); });
  $$("[data-gl]", $("#view")).forEach((t) => t.onclick = () => { const g = glMiss[+t.dataset.gl]; if (g) openGamelibGame(t, g); });
  $$("[data-tm]", $("#view")).forEach((b) => b.onclick = (e) => { e.stopPropagation(); const it = state.items.find((i) => i.key === b.dataset.tm); if (it) openMenu(b, itemActions([it]), "", it.title); });
  $$("[data-todo]").forEach((b) => b.onclick = () => (state.todo || todo)[+b.dataset.todo].go(b));
  $$("[data-todo-ack]").forEach((b) => b.onclick = (e) => {  // carte Synchro : « Pas maintenant »
    e.stopPropagation();
    const c = (state.todo || todo)[+b.dataset.todoAck];
    if (!c.ack) {  // 29/11 : toute tuile se masque jusqu'au prochain changement
      openMenu(b, [{ label: T("Ouvrir"), run: () => c.go() },
        { label: T("Masquer jusqu'au prochain changement"), hint: T("Elle revient seule quand ce qu'elle montre change. Paramètres › Notifications pour toutes les remettre."), run: () => homeHide(c) },
        { label: T("Me le rappeler demain"), hint: T("Revient demain"), run: () => homeHide(c, Math.floor(Date.now() / 1000) + 86400) }]);
      return;
    }
    openMenu(b, [{ label: T("Ouvrir Synchro"), run: () => c.go() },
      { label: T("Pas maintenant : masquer jusqu'à du nouveau"), hint: T("Elle revient seule si un jeu, une partie ou un appareil de plus est à synchroniser. Une synchro en cours reste toujours affichée."), run: () => syncAck(true) }]);
  });
  state.todo = todo; state.todoSig = todoSig(todo);
  if ($("#home-parties")) $("#home-parties").onclick = () => setTab("saves");
}

// ---- Bibliothèque ---------------------------------------------------------------------
// Comme la télé : filtres Tout / PS5 / PS4 / Applications / ROM, puis les éléments regroupés
// (jeux PS5, jeux PS4, une rangée par console rétro, applications, sauvegardes sans le jeu).
function libraryShelves(items) {
  const ps5 = { title: T("Jeux PS5"), items: [] }, ps4 = { title: T("Jeux PS4"), items: [] }, apps = { title: T("Applications"), items: [] }, orphans = { title: T("Sauvegardes sans le jeu"), items: [] };
  const retro = new Map();
  for (const i of items) {
    if (i.key.startsWith("save:") && i.kind !== "app") orphans.items.push(i);
    else if (i.kind === "game_ps5") ps5.items.push(i);
    else if (i.kind === "game_ps4") ps4.items.push(i);
    else if (i.kind === "app") apps.items.push(i);
    else { if (!retro.has(i.platform)) retro.set(i.platform, { title: i.platform || T("Autres"), items: [] }); retro.get(i.platform).items.push(i); }
  }
  return [ps5, ps4, ...[...retro.values()].sort((a, b) => b.items.length - a.items.length), apps, orphans].filter((s) => s.items.length);
}
function library() {
  if (state.libPeer) return remoteLibrary();
  const f = state.filter;
  const apps = [...new Set(state.items.flatMap((i) => i.apps))].sort();
  state.libSel = state.libSel || new Set();
  for (const k of [...state.libSel]) if (!state.items.some((i) => i.key === k)) state.libSel.delete(k);
  const items = state.items.filter((i) => (f.kind === "ignored" ? i.ignored : !f.kind || i.kind === f.kind) && (!f.app || i.apps.includes(f.app)) && (!f.place || i.place === f.place) &&
    (!f.q || fold(i.title + " " + i.title_id).includes(fold(f.q))));
  const st = state.status || {};
  const kinds = [["", T("Tout")], ["game_ps5", "PS5"], ["game_ps4", "PS4"], ["app", T("Applications")], ["rom", "ROM"], ["ignored", T("Ignorés")]];
  const first = items.find((i) => i.has_cover);
  const shelves = libraryShelves(items);
  const sel = state.libSel;
  loadGamelib(() => { if (state.tab === "library" && !state.libPeer) library(); });
  const glLib = !f.app && !f.place && (!f.kind || f.kind === "game_ps5" || f.kind === "game_ps4")
    ? gamelibMissing().filter((g) => (!f.kind || g.kind === f.kind) && (!f.q || fold(g.title + " " + g.title_id).includes(fold(f.q)))) : [];
  $("#view").innerHTML = `<div class="banner" id="lib-banner" ${first ? `style="background-image:url('${coverUrl(first, 512)}')"` : ""}></div>
    <h1>${T("Bibliothèque")}<small>${T("%d sur %d", items.length, state.items.length)} · ${st.scanning ? T("actualisation…") : st.scanned_at ? T("relevé %s", mgTime(st.scanned_at)) : T("premier relevé…")}</small></h1>
    <div class="filters">
      <div class="pills">${kinds.map(([k, l]) => `<button data-kind="${k}" class="${f.kind === k ? "active" : ""}">${l}</button>`).join("")}</div>
      <select id="f-app"><option value="">${T("Émulateur")}</option>${apps.map((a) => `<option value="${esc(a)}" ${f.app === a ? "selected" : ""}>${esc(a)}</option>`).join("")}</select>
      <select id="f-place"><option value="">${T("Emplacement")}</option>${state.places.filter((p) => !p.remote).map((p) => `<option value="${esc(p.id)}" ${f.place === p.id ? "selected" : ""}>${esc(p.label)}</option>`).join("")}</select>
      <input type="search" id="f-q" placeholder="${esc(T("Rechercher un titre ou un identifiant"))}" value="${esc(f.q)}">
      <button class="secondary" id="rescan">${st.scanning ? SPIN : ""}${T("Actualiser")}</button>
      ${consoleSelectHtml()}
    </div>
    <div class="${sel.size ? "selecting" : ""}">${items.length ? shelves.map((s, si) => `<section class="lib-shelf"><h2>${esc(s.title)} <span class="n">${s.items.length}</span>
      ${allBoxHtml("lib-all-" + si, s.items.filter((i) => sel.has(i.key)).length, s.items.length).replace("<label", `<label data-shelf="${si}"`)}</h2>
      <div class="grid">${s.items.map((it) => tileHtml(it, sel)).join("")}</div></section>`).join("")
      : `<div class="empty"><div class="icon">⌕</div>${T("Aucun élément ne correspond à ces filtres.")}</div>`}
    ${glLib.length ? `<section class="lib-shelf"><h2>${T("À installer")} <span class="n">${glLib.length}</span> <span class="tag info away">${esc([...new Set(glLib.map((g) => g.place_label))].join(" · "))}</span></h2>
      <div class="grid">${glLib.map(gamelibTile).join("")}</div></section>` : ""}</div>`;
  $$(".pills button[data-kind]").forEach((b) => b.onclick = () => { f.kind = b.dataset.kind; library(); });
  $("#f-app").onchange = (e) => { f.app = e.target.value; library(); };
  $("#f-place").onchange = (e) => { f.place = e.target.value; library(); };
  $("#f-q").oninput = (e) => { f.q = e.target.value; clearTimeout(library.t); library.t = setTimeout(() => { library(); $("#f-q").focus(); $("#f-q").setSelectionRange(f.q.length, f.q.length); }, 250); };
  $("#rescan").onclick = async () => { try { await post("/scan"); toast(T("Actualisation demandée")); } catch (e) { toast(e.message); } };
  bindConsoleSelect();
  bindTiles($("#view"));
  $$("[data-gl]", $("#view")).forEach((t) => t.onclick = () => { const g = glLib[+t.dataset.gl]; if (g) openGamelibGame(t, g); });
  $$(".tile[data-key]").forEach((t) => t.onmouseenter = () => {
    const it = state.items.find((i) => i.key === t.dataset.key), b = $("#lib-banner");
    if (it && it.has_cover && b) b.style.backgroundImage = `url('${coverUrl(it, 512)}')`;
  });
  // Règle de sélection : case sur chaque jaquette, « Tout » par rangée, « ⋯ » pour un seul élément.
  $$("[data-tk]").forEach((c) => c.onchange = () => { c.checked ? sel.add(c.dataset.tk) : sel.delete(c.dataset.tk); library(); });
  shelves.forEach((s, si) => {
    const box = $("#lib-all-" + si);
    if (!box) return;
    setAllBox(box, s.items.filter((i) => sel.has(i.key)).length, s.items.length);
    box.onchange = () => { for (const it of s.items) box.checked ? sel.add(it.key) : sel.delete(it.key); library(); };
  });
  $$("[data-tm]").forEach((b) => b.onclick = (e) => { e.stopPropagation(); const it = state.items.find((i) => i.key === b.dataset.tm); if (it) openMenu(b, itemActions([it]), "", it.title); });
  const picked = state.items.filter((i) => sel.has(i.key));
  selBar(picked.length, itemActions(picked, true), () => { sel.clear(); library(); });
}
// ---- Bibliothèque d'une autre PS5 -----------------------------------------------------------------------------
// Menu « Console » : cette PS5 ou une PS5 jumelée. Ses éléments viennent du cache du moteur (aucun appel tant qu'on ne
// relit pas) ; chacun dit s'il est aussi ici et où est la partie la plus récente ; les actions se font là-bas.
function consoleSelectHtml() {
  const peers = (state.linkPeers || []).filter((p) => p.paired);
  if (!peers.length) return "";
  return `<select id="f-console"><option value="">${esc(T("Console : %s", T("cette PS5")))}</option>${peers.map((p) =>
    `<option value="${esc(p.instance)}" ${state.libPeer === p.instance ? "selected" : ""}>${esc(T("Console : %s", p.name || p.host))}${p.online ? "" : " · " + esc(T("hors ligne"))}</option>`).join("")}</select>`;
}
function bindConsoleSelect() {
  if (!state.linkPeers) { mgLoadPeers().then(() => { if (state.tab === "library" && (state.linkPeers || []).some((p) => p.paired)) library(); }); return; }
  const s = $("#f-console");
  if (s) s.onchange = (e) => { state.peerPick = new Set(); state.libPeer = e.target.value; state.peerLib = null; state.libPresence = ""; library(); };
}
async function loadPeerLibrary(fresh) {
  const inst = state.libPeer;
  state.peerLibLoading = true;
  try {
    const d = await api(`/link/peer-library?instance=${encodeURIComponent(inst)}${fresh ? "&fresh=1" : ""}`);
    if (state.libPeer !== inst) return;
    if (d.error) { toast(d.error); state.peerLib = { items: [], name: "", online: false }; }
    else {
      state.peerLib = d;
      if (d.read_error) toast(`${d.name} : ${d.read_error}`);
      if (!fresh && !d.items.length && d.online) return loadPeerLibrary(true);  // rien en cache mais en ligne : une lecture
    }
  } catch (e) { toast(e.message); }
  finally { state.peerLibLoading = false; }
  if (state.tab === "library" && state.libPeer === inst) library();
}
const peerBadge = (it) => it.save === "there" ? [T("À jour là-bas"), "info"] : it.save === "here" ? [T("À jour ici"), "info"]
  : it.here === "missing" ? [T("Manque ici"), "warn"] : it.here === "both" ? [T("Aussi ici"), "ok"] : null;
function remoteLibrary() {
  const d = state.peerLib;
  if (!d) { $("#view").innerHTML = loading(T("Lecture de l'autre PS5…")); if (!state.peerLibLoading) loadPeerLibrary(false); return; }
  const f = state.filter, pres = state.libPresence || "";
  const name = d.name || T("autre PS5");
  const items = (d.items || []).filter((i) => (!f.kind || f.kind === "ignored" || i.kind === f.kind) && (!pres || i.here === pres) &&
    (!f.q || fold(i.title + " " + i.title_id).includes(fold(f.q))));
  const kinds = [["", T("Tout")], ["game_ps5", "PS5"], ["game_ps4", "PS4"], ["app", T("Applications")], ["rom", "ROM"]];
  const age = d.read_at ? Math.max(0, Math.round(Date.now() / 1000 - d.read_at)) : -1;
  const when = !d.online ? T("hors ligne : dernière liste connue") : age < 0 ? "" : age < 90 ? T("lue il y a %d s", age) : T("lue il y a %d min", Math.round(age / 60));
  // Sauvegarde sans le jeu là-bas : rangée « Sauvegardes sans le jeu », comme ici.
  const shelves = libraryShelves(items.map((i) => ({ ...i, key: i.here === "save_only" && !String(i.key).startsWith("save:") ? "save:" + i.key : i.key, _src: i })));
  $("#view").innerHTML = `<h1>${esc(T("Bibliothèque de %s", name))}<small>${T("%d sur %d", items.length, (d.items || []).length)} · ${esc(when)}</small></h1>
    <div class="remote-banner">${esc(T("Vous regardez %s : les actions se font là-bas", name))}</div>
    ${(state.peerPick && state.peerPick.size) ? `<div class="actions pick-bar"><b>${esc(T("%d élément(s) coché(s) sur %s", state.peerPick.size, name))}</b>
      <button class="secondary" id="rp-saves">${esc(T("Sauvegarder leurs parties là-bas (%d)", [...state.peerPick].filter((i) => peerHasSave(d.items[i])).length))}</button>
      <button class="secondary" id="rp-full">${esc(T("Faire une copie complète là-bas (%d)", [...state.peerPick].filter((i) => peerFull(d.items[i])).length))}</button>
      <button class="secondary" id="rp-newer">${esc(T("Prendre ici les parties plus récentes là-bas (%d)", [...state.peerPick].filter((i) => (d.items[i] || {}).save === "there").length))}</button>
      <button class="secondary" id="rp-clear">${esc(T("Tout décocher"))}</button></div>` : ""}
    <div class="filters">
      <div class="pills">${kinds.map(([k, l]) => `<button data-kind="${k}" class="${(f.kind === "ignored" ? "" : f.kind) === k ? "active" : ""}">${l}</button>`).join("")}</div>
      <select id="f-pres"><option value="">${T("Tous ses jeux")}</option><option value="missing" ${pres === "missing" ? "selected" : ""}>${T("Absents d'ici")}</option><option value="both" ${pres === "both" ? "selected" : ""}>${T("Aussi ici")}</option></select>
      <input type="search" id="f-q" placeholder="${esc(T("Rechercher un titre ou un identifiant"))}" value="${esc(f.q)}">
      <button class="secondary" id="peer-reread" ${d.online ? "" : "disabled"}>${state.peerLibLoading ? SPIN : ""}${T("Actualiser")}</button>
      ${consoleSelectHtml()}
    </div>
    ${items.length ? shelves.map((s) => `<section class="lib-shelf"><h2>${esc(s.title)} <span class="n">${s.items.length}</span></h2>
      <div class="grid">${s.items.map((it) => { const b = peerBadge(it); const i = d.items.indexOf(it._src);
        return `<div class="tile ${(state.peerPick || new Set()).has(i) ? "picked" : ""}" data-ri="${i}" tabindex="0" role="button"><label class="pick" title="${esc(T("Cocher"))}"><input type="checkbox" data-rpick="${i}" ${(state.peerPick || new Set()).has(i) ? "checked" : ""}></label>${coverHtml({ key: it.cover_key, has_cover: true, title: it.title, kind: it.kind, platform: it.platform })}${b ? `<span class="peer-badge ${b[1]}">${esc(b[0])}</span>` : ""}
        <div class="name">${esc(cleanTitle(it.title))}</div><div class="meta">${esc(it.image_type || it.platform || "")}</div></div>`; }).join("")}</div></section>`).join("")
      : `<div class="empty"><div class="icon">⌕</div>${T("Aucun élément ne correspond à ces filtres.")}</div>`}`;
  $$(".pills button[data-kind]").forEach((b) => b.onclick = () => { f.kind = b.dataset.kind; library(); });
  $("#f-pres").onchange = (e) => { state.libPresence = e.target.value; library(); };
  $("#f-q").oninput = (e) => { f.q = e.target.value; clearTimeout(library.t); library.t = setTimeout(() => { library(); $("#f-q").focus(); $("#f-q").setSelectionRange(f.q.length, f.q.length); }, 250); };
  $("#peer-reread").onclick = () => { loadPeerLibrary(true); library(); };
  bindConsoleSelect();
  $$("[data-ri]").forEach((t) => t.onclick = (ev) => { if (ev.target.closest(".pick")) return; const it = d.items[+t.dataset.ri]; if (it) openRemoteItem(state.libPeer, name, it, d.online); });
  $$("[data-rpick]").forEach((c) => c.onchange = () => { state.peerPick = state.peerPick || new Set(); const i = +c.dataset.rpick; if (c.checked) state.peerPick.add(i); else state.peerPick.delete(i); library(); });
  const picked = () => [...(state.peerPick || [])].map((i) => d.items[i]).filter(Boolean);
  const run = async (action, keep) => {
    if (!d.online) { toast(T("%s est hors ligne : les actions reviendront quand elle sera allumée.", name)); return; }
    let n = 0;
    for (const it of picked().filter(keep)) { try { await post("/link/peer-action", { instance: state.libPeer, action, item: it.key }); n++; } catch (e) { toast(e.message); } }
    toast(T("%s : %d sauvegarde(s) lancée(s) là-bas (onglet Tâches)", name, n)); state.peerPick = new Set(); library();
  };
  if ($("#rp-saves")) $("#rp-saves").onclick = () => run("backup_saves", peerHasSave);
  if ($("#rp-full")) $("#rp-full").onclick = () => run("backup", peerFull);
  if ($("#rp-newer")) $("#rp-newer").onclick = async () => {
    const ids = picked().filter((it) => it.save === "there" && it.title_id).map((it) => it.title_id);
    try { await post("/sync/parties/start", { peer: state.libPeer, title_ids: ids, one: true }); toast(T("Parties : mise à niveau lancée (l'ancienne est sauvegardée d'abord)")); } catch (e) { toast(e.message); }
    state.peerPick = new Set(); library();
  };
  if ($("#rp-clear")) $("#rp-clear").onclick = () => { state.peerPick = new Set(); library(); };
}
const peerHasSave = (it) => !!it && (String(it.key).startsWith("save:") || it.here === "save_only" || (it.components || []).some((c) => c.part === "save"));
const peerFull = (it) => !!it && !String(it.key).startsWith("save:") && it.here !== "save_only" && (it.components || []).length > 0;
// Fiche d'un élément d'une autre PS5 : ses actions, faites là-bas par son moteur (ou ici quand on récupère).
function openRemoteItem(inst, name, it, online) {
  const saveOnly = String(it.key || "").startsWith("save:");
  const comps = it.components || [];
  const hasSave = saveOnly || comps.some((c) => c.part === "save");
  const bytes = it.bytes || comps.reduce((a, c) => a + c.bytes, 0);
  const game = (it.kind === "game_ps5" || it.kind === "game_ps4") && !saveOnly;
  const acts = [];
  if (online) {
    if (game && it.here !== "both") acts.push(["rs-pull", "primary", T("Récupérer ici…")]);
    if (it.title_id && (it.save === "there" || it.save === "here")) acts.push(["rs-parties", "secondary", it.save === "there" ? T("Prendre ici sa partie (plus récente là-bas)") : T("Envoyer là-bas la partie d'ici (plus récente ici)")]);
    if (hasSave) acts.push(["rs-bksave", "secondary", T("Sauvegarder sa partie là-bas")]);
    if (!saveOnly && comps.length) acts.push(["rs-bkfull", "secondary", T("Faire une copie complète là-bas")]);
    if (canUninstall(it)) acts.push(["rs-uninstall", "danger", T("Désinstaller de %s…", name)]);
  }
  const chips = [it.image_type, bytes ? size(bytes) : "", it.here === "both" ? T("Aussi ici") : it.here === "missing" ? T("Absent d'ici") : T("Sauvegarde seule"),
    it.save === "there" ? T("Partie plus récente là-bas") : it.save === "here" ? T("Partie plus récente ici") : it.save === "same" ? T("Parties identiques") : it.save === "conflict" ? T("Parties : à trancher dans Synchro") : ""].filter(Boolean);
  const ck = it.cover_key || (it.title_id ? (it.kind === "game_ps4" ? "tid:ps4:" : "tid:ps5:") + it.title_id : "");
  $("#sheet-panel").innerHTML = `
    <div class="panel-head">${coverHtml({ key: ck, has_cover: !!ck, title: it.title, kind: it.kind, platform: it.platform }, true)}
      <div><div class="eyebrow">${esc(kindLabel(it))}${it.title_id ? " · " + esc(it.title_id) : ""} · ${esc(T("sur %s", name))}</div>
        <h3>${esc(it.title)}</h3>
        <div class="chips">${chips.map((c) => `<span class="chip">${esc(c)}</span>`).join("")}</div></div></div>
    <p class="hint">${esc(online ? T("Les actions sont faites par %s ; elles apparaissent dans Tâches.", name) : T("%s est hors ligne : dernière liste connue, actions indisponibles.", name))}</p>
    <div class="actions">${acts.map(([id, cls, l]) => `<button class="${cls}" id="${id}">${esc(l)}</button>`).join("")}<button class="secondary" id="rs-close">${T("Fermer")}</button></div>`;
  $("#sheet").classList.remove("hidden");
  $("#rs-close").onclick = closeSheet;
  const backup = async (action) => {
    try { await post("/link/peer-action", { instance: inst, action, item: it.key }); toast(T("%s : sauvegarde de %s lancée là-bas", name, it.title)); closeSheet(); }
    catch (e) { toast(e.message); }
  };
  if ($("#rs-pull")) $("#rs-pull").onclick = (ev) => receivePeerGame(ev.currentTarget, { instance: inst, name }, { key: it.key, title: it.title, title_id: it.title_id, kind: it.kind, bytes });
  if ($("#rs-parties")) $("#rs-parties").onclick = async () => {
    try { await post("/sync/parties/start", { peer: inst, title_ids: [it.title_id], one: true }); toast(T("Parties de %s : mise à niveau lancée (l'ancienne est sauvegardée d'abord)", it.title)); closeSheet(); }
    catch (e) { toast(e.message); }
  };
  if ($("#rs-bksave")) $("#rs-bksave").onclick = () => backup("backup_saves");
  if ($("#rs-bkfull")) $("#rs-bkfull").onclick = () => backup("backup");
  if ($("#rs-uninstall")) $("#rs-uninstall").onclick = () => uninstallGame(inst, name, it.title_id, it.title, it.image_type || "");
}
// Désinstaller : jeu ou appli installés (pas une sauvegarde seule, jamais Backup Center).
const canUninstall = (it) => ["game_ps5", "game_ps4", "app"].includes(it.kind) && !String(it.key || "").startsWith("save:") &&
  /^(PPSA|CUSA)\d{5}$/.test(it.title_id || "") && !["PPSA99950", "PPSA99951"].includes(it.title_id);  // jamais Backup Center ni PS5 Center (comme la télé)
// Trois validations : ce qui va se passer + garder (par défaut) ou supprimer l'image ; « définitif » si l'image part ;
// taper DESINSTALLER. Le travail se fait dans le moteur de la console qui a le jeu (ici, ou une PS5 jumelée).
async function uninstallGame(inst, consoleName, tid, title, detail) {
  // Comme la télé : d'abord, comment ce jeu se désinstalle (ShadowMountPlus ou la console) et ce qui peut partir avec.
  let info = {};
  try { info = await api(inst ? `/link/peer-uninstall-info?instance=${encodeURIComponent(inst)}&title_id=${encodeURIComponent(tid)}` : `/games/uninstall-info?title_id=${encodeURIComponent(tid)}`); } catch (e) { info = {}; }
  const kind = "kind" in info ? info.kind : "image", byConsole = info.by === "console";
  window.__unDel = "0";
  const head = consoleName ? T("Désinstaller %s de %s ?", title, consoleName) : T("Désinstaller %s de cette PS5 ?", title);
  const how = kind === "pkg" ? T("Lancé depuis son .pkg (Kraken) : la console le désinstalle elle-même.")
    : byConsole ? T("Installé par la console : elle le désinstalle elle-même ; rien d'autre à supprimer.") : T("Le jeu est retiré de ShadowMountPlus puis désinstallé.");
  const keep = { pkg: T("Désinstaller et garder le .pkg"), folder: T("Désinstaller et garder le dossier"), image: T("Désinstaller et garder l'image") }[kind];
  const drop = { pkg: T("Désinstaller et supprimer le .pkg"), folder: T("Désinstaller et supprimer le dossier"), image: T("Désinstaller et supprimer l'image") }[kind];
  const html = `<p class="hint">${esc(T("Vos parties sont sauvegardées d'abord (copie restaurable) et restent sur la console."))}<br>${esc(how)}${detail ? "<br>" + esc(detail) : ""}</p>
    ${keep ? `<label><input type="radio" name="un-img" checked onchange="window.__unDel='0'"> ${esc(keep)}</label><br>
    <label><input type="radio" name="un-img" onchange="window.__unDel='1'"> ${esc(drop)}</label>` : ""}`;
  if (!await ask(head, html, T("Continuer"))) return;
  const del = !!keep && window.__unDel === "1";
  if (del && !await ask(T("Définitif"), `<p>${esc(T("Définitif : pas de corbeille."))}</p>`, T("Continuer"))) return;
  window.__unOk = "";
  if (!await ask(T("Dernière confirmation"), `<p>${esc(T("Tapez DESINSTALLER pour confirmer."))}</p><input class="input" autocomplete="off" oninput="window.__unOk=this.value">`, T("Désinstaller"))) return;
  if ((window.__unOk || "").trim().toUpperCase() !== "DESINSTALLER") { toast(T("Désinstallation annulée")); return; }
  try {
    const body = { title_id: tid, delete_source: del, confirm: "DESINSTALLER" };
    if (inst) await post("/link/peer-uninstall", { ...body, instance: inst }); else await post("/games/uninstall", body);
    toast(consoleName ? T("%s : désinstallation de %s lancée", consoleName, title) : T("Désinstallation de %s lancée : suivez-la dans Tâches", title));
    closeSheet(); refresh(true);
  } catch (e) { toast(e.message); }
}
async function peerUninstallList(inst, name) {
  let items = [];
  try { items = await api(`/link/peer?instance=${encodeURIComponent(inst)}&what=items`); } catch (e) { toast(e.message); return; }
  const list = (Array.isArray(items) ? items : items.items || []).filter(canUninstall);
  if (!list.length) { toast(T("Aucun jeu à désinstaller là-bas")); return; }
  window.__unPick = "0";
  const html = `<select onchange="window.__unPick=this.value">${list.map((it, i) => `<option value="${i}">${esc(it.title)}${it.image_type ? " · " + esc(it.image_type) : ""}</option>`).join("")}</select>`;
  if (!await ask(T("Désinstaller un jeu sur %s", name), html, T("Continuer"))) return;
  const it = list[Number(window.__unPick) || 0];
  uninstallGame(inst, name, it.title_id, it.title, it.image_type || "");
}
// Actions sur des éléments de la bibliothèque (menu « ⋯ » d'un élément, ou barre d'actions de la sélection).
function itemActions(list, bar = false) {
  const one = list.length === 1 ? list[0] : null, out = [];
  const done = () => { state.libSel.clear(); refresh(true); if (state.tab === "library") library(); };
  if (one && !bar) out.push({ label: T("Ouvrir la fiche"), run: () => openItem(one) });
  if (one && !bar) out.push({ label: T("Détails"), run: () => openVersions(one) });
  if (one && !bar) out.push({ label: T("Comparer"), run: () => openCompare({ key: one.key, title_id: one.title_id }) });
  const live = list.filter((i) => !i.ignored), gone = list.filter((i) => i.ignored);
  if (live.length) out.push({ label: T("Ignorer…"), cls: bar ? "danger" : "bad", run: () => ignoreDialog(live.map(ignoreTarget), -1, done) });
  if (gone.length) out.push({ label: one && !bar ? T("Sauvegarder de nouveau") : T("Ne plus ignorer"), run: async () => {  // comme la télé
    for (const it of gone) { const t = ignoreTarget(it); try { await post("/ignore", { [t.field]: t.value, on: false }); } catch (e) { toast(e.message); } }
    toast(gone.length > 1 ? T("%d élément(s) ne sont plus ignorés", gone.length) : T("« %s » n'est plus ignoré", gone[0].title)); state.overview = null; done();
  } });
  if (one && !bar && hasConsoleSave(one.title_id)) out.push({ label: T("Supprimer la partie de la console…"), cls: "bad", run: () => deleteConsoleSave(document.body, one.title_id, one.title, done) });
  if (one && !bar && canUninstall(one)) out.push({ label: T("Désinstaller de cette PS5…"), cls: "bad", run: () => uninstallGame("", "", one.title_id, one.title, one.image_type || "") });
  if (!bar && state.tab === "library") out.push({ label: T("Tout cocher"), run: () => {  // comme la télé : tout ce qui est affiché
    $$("#view [data-tm]").forEach((b) => state.libSel.add(b.dataset.tm));
    library();
  } });
  const movable = list.filter((i) => i.components && i.components.length && !i.key.startsWith("save:"));
  if (movable.length) out.push({ label: T("Envoyer vers…"), run: () => sendTo(movable) });
  if (movable.length) out.push({ label: T("Copier vers…"), run: () => copyTo(movable) });
  return out;
}
// « Où ranger ? » : les endroits possibles, par famille, le défaut en premier (comme sur la télé).
// filter : 0 sauvegardes (ni Switch, ni lien reçu, ni NAS « synchro seulement »), 2 « Envoyer vers… » (tous les appareils).
function whereOptions(filter, def) {
  const devs = trDevices().filter((d) => d.kind !== "ps5" && d.kind !== "share" && (filter !== 0 || (d.kind !== "switch" && !state.places.some((p) => p.id === d.id && (p.use === "sync" || p.readonly)))));
  const cloudy = (t) => t === "s3" || t === "gdrive" || t === "onedrive" || t === "dropbox" || t === "mega";
  const fams = [[T("Cette PS5"), (d) => d.kind === "internal" || d.kind === "usb"], [T("Autres PS5"), (d) => d.kind === "peer"], ["Switch", (d) => d.kind === "switch"],
    ["NAS", (d) => !cloudy(d.kind) && !["internal", "usb", "peer", "switch"].includes(d.kind)], [T("Nuage"), (d) => cloudy(d.kind)]];
  const opt = (id, name) => `<option value="${esc(id)}" ${id === def ? "selected" : ""}>${esc(id === def ? T("%s (par défaut)", name) : name)}</option>`;
  let html = filter === 0 ? opt("auto", T("Automatique (premier disque USB, sinon interne)")) : "";
  for (const [name, test] of fams) {
    const list = devs.filter(test);
    if (list.length) html += `<optgroup label="${esc(name)}">${list.map((d) => opt(d.id, d.name)).join("")}</optgroup>`;
  }
  // Comme la télé : la dernière famille, AUTRE CHOSE, ajoute un service sans quitter le choix.
  return html + `<optgroup label="${esc(T("AUTRE CHOSE"))}"><option value="__add">${esc(T("+ Ajouter un service"))}</option></optgroup>`;
}
// « + Ajouter un service » dans un choix d'endroit : on revient à la valeur d'avant (rien n'est enregistré), puis on ouvre l'ajout.
document.addEventListener("focusin", (e) => { if (e.target.tagName === "SELECT") e.target.dataset.prev = e.target.value; }, true);
document.addEventListener("change", (e) => {
  const s = e.target;
  if (s.tagName !== "SELECT" || s.value !== "__add") return;
  e.stopImmediatePropagation(); e.stopPropagation();
  s.value = s.dataset.prev && s.dataset.prev !== "__add" ? s.dataset.prev : (s.options[0] || {}).value || "";
  addService();
}, true);

const destName = (id) => id === "auto" ? T("Automatique") : ((trDevices().find((d) => d.id === id) || {}).name || (id === "internal" ? T("Interne") : id));
// « Où ranger ? » (comme la télé, ask_where_then) : des cartes par famille, le choix par défaut en premier. Avec
// « Demander où ranger : Non » (Paramètres › Où ranger), rien ne s'ouvre : le défaut est pris tout de suite.
// filter : 0 sauvegardes (ni Switch, ni lien reçu, ni NAS « synchro seulement »), 1 téléchargements (disques de cette
// console), 2 « Envoyer vers… » (tous les appareils). Rend l'identifiant choisi, ou "" si on ferme.
function askWhere(title, note, def, filter) {
  const st = state.settings || {};
  if (st.ask_where === false) {
    let id = def || (filter === 0 ? "auto" : (state.places.find((p) => p.type === "internal") || {}).id || "");
    if (filter !== 0 && id === "auto") id = (state.places.find((p) => p.type === "internal") || {}).id || "";
    return Promise.resolve(id);
  }
  const cloudy = (k) => ["s3", "gdrive", "onedrive", "dropbox", "mega"].includes(k);
  const allowed = (d) => {
    if (d.kind === "ps5" || d.kind === "share") return false;
    if (filter === 1) return d.kind === "internal" || d.kind === "usb";
    if (filter === 0) return d.kind !== "switch" && !state.places.some((p) => p.id === d.id && (p.use === "sync" || p.readonly));
    return true;
  };
  const devs = trDevices().filter(allowed);
  const card = (id, name, sub, icon, isDef, light) => ({ id, name, sub, icon, isDef, light });
  const secs = [];
  const autoCard = card("auto", T("Automatique"), T("premier disque USB, sinon interne"), ICONS.usb);
  const devCard = (d) => card(d.id, d.name, d.hasFree ? `${d.sub} · ${T("%s libres", size(d.free))}` : d.sub, d.cloud || ICONS[d.icon || "nas"]);
  const defDev = def === "auto" && filter === 0 ? autoCard : devs.find((d) => d.id === def) ? devCard(devs.find((d) => d.id === def))
    : def === "internal" ? (devs.find((d) => d.kind === "internal") && devCard(devs.find((d) => d.kind === "internal"))) : null;
  if (defDev) secs.push([T("PAR DÉFAUT"), [{ ...defDev, isDef: true }]]);
  const add = (t, c) => { if (defDev && c.id === defDev.id) return; const sec = secs.find((x) => x[0] === t); if (sec) sec[1].push(c); else secs.push([t, [c]]); };
  if (filter === 0 && (!defDev || defDev.id !== "auto")) add(T("CETTE PS5"), autoCard);
  for (const d of devs) {
    if (d.kind === "internal" || d.kind === "usb") add(T("CETTE PS5"), devCard(d));
    else if (d.kind === "peer") { const [con, disk] = d.name.includes(" · ") ? d.name.split(" · ") : [d.name, d.name]; add(T("AUTRE PS5 · %s", con), card(d.id, disk, T("%s libres", size(d.free)), ICONS[/USB/.test(disk) ? "usb" : "ps5"])); }
    else if (d.kind === "switch") add("SWITCH", devCard(d));
    else if (cloudy(d.kind)) add(T("NUAGE"), devCard(d));
    else add("NAS", devCard(d));
  }
  const rank = (t) => t === T("PAR DÉFAUT") ? 0 : t === T("CETTE PS5") ? 1 : t === "SWITCH" ? 3 : t === "NAS" ? 4 : t === T("NUAGE") ? 5 : 2;
  secs.sort((a, b) => rank(a[0]) - rank(b[0]));
  if (filter !== 1) secs.push([T("AUTRE CHOSE"), [card("__add", T("+ Ajouter un service"), T("NAS, nuage, Switch, PS5…"), ICONS.cloud, false, true)]]);
  const html = `<p class="hint">${esc(note || "")}</p>${secs.map(([t, cs]) => `<div class="tr-label ${t === T("PAR DÉFAUT") ? "accent" : ""}">${esc(t)}</div>
    <div class="where-cards">${cs.map((c) => `<button class="tr-dev where-card ${c.isDef ? "chosen" : ""} ${c.light ? "light" : ""}" data-where="${esc(c.id)}"><span class="dev-ico">${c.icon || ""}</span><span class="grow"><b>${esc(c.name)}</b><span class="hint">${esc(c.sub || "")}</span></span></button>`).join("")}</div>`).join("")}`;
  // Comme la télé : on choisit une carte (le défaut est déjà choisi), puis « Ranger ici » ; un double-clic va plus vite.
  return new Promise((resolve) => {
    let picked = defDev ? defDev.id : "";
    const p = ask(title, html, T("Ranger ici"), T("Fermer"));
    const box = $$(".modal").pop();
    box.querySelector(".dialog").classList.add("wide");
    const cards = box.querySelectorAll("[data-where]");
    cards.forEach((b) => {
      b.onclick = () => { picked = b.dataset.where; cards.forEach((x) => x.classList.toggle("chosen", x === b)); if (picked === "__add") box.querySelector("[data-r='1']").click(); };
      b.ondblclick = () => { picked = b.dataset.where; box.querySelector("[data-r='1']").click(); };
    });
    p.then((ok) => {
      if (!ok) { resolve(""); return; }
      if (picked === "__add") { addService(); resolve(""); return; }
      resolve(picked);
    });
  });
}
// Envoyer vers… : vers un disque de cette console, une copie vérifiée ; ailleurs (NAS, nuage, autre PS5), une sauvegarde vérifiée.
async function sendTo(list) {
  const s = state.settings || {};
  const def = s.send_place || (s.default_place && s.default_place !== "auto" ? s.default_place : (state.places.find((p) => p.type === "internal") || {}).id || "");
  const place = await askWhere(T("Envoyer %d élément(s) vers…", list.length), T("Copiés puis vérifiés, comme une sauvegarde. Rien n'est retiré de la console."), def, 2);
  if (!place) return;
  const d = trDevices().find((x) => x.id === place);
  if (!d) { toast(T("Destination introuvable (disque débranché ?)")); return; }
  if (d.kind === "switch") { toast(T("Vers une Switch : passez par Transferts › Synchroniser (jeux et parties des émulateurs).")); return; }
  for (const it of list) {
    const body = d.kind === "internal" || d.kind === "usb"
      ? { type: "transfer", mode: "copy", item: it.key, to: place, saves: false, verify: true, verify_mode: "quick", compress: false }
      : { type: "backup", item: it.key, parts: [], place };
    try { await post("/tasks", body); } catch (e) { toast(e.message); }
  }
  state.libSel.clear();
  toast(T("%d élément(s) envoyé(s) vers %s : suivez-les dans Transferts › Transferts en cours", list.length, d.name));
  refresh(true); if (state.tab === "library") library();
}
// Copier vers… : Transferts, depuis la PS5, éléments déjà cochés ; il reste à choisir la destination.
function copyTo(list) {
  const tr = state.tr, cat = TR_CATS.findIndex(([k]) => k === list[0].kind);
  tr.from = "ps5"; tr.screen = "main"; tr.action = 0; tr.cat = cat < 0 ? 0 : cat;
  tr.sel = new Set(list.map((i) => i.key));
  if (!tr.to || tr.to === tr.from) tr.to = (trDevices().find((d) => d.id !== "ps5" && d.kind !== "switch" && d.kind !== "internal") || {}).id || "";
  state.libSel.clear();
  closeSheet(); setTab("transfers");
  toast(T("Choisissez la destination, puis Copier ou Déplacer."));
}

// ---- Fiche d'un élément : que sauvegarder, où ; outils de l'image pour les jeux --------------
function openItem(it) {
  const parts = it.components.map((c) => `
    <label class="part"><input type="checkbox" data-part="${c.part}" checked><span class="label">${esc(c.label || PARTS[c.part])}</span><span class="size">${size(c.bytes)}</span></label>`).join("");
  const total = it.components.reduce((a, c) => a + c.bytes, 0);
  // Destinations : interne, disques USB, appareils réseau (NAS / FTP). Une Switch est une source, pas une destination.
  const game = it.kind === "game_ps5" || it.kind === "game_ps4";
  $("#sheet-panel").innerHTML = `
    <div class="panel-head">${coverHtml(it, true)}
      <div><div class="eyebrow">${esc(kindLabel(it))}${it.title_id ? " · " + esc(it.title_id) : ""}</div>
        <h3>${esc(it.title)}${it.ignored ? ` <span class="tag warn">${T("Ignoré")}</span>` : ""}</h3>
        <div class="chips"><span class="chip">${esc(placeLabel(it.place))}</span>${it.image_type ? `<span class="chip">${esc(it.image_type)}</span>` : ""}${it.apps.map((a) => `<span class="chip">${esc(a)}</span>`).join("")}${it.via ? `<span class="chip">${esc(T("Arrivé par %s", it.via.app_name))}</span>${it.via.saved ? "" : `<span class="chip warn">${T("Pas encore sauvegardé")}</span>`}` : ""}</div></div></div>
    <div id="it-compat" class="compat"></div>
    <div class="sheet-cols">
      <div class="sheet-left"><h2>${T("Sauvegarde")}</h2>
        <div class="parts">${parts}</div>
        <input type="hidden" id="dest" value="${esc((state.settings || {}).default_place || "auto")}">
        <div class="act-lines" role="group" aria-label="${T("Sauvegarde")}">
          <button class="primary go-dest" id="go">${T("Sauvegarder (%s)", size(total))}<small id="dest-line">${esc(T("Destination : %s", destName((state.settings || {}).default_place || "auto")))}</small></button>
          <button id="it-plans">${T("Plans programmés…")}<small class="mi-hint ok" id="it-plans-n"></small></button>
          <button id="it-versions">${T("Détails")}<small class="mi-hint">${T("Toutes les versions, comparer")}</small></button>
          ${it.ignored ? `<button id="it-ignore">${T("Sauvegarder de nouveau")}</button>` : ""}
          ${!it.ignored || hasConsoleSave(it.title_id) || canUninstall(it) ? '<hr class="mi-sep">' : ""}
          ${!it.ignored ? `<button class="bad" id="it-ignore">${T("Ne plus sauvegarder…")}</button>` : ""}
          ${hasConsoleSave(it.title_id) ? `<button class="bad" id="it-delsave">${T("Supprimer la partie de la console…")}</button>` : ""}
          ${canUninstall(it) ? `<button class="bad" id="it-uninstall">${T("Désinstaller…")}</button>` : ""}</div>
        <p class="hint">${T("La sauvegarde continue même si vous fermez cette page ou l'application sur la télé.")}</p></div>
      <div class="sheet-right"><h2>${(game || it.kind === "rom") && !it.key.startsWith("save:") ? T("Le jeu") : T("Actions")}</h2>
        <div class="act-lines" role="group" aria-label="${T("Actions")}">
          ${game ? `<button id="it-install" hidden>${T("Installer…")}<small class="mi-hint">${T("le monter là où il est, ou sur un autre disque ou une autre PS5")}</small></button>` : ""}
          <button id="it-send">${T("Envoyer à une PS5…")}</button>
          <button id="it-share">${T("Partager ma copie…")}</button>
          ${game ? `<button id="it-tools">${T("Outils de l'image…")}<small class="mi-hint">${T("vérifier, compresser, créer un .pkg…")}</small></button>` : ""}
          <button id="it-browse">${T("Parcourir")}</button></div>
        <div class="actions"><button class="secondary" id="dest-pick">${T("Destination")}</button><button class="secondary" id="close">${T("Fermer")}</button></div>
      </div>
    </div>
    ${game ? `<div id="img-tools-wrap" hidden><h2>${T("Outils de l'image")}</h2><div id="img-tools">${loading(T("Lecture des images…"))}</div></div>` : ""}
    <table class="info">
      <tr><td>${T("Emplacement")}</td><td>${esc(placeLabel(it.place))}</td></tr>
      <tr><td>${T("Format")}</td><td>${esc(it.image_type || "—")}</td></tr>
      <tr><td>${T("Utilisé par")}</td><td>${esc(it.apps.join(", ") || "—")}</td></tr>
      <tr><td>${T("Taille totale")}</td><td>${size(total)}</td></tr>
      <tr><td>${T("Identifiant")}</td><td>${esc(it.title_id || "—")}</td></tr>
    </table>`;
  $("#sheet").classList.remove("hidden");
  const sel = () => $$(".part input:checked").map((x) => x.dataset.part);
  const upd = () => {
    const chosen = sel();
    const bytes = it.components.filter((c) => chosen.includes(c.part)).reduce((a, c) => a + c.bytes, 0);
    $("#go").textContent = T("Sauvegarder (%s)", size(bytes)); $("#go").disabled = !chosen.length;
  };
  $$(".part input").forEach((x) => x.onchange = upd);
  $("#close").onclick = closeSheet;
  // Comme la télé : « Sauvegarder » demande où (le défaut en premier) si « Demander où ranger » est sur Oui ;
  // « Destination » change seulement le choix proposé.
  const setDest = (id) => { $("#dest").value = id; $("#dest-line").textContent = T("Destination : %s", destName(id)); };
  $("#dest-pick").onclick = async () => {
    const id = await askWhere(T("Sauvegarder « %s » où ?", it.title), T("Le défaut des sauvegardes est proposé en premier (Paramètres › Où ranger)."), $("#dest").value, 0);
    if (id) setDest(id);
  };
  $("#go").onclick = async () => {
    const chosen = [...new Set(sel())], all = [...new Set(it.components.map((c) => c.part))];
    const place = await askWhere(T("Sauvegarder « %s » où ?", it.title), T("Le défaut des sauvegardes est proposé en premier (Paramètres › Où ranger)."), $("#dest").value, 0);
    if (!place) return;
    try {
      await post("/tasks", { type: "backup", item: it.key, parts: chosen.length === all.length ? [] : chosen, place });
      closeSheet(); toast(T("Sauvegarde ajoutée aux tâches")); refresh(true);
    } catch (e) { toast(e.message); }
  };
  $("#it-plans").onclick = () => itemPlans(it);
  // « Installer… » (comme la télé) : seulement si le jeu est une image ou un dossier (pas installé par la console).
  if ($("#it-install")) loadImages().then((m) => {
    const g = m.get(it.key), b = $("#it-install");
    if (!g || !b || g.storage === "native") return;
    b.hidden = false;
    b.onclick = (ev) => openInstall(ev.currentTarget, g.path, it.title, g.size || 0, g.container === "pkg");
  });
  // « Outils de l'image… » (comme la ligne de la télé) : ouvre les outils sous la fiche.
  if ($("#it-tools")) $("#it-tools").onclick = () => { const w = $("#img-tools-wrap"); w.hidden = !w.hidden; if (!w.hidden) w.scrollIntoView({ behavior: "smooth", block: "start" }); };
  // Compatibilité avec cette console : identité du jeu (version, SDK des exécutables, minimum déclaré) et état.
  if (it.kind === "game_ps5" || it.kind === "app") api(`/compat?item=${encodeURIComponent(it.key)}`).then((c) => {
    const el = $("#it-compat");
    if (!el || !c || !c.state) return;
    const id = c.identity || {};
    const idl = [id.version && T("Version %s", id.version), id.exe_sdk_max && T("SDK %s", id.exe_sdk_max), id.declared_min && T("minimum déclaré %s", id.declared_min)].filter(Boolean).join(" · ");
    const why = compatReasons(c);
    const bt = compatBackportText(c), bl = bt ? T("Backport : %s", bt) : T("Aucun backport trouvé pour ce jeu");
    const peers = (c.peers || []).map((pc) => `<div class="${compatClass(pc)}">● ${esc(compatStateText(pc))}</div>`).join("");
    el.innerHTML = `<div class="${compatClass(c)}">● ${esc(compatStateText(c))}</div>${idl ? `<div class="hint">${esc(idl)}</div>` : ""}<div class="hint">${esc(bl)}</div>${peers}`;
  }).catch(() => {});
  $("#it-versions").onclick = () => openVersions(it);
  $("#it-share").onclick = (ev) => shareFromSheet(ev.currentTarget, it);
  // Envoyer ce jeu à une PS5 jumelée : copie vérifiée sur son disque, puis installation et sauvegarde re-signée là-bas.
  $("#it-send").onclick = (ev) => {
    const peers = state.places.filter((p) => p.type === "peer");
    if (!peers.length) { toast(T("Aucune autre PS5 jumelée et allumée : Appareils › PlayStation 5.")); return; }
    const btn = ev.currentTarget;
    const disks = () => openMenu(btn, peers.map((p) => ({ label: `${p.label} · ${T("%s libres", size(p.free))}`, run: async () => (await systemOk("/link/send-check", { place: p.id, item: it.key }, it.title)) && chooseFormat(btn, async (format) => {
      const inst = p.id.split(":")[1];
      pickAccount(btn, inst, p.label, (uid) => {
        const go = async (keep) => {
          try { await post("/link/send-game", { place: p.id, item: it.key, format, user_id: uid, keep_copy: keep }); closeSheet(); toast(T("%s part vers %s : copie, installation et sauvegarde, suivies dans Tâches ; il apparaît là-bas une fois l'application fermée", it.title, p.label)); refresh(true); }
          catch (e) { toast(e.message); }
        };
        // Par défaut, pas de doublon : le jeu n'existera qu'une fois là-bas (dossier de jeux).
        setTimeout(() => openMenu(btn, [
          { label: T("Envoyer (le jeu n'est gardé qu'une fois, installé)"), run: () => go(false) },
          { label: T("Envoyer et garder aussi une copie de secours là-bas"), run: () => go(true) },
        ], "", T("Envoyer « %s »", it.title)), 0);
      });
    }, T("Format de « %s » sur %s", it.title, p.label)) })), "", T("Envoyer « %s » à…", it.title));
    // Le jeu (installé là-bas avec sa sauvegarde), ou seulement sa sauvegarde, comme sur la télé.
    if (!it.components.some((c) => c.part === "save")) return disks();
    openMenu(btn, [
      { label: T("Le jeu, installé là-bas avec sa sauvegarde"), run: () => setTimeout(disks, 0) },
      { label: T("Sa sauvegarde seulement"), run: () => sendSaveToPeer(btn, it.key, it.title, "") },
    ], "", it.title);
  };
  if ($("#it-delsave")) $("#it-delsave").onclick = (ev) => deleteConsoleSave(ev.currentTarget, it.title_id, it.title, () => { closeSheet(); refresh(true); });
  if ($("#it-uninstall")) $("#it-uninstall").onclick = () => uninstallGame("", "", it.title_id, it.title, it.image_type || "");
  $("#it-ignore").onclick = async () => {
    if (!it.ignored) { ignoreDialog([ignoreTarget(it)], -1, () => { closeSheet(); refresh(true); }); return; }
    const t = ignoreTarget(it);
    try { await post("/ignore", { [t.field]: t.value, on: false }); toast(T("« %s » n'est plus ignoré", it.title)); closeSheet(); state.overview = null; refresh(true); }
    catch (e) { toast(e.message); }
  };
  (state.plans ? Promise.resolve(state.plans) : loadPlans()).then((pl) => {
    const n = pl.filter((x) => (x.items || []).includes(it.key)).length, el = $("#it-plans-n");
    if (el && n) el.textContent = T("dans %d plan(s)", n);
  });
  $("#it-browse").onclick = async () => {
    const loc = await itemLocation(it);
    if (!loc) { toast(T("Emplacement inconnu pour cet élément")); return; }
    openBrowser({ title: it.title, start: loc });
  };
  if (game) imageTools(it);
}
// Où vit l'élément sur la console : dossier de la ROM, image ou dossier du jeu, sinon son inscription.
async function itemLocation(it) {
  if (it.location) return it.location;  // calculé par le moteur (même réponse que la télé)
  const dir = (p) => { const i = p.lastIndexOf("/"); return i <= 0 ? "/" : p.slice(0, i); };
  for (const c of it.components) {
    if (c.sources && c.sources.length) return c.sources[0].dir ? c.sources[0].source : dir(c.sources[0].source);
  }
  if (it.key.startsWith("rom:")) return dir(it.key.slice(4));
  const m = await loadImages();
  const g = m.get(it.key);
  if (g) return g.storage === "folder" ? g.path : dir(g.path);
  for (const c of it.components) { const mt = c.meta || {}; if (mt.image) return dir(mt.image); if (mt.registration) return mt.registration; }
  return "";
}
function closeSheet() { $("#sheet").classList.add("hidden"); }
$("#sheet").onclick = (e) => { if (e.target.id === "sheet") closeSheet(); };
// Toutes les fenêtres s'ouvrent et se ferment de la même façon (charte §4.6, comme la télé) : à l'ouverture, le focus
// entre dans la fenêtre ; à la fermeture (bouton, Échap, clic dehors), il revient exactement où on était.
new MutationObserver((muts) => {
  for (const m of muts) {
    for (const n of m.addedNodes) if (n.nodeType === 1 && n.classList.contains("modal") && !n._from) {
      n._from = document.activeElement;
      n.setAttribute("role", "dialog"); n.setAttribute("aria-modal", "true");
      setTimeout(() => { if (n.isConnected && !n.contains(document.activeElement)) { const f = n.querySelector("input, select, textarea, button.primary, button"); if (f) f.focus({ preventScroll: true }); } }, 0);
    }
    for (const n of m.removedNodes) if (n.nodeType === 1 && n.classList.contains("modal") && n._from && n._from.isConnected && n._from.focus) n._from.focus({ preventScroll: true });
  }
}).observe(document.body, { childList: true });
document.addEventListener("keydown", (e) => {
  if (e.key !== "Escape") return;
  if ($("#popmenu")) return closeMenu();
  const m = $$(".modal").pop();
  if (m) { if (m.cancel) m.cancel(); else m.remove(); return; }
  if (!$("#sheet").classList.contains("hidden")) return closeSheet();
  if (state.tab === "settings" && !/^(INPUT|TEXTAREA|SELECT)$/.test((document.activeElement || {}).tagName || "")) closeSettings();  // comme Rond à la télé
});

// 3.2.62 (PS5-02 : 20 s, puis « moteur injoignable ») : le moteur répond en 4 s au plus ; tant que sa lecture des jeux
// continue, la réponse est « busy » sans liste : on redemande toutes les 1,5 s, 45 s au plus (jamais une requête bloquée).
// 4/12 : `tries` = 1 pour une fenêtre qui affiche déjà ce qu'elle a (« Installer un jeu ») : une demande, 4 s au plus.
async function imagesList(quiet = false, tries = 30) {
  let told = quiet;
  for (let i = 0; i < tries; i++) {
    const r = await api("/images?measure=0");
    if (!(r && r.busy && !(r.images || []).length) || tries === 1) return r || {};  // un seul essai : la réponse telle quelle, « busy » compris
    if (!told) { told = true; toast(T("Lecture des jeux de la console…")); }
    await new Promise((ok) => setTimeout(ok, 1500));
  }
  throw new Error(T("La console met trop de temps à lister ses jeux : réessayez dans un moment."));
}
// Images des jeux (/images) : comment et où vit chaque jeu (installé, dossier, image .ffpfsc…).
async function loadImages(force = false) {
  if (!force && state.images && Date.now() - state.imagesAt < 20000) return state.images;
  if (loadImages.p) return loadImages.p;
  loadImages.p = imagesList(true).then((j) => {
    const m = new Map();
    for (const g of j.images || []) if (g.item && !m.has(g.item)) m.set(g.item, g);
    state.images = m; state.imagesAt = Date.now(); return m;
  }).catch(() => state.images || new Map()).finally(() => { loadImages.p = null; });
  return loadImages.p;
}
function imageActions(g) {
  const st = g.storage;
  return st === "native" ? imageActions0(g) : [["install", T("Installer…")], ...imageActions0(g)];  // le monter là où il est, ou ailleurs
}
function imageActions0(g) {
  const st = g.storage, ct = g.container;
  if (st === "native") return [["native_send", T("Envoyer vers…")], ["speed", T("Test de vitesse de lecture")]];
  if (st === "image" && ct === "ffpfsc") return [["validate", T("Vérifier l'image")], ["repair", T("Vérifier et réparer")], ["uncompress", T("Décompresser en dossier")],
    ["uncompress_exfat", T("Décompresser en image .exfat")], ["make_pkg", T("Créer un paquet .pkg (Kraken)")], ["read_only", T("Lecture seule (ShadowMount)")], ["speed", T("Test de vitesse de lecture")], ["transfer", T("Copier ou déplacer vers un autre disque…")]];
  if (st === "image") return [["validate", T("Vérifier l'image")], ["extract", T("Extraire en dossier")], ...(ct !== "ffpkg" ? [["compress", T("Compresser en .ffpfsc")]] : []),
    ["make_pkg", T("Créer un paquet .pkg (Kraken)")], ["speed", T("Test de vitesse de lecture")], ["transfer", T("Copier ou déplacer vers un autre disque…")]];
  return [["compress", T("Compresser en .ffpfsc")], ["make_pkg", T("Créer un paquet .pkg (Kraken)")], ["make_image", T("Créer une image .exfat")], ["ampr", T("Construire l'index AMPR")],
    ["speed", T("Test de vitesse de lecture")], ["transfer", T("Copier ou déplacer vers un autre disque…")]];
}
const storageText = (g) => g.storage === "native" ? T("installé (natif)") : g.storage === "image" ? T("image .%s", g.container) : T("dossier");
async function imageTools(it) {
  const m = await loadImages();
  const box = $("#img-tools");
  if (!box) return;
  const g = m.get(it.key);
  if (!g) { box.innerHTML = `<p class="hint">${T("Aucune image ni dossier de jeu trouvé pour ce jeu.")}</p>`; return; }
  const where = g.disk && g.disk.label ? T(g.disk.label) : "";
  // Le vrai disque du jeu (l'image peut être sur une clé USB alors que l'inscription est sur l'interne).
  const chip = $("#sheet-panel .panel-head .chip");
  if (chip && where) chip.textContent = where;
  box.innerHTML = `<p class="hint">${esc(storageText(g))}${where ? " · " + esc(where) : ""}${g.running ? " · " + T("en cours de jeu") : g.mounted ? " · " + T("monté") : ""} · <span class="mono">${esc(g.path)}</span></p>
    <div class="actions"><button class="secondary" data-tools>${T("Outils de l'image…")}</button></div>`;
  // Un seul bouton : les outils s'ouvrent dans un menu (comme sur la télé).
  const browse = () => {
    const dir = g.storage === "folder" ? g.path : g.path.replace(/\/[^/]*$/, "") || "/";
    openBrowser({ title: it.title, start: dir });
  };
  $("[data-tools]", box).onclick = (ev) => openMenu(ev.currentTarget, [
    ...imageActions(g).map(([a, l]) => ({ label: l, hint: ({ validate: T("relit tout et contrôle chaque bloc, sans rien modifier"), repair: T("contrôle, puis corrige les blocs abîmés"), uncompress: T("recrée le dossier du jeu à côté"), uncompress_exfat: T("image non compressée, pour les consoles qui ne lisent pas le .ffpfsc"), read_only: T("l'image est montée sans écriture (conseillé pour APR-EMU)"), speed: T("mesure la vitesse de lecture du disque du jeu"), transfer: T("vers un autre disque, copie vérifiée"), install: T("le monter là où il est, ou sur un autre disque ou une autre PS5"), extract: T("recrée le dossier du jeu à côté"), compress: T("prend moins de place, se lance tel quel"), make_image: T("regroupe le dossier en une seule image"), make_pkg: T("un seul fichier compressé et vérifié, à côté ; l'original reste"), ampr: T("pour les jeux APR-EMU : prépare leur index") })[a], run: () => runImageTool(it, g, a) })),
    { label: T("Parcourir le dossier"), run: browse },
  ]);
}
const TOOL_NAMES = { validate: T("Vérifier l'image"), repair: T("Vérifier et réparer"), uncompress: T("Décompresser en dossier"), uncompress_exfat: T("Décompresser en image .exfat"),
  read_only: T("Lecture seule (ShadowMount)"), speed: T("Test de vitesse de lecture"), extract: T("Extraire en dossier"), compress: T("Compresser en .ffpfsc"),
  make_image: T("Créer une image .exfat"), make_pkg: T("Créer un paquet .pkg (Kraken)"), ampr: T("Construire l'index AMPR") };
// « Installer… » (maquette docs/maquettes/installer.html), comme la télé : le monter là où il est, ou l'installer sur un autre
// disque (installation par étapes : copie vérifiée, garder ou retirer l'original, puis montage) ou sur une autre PS5.
function openInstall(anchor, path, name, bytes, pkg) {
  const disks = (state.places || []).filter((p) => p.type === "internal" || p.type === "usb");
  let mine = null;
  for (const p of disks) if (p.mount && path.startsWith(p.mount + "/") && (!mine || p.mount.length > mine.mount.length)) mine = p;
  if (!mine) mine = disks.find((p) => p.type === "internal") || null;
  const here = mine ? mine.label : T("ce disque"), need = (bytes || 0) + 512 * 1024 * 1024;
  const acts = [{ label: T("Le monter là où il est (%s)", here), run: async () => {
    try {
      const j = await post("/install/here", { path });
      toast(j.by === "krakenmount" ? T("Rangé dans le dossier de jeux : Kraken Mount le monte et l'inscrit") : j.by === "smp_ours" ? T("Rangé dans le dossier de jeux : notre ShadowMount intégré le monte et l'inscrit") : j.by === "smp_theirs" ? T("Rangé dans le dossier de jeux : ShadowMountPlus le monte et l'inscrit dès que l'application est fermée sur la télé") : pkg ? T("Préparation lancée : le jeu apparaîtra sur l'écran d'accueil et se lancera depuis son .pkg") : j.already ? T("Déjà installé : dans le dossier de jeux, monté par ShadowMount") : T("Rangé dans le dossier de jeux de ce disque : ShadowMount le monte dans quelques secondes"));
      state.packagesAt = 0; state.appsDlAt = 0; refresh(true);
    } catch (e) { toast(e.message); }
  } }];
  if (pkg) acts.push({ label: T("Installer par la console (comme un jeu du Store)"), run: async () => {
    if (!await ask(T("Installer « %s » par la console ?", name), `<p class="hint">${esc(T("La console recopie le jeu dans son stockage, à l'endroit choisi dans ses réglages (Stockage) : il faut la place du jeu entier. Le paquet reste où il est ; on pourra le libérer après. Jamais pendant une partie."))}</p>`, T("Oui, installer"), T("Annuler"))) return;
    try { await post("/packages/install", { path }); toast(T("Installation demandée : la console l'installe en arrière-plan (sa notification montre l'avancement)")); } catch (e) { toast(e.message); }
  } });
  for (const p of state.places || []) {
    if (p.readonly || (mine && p.id === mine.id)) continue;
    const local = p.type === "internal" || p.type === "usb";
    if (!local && p.type !== "peer") continue;
    const small = bytes && p.free && p.free < need;
    acts.push({ label: T("L'installer sur %s", placeText(p.label)) + " · " + (small ? T("%s libres · trop petit", size(p.free)) : p.free ? T("%s libres", size(p.free)) : ""), run: async () => {
      if (small) { toast(T("Pas assez de place sur %s", p.label)); return; }
      if (!local) {
        try { await post("/packages/send", { path, place: p.id, game: true }); toast(T("Ajouté aux tâches : suivez-le dans Transferts › Transferts en cours")); refresh(true); } catch (e) { toast(e.message); }
        return;
      }
      // Copie vérifiée puis montage ou inscription (Kraken Mount, notre Kraken, ShadowMount) : une tâche à étapes, comme la télé.
      const go = async (move) => {
        try {
          await post("/install/from", { src_place: mine ? mine.id : "internal", path, dst_place: p.id, how: "mount", as: pkg ? "pkg" : "image", size: bytes || 0, title: name,
            dir: !pkg && !/\.(exfat|ffpkg|ffpfsc|ffpfs)$/i.test(path), move });
          toast(T("Installation lancée : suivez ses étapes dans Transferts en cours")); state.packagesAt = 0; refresh(true);
        } catch (e) { toast(e.message); }
      };
      openMenu(anchor, [{ label: T("Le garder (deux exemplaires)"), run: () => go(false) },
        { label: T("Le retirer une fois la copie vérifiée"), run: () => go(true) },
        { label: T("Annuler"), run: () => {} }], "", T("Après la copie, que fait-on de l'original ?"));
    } });
  }
  if (pkg) for (const p of state.places || []) {  // un paquet : l'envoyer et l'y faire installer par sa console, en une fois
    if (p.readonly || p.type !== "peer" || (bytes && p.free && p.free < need)) continue;
    acts.push({ label: T("L'envoyer sur %s et l'y installer", p.label), run: async () => {
      try { await post("/packages/send", { path, place: p.id, install: true }); toast(T("Envoi lancé : l'autre PS5 l'installera une fois la copie vérifiée")); refresh(true); } catch (e) { toast(e.message); }
    } });
  }
  acts.push({ label: T("Annuler"), run: () => {} });
  openMenu(anchor, acts, pkg ? T("Paquet .pkg Kraken : « Le monter là où il est » le lance depuis le paquet, sans rien décompresser — par Kraken Mount s'il est installé, sinon par notre version intégrée (Paramètres › Montage des jeux). Ou : l'installer par la console, ou ailleurs.")
    : T("Monté par ShadowMount : rien n'est décompressé, le jeu se lance depuis l'image ou le dossier. Sur un autre disque ou une autre PS5 : copie vérifiée, puis montée."), T("Installer « %s »", name));
}
async function runImageTool(it, g, a, lvl) {
  if (a === "install") { openInstall($("[data-tools]") || document.body, g.path, it.title, g.size || 0, g.container === "pkg"); return; }
  // Paquet .pkg : d'abord la compression (comme la télé).
  if (a === "make_pkg" && lvl === undefined) {
    const anchor = $("[data-tools]") || document.body;
    openMenu(anchor, [{ label: T("Rapide (conseillé)"), run: () => runImageTool(it, g, a, 1) }, { label: T("Sans compression (le plus sûr)"), run: () => runImageTool(it, g, a, 0) },
      { label: T("Plus petit (plus lent)"), run: () => runImageTool(it, g, a, 2) }, { label: T("Annuler"), run: () => {} }],
      T("Le paquet est relu et vérifié avant d'être gardé ; l'original reste. Sans compression : plus gros, mais lu par toutes les consoles."), T("Créer un paquet .pkg (Kraken)"));
    return;
  }
  if (a === "native_send") {  // Transferts › Paquets .pkg, depuis cette PS5, le jeu déjà coché : NAS, nuage, autre PS5 ; copier ou déplacer
    const tr = state.tr, devs = trDevices();
    tr.from = "ps5";
    if (!tr.to || tr.to === tr.from) tr.to = (devs.find((d) => d.id !== tr.from && d.kind !== "switch") || {}).id || "";
    tr.screen = "main"; tr.action = 0; tr.cat = TR_CATS.findIndex(([k]) => k === "pkg"); tr.sel = new Set([it.key]);
    closeSheet(); setTab("transfers");
    toast(T("Choisissez la destination, puis Copier ou Déplacer."));
    return;
  }
  if (a === "transfer") {  // Transferts, source = disque du jeu, jeu déjà coché
    const tr = state.tr, devs = trDevices();
    tr.from = g.disk && devs.some((d) => d.id === g.disk.id) ? g.disk.id : "ps5";
    if (!tr.to || tr.to === tr.from) tr.to = (devs.find((d) => d.id !== tr.from && d.id !== "ps5" && d.kind !== "switch") || {}).id || "";
    tr.screen = "main"; tr.action = 0; tr.sel = new Set([it.key]);
    closeSheet(); setTab("transfers");
    toast(T("Choisissez la destination, puis Copier ou Déplacer."));
    return;
  }
  const bodies = { validate: { type: "validate_image" }, repair: { type: "validate_image", repair: true }, uncompress: { type: "uncompress", to: "folder" },
    uncompress_exfat: { type: "uncompress", to: "exfat" }, read_only: { type: "set_read_only" }, speed: { type: "read_speed_test", seconds: 20 },
    extract: { type: "extract_image" }, compress: { type: "compress" }, make_image: { type: "make_image" }, make_pkg: { type: "make_pkg", pkg_level: 1 }, ampr: { type: "build_ampr_index" } };
  const body = { ...bodies[a], item: it.key, ...(a === "make_pkg" ? { pkg_level: lvl } : {}) };
  // D'abord le plan (place nécessaire, jeu en cours, image montée…), puis la tâche.
  let p;
  try { p = await post("/images/plan", body); } catch (e) { toast(e.message); return; }
  if (p && p.ok === false) { toast(p.error || T("Opération impossible")); return; }
  const rows = [p.source && [T("Source"), p.source], p.output && [T("Résultat"), p.output], p.source_bytes && [T("Taille"), size(p.source_bytes)],
    p.required_bytes && [T("Place nécessaire"), p.estimate ? T("environ %s", size(p.required_bytes)) : size(p.required_bytes)], p.free_bytes && [T("Place libre"), size(p.free_bytes)],
    p.missing_bytes && [T("Manque"), size(p.missing_bytes)]].filter(Boolean);
  const ok = await ask(`${TOOL_NAMES[a]} · ${cleanTitle(it.title)}`, `<table class="info">${rows.map(([k, v]) => `<tr><td>${esc(k)}</td><td class="mono">${esc(v)}</td></tr>`).join("")}</table>
    <p class="hint">${T("Un jeu en cours d'utilisation n'est jamais touché : la tâche attend qu'il soit fermé.")}</p>`, T("Lancer"));
  if (!ok) return;
  try { await post("/tasks", body); toast(T("Ajouté aux tâches : suivez-le dans Transferts › Transferts en cours")); closeSheet(); refresh(true); }
  catch (e) { toast(e.message); }
}

// ---- Explorateur de dossiers (console, disque ou appareil réseau) ------------------------------
function openBrowser({ title, start, remote = "", config = null, pick = null, files = false }) {
  const box = document.createElement("div");
  box.className = "modal";
  box.innerHTML = `<div class="dialog wide"><h2>${esc(title)}</h2><div class="br-path"><button class="secondary small" id="br-up">↑ ${T("Dossier parent")}</button><span class="mono" id="br-path"></span></div>
    <div class="br-list" id="br-list"></div>
    <div class="actions">${pick && !files && (config || (remote && !remote.startsWith("peer:"))) ? `<button class="secondary" id="br-mkdir">＋ ${T("Nouveau dossier")}</button>` : ""}${pick && !files ? `<button class="primary" id="br-pick">${T("Choisir ce dossier")}</button>` : ""}${pick && files ? `<span class="hint">${T("Touchez un fichier pour le choisir.")}</span>` : ""}<button class="secondary" id="br-close">${T("Fermer")}</button></div></div>`;
  document.body.appendChild(box);
  let path = start || "/";
  const go = async (p) => {
    path = p || "/";
    $("#br-path", box).textContent = path;
    $("#br-list", box).innerHTML = loading(T("Lecture du dossier…"));
    try {
      const j = config ? await post("/remotes/browse", { ...config, path })
        : await api(remote.startsWith("peer:") ? `/link/peer-list?instance=${encodeURIComponent(remote.slice(5))}&path=${encodeURIComponent(path)}`
          : remote ? `/remotes/${encodeURIComponent(remote)}/list?path=${encodeURIComponent(path)}` : `/fs/list?path=${encodeURIComponent(path)}`);
      if (path !== p && p) return;
      const list = (j.entries || []).slice().sort((a, b) => (b.dir - a.dir) || a.name.localeCompare(b.name));
      $("#br-list", box).innerHTML = list.length ? list.map((e, i) => `<button class="br-row ${e.dir ? "dir" : ""}" data-i="${i}" ${e.dir ? "" : "disabled"}>
        <span class="br-ico">${e.dir ? "📁" : "📄"}</span><span class="grow">${esc(e.name)}</span><span class="hint">${e.dir ? "" : size(e.size)}</span></button>`).join("").replace(/ disabled>/g, pick && files ? ">" : " disabled>")
        : `<div class="empty">${T("Dossier vide.")}</div>`;
      $$(".br-row.dir", box).forEach((b) => b.onclick = () => go((path === "/" ? "" : path) + "/" + list[+b.dataset.i].name));
      if (pick && files) $$(".br-row:not(.dir)", box).forEach((b) => b.onclick = () => { pick((path === "/" ? "" : path) + "/" + list[+b.dataset.i].name); box.remove(); });
    } catch (e) { $("#br-list", box).innerHTML = `<div class="empty">${esc(e.message || T("dossier illisible"))}</div>`; }
  };
  $("#br-up", box).onclick = () => { if (path === "/" || !path) return; const i = path.lastIndexOf("/"); go(i <= 0 ? "/" : path.slice(0, i)); };
  $("#br-close", box).onclick = () => box.remove();
  // « Nouveau dossier » (appareil réseau : NAS, Switch, nuage) : créé dans le dossier ouvert, puis on y entre.
  if ($("#br-mkdir", box)) $("#br-mkdir", box).onclick = async () => {
    window.__fNew = "";
    const ok = await ask(T("Nouveau dossier"), `<input id="f-newname" class="input" placeholder="${esc(T("Nom du dossier"))}" oninput="window.__fNew=this.value">`, T("Créer"));
    const name = (window.__fNew || "").trim();
    if (!ok || !name) return;
    const p = (path === "/" ? "" : path) + "/" + name;
    try {
      if (config) await post("/remotes/browse", { ...config, path: p, mkdir: true });
      else await post(`/remotes/${encodeURIComponent(remote)}/mkdir`, { path: p });
      toast(T("Dossier créé")); go(p);
    } catch (e) { toast(T("Dossier impossible à créer : %s", e.message)); }
  };
  if (pick && !files) $("#br-pick", box).onclick = () => { if (path === "/") { toast(T("Choisissez un dossier.")); return; } pick(path); box.remove(); };
  go(path);
}

// ---- Appareils (ex-Destinations) ---------------------------------------------------------------------
// Images d'appareils : les mêmes que l'app télé (engine/web/devices/*.png, tirées de make_devices.py).
const DEVICE_FILES = { ps5: "internal", internal: "internal", usb: "usb", switch: "switch", consoles: "consoles", nas: "nas",
  network: "network", cloud: "cloud", synology: "synology", qnap: "qnap", x: "x", youtube: "youtube", reddit: "reddit", discord: "discord",
  gdrive: "svc-gdrive", dropbox: "svc-dropbox", onedrive: "svc-onedrive", b2: "svc-b2", aws: "svc-aws", mega: "svc-mega" };
// Logo du service dans le nuage (comme la télé) ; sinon le nuage.
const cloudIcon = (type, service) => ICONS[type === "s3" ? (service === "b2" ? "b2" : service === "aws" ? "aws" : "cloud") : (type === "gdrive" || type === "dropbox" || type === "onedrive" || type === "mega") ? type : "cloud"];
const ICONS = new Proxy({}, { get: (_, k) => `<img class="dev-img" src="/devices/${DEVICE_FILES[k] || "network"}.png" alt="">` });
function devCardHtml(p) {
  const def = state.settings.default_place === p.id;
  const tag = def ? T("Par défaut") : p.type === "usb" ? (p.marked ? T("Reconnu") : T("Nouveau")) : "PS5";
  const used = p.total ? (p.total - p.free) / p.total : 0;
  const links = (p.type === "internal" ? [`<button class="go" data-go-party="ps5">${T("Ses parties")}</button>`] : []).concat(`<button class="go" data-go-backups="${esc(p.id)}">${T("Ses sauvegardes")}</button>`);
  return `<div class="dev ${def ? "selected" : ""}"><div class="dev-ico">${p.type === "usb" ? ICONS.usb : ICONS.ps5}</div><div class="dev-body">
    <div class="title"><b>${esc(p.label)}</b><span class="tag ${def ? "info" : ""}">${tag}</span></div>
    <div class="hint">${p.type === "usb" ? T("Disque USB") + " · " + esc(p.mount) : T("Stockage interne de la PS5")}</div>
    <div class="bar"><span style="width:${Math.max(2, Math.round(used * 100))}%"></span></div>
    <div><b>${T("%s libres", size(p.free))}</b> <span class="hint">${T("sur %s", size(p.total))}</span></div>
    <div class="dev-actions">${links.join("")}${def ? "" : `<button data-default="${esc(p.id)}">${T("Destination par défaut")}</button>`}<button data-browse-place="${esc(p.id)}">${T("Parcourir")}</button></div></div></div>`;
}
// Partage reçu : nom de son service, et combien de temps il reste.
const SHARE_SVC = { mega: "MEGA", gdrive: "Google Drive", dropbox: "Dropbox", onedrive: "OneDrive" };
// Partage reçu : combien de temps il reste.
const shareLeft = (c) => {
  if (!c.expires) return T("gardé jusqu'à ce que vous l'enleviez");
  const d = Math.ceil((c.expires - Date.now() / 1000) / 86400);
  return d <= 1 ? T("expire aujourd'hui") : T("expire dans %d j", d);
};
function shareCardHtml(r) {
  const c = r.config || {};
  return `<div class="dev"><div class="dev-ico">${cloudIcon(c.host)}</div><div class="dev-body">
    <div class="title"><b>${esc(r.name)}</b><span class="tag share">${T("Partage")}</span></div>
    <div class="hint">${esc(SHARE_SVC[c.host] || c.host || "")} · ${T("lecture seule")}</div>
    <div class="dev-line"><span class="tag share">${esc(shareLeft(c))}</span></div>
    <div class="dev-actions"><button class="go" data-go-backups="${esc(r.id)}">${T("Ses sauvegardes")}</button><button data-browse-remote="${esc(r.id)}">${T("Parcourir")}</button>
      <button data-share-keep="${esc(r.id)}">${T("Garder plus longtemps")}</button><button class="danger" data-share-drop="${esc(r.id)}" data-name="${esc(r.name)}">${T("Retirer ce partage")}</button></div></div></div>`;
}
function remoteCardHtml(r) {
  if (r.type === "share") return shareCardHtml(r);
  const sw = r.type === "switch", c = r.config || {};
  const links = sw ? [`<button class="go" data-go-party="switch:${esc(r.id)}">${T("Ses parties")}</button>`, `<button class="go" data-go-sync="switch:${esc(r.id)}">${T("Synchroniser")}</button>`]
    : [`<button class="go" data-go-backups="${esc(r.id)}">${T("Ses sauvegardes")}</button>`, `<button class="go" data-go-sync="nas:${esc(r.id)}">${T("Synchroniser")}</button>`];
  const drive = r.type === "gdrive" || r.type === "onedrive" || r.type === "dropbox";
  const s3 = r.type === "s3" || r.type === "mega" || drive;  // stockage dans le nuage : service et compte plutôt qu'une adresse
  const where = drive || r.type === "mega" ? esc(c.bucket || c.user || "") : s3 ? `${c.service === "b2" ? "Backblaze B2" : c.service === "other" ? esc(c.host || "") : "Amazon S3"}${c.region ? " · " + esc(c.region) : ""} · ${esc(c.bucket || "")}`
    : `${esc(c.host || "")}:${esc(c.port || "")}`;
  return `<div class="dev"><div class="dev-ico">${sw ? ICONS.switch : s3 ? cloudIcon(r.type, c.service) : ICONS.nas}</div><div class="dev-body">
    <div class="title"><b>${esc(r.name)}</b><span class="tag ${sw ? "sw" : "info"}">${sw ? "Switch" : drive ? (r.type === "gdrive" ? "Drive" : r.type === "dropbox" ? "Dropbox" : "OneDrive") : r.type === "mega" ? "MEGA" : s3 ? (c.service === "b2" ? "B2" : "S3") : r.type === "webdav" ? "WebDAV" : r.type === "sftp" ? "SFTP" : r.type === "nfs" ? "NFS" : "FTP"}</span></div>
    <div class="hint">${where}${c.root && c.root !== "/" ? " · " + esc(c.root) : ""}</div>
    <div class="dev-line">${sw ? T("Un joueur : ses parties et leur synchro avec Eden") : `<span class="tag ${r.use === "sync" ? "off" : "ok"}">${T("Sauvegardes")}</span><span class="tag ${r.use === "backups" ? "off" : "ok"}">${T("Synchro")}</span>`}</div>
    ${(() => {  // 3.2.65 : un même dossier atteint par plusieurs accès (FTP, WebDAV, NFS…) : un NAS, compté une fois
      const pl = (state.places || []).find((x) => x.id === r.id) || {};
      if (!(pl.accesses > 1)) return "";
      const ref = pl.same_folder_as || pl.same_backups_as, main = ref ? (state.places || []).find((x) => x.id === ref) : null;
      return `<div class="hint">${esc(T("un NAS, %d accès", pl.accesses) + " · " + (main ? T("même dossier que « %s » : compté une fois", main.label) : T("ses sauvegardes sont comptées une fois")))}</div>`;
    })()}
    <div class="dev-actions">${links.join("")}<button data-edit-remote="${esc(r.id)}">${T("Régler")}</button><button data-browse-remote="${esc(r.id)}">${T("Parcourir")}</button></div></div></div>`;
}
// Mettre à jour une autre PS5 depuis celle-ci (comme la télé) : elle télécharge notre version, vérifiée chez elle.
const verCmp = (a, b) => { const x = String(a || "").split("."), y = String(b || "").split("."); for (let i = 0; i < Math.max(x.length, y.length); i++) { const d = (parseInt(x[i], 10) || 0) - (parseInt(y[i], 10) || 0); if (d) return d < 0 ? -1 : 1; } return 0; };
function peerUpdateButton(p, pname) {
  // Sa version en marche et sa version installée (lues chez elle), comparées à la nôtre : la bonne action seulement.
  const mine = (state.status || {}).version, ps = (state.peerStatus || {})[p.instance] || {};
  const running = ps.version || p.version, installed = (ps.update || {}).installed || running;
  const open = `<button data-peer-open="${esc(p.instance)}" data-name="${esc(pname)}">${esc(T("Ouvrir Backup Center sur %s", pname))}</button>`;
  if (installed && mine && verCmp(installed, mine) > 0) return `<button data-peer-pull="${esc(p.instance)}" data-name="${esc(pname)}" data-theirs="${esc(installed)}">${esc(T("Récupérer la %s depuis %s", installed, pname))}</button>` + open + `<button data-peer-closeapp="${esc(p.instance)}" data-name="${esc(pname)}">${esc(T("Fermer Backup Center sur %s", pname))}</button>`;
  if (installed && mine && verCmp(installed, mine) < 0) return `<button data-peer-update="${esc(p.instance)}" data-name="${esc(pname)}" data-theirs="${esc(running)}">${esc(T("Mettre à jour vers %s (elle est en %s)", mine, running))}</button>` + open;
  const close = `<button data-peer-closeapp="${esc(p.instance)}" data-name="${esc(pname)}">${esc(T("Fermer Backup Center sur %s", pname))}</button>`;
  if (installed && running && verCmp(running, installed) < 0) return `<button data-peer-restart="${esc(p.instance)}" data-name="${esc(pname)}" data-v="${esc(installed)}">${esc(T("Relancer son moteur (%s installée, %s en marche)", installed, running))}</button>` + open + close;
  // même version : relancer son moteur quand même (bloqué, lent…) — le jeu en cours n'est pas touché
  return `<button data-peer-restart="${esc(p.instance)}" data-name="${esc(pname)}" data-v="">${esc(T("Relancer le moteur de Backup Center sur %s", pname))}</button>` + open + close;
}
const pbcUpdatedAt = () => { try { return Number(sessionStorage.getItem("pbcUpdatedAt")) || 0; } catch (e) { return 0; } };
function peerUpdateLine(p) {
  if (state.updPush === undefined) { state.updPush = {}; setTimeout(pollUpdPush, 0); }  // état au premier affichage
  // Comme la télé : seulement quand c'est utile (en cours, échouée, pas encore en marche, versions différentes).
  const u = state.updPush || {}, me = state.status || {};
  const mine = (me.update || {}).installed || me.version, theirs = p.version, ours = u.peer === p.instance && u.state, v = u.version || "", st = u.state;
  let line = "", cls = "";
  const lu = me.update || {};
  if (!ours && (lu.state === "downloading" || lu.state === "installing") && lu.received_from === (p.name || p.host)) line = lu.state === "downloading" ? T("Mise à jour : téléchargement…") : T("Mise à jour : installation…");
  else if (ours && !u.finished) line = st === "downloading" ? T("Mise à jour : téléchargement…") : st === "installing" ? T("Mise à jour : installation…") : st === "restarting" ? T("Mise à jour : relance du moteur…") : T("Mise à jour : préparation…");
  else if (ours && st === "failed" && Date.now() / 1000 - u.finished < 600) { line = T("Mise à jour impossible : %s", u.message || ""); cls = "bad"; }
  else if (ours && st === "done" && Date.now() / 1000 - u.finished < 60) { line = T("Mise à jour : %s en marche", v); cls = "ok"; }
  else if (!ours && lu.received_from === (p.name || p.host) && pbcUpdatedAt() && Date.now() - pbcUpdatedAt() < 60000) { line = T("Mise à jour : %s en marche", me.version); cls = "ok"; }
  else if (ours && st === "installed_not_restarted" && theirs !== v) { line = T("Mise à jour : %s installée, active au prochain démarrage", v); cls = "warn"; }
  else if (p.installed && p.installed !== theirs && mine && verCmp(p.installed, mine) >= 0) { line = T("Mise à jour : %s installée, active au prochain démarrage", p.installed); cls = "warn"; }  // déjà installée là-bas
  else if (theirs && mine && verCmp(theirs, mine) < 0) { line = T("Mise à jour : %s → %s", p.installed && verCmp(p.installed, theirs) > 0 ? p.installed : theirs, mine); cls = "warn"; }
  else if (theirs && mine && verCmp(theirs, mine) > 0) { line = T("Mise à jour disponible : %s", theirs); cls = "warn"; }
  return line ? `<div class="hint ${cls}">${esc(line)}</div>` : "";
}
async function pollUpdPush() {
  try { state.updPush = await api("/update/push"); } catch (e) { return; }
  if (state.tab === "devices") render();
  if (state.updPush && state.updPush.state && !state.updPush.finished) setTimeout(pollUpdPush, 2000);
}
// Disques des PS5 jumelées : une carte par disque (comme ceux d'ici) ; hors ligne : une carte pour la console.
function peerCardsHtml() {
  return (state.linkPeers || []).filter((p) => p.paired).map((p) => {
    const disks = state.places.filter((x) => x.type === "peer" && x.id.startsWith(`peer:${p.instance}:`));
    if (!disks.length) return peerCardHtml(p);
    const pname = p.name || p.host;
    // Une carte par console : son nom en titre, puis ses disques et leur place libre (ce sont SES disques, pas ceux d'ici).
    const cut0 = disks[0].label.lastIndexOf(" · "), fwm = (cut0 < 0 ? "" : disks[0].label.slice(0, cut0)).match(/\(([^)]+)\)$/);
    const rows = disks.map((d) => {
      const c = d.label.lastIndexOf(" · "), dn = (c < 0 ? d.label : d.label.slice(c + 3)).trim();
      const pct = d.total ? Math.round(((d.total - d.free) / d.total) * 100) : 0;
      const start = dn === "Interne" || dn === T("Interne") ? "/data" : (d.label.match(/USB (\d+)/) ? "/mnt/usb" + d.label.match(/USB (\d+)/)[1] : "/");
      return `<div class="peer-disk"><button class="link" data-peer-browse="${esc(p.instance)}" data-start="${esc(start)}" data-title="${esc(pname + " · " + dn)}"><b>${esc(dn)}</b></button><span class="bar"><span style="width:${Math.max(2, pct)}%"></span></span><span class="hint">${T("%s libres", size(d.free))}${d.total ? " · " + T("sur %s", size(d.total)) : ""}</span></div>`;
    }).join("");
    return `<div class="dev"><div class="dev-ico">${ICONS.ps5}</div><div class="dev-body">
        ${peerUpdateLine(p)}<div class="title"><b>${esc(pname)}</b>${p.remote ? `<span class="tag ok">${T("À distance")}</span>` : `<span class="tag info">${T("Autre PS5")}</span>`}</div>
        <div class="hint">${(p.remote ? esc(wanWhere(p)) + (fwm ? " · " + esc(fwm[1]) : "") : p.host ? esc(p.host) + (fwm ? " · " + esc(fwm[1]) : "") : fwm ? T("système %s · %d disque(s)", fwm[1], disks.length) : T("%d disque(s)", disks.length)) + peerVerMs(p)}</div>
        ${rows}
        <div class="dev-actions"><button data-peer-parties="${esc(p.instance)}" data-name="${esc(pname)}">${T("Ses parties")}</button><button class="go" data-peer-more>${T("Actions")} ⋯</button></div>
        <div class="peer-more" hidden>${peerUpdateButton(p, pname)}<button data-peer-uninstall="${esc(p.instance)}" data-name="${esc(pname)}">${esc(T("Désinstaller un jeu sur %s…", pname))}</button><button data-peer-sendgame data-name="${esc(pname)}">${T("Envoyer un jeu…")}</button><button data-peer-sendsave data-name="${esc(pname)}">${T("Envoyer une sauvegarde…")}</button><button data-peer-close="${esc(p.instance)}" data-name="${esc(pname)}">${T("Fermer l'application ouverte…")}</button>${p.remote ? `<button data-peer-wantest="${esc(p.instance)}" data-name="${esc(pname)}">${T("Tester la connexion")}</button><button data-peer-session="${esc(p.instance)}">${esc(T("Qui ouvre la session : %s", wanDirLabel(p, pname)))}</button>` : ""}<button data-peer-forget="${esc(p.instance)}" data-name="${esc(pname)}">${T("Oublier cette console…")}</button></div></div></div>`;
  }).join("");
}
// Autre PS5 jumelée (liaison) : une carte comme les autres appareils.
function peerCardHtml(p) {
  return `<div class="dev"><div class="dev-ico">${ICONS.ps5}</div><div class="dev-body">
    <div class="title"><b>${esc(p.name || p.host)}</b><span class="tag ${p.online ? "ok" : "muted"}">${p.online ? T("En ligne") : T("Hors ligne")}</span></div>
    <div class="hint">${esc(p.remote ? wanWhere(p) : T("PS5 jumelée · %s", p.host))}</div>
    ${!p.online && !p.remote ? `<div class="hint">${esc(T("Ses disques s'affichent quand elle est allumée."))}</div>` : ""}
    <div class="dev-line">${T("Envoyez-lui des sauvegardes : Sauvegardes › un jeu › ⋯ › « Envoyer à … »")}</div>
    <div class="dev-actions">${p.online ? `<button class="go" data-peer-disks="${esc(p.instance)}">${T("Voir ses disques")}</button>` : ""}${p.remote ? `<button data-peer-wantest="${esc(p.instance)}" data-name="${esc(p.name || p.host)}">${T("Tester la connexion")}</button>` : ""}<button data-peer-forget="${esc(p.instance)}" data-name="${esc(p.name || p.host)}">${T("Oublier cette console…")}</button></div></div></div>`;
}
const wanWhere = (p) => ((p.wan_host || p.seen_ip) ? T("par Internet · %s", p.wan_host || p.seen_ip) : T("par Internet · elle nous appelle")) + (p.lan_ip ? " · " + T("locale %s", p.lan_ip) : "");
const wanDirLabel = (p, name) => p.wan_dir === "out" ? T("Cette PS5 appelle %s", name) : p.wan_dir === "in" ? T("%s appelle cette PS5", name) : T("Automatique");
// Qui ouvre la session avec une PS5 à distance (comme la télé) : au choix, changeable ; l'autre PS5 reçoit le choix inversé.
function wanSession(p) {
  const name = p.name || p.host, cur = p.wan_dir || "auto";
  const box = document.createElement("div");
  box.className = "modal";
  const opt = (v, label) => `<label class="radio"><input type="radio" name="wan-dir" value="${v}" ${cur === v ? "checked" : ""}><span class="grow">${esc(label)}</span></label>`;
  box.innerHTML = `<div class="dialog"><h2>${esc(T("Qui ouvre la session avec %s ?", name))}</h2>
    <p class="hint">${esc(T("Celle qui est derrière un pare-feu, en LTE ou sur Starlink devrait appeler l'autre : son trafic sort, rien à ouvrir chez elle. Celle qu'on appelle doit être joignable (redirection du port). Le choix est aussi fait sur l'autre PS5 ; changez-le si vous vous déplacez."))}</p>
    ${opt("auto", T("Automatique"))}${opt("out", T("Cette PS5 appelle %s", name))}${opt("in", T("%s appelle cette PS5", name))}
    <label class="field-row">${esc(T("Adresse publique de %s (ex. maison.exemple.net)", name))}<input class="field" id="wan-peer-host" value="${esc(p.wan_host || "")}"></label>
    <div class="actions"><button class="secondary" id="wan-s-cancel">${T("Annuler")}</button><button class="primary" id="wan-s-ok">${T("Enregistrer")}</button></div></div>`;
  document.body.appendChild(box);
  const closeBox = () => box.parentNode && box.parentNode.removeChild(box);
  box.querySelector("#wan-s-cancel").onclick = closeBox;
  box.querySelector("#wan-s-ok").onclick = async () => {
    const dir = box.querySelector("input[name=wan-dir]:checked").value, host = box.querySelector("#wan-peer-host").value.replace(/\s/g, "");
    try { await post("/wan/peer", { instance: p.instance, dir, host: host !== (p.wan_host || "") ? host : "" }); toast(T("Choix enregistré, aussi sur %s", name)); closeBox(); state.devicesAt = 0; render(); }
    catch (e) { toast(e.message); }
  };
}
// Comme la télé : sa version de Backup Center et son temps de réponse (« · v2.89.0 · 12 ms »).
const peerVerMs = (p) => (p.version ? " · v" + esc(p.version) : "") + (typeof p.rtt_ms === "number" ? " · " + p.rtt_ms + " ms" : "");
const ADD_DEVICES = [["ps5", "PlayStation 5", T("une autre PS5")], ["ps5", T("PS5 à distance"), T("par Internet")], ["usb", T("Disque USB"), T("disque externe")],
  ["switch", "Switch", T("réseau ou USB")], ["synology", "Synology", "NAS"], ["qnap", "QNAP", "NAS"], ["network", "FTP / SMB", T("PC, serveur")], ["cloud", T("Cloud"), T("Drive, OneDrive, S3…")]];
// Appareils (ex-Destinations) : cartes avec images et barres d'espace, raccourcis directs (Ses parties, Ses backups,
// Synchroniser) ; les réglages de connexion vivent ici seulement (disque par défaut, téléphones et ordinateurs associés).
// Appareils (comme la télé) : une rangée de familles — Cette PS5 (interne, USB), chaque NAS ou Switch, le Nuage (tous
// les services), les autres PS5 — puis, sous la famille choisie, ses cartes détaillées avec leurs actions.
const CLOUD_TYPES = ["s3", "gdrive", "onedrive", "dropbox", "mega"];
function devFamilies(places) {
  // Comme la télé : les liens de partage reçus (MEGA, Drive…) font partie du Nuage, avec leur logo et leur fin.
  const rem = state.remotes;
  const cloud = rem.filter((r) => CLOUD_TYPES.includes(r.type) || r.type === "share");
  const fams = [{ id: "ps5", name: T("Cette PS5"), icon: ICONS.ps5, n: places.length,
    sub: places.map((p) => (p.type === "internal" ? T("Interne") : p.label)).join(" · "),
    sub2: T("%s libres", size(places.reduce((a, p) => a + (p.free || 0), 0))), detail: () => places.map(devCardHtml).join("") }];
  // Comme la télé : un NAS ou une Switch seuls ont leur carte ; à plusieurs, une seule carte de famille « Voir les appareils › ».
  const famOf = (r) => (r.type === "switch" ? "switch" : "nas");
  const local = rem.filter((x) => !CLOUD_TYPES.includes(x.type) && x.type !== "share"), grouped = new Set();
  for (const r of local) {
    const f = famOf(r), same = local.filter((x) => famOf(x) === f);
    if (same.length > 1) {
      if (grouped.has(f)) continue;
      grouped.add(f);
      fams.push({ id: f, name: f === "switch" ? "Switch" : "NAS", icon: f === "switch" ? ICONS.switch : ICONS.nas, n: same.length, sub: same.map((x) => x.name).join(" · "),
        sub2: T("Voir les appareils ›"), detail: () => same.map(remoteCardHtml).join("") });
      continue;
    }
    fams.push({ id: "r:" + r.id, name: r.name, icon: r.type === "switch" ? ICONS.switch : ICONS.nas, n: 1,
      sub: r.type === "switch" ? "Switch" : `${(r.config || {}).host || ""}`, tag: r.type === "switch" ? "" : (r.type === "webdav" ? "WebDAV" : r.type === "sftp" ? "SFTP" : r.type === "nfs" ? "NFS" : r.type === "smb" ? "SMB" : "FTP"),
      detail: () => remoteCardHtml(r) });
  }
  if (cloud.length) fams.push({ id: "cloud", name: T("Nuage"), icon: ICONS.cloud, n: cloud.length, sub: cloud.map((r) => r.name).join(" · "),
    sub2: T("Voir les services ›"), detail: () => cloud.map(remoteCardHtml).join("") });
  const peers = peerCardsHtml();
  // Comme la télé : une seule autre PS5 a sa propre carte (son nom, « Hors ligne », « PS5 jumelée · adresse », la phrase
  // d'attente) ; plusieurs : la famille « Autres PS5 ».
  const lp = state.linkPeers || [];
  if (peers && lp.length === 1) {
    const p = lp[0];
    fams.push({ id: "peers", name: p.name || p.host, icon: ICONS.ps5, n: 1, tag: p.online ? "" : T("Hors ligne"), tagTone: "muted",
      sub: p.remote ? T("PS5 à distance · %s", p.wan_host || p.seen_ip || "") : T("PS5 jumelée · %s", p.host || ""),
      sub2: p.online ? "" : (p.remote ? T("Options : tester la connexion") : T("Ses disques s'affichent quand elle est allumée.")), detail: () => peers });
  } else if (peers) fams.push({ id: "peers", name: T("Autres PS5"), icon: ICONS.ps5, n: lp.length, sub: lp.map((p) => p.name || p.host).join(" · "), detail: () => peers });
  return fams;
}
function devFamiliesHtml(places) {
  const fams = devFamilies(places);
  if (!fams.some((f) => f.id === state.devFam)) state.devFam = "";
  const open = fams.find((f) => f.id === state.devFam);
  return `<div class="dev-fams">${fams.map((f) => `<button class="dev-fam ${f.id === state.devFam ? "chosen" : ""}" data-fam="${esc(f.id)}">
      <span class="dev-ico">${f.icon}</span><span class="grow"><span class="fam-top"><b>${esc(f.name)}</b>${f.tag ? `<span class="tag ${f.tagTone || "info"}">${esc(f.tag)}</span>` : f.n > 1 ? `<span class="fam-n">${f.n} ›</span>` : ""}</span>
      <span class="hint">${esc(f.sub || "")}</span>${f.sub2 ? `<span class="fam-sub2">${esc(f.sub2)}</span>` : ""}</span></button>`).join("")}</div>
    ${open ? `<div class="devs dev-open">${open.detail()}</div>` : `<p class="hint">${esc(T("Choisissez un appareil : ses actions s'ouvrent ici."))}</p>`}`;
}

// Cartes d'appareils (comme la télé) : Croix = « Destination par défaut » ou « Régler », Triangle = « Parcourir » restent
// des boutons ; le reste (ses sauvegardes, ses parties, synchroniser, garder, retirer, oublier…) passe dans « ≡ Actions »,
// le menu de la touche ≡, titré du nom de l'appareil. Les boutons d'origine gardent leur action (le menu les déclenche).
function menuizeDevActions(root) {
  const keepSel = "[data-default],[data-edit-remote],[data-browse-place],[data-browse-remote],[data-dl-open]";
  root.querySelectorAll(".dev .dev-actions").forEach((box) => {
    if (box.dataset.menu) return;
    box.dataset.menu = "1";
    const btns = [...box.querySelectorAll("button")];
    const peer = btns.some((b) => b.matches("[data-peer-forget]"));
    const keep = peer ? btns.slice(0, 1) : btns.filter((b) => b.matches(keepSel));
    const rest = btns.filter((b) => !keep.includes(b));
    if (!rest.length) return;
    rest.forEach((b) => { b.hidden = true; });
    const title = ((box.closest(".dev") || box).querySelector(".title b") || {}).textContent || "";
    const m = document.createElement("button");
    m.className = "secondary dev-menu";
    m.textContent = "≡ " + T("Actions");
    m.onclick = (ev) => { ev.stopPropagation(); openMenu(m, rest.map((b) => ({ label: b.textContent.trim(), cls: b.classList.contains("danger") ? "bad" : "", run: () => b.click() })), "", title); };
    box.appendChild(m);
  });
}
function devicesView() {
  if (!state.devicesAt || Date.now() - state.devicesAt > 30000) {
    state.devicesAt = Date.now();
    api("/devices").then((d) => { state.devices = d; if (state.tab === "devices") render(); }).catch(() => {});
    api("/link/peers").then((d) => {
      state.linkPeers = d; if (state.tab === "devices") render();
      for (const p of (d || []).filter((x) => x.paired && x.online))  // leur état (version installée) pour la bonne action
        api(`/link/peer?instance=${encodeURIComponent(p.instance)}&what=status`).then((st) => { state.peerStatus = state.peerStatus || {}; state.peerStatus[p.instance] = st; if (state.tab === "devices") render(); }).catch(() => {});
    }).catch(() => {});
  }
  const places = state.places.filter((p) => p.type === "usb" || p.type === "internal");
  $("#view").innerHTML = `<h1>${T("Appareils")}</h1><p class="sub">${T("Vos disques, NAS, nuages, Switch et PS5.")}</p>
    ${devFamiliesHtml(places)}
    <h2 class="eyebrow-h">${T("Ajouter un appareil")}</h2>
    <div class="adds">${ADD_DEVICES.map(([ico, name, sub], i) => { const brand = ico === "synology" || ico === "qnap";  // le logo porte déjà le nom
      return `<button class="add${brand ? " add-brand" : ""}${ico === "cloud" || ico === "network" ? " add-wide" : ""}" data-add="${i}"><span class="dev-ico">${ICONS[ico]}</span><b>${esc(name)}</b><span class="hint">${esc(sub)}</span></button>`; }).join("")}</div>`;
  $$("[data-default]").forEach((b) => b.onclick = async () => {
    try { state.settings = await post("/settings", { default_place: b.dataset.default }); toast(T("Destination par défaut enregistrée")); devicesView(); } catch (e) { toast(e.message); }
  });
  $$("[data-fam]").forEach((b) => b.onclick = () => { state.devFam = state.devFam === b.dataset.fam ? "" : b.dataset.fam; devicesView(); });
  $$("[data-forget]").forEach((b) => b.onclick = async () => { try { await post(`/devices/${b.dataset.forget}/forget`); state.devicesAt = 0; } catch (e) { toast(e.message); } devicesView(); });
  $$("[data-go-party]").forEach((b) => b.onclick = () => { const v = b.dataset.goParty; state.party.player = v === "ps5" ? "" : v; state.party.sel.clear(); setTab("saves"); });
  $$("[data-go-backups]").forEach((b) => b.onclick = () => { mg.place = b.dataset.goBackups; mg.view = 0; mg.game = ""; mg.back = ""; mg.gsel.clear(); setTab("backups"); });
  $$("[data-go-sync]").forEach((b) => b.onclick = () => openSync(b.dataset.goSync));
  $$("[data-browse-place]").forEach((b) => b.onclick = () => { const p = state.places.find((x) => x.id === b.dataset.browsePlace); openBrowser({ title: p.label, start: p.type === "internal" ? "/data" : p.mount }); });
  $$("[data-browse-remote]").forEach((b) => b.onclick = () => { const r = state.remotes.find((x) => x.id === b.dataset.browseRemote); openBrowser({ title: r.name, start: (r.config && r.config.root) || "/", remote: r.id }); });
  $$("[data-edit-remote]").forEach((b) => b.onclick = () => { const r = state.remotes.find((x) => x.id === b.dataset.editRemote); openEditor(r.id, r.type); });
  $$("[data-peer-disks]").forEach((b) => b.onclick = async () => {
    try {
      const pl = await api(`/link/peer?instance=${encodeURIComponent(b.dataset.peerDisks)}&what=places`);
      toast(pl.filter((p) => p.type === "usb" || p.type === "internal").map((p) => `${p.label} : ${T("%s libres", size(p.free))}`).join(" · "));
    } catch (e) { toast(e.message); }
  });
  // Ses parties (lecture), et raccourcis pour envoyer un jeu ou une sauvegarde à cette PS5.
  $$("[data-peer-parties]").forEach((b) => b.onclick = async () => {
    let j = null;
    try { j = await api(`/link/peer?instance=${encodeURIComponent(b.dataset.peerParties)}&what=overview`); } catch (e) { toast(e.message); return; }
    const rows = (j.entries || []).filter((x) => x.console).map((x) => `<li>${esc(x.title)} · ${x.account && x.account.startsWith("ps4:") ? "PS4" : "PS5"}${x.console.progress && x.console.progress.percent != null ? " · " + x.console.progress.percent + " %" : ""}</li>`);
    if (!rows.length) { toast(T("Aucune partie sur %s", b.dataset.name)); return; }
    ask(T("Parties sur %s (%d)", b.dataset.name, rows.length), `<ul class="hint">${rows.join("")}</ul>`, T("Fermer"), "");
  });
  $$("[data-peer-browse]").forEach((b) => b.onclick = () => openBrowser({ title: b.dataset.title, start: b.dataset.start, remote: "peer:" + b.dataset.peerBrowse }));
  $$("[data-peer-sendgame]").forEach((b) => b.onclick = () => { setTab("library"); toast(T("Choisissez un jeu, puis « Envoyer à une PS5… » sur sa fiche (vers %s).", b.dataset.name)); });
  $$("[data-peer-sendsave]").forEach((b) => b.onclick = () => { setTab("saves"); toast(T("Choisissez une partie, puis Actions › « Envoyer la sauvegarde à une PS5… » (vers %s).", b.dataset.name)); });
  // Comme la télé : la carte reste simple, ses actions s'ouvrent en menu (les boutons cachés gardent leur action).
  $$("[data-peer-more]").forEach((b) => b.onclick = (e) => {
    e.stopPropagation();
    const btns = $$(".peer-more button", b.closest(".dev-body"));
    openMenu(b, btns.map((x) => ({ label: x.textContent, run: () => x.click() })));
  });
  $$("[data-peer-uninstall]").forEach((b) => b.onclick = () => peerUninstallList(b.dataset.peerUninstall, b.dataset.name));
  $$("[data-peer-restart]").forEach((b) => b.onclick = async () => {
    const v = b.dataset.v;
    try { await post("/link/peer-restart-engine", { instance: b.dataset.peerRestart }); toast(v ? T("%s : relance du moteur demandée (%s)", b.dataset.name, v) : T("%s : relance du moteur demandée", b.dataset.name)); state.devicesAt = 0; }
    catch (e) { toast(v ? T("%s refuse la relance : %s — %s sera active à son prochain démarrage", b.dataset.name, e.message, v) : T("%s refuse la relance : %s", b.dataset.name, e.message)); }
  });
  $$("[data-peer-pull]").forEach((b) => b.onclick = async () => {
    const note = T("Cette PS5 est en %s. Elle télécharge la version de %s, vérifie chaque fichier et garde l'ancienne si quelque chose échoue. Son moteur est ensuite relancé ; s'il refuse, la nouvelle version sera active au prochain démarrage. Le jeu en cours n'est jamais touché.", (state.status || {}).version, b.dataset.name);
    if (!(await ask(T("Mettre cette PS5 en %s ?", b.dataset.theirs), `<p class="hint">${esc(note)}</p>`, T("Récupérer la %s", b.dataset.theirs)))) return;
    try { await post("/link/peer-update-me", { instance: b.dataset.peerPull }); toast(T("Mise à jour demandée à %s : l'avancement s'affiche sur sa carte et à l'Accueil", b.dataset.name)); } catch (e) { toast(e.message); }
  });
  $$("[data-peer-closeapp]").forEach((b) => b.onclick = async () => {
    if (!(await ask(T("Fermer Backup Center sur %s ?", b.dataset.name), `<p class="hint">${esc(T("Seulement si Backup Center est l'application ouverte là-bas : un jeu n'est jamais fermé. Son moteur continue (sauvegardes, synchro)."))}</p>`, T("Fermer sur %s", b.dataset.name)))) return;
    try { await post("/link/close-app", { instance: b.dataset.peerCloseapp, title_id: "PPSA99950" }); toast(T("Backup Center se ferme sur %s", b.dataset.name)); } catch (e) { toast(T("%s : %s", b.dataset.name, e.message)); }
  });
  $$("[data-peer-open]").forEach((b) => b.onclick = async () => {
    if (!(await ask(T("Ouvrir Backup Center sur %s ?", b.dataset.name), `<p class="hint">${esc(T("S'il y a un jeu en cours là-bas, il passe en arrière-plan (sa partie n'est pas fermée). À faire seulement si personne n'y joue."))}</p>`, T("Ouvrir sur %s", b.dataset.name)))) return;
    try { await post("/link/peer-open-app", { instance: b.dataset.peerOpen }); toast(T("Backup Center s'ouvre sur %s", b.dataset.name)); } catch (e) { toast(e.message); }
  });
  $$("[data-peer-update]").forEach((b) => b.onclick = async () => {
    const mine = (state.status || {}).version;
    const note = T("Elle est en %s. Elle télécharge la version de cette PS5, vérifie chaque fichier et garde l'ancienne si quelque chose échoue. Son moteur est ensuite relancé ; s'il refuse, la nouvelle version sera active au prochain démarrage de la console. Le jeu en cours n'est jamais touché.", b.dataset.theirs);
    if (!(await ask(T("Mettre %s en %s ?", b.dataset.name, mine), `<p class="hint">${esc(note)}</p>`, T("Mettre à jour %s", b.dataset.name)))) return;
    try { await post("/update/push", { peer: b.dataset.peerUpdate }); toast(T("Mise à jour de %s lancée : l'avancement s'affiche sur sa carte", b.dataset.name)); pollUpdPush(); } catch (e) { toast(e.message); }
  });
  $$("[data-peer-close]").forEach((b) => b.onclick = async () => {
    let fg = null;
    try { fg = await api(`/link/peer?instance=${encodeURIComponent(b.dataset.peerClose)}&what=foreground`); } catch (e) { toast(e.message); return; }
    confirmCloseRemote(b.dataset.peerClose, b.dataset.name, fg);
  });
  $$("[data-peer-forget]").forEach((b) => b.onclick = async () => {
    if (!(await ask(T("Défaire le lien avec %s ?", b.dataset.name), `<p class="hint">${esc(T("Les deux PS5 ne se verront plus. Rien n'est effacé : vous pourrez les jumeler de nouveau."))}</p>`, T("Défaire le lien")))) return;
    try { await post("/link/forget", { instance: b.dataset.peerForget }); toast(T("%s n'est plus jumelée", b.dataset.name)); state.devicesAt = 0; render(); } catch (e) { toast(e.message); }
  });
  $$("[data-peer-wantest]").forEach((b) => b.onclick = () => wanTest(b.dataset.peerWantest, b.dataset.name));
  $$("[data-peer-session]").forEach((b) => b.onclick = () => { const p = (state.linkPeers || []).find((x) => x.instance === b.dataset.peerSession); if (p) wanSession(p); });
  $$("[data-add]").forEach((b) => b.onclick = () => addDevice(+b.dataset.add));
  menuizeDevActions($("#view"));
  $$("[data-share-keep]").forEach((b) => b.onclick = () => shareKeep(b.dataset.shareKeep));
  $$("[data-share-drop]").forEach((b) => b.onclick = () => shareDrop(b.dataset.shareDrop, b.dataset.name));
}
// 0 PS5, 1 PS5 à distance, 2 USB, 3 Switch, 4 Synology, 5 QNAP, 6 FTP / SMB / WebDAV, 7 nuage
function addDevice(i) {
  if (i === 0) otherPs5();
  else if (i === 1) remotePs5();
  else if (i === 2) toast(T("Branchez le disque : il apparaît tout seul, et reste reconnu même sur un autre port."));
  else if (i === 3) openEditor("", "switch");
  else if (i >= 4 && i <= 6) openEditor("", "ftp");
  else if (i === 8) openShareEditor();
  else cloudPick();
}
// « Ajouter un service » (Transferts) : le même choix que dans Appareils.
async function addService() {
  const opts = [[9, T("Trouvés sur le réseau…")], [0, T("Une autre PS5")], [1, T("PS5 à distance (par Internet)")], [2, T("Disque USB")], [3, T("Switch")],
    [6, T("NAS (Synology, QNAP, FTP, SMB, WebDAV)")], [7, T("Nuage (Google Drive, OneDrive, Dropbox, S3…)")], [8, T("Lien de partage (reçu de quelqu'un)")]];
  window.__addSvc = -1;
  const ok = await ask(T("Ajouter un service"), `<div class="actions" style="flex-direction:column;align-items:stretch">${opts.map(([i, n]) => `<button class="secondary" onclick="window.__addSvc=${i};this.closest('.modal').querySelector('.primary').click()">${esc(n)}</button>`).join("")}</div>`, T("Fermer"));
  if (ok && window.__addSvc === 9) { discoverPick(); return; }
  if (ok && window.__addSvc >= 0) addDevice(window.__addSvc);
}
// Ajout guidé : les NAS et ordinateurs du réseau (mDNS, SSDP) ; un choix ouvre le formulaire déjà rempli.
async function discoverPick() {
  toast(T("Recherche sur le réseau…"));
  let list = [];
  try { list = await api("/remotes/discover"); } catch (e) { toast(e.message); return; }
  const label = { smb: "SMB", sftp: "SFTP", nfs: "NFS", webdav: "WebDAV", ftp: "FTP" };
  const rows = [];
  for (const d of list || []) for (const t of ["smb", "sftp", "nfs", "webdav", "ftp"]) {
    const sv = (d.services || []).find((x) => x.type === t);
    if (sv) rows.push({ d, t, port: sv.port });
  }
  if (!rows.length) { toast(T("Aucun NAS trouvé sur le réseau : ajoutez-le à la main avec son adresse.")); return; }
  window.__disc = -1;
  const ok = await ask(T("Trouvés sur le réseau"), `<p class="hint">${esc(T("Choisissez un appareil et sa façon d'y accéder : le formulaire s'ouvre déjà rempli."))}</p><div class="actions" style="flex-direction:column;align-items:stretch">${rows.map((r, i) => `<button class="secondary" onclick="window.__disc=${i};this.closest('.modal').querySelector('.primary').click()">${esc(r.d.name + "  ·  " + label[r.t] + (r.d.model ? "  ·  " + r.d.model : ""))}</button>`).join("")}</div>`, T("Fermer"));
  if (!ok || window.__disc < 0) return;
  const r = rows[window.__disc];
  openEditor("", r.t, { name: r.d.name, host: r.d.host, port: r.port ? String(r.port) : "", root: "/" });
}
// Nuage : Amazon S3, Backblaze B2, autre service S3 ; Google Drive et OneDrive viendront ensuite.
const S3_SERVICES = () => [["aws", "Amazon S3", T("clés S3")], ["b2", "Backblaze B2", T("clés S3")], ["wasabi", "Wasabi", T("clés S3")], ["r2", "Cloudflare R2", T("clés S3")],
  ["scaleway", "Scaleway", T("clés S3")], ["ovh", "OVHcloud", T("clés S3")], ["c2", "Synology C2", T("clés S3")], ["other", T("Autre S3"), T("MinIO, iDrive e2…")]];
// WebDAV : le réglage du NAS, adresse et dossier déjà remplis.
const DAV_SERVICES = () => [["pCloud", "webdav.pcloud.com", "/", T("pCloud : e-mail et mot de passe du compte. Compte européen : ewebdav.pcloud.com.")],
  ["Koofr", "app.koofr.net", "/dav/Koofr", T("Koofr : e-mail et un mot de passe d'appli (Koofr › Réglages › Mots de passe).")],
  ["Nextcloud", "", "/remote.php/dav/files/", T("Nextcloud : adresse de votre serveur ; ajoutez votre identifiant à la fin du dossier.")]];
const S3_HOST_TYPED = (k) => k === "other" || k === "r2";
function cloudPick() {
  const box = document.createElement("div");
  box.className = "modal";
  box.innerHTML = `<div class="dialog"><h2>${T("Ajouter un stockage dans le nuage")}</h2>
    <div class="adds"><button class="add" data-share-link="1"><span class="dev-ico">${ICONS.cloud}</span><b>${T("Lien de partage")}</b><span class="hint">${esc(T("reçu de quelqu'un : MEGA, Google Drive, Dropbox, OneDrive"))}</span></button>${[["gdrive", "Google Drive", T("connexion par code")], ["onedrive", "OneDrive", T("connexion par code")], ["dropbox", "Dropbox", T("depuis le téléphone")]].map(([k, n, sub]) => `<button class="add" data-drive="${k}"><span class="dev-ico">${ICONS.cloud}</span><b>${n}</b><span class="hint">${esc(sub)}</span></button>`).join("")}<button class="add" data-mega="1"><span class="dev-ico">${cloudIcon("mega")}</span><b>MEGA</b><span class="hint">${esc(T("e-mail et mot de passe"))}</span></button>${S3_SERVICES().filter(([k]) => k !== "other").map(([k, n, sub]) => `<button class="add" data-s3="${k}"><span class="dev-ico">${ICONS.cloud}</span><b>${esc(n)}</b><span class="hint">${esc(sub)}</span></button>`).join("")}${DAV_SERVICES().map(([n], i) => `<button class="add" data-dav="${i}"><span class="dev-ico">${ICONS.cloud}</span><b>${esc(n)}</b><span class="hint">${T("compte WebDAV")}</span></button>`).join("")}<button class="add" data-s3="other"><span class="dev-ico">${ICONS.cloud}</span><b>${T("Autre S3")}</b><span class="hint">${T("MinIO, iDrive e2…")}</span></button></div>
    <div class="actions"><button class="secondary" id="cp-close">${T("Fermer")}</button></div></div>`;
  document.body.appendChild(box);
  const close = () => box.remove();
  $("#cp-close", box).onclick = close;
  $$("[data-s3]", box).forEach((b) => b.onclick = () => { close(); openS3Editor("", b.dataset.s3); });
  $$("[data-drive]", box).forEach((b) => b.onclick = () => { close(); driveLink(b.dataset.drive); });
  $$("[data-mega]", box).forEach((b) => b.onclick = () => { close(); openMegaEditor(""); });
  $$("[data-share-link]", box).forEach((b) => b.onclick = () => { close(); openShareEditor(); });
  $$("[data-dav]", box).forEach((b) => b.onclick = () => { close(); const [name, host, root, hint] = DAV_SERVICES()[+b.dataset.dav]; openEditor("", "webdav", { name, host, port: "443", root, hint }); });
}
// Google Drive, OneDrive : connexion par code. Sur un téléphone, le bouton ouvre directement la page du service.
const DRIVE_NAME = { gdrive: "Google Drive", onedrive: "OneDrive", dropbox: "Dropbox" };
// Dropbox : ouvrir la page d'autorisation, puis coller le code affiché par Dropbox (ici, ou sur le téléphone).
function dropboxSteps(id, authorize, done) {
  return `<p>${T("1. Ouvrez Dropbox, connectez-vous et appuyez sur « Autoriser » :")}</p>
    <p><a class="primary button-link" href="${esc(authorize)}" target="_blank" rel="noopener">${T("Se connecter à Dropbox")}</a></p>
    <p>${T("2. Dropbox affiche un code : copiez-le et collez-le ici.")}</p>
    <p class="row-inline"><input class="field" id="dbx-code" autocomplete="off" placeholder="${esc(T("Code de Dropbox"))}"><button class="primary" id="dbx-ok">${T("Valider")}</button></p>
    <p class="hint" id="dbx-state"></p>`;
}
async function dropboxSend(id, root, after) {
  const code = $("#dbx-code", root).value.trim();
  if (!code) return;
  $("#dbx-state", root).innerHTML = `${SPIN}${T("Vérification…")}`;
  try {
    const r = await fetch("/api/v2/cloud/link/code", { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify({ id, code }) });
    if (!r.ok) { const j = await r.json().catch(() => ({})); throw new Error(j.error || r.statusText); }
    after();
  } catch (e) { $("#dbx-state", root).innerHTML = `<span class="bad">${esc(e.message)}</span>`; }
}
// Page ouverte sur le téléphone par le code QR de la télé (« …/#link=<id> ») : pas besoin d'associer le téléphone.
function linkPage() {
  if (!location.hash.startsWith("#link=")) return false;
  const id = decodeURIComponent(location.hash.slice(6));
  const box = document.createElement("div");
  box.className = "modal";
  box.innerHTML = `<div class="dialog"><div class="ed-head"><span class="dev-ico">${cloudIcon("dropbox")}</span><div><h2>${esc(T("Connecter %s", "Dropbox"))}</h2>
    <p class="hint">${T("L'appli n'aura accès qu'à son propre dossier, jamais à vos autres fichiers.")}</p></div></div><div id="lp-body">${SPIN}</div></div>`;
  document.body.appendChild(box);
  fetch(`/api/v2/cloud/link/info?id=${encodeURIComponent(id)}`).then((r) => r.json()).then((info) => {
    if (info.state !== "waiting_code" || !info.authorize) { $("#lp-body", box).innerHTML = `<p class="bad">${T("Lien expiré : recommencez depuis la télé.")}</p>`; return; }
    $("#lp-body", box).innerHTML = dropboxSteps(id, info.authorize);
    $("#dbx-ok", box).onclick = () => dropboxSend(id, box, () => { $("#lp-body", box).innerHTML = `<p class="ok">${T("C'est fait : la suite se passe sur la télé.")}</p>`; });
  }).catch(() => { $("#lp-body", box).innerHTML = `<p class="bad">${T("Console injoignable.")}</p>`; });
  return true;
}
// reconnect : l'identifiant d'un compte déjà là — à la fin, il garde ses réglages (seul le jeton change), par exemple
// quand l'appli a reçu un nouveau droit (Dropbox « sharing.write », 18/11).
async function driveLink(provider, reconnect) {
  const box = document.createElement("div");
  box.className = "modal";
  box.innerHTML = `<div class="dialog"><div class="ed-head"><span class="dev-ico">${cloudIcon(provider)}</span><div><h2>${esc(T("Connecter %s", DRIVE_NAME[provider]))}</h2>
    <p class="hint">${T("Rien à taper ici : la connexion se fait sur votre téléphone, chez le service.")}</p></div></div>
    <div id="dl-body">${SPIN}</div>
    <p class="hint">${T("L'appli n'aura accès qu'à son propre dossier, jamais à vos autres fichiers.")}</p>
    <div class="actions"><button class="secondary" id="dl-new">${T("Nouveau code")}</button><button class="secondary" id="dl-close">${T("Annuler")}</button></div></div>`;
  document.body.appendChild(box);
  let timer = 0, alive = true;
  const close = () => { alive = false; clearTimeout(timer); box.remove(); };
  $("#dl-close", box).onclick = close;
  const show = (html) => { $("#dl-body", box).innerHTML = html; };
  const start = async () => {
    clearTimeout(timer);
    show(SPIN);
    let l;
    try { l = await post("/cloud/link", { provider }); } catch (e) { show(`<p class="bad">${esc(T("Connexion impossible : %s", e.message))}</p>`); return; }
    if (provider === "dropbox") {  // sur cette page : le lien d'autorisation et le code à coller, sans code QR
      const info = await (await fetch(`/api/v2/cloud/link/info?id=${encodeURIComponent(l.id)}`)).json();
      show(dropboxSteps(l.id, info.authorize));
      $("#dbx-ok", box).onclick = () => dropboxSend(l.id, box, async () => {
        const s = await api(`/cloud/link?id=${encodeURIComponent(l.id)}`);
        if (s.state === "ok") { close(); reconnect ? finishReconnect(reconnect, l.id) : openDriveEditor("", provider, l.id, s); }
      });
      return;
    }
    show(`<div class="row-inline" style="gap:20px;align-items:center;flex-wrap:wrap"><div class="qr">${qrSvg(l.qr)}</div><div>
      <p>${T("1. Scannez le code avec votre téléphone, ou ouvrez :")} <a href="${esc(l.url)}" target="_blank" rel="noopener">${esc(l.url)}</a></p>
      <p>${T("2. Saisissez ce code :")} <b style="font-size:1.6em;letter-spacing:.1em">${esc(l.user_code)}</b></p>
      <p>${T("3. Connectez-vous (e-mail, mot de passe, code de validation…) et acceptez.")}</p>
      <p class="hint" id="dl-state">${SPIN}${T("En attente de votre accord…")}</p></div></div>`);
    const poll = async () => {
      if (!alive) return;
      let s = {};
      try { s = await api(`/cloud/link?id=${encodeURIComponent(l.id)}`); } catch (e) {}
      if (!alive) return;
      if (s.state === "ok") { close(); reconnect ? finishReconnect(reconnect, l.id) : openDriveEditor("", provider, l.id, s); return; }
      if (s.state === "denied") { $("#dl-state", box).innerHTML = `<span class="bad">${T("Refusé sur le téléphone : demandez un nouveau code.")}</span>`; return; }
      if (s.state === "expired") { $("#dl-state", box).innerHTML = `<span class="bad">${T("Code expiré : demandez un nouveau code.")}</span>`; return; }
      if (s.state === "error") { $("#dl-state", box).innerHTML = `<span class="bad">${esc(T("Connexion impossible : %s", s.error || ""))}</span>`; return; }
      timer = setTimeout(poll, 2000);
    };
    timer = setTimeout(poll, 2000);
  };
  $("#dl-new", box).onclick = start;
  start();
}
async function finishReconnect(id, link) {
  try { await post(`/remotes/${encodeURIComponent(id)}/update`, { reconnect: true, link }); toast(T("Compte reconnecté : rien d'autre ne change")); reloadRemotes(); }
  catch (e) { toast(T("Connexion impossible : %s", e.message)); }
}
// Réglage d'un compte Drive : nom, dossier, usage ; le compte vient de la connexion par code.
function openDriveEditor(id, provider, link, linked) {
  const r = state.remotes.find((x) => x.id === id), c = (r && r.config) || {};
  provider = (r && r.type) || provider;
  const account = (linked && linked.account) || c.bucket || "";
  const box = document.createElement("div");
  box.className = "modal";
  const place = linked && linked.total ? T("%s libres sur %s", size(linked.free), size(linked.total)) : "";
  box.innerHTML = `<div class="dialog"><div class="ed-head"><span class="dev-ico">${cloudIcon(provider)}</span><div><h2>${esc(DRIVE_NAME[provider])}</h2>
      <p class="hint">${T("Par Internet : plus lent qu'un NAS. Le service peut facturer le stockage et les téléchargements.")}</p></div></div>
    <label class="field-row">${T("Compte")}<input class="field" value="${esc(account)}" disabled title="${esc(T("Pour changer de compte : Oublier, puis reconnecter."))}"></label>
    <p class="hint">${T("Pour changer de compte : Oublier, puis reconnecter.")}${id ? ` <button class="secondary small" id="ed-reconnect">${T("Reconnecter le compte")}</button>` : ""}</p>
    ${place ? `<label class="field-row">${T("Place")}<input class="field" value="${esc(place)}" disabled></label>` : ""}
    <label class="field-row">${T("Nom")}<input class="field" id="dr-name" value="${esc(r ? r.name : DRIVE_NAME[provider])}"></label>
    <label class="field-row">${T("Dossier")}<span class="row-inline"><input class="field" id="dr-root" value="${esc(r ? (c.root || "/") : "/PBC Backup")}"><button class="secondary small" id="dr-browse">${T("Parcourir")}</button></span></label>
    <label class="field-row">${T("Utilisé pour")}<select id="dr-use"><option value="backups">${T("Sauvegardes seulement")}</option><option value="both" ${!r || !r.use ? "selected" : ""}>${T("Sauvegardes et Synchro")}</option><option value="sync" ${r && r.use === "sync" ? "selected" : ""}>${T("Synchro seulement")}</option></select></label>
    <div class="actions"><button class="primary" id="dr-save">${T("Enregistrer")}</button><button class="secondary" id="dr-test">${T("Tester la connexion")}</button>${id ? `<button class="danger" id="dr-forget">${T("Oublier")}</button>` : ""}<button class="secondary" id="dr-close">${T("Fermer sans enregistrer")}</button></div>
    <p class="hint" id="dr-status"></p></div>`;
  document.body.appendChild(box);
  const close = () => box.remove();
  const status = (html) => { $("#dr-status", box).innerHTML = html; };
  const busy = (on) => { $$("button", box).forEach((b) => { b.disabled = on && b.id !== "dr-close"; }); if (on) status(`${SPIN}${T("Connexion au service…")}`); };
  const body = () => ({ type: provider, id, link, name: $("#dr-name", box).value.trim(), root: $("#dr-root", box).value.trim() || "/", use: $("#dr-use", box).value });
  $("#dr-close", box).onclick = close;
  if ($("#ed-reconnect", box)) $("#ed-reconnect", box).onclick = () => { close(); driveLink(provider, id); };
  $("#dr-browse", box).onclick = () => openBrowser({ title: DRIVE_NAME[provider], start: "/", config: body(), pick: (p) => { $("#dr-root", box).value = p; } });
  $("#dr-test", box).onclick = async () => {
    busy(true);
    try { await post("/remotes/test-config", body()); busy(false); status(`<span class="ok">${T("Connexion réussie : vous pouvez enregistrer")}</span>`); }
    catch (e) { busy(false); status(`<span class="bad">${esc(e.message)}</span>`); }
  };
  $("#dr-save", box).onclick = async () => {
    busy(true);
    try {
      await post(id ? `/remotes/${encodeURIComponent(id)}/update` : "/remotes", body());
      toast(T("Appareil enregistré : connexion vérifiée")); close(); reloadRemotes();
    } catch (e) {
      busy(false);
      const taken = e.message.startsWith("sync_taken:") ? e.message.slice(11) : "";
      status(`<span class="bad">${esc(taken ? T("Ce dossier sert déjà à la synchro de « %s ». Choisissez un autre dossier, ou « Sauvegardes seulement ».", taken) : T("Connexion impossible : %s", e.message))}</span>`);
    }
  };
  let armed = false;
  if (id) $("#dr-forget", box).onclick = async () => {
    if (!armed) { armed = true; $("#dr-forget", box).textContent = T("Confirmer : oublier"); status(T("Appuyez encore pour oublier cet appareil (rien n'est effacé dessus).")); return; }
    try { await post(`/remotes/${encodeURIComponent(id)}/forget`); toast(T("Appareil oublié")); close(); reloadRemotes(); } catch (e) { status(`<span class="bad">${esc(e.message)}</span>`); }
  };
}
const S3_REGION = { aws: "eu-west-3", b2: "us-west-004", wasabi: "eu-central-1", r2: "auto", scaleway: "fr-par", ovh: "gra", c2: "eu-002", other: "" };
function openS3Editor(id, service) {
  const r = state.remotes.find((x) => x.id === id), c = (r && r.config) || {};
  service = c.service || service || "aws";
  const box = document.createElement("div");
  box.className = "modal";
  const field = (k, label, val, extra = "") => `<label class="field-row">${label}<input class="field" id="s3-${k}" value="${esc(val || "")}" autocomplete="off" ${extra}></label>`;
  const svcName = (k) => (S3_SERVICES().find((x) => x[0] === k) || [k, k])[1];
  box.innerHTML = `<div class="dialog"><div class="ed-head"><span class="dev-ico">${ICONS.cloud}</span><div>
      <h2 id="s3-title">${id ? T("Régler l'appareil") : esc(T("Ajouter un stockage %s", svcName(service)))}</h2>
      <p class="hint">${T("Les clés se créent sur le site du service (Amazon : IAM › Clés d'accès ; Backblaze : Application Keys).")}</p></div></div>
    ${field("name", T("Nom"), r ? r.name : "", `placeholder="${esc(T("Mes sauvegardes"))}"`)}
    <label class="field-row">${T("Service")}<select id="s3-service">${S3_SERVICES().map(([k, n]) => `<option value="${k}" ${service === k ? "selected" : ""}>${esc(n)}</option>`).join("")}</select></label>
    ${field("host", service === "r2" ? T("N° de compte") : T("Adresse du service"), S3_HOST_TYPED(c.service) ? c.host : "", 'placeholder="https://s3.example.com"')}
    ${field("region", T("Région"), c.region || S3_REGION[service])}
    ${field("bucket", T("Compartiment"), c.bucket)}
    ${field("user", T("Clé d'accès"), c.user && c.user !== "anonymous" ? c.user : "")}
    <label class="field-row">${T("Clé secrète")}<input class="field" id="s3-password" type="password" autocomplete="new-password" placeholder="${esc(id ? T("(inchangé)") : "")}"></label>
    ${field("root", T("Dossier"), c.root || "/")}
    <label class="field-row">${T("Utilisé pour")}<select id="s3-use"><option value="backups">${T("Sauvegardes seulement")}</option><option value="both" ${!r || !r.use ? "selected" : ""}>${T("Sauvegardes et Synchro")}</option><option value="sync" ${r && r.use === "sync" ? "selected" : ""}>${T("Synchro seulement")}</option></select></label>
    <p class="hint">${T("Par Internet : plus lent qu'un NAS. Le service peut facturer le stockage et les téléchargements.")}</p>
    <div class="actions"><button class="primary" id="s3-save">${T("Enregistrer")}</button><button class="secondary" id="s3-test">${T("Tester la connexion")}</button>${id ? `<button class="danger" id="s3-forget">${T("Oublier")}</button>` : ""}<button class="secondary" id="s3-close">${T("Fermer sans enregistrer")}</button></div>
    <p class="hint" id="s3-status"></p></div>`;
  document.body.appendChild(box);
  const close = () => box.remove();
  const status = (html) => { $("#s3-status", box).innerHTML = html; };
  const busy = (on) => { $$("button", box).forEach((b) => { b.disabled = on && b.id !== "s3-close"; }); if (on) status(`${SPIN}${T("Connexion au service…")}`); };
  const showHost = () => {
    const l = $("#s3-host", box).closest("label");
    l.style.display = S3_HOST_TYPED(service) ? "" : "none";
    l.firstChild.textContent = service === "r2" ? T("N° de compte") : T("Adresse du service");
    $("#s3-host", box).placeholder = service === "r2" ? "0123abcd…" : "https://s3.example.com";
  };
  showHost();
  $("#s3-service", box).onchange = () => {
    const before = service;
    service = $("#s3-service", box).value;
    if ($("#s3-region", box).value === S3_REGION[before]) $("#s3-region", box).value = S3_REGION[service];
    if (!id) $("#s3-title", box).textContent = T("Ajouter un stockage %s", svcName(service));
    showHost();
  };
  $("#s3-close", box).onclick = close;
  $("#s3-name", box).focus();
  const body = () => ({ type: "s3", id, service, name: $("#s3-name", box).value.trim(), host: S3_HOST_TYPED(service) ? $("#s3-host", box).value.trim() : "",
    region: $("#s3-region", box).value.trim(), bucket: $("#s3-bucket", box).value.trim(), user: $("#s3-user", box).value.trim(), password: $("#s3-password", box).value.trim(),
    root: $("#s3-root", box).value.trim() || "/", use: $("#s3-use", box).value });
  $("#s3-test", box).onclick = async () => {
    busy(true);
    try { await post("/remotes/test-config", body()); busy(false); status(`<span class="ok">${T("Connexion réussie : vous pouvez enregistrer")}</span>`); }
    catch (e) { busy(false); status(`<span class="bad">${esc(e.message)}</span>`); }
  };
  $("#s3-save", box).onclick = async () => {
    busy(true);
    try {
      await post(id ? `/remotes/${encodeURIComponent(id)}/update` : "/remotes", body());
      toast(T("Appareil enregistré : connexion vérifiée")); close(); reloadRemotes();
    } catch (e) {
      busy(false);
      const taken = e.message.startsWith("sync_taken:") ? e.message.slice(11) : "";
      status(`<span class="bad">${esc(taken ? T("Ce dossier sert déjà à la synchro de « %s ». Choisissez un autre dossier, ou « Sauvegardes seulement ».", taken) : T("Connexion impossible : %s", e.message))}</span>`);
    }
  };
  let armed = false;
  if (id) $("#s3-forget", box).onclick = async () => {
    if (!armed) { armed = true; $("#s3-forget", box).textContent = T("Confirmer : oublier"); status(T("Appuyez encore pour oublier cet appareil (rien n'est effacé dessus).")); return; }
    try { await post(`/remotes/${encodeURIComponent(id)}/forget`); toast(T("Appareil oublié")); close(); reloadRemotes(); } catch (e) { status(`<span class="bad">${esc(e.message)}</span>`); }
  };
}
// Lien de partage reçu (MEGA pour l'instant) : collé ici, vérifié, gardé quelques jours en lecture seule. Le lien porte
// sa clé : il reste sur la console et n'est jamais réaffiché.
const SHARE_DAYS = () => [[1, T("1 jour")], [7, T("7 jours")], [30, T("30 jours")], [0, T("Jusqu'à ce que je l'enlève")]];
function openShareEditor() {
  const box = document.createElement("div");
  box.className = "modal";
  box.innerHTML = `<div class="dialog"><div class="ed-head"><span class="dev-ico">${ICONS.cloud}</span><div>
      <h2>${T("Ajouter un lien de partage")}</h2>
      <p class="hint">${T("Un lien reçu de quelqu'un devient un endroit en lecture seule : Transferts, Fichiers et Sauvegardes s'en servent comme d'un disque. Rien n'y est jamais écrit.")}</p></div></div>
    <label class="field-row">${T("Lien")}<textarea class="field" id="sh-url" rows="3" autocomplete="off" spellcheck="false" placeholder="https://mega.nz/folder/…  ·  drive.google.com  ·  dropbox.com  ·  1drv.ms"></textarea></label>
    <label class="field-row">${T("Nom")}<input class="field" id="sh-name" autocomplete="off" placeholder="${esc(T("(le nom du dossier partagé)"))}"></label>
    <label class="field-row">${T("Garder")}<select id="sh-days">${SHARE_DAYS().map(([d, n]) => `<option value="${d}" ${d === 7 ? "selected" : ""}>${esc(n)}</option>`).join("")}</select></label>
    <p class="hint" id="sh-status"></p>
    <div class="actions"><button class="primary" id="sh-add">${T("Ajouter")}</button><button class="secondary" id="sh-test">${T("Vérifier le lien")}</button><button class="secondary" id="sh-close">${T("Fermer sans enregistrer")}</button></div></div>`;
  document.body.appendChild(box);
  const close = () => box.remove();
  const status = (html) => { $("#sh-status", box).innerHTML = html; };
  const busy = (on) => { $$("button", box).forEach((b) => { b.disabled = on && b.id !== "sh-close"; }); if (on) status(`${SPIN}${T("Lecture du lien…")}`); };
  $("#sh-close", box).onclick = close;
  const url = () => $("#sh-url", box).value.trim();
  const found = (j) => T("%s · %s · %d fichier(s), %d dossier(s), %s", SHARE_SVC[j.service] || j.service, j.kind === "file" ? T("fichier") : T("dossier"), j.files || 0, j.dirs || 0, size(j.bytes || 0));
  $("#sh-test", box).onclick = async () => {
    if (!url()) { status(`<span class="bad">${T("Collez d'abord le lien")}</span>`); return; }
    busy(true);
    try { const j = await post("/shares/probe", { url: url() }); busy(false); status(`<span class="ok">${esc(found(j))}</span>`); if (!$("#sh-name", box).value.trim() && j.name) $("#sh-name", box).value = j.name; }
    catch (e) { busy(false); status(`<span class="bad">${esc(e.message)}</span>`); }
  };
  $("#sh-add", box).onclick = async () => {
    if (!url()) { status(`<span class="bad">${T("Collez d'abord le lien")}</span>`); return; }
    busy(true);
    try { await post("/remotes", { type: "share", url: url(), name: $("#sh-name", box).value.trim(), days: +$("#sh-days", box).value }); toast(T("Partage ajouté : lecture seule")); close(); reloadRemotes(); }
    catch (e) { busy(false); status(`<span class="bad">${esc(e.message)}</span>`); }
  };
  setTimeout(() => $("#sh-url", box).focus(), 50);
}
async function shareKeep(id) {
  const r = state.remotes.find((x) => x.id === id);
  if (!r) return;
  window.__shDays = -1;
  const ok = await ask(T("Garder « %s »", r.name), `<p class="hint">${esc(T("À partir d'aujourd'hui."))}</p><div class="actions" style="flex-direction:column;align-items:stretch">${SHARE_DAYS().map(([d, n]) => `<button class="secondary" onclick="window.__shDays=${d};this.closest('.modal').querySelector('.primary').click()">${esc(n)}</button>`).join("")}</div>`, T("Fermer"));
  if (!ok || window.__shDays < 0) return;
  try { await post(`/remotes/${encodeURIComponent(id)}/update`, { type: "share", name: r.name, days: window.__shDays }); toast(T("C'est noté")); reloadRemotes(); } catch (e) { toast(e.message); }
}
async function shareDrop(id, name) {
  if (!(await ask(T("Retirer « %s » ?", name), `<p>${esc(T("Le lien est oublié par la console. Rien n'est effacé chez la personne qui partage, ni chez vous."))}</p>`, T("Retirer")))) return;
  try { await post(`/remotes/${encodeURIComponent(id)}/forget`); toast(T("Partage retiré")); reloadRemotes(); } catch (e) { toast(e.message); }
}
// MEGA : e-mail et mot de passe du compte (gardés sur la console ; le mot de passe n'est jamais réaffiché).
function openMegaEditor(id) {
  const r = state.remotes.find((x) => x.id === id), c = (r && r.config) || {};
  const box = document.createElement("div");
  box.className = "modal";
  const field = (k, label, val, extra = "") => `<label class="field-row">${label}<input class="field" id="mg-${k}" value="${esc(val || "")}" autocomplete="off" ${extra}></label>`;
  box.innerHTML = `<div class="dialog"><div class="ed-head"><span class="dev-ico">${ICONS.cloud}</span><div>
      <h2>${id ? T("Régler l'appareil") : T("Ajouter un compte MEGA")}</h2>
      <p class="hint">${T("Tout est chiffré sur la console avant l'envoi : MEGA ne voit jamais le contenu.")}</p></div></div>
    ${field("name", T("Nom"), r ? r.name : "MEGA")}
    ${field("user", T("E-mail"), c.user && c.user !== "anonymous" ? c.user : "", 'type="email" autocomplete="username"')}
    <label class="field-row">${T("Mot de passe")}<input class="field" id="mg-password" type="password" autocomplete="new-password" placeholder="${esc(id ? T("(inchangé)") : "")}"></label>
    ${field("root", T("Dossier"), c.root || "/")}
    <label class="field-row">${T("Utilisé pour")}<select id="mg-use"><option value="backups" ${r && r.use === "backups" ? "selected" : ""}>${T("Sauvegardes seulement")}</option><option value="both" ${!r || !r.use || r.use === "both" ? "selected" : ""}>${T("Sauvegardes et Synchro")}</option><option value="sync" ${r && r.use === "sync" ? "selected" : ""}>${T("Synchro seulement")}</option></select></label>
    <p class="hint">${T("Par Internet : plus lent qu'un NAS. Le service peut facturer le stockage et les téléchargements.")}</p>
    <div class="actions"><button class="primary" id="mg-save">${T("Enregistrer")}</button><button class="secondary" id="mg-test">${T("Tester la connexion")}</button>${id ? `<button class="danger" id="mg-forget">${T("Oublier")}</button>` : ""}<button class="secondary" id="mg-close">${T("Fermer sans enregistrer")}</button></div>
    <p class="hint" id="mg-status"></p></div>`;
  document.body.appendChild(box);
  const close = () => box.remove();
  const status = (html) => { $("#mg-status", box).innerHTML = html; };
  const busy = (on) => { $$("button", box).forEach((b) => { b.disabled = on && b.id !== "mg-close"; }); if (on) status(`${SPIN}${T("Connexion au service…")}`); };
  $("#mg-close", box).onclick = close;
  const body = () => ({ type: "mega", id, name: $("#mg-name", box).value.trim() || "MEGA", user: $("#mg-user", box).value.trim(), password: $("#mg-password", box).value,
    root: $("#mg-root", box).value.trim() || "/", use: $("#mg-use", box).value });
  $("#mg-test", box).onclick = async () => {
    busy(true);
    try { await post("/remotes/test-config", body()); busy(false); status(`<span class="ok">${T("Connexion réussie : vous pouvez enregistrer")}</span>`); }
    catch (e) { busy(false); status(`<span class="bad">${esc(e.message)}</span>`); }
  };
  $("#mg-save", box).onclick = async () => {
    busy(true);
    try { await post(id ? `/remotes/${encodeURIComponent(id)}/update` : "/remotes", body()); toast(T("Appareil enregistré : connexion vérifiée")); close(); reloadRemotes(); }
    catch (e) { busy(false); status(`<span class="bad">${esc(T("Connexion impossible : %s", e.message))}</span>`); }
  };
  let armed = false;
  if (id) $("#mg-forget", box).onclick = async () => {
    if (!armed) { armed = true; $("#mg-forget", box).textContent = T("Confirmer : oublier"); status(T("Appuyez encore pour oublier cet appareil (rien n'est effacé dessus).")); return; }
    try { await post(`/remotes/${encodeURIComponent(id)}/forget`); toast(T("Appareil oublié")); close(); reloadRemotes(); } catch (e) { status(`<span class="bad">${esc(e.message)}</span>`); }
  };
}
// Une autre PS5 (liaison entre consoles, docs/PROTOCOLE-link.md) : même menu que la télé.
const REPAIR_TEXTS = [N_("Rejumeler %s (remise à zéro)…"), N_("%s — ancienne fiche (remise à zéro)")];  // mêmes libellés à la télé
async function otherPs5() {
  let peers = [];
  try { peers = await api("/link/peers"); } catch (e) { toast(e.message); return; }
  const rows = peers.filter((p) => p.paired || p.online).map((p) => `<div class="row"><div class="grow"><div class="t">${esc(p.name || p.host)}</div>
      <div class="d">${esc(p.host)} · ${esc(p.app)} ${esc(p.version)} · ${p.replaced_by ? T("ancienne fiche : cette console est revenue avec une nouvelle identité (remise à zéro)") : p.replaces ? T("remise à zéro : à rejumeler une fois (l'ancienne fiche partira toute seule)") : p.paired ? (p.online ? T("jumelée ✓, en ligne") : T("jumelée ✓, hors ligne")) : T("vue sur le réseau")}</div></div>
      <span class="vbtns">${p.replaces ? `<button class="primary small" data-lk-pair="${esc(p.host)}">${T("Rejumeler…")}</button>` : p.paired ? `<button class="secondary small" data-lk-disks="${esc(p.instance)}">${T("Ses disques")}</button><button class="secondary small" data-lk-forget="${esc(p.instance)}" data-name="${esc(p.name || p.host)}">${T("Oublier cette console…")}</button>`
        : `<button class="small" data-lk-pair="${esc(p.host)}">${T("Jumeler…")}</button>`}</span></div>`).join("");
  const box = document.createElement("div");
  box.className = "modal";
  box.innerHTML = `<div class="dialog wide"><h2>${T("Une autre PS5")}</h2>
    <ol class="hint lk-steps"><li>${T("1. Installez Backup Center sur les deux PS5, sur le même réseau.")}</li><li>${T("2. Sur l'une, choisissez l'autre PS5 dans cette liste.")}</li>
      <li>${T("3. Tapez le code affiché sur la télé de l'autre PS5. C'est tout : le lien marche dans les deux sens.")}</li><li>${T("Ensuite : Sauvegardes › un jeu › Actions › « Envoyer à … ».")}</li></ol>
    <p class="hint">${T("Le code de cette console s'affiche sur sa télé : Appareils › PlayStation 5. Sur l'autre PS5, saisissez-le pour jumeler.")}</p>
    <div class="list">${rows || `<p class="hint">${T("Aucune autre PS5 vue sur le réseau pour l'instant.")}</p>`}</div>
    <h4>${T("Par adresse IP")}</h4>
    <div class="lk-row"><input id="lk-ip" placeholder="192.168.1.20"><input id="lk-code" placeholder="${esc(T("Code à 6 chiffres"))}" maxlength="7"><button class="primary" id="lk-go">${T("Jumeler")}</button></div>
    <div class="actions"><button class="secondary" id="lk-close">${T("Fermer")}</button></div></div>`;
  document.body.appendChild(box);
  const close = () => box.remove();
  box.querySelector("#lk-close").onclick = close;
  const pair = async (host, code) => {
    code = String(code || "").replace(/\D/g, "");
    if (!host || code.length !== 6) { toast(T("Le code a 6 chiffres")); return; }
    toast(T("Jumelage avec %s…", host));  // comme la télé : un retour pendant la demande
    const go = box.querySelector("#lk-go"); if (go) go.disabled = true;
    try { await post("/link/pair", { host, port: 52370, code }); toast(T("%s est jumelée", host)); close(); otherPs5(); } catch (e) { toast(e.message); } finally { if (go) go.disabled = false; }
  };
  box.querySelector("#lk-go").onclick = () => pair(box.querySelector("#lk-ip").value.trim(), box.querySelector("#lk-code").value);
  box.querySelectorAll("[data-lk-pair]").forEach((b) => b.onclick = () => { box.querySelector("#lk-ip").value = b.dataset.lkPair; box.querySelector("#lk-code").focus(); });
  box.querySelectorAll("[data-lk-forget]").forEach((b) => b.onclick = async () => { if (!(await ask(T("Défaire le lien avec %s ?", b.dataset.name), `<p class="hint">${esc(T("Les deux PS5 ne se verront plus. Rien n'est effacé : vous pourrez les jumeler de nouveau."))}</p>`, T("Défaire le lien")))) return; try { await post("/link/forget", { instance: b.dataset.lkForget }); toast(T("%s n'est plus jumelée", b.dataset.name)); close(); otherPs5(); } catch (e) { toast(e.message); } });
  box.querySelectorAll("[data-lk-disks]").forEach((b) => b.onclick = async () => {
    try {
      const pl = await api(`/link/peer?instance=${encodeURIComponent(b.dataset.lkDisks)}&what=places`);
      toast(pl.filter((p) => p.type === "usb" || p.type === "internal").map((p) => `${p.label} : ${T("%s libres", size(p.free))}`).join(" · "));
    } catch (e) { toast(e.message); }
  });
}
// PS5 à distance : liaison par Internet (docs/PROTOCOLE-link.md §11) — mêmes réglages et actions que la télé.
const WAN_TEXTS = [  // textes du test de connexion (envoyés par le moteur, traduits ici)
  N_("Liaison par Internet désactivée ici"), N_("Appareils › PS5 à distance : activez-la pour que l'autre PS5 puisse vous joindre."),
  N_("Écoute impossible sur le port %s"), N_("Un autre programme utilise ce port : choisissez-en un autre dans Appareils › PS5 à distance."),
  N_("Liaison par Internet active ici (port %s)"), N_("Adresse de « %s » inconnue"), N_("Elle n'a pas d'adresse joignable (LTE, Starlink…) : c'est elle qui appelle cette PS5."),
  N_("Port %s fermé ou injoignable chez « %s » (%s)"),
  N_("Il faut une redirection du port %s (TCP) vers sa PS5 dans son routeur ou son pare-feu (Fortinet : « Virtual IP »), ou que son adresse soit la bonne."),
  N_("« %s » répond : %s, %s ms"), N_("Canal chiffré refusé par « %s »"), N_("Le jumelage n'est plus reconnu là-bas : oubliez-la et invitez-la de nouveau."),
  N_("Canal chiffré établi avec « %s »"), N_("Cette PS5 est joignable depuis Internet (%s:%s)"), N_("Cette PS5 n'est pas joignable depuis Internet (%s)"),
  N_("Pas grave : elle garde une connexion ouverte vers « %s », qui s'en sert pour l'appeler."), N_("Pas de réponse dans le canal chiffré"),
  N_("« %s » garde une connexion ouverte vers cette PS5"), N_("Cette PS5 garde une connexion ouverte vers « %s »"), N_("Aucun chemin vers « %s »"),
  N_("Il faut qu'au moins une des deux PS5 soit joignable depuis Internet (redirection de port)."),
];
void WAN_TEXTS;
// C29a : la box (comme la télé) : port ouvert tout seul par UPnP / NAT-PMP, ou ce qui bloque et quoi faire.
function wanBoxHtml(w) {
  const b = w.box || {}, v = b.verdict;
  const line = v === "open" ? T("Box « %s » : port ouvert tout seul, rien à régler.", b.box || "")
    : v === "double_nat" ? T("Une autre box est devant la vôtre : ouvrez le port sur la première, ou mettez votre box en mode bridge.")
    : v === "cgnat" ? T("Votre opérateur partage votre adresse : personne ne peut entrer chez vous. L'autre PS5 doit être joignable, ou passez par Tailscale.")
    : v === "refused" ? T("La box refuse d'ouvrir le port (%s) : activez UPnP sur la box, ou redirigez le port à la main.", T(b.error || ""))
    : v === "no_box" ? T("Aucune box n'a répondu (UPnP coupé ?) : activez-le sur la box, ou redirigez le port à la main.") : "";
  return `<label class="radio"><input type="checkbox" id="wan-upnp" ${w.upnp !== false ? "checked" : ""}><span class="grow"><b>${T("Ouvrir le port sur la box tout seul")}</b>
    ${line ? `<br><span class="hint ${v === "open" ? "ok" : ""}">${esc(line)}</span>` : ""}${b.ipv6 ? `<br><span class="hint">${T("IPv6 : cette PS5 a aussi une adresse publique.")}</span>` : ""}</span>
    ${line && v !== "open" ? `<button class="secondary small" id="wan-box-retry">${T("Réessayer")}</button>` : ""}</label>`;
}
async function remotePs5() {
  let w, peers = [];
  try { [w, peers] = await Promise.all([api("/wan"), api("/link/peers")]); } catch (e) { toast(e.message); return; }
  const box = document.createElement("div");
  box.className = "modal";
  const remote = peers.filter((p) => p.remote && p.paired);
  box.innerHTML = `<div class="dialog wide"><h2>${T("PS5 à distance")}</h2>
    <p class="hint">${esc(w.enabled ? T("Une PS5 jumelée par Internet : ses disques, ses parties, envoyer un jeu ou une sauvegarde, la synchro et les mises à jour, comme avec une PS5 du salon. Tout est chiffré.")
                                    : T("Désactivée : rien n'écoute sur Internet. Activez-la sur les deux PS5 pour en jumeler une à distance."))}</p>
    <ol class="hint lk-steps"><li>${T("1. Activez la liaison par Internet sur les deux PS5.")}</li><li>${T("2. Il suffit qu'UNE des deux soit joignable : redirigez son port (TCP) vers elle dans le routeur ou le pare-feu.")}</li>
      <li>${T("3. Sur celle-là, « Créer une invitation » ; donnez le code à l'autre personne.")}</li><li>${T("4. Sur l'autre PS5 : « J'ai un code d'invitation ». Ensuite, c'est une PS5 jumelée comme les autres.")}</li></ol>
    <label class="radio"><input type="checkbox" id="wan-on" ${w.enabled ? "checked" : ""}><span class="grow"><b>${T("Liaison par Internet")}</b><br><span class="hint">${esc(w.enabled ? (w.listening ? T("Liaison par Internet active ici (port %s)", String(w.port)) : w.error || "") : T("Liaison par Internet : désactivée"))}</span></span></label>
    <div class="lk-row"><label class="field-row">${T("Port")}<input class="field" id="wan-port" value="${esc(String(w.port))}" inputmode="numeric"></label>
      <label class="field-row">${T("Adresse publique")}<input class="field" id="wan-host" value="${esc(w.public_host || "")}" placeholder="${esc(w.observed_ip || "maison.exemple.net")}"></label>
      <button class="secondary small" id="wan-detect">${T("Détecter l'adresse publique")}</button><button class="secondary small" id="wan-save">${T("Enregistrer")}</button></div>
    ${w.observed_ip ? `<p class="hint">${esc(T("Vue par l'autre PS5 : %s", w.observed_ip))}</p>` : ""}
    ${w.enabled ? wanBoxHtml(w) : ""}
    <h4>${T("Inviter une PS5 à distance")}</h4>
    <div class="lk-row"><button class="primary" id="wan-invite" ${w.enabled ? "" : "disabled"}>${T("Créer une invitation…")}</button><span id="wan-code" class="hint"></span></div>
    <h4>${T("J'ai un code d'invitation…")}</h4>
    <div class="lk-row"><input class="field" id="wan-join-code" placeholder="PBC-…"><button class="primary" id="wan-join" ${w.enabled ? "" : "disabled"}>${T("Rejoindre")}</button></div>
    ${remote.length ? `<h4>${T("Jumelées à distance")}</h4><div class="list">${remote.map((p) => `<div class="row"><div class="grow"><div class="t">${esc(p.name || p.host)}</div><div class="d">${esc(wanWhere(p))} · ${p.online ? T("En ligne") : T("Hors ligne")}</div></div><span class="vbtns"><button class="secondary small" data-wt="${esc(p.instance)}" data-name="${esc(p.name || p.host)}">${T("Tester la connexion")}</button></span></div>`).join("")}</div>` : ""}
    <div class="actions"><button class="secondary" id="wan-close">${T("Fermer")}</button></div></div>`;
  document.body.appendChild(box);
  const close = () => box.remove();
  const $b = (q) => box.querySelector(q);
  $b("#wan-close").onclick = close;
  const save = async (extra) => {
    const port = parseInt($b("#wan-port").value, 10);
    if (!(port >= 1024 && port <= 65535)) { toast(T("Port invalide")); return false; }
    try { state.settings = await post("/settings", { wan_enabled: $b("#wan-on").checked, wan_port: port, wan_public_host: $b("#wan-host").value.trim(), ...(extra || {}) }); return true; } catch (e) { toast(e.message); return false; }
  };
  $b("#wan-on").onchange = async () => { if (await save()) { toast($b("#wan-on").checked ? T("Liaison par Internet activée") : T("Liaison par Internet désactivée")); close(); remotePs5(); } };
  $b("#wan-save").onclick = async () => { if (await save()) { toast(T("Réglage enregistré")); close(); remotePs5(); } };
  if ($b("#wan-box-retry")) $b("#wan-box-retry").onclick = async () => { try { await post("/wan/box/retry", {}); toast(T("Nouvel essai avec la box…")); setTimeout(() => { close(); remotePs5(); }, 4000); } catch (e) { toast(e.message); } };
  if ($b("#wan-upnp")) $b("#wan-upnp").onchange = async () => { if (await save({ wan_upnp: $b("#wan-upnp").checked })) { toast(T("Réglage enregistré")); close(); remotePs5(); } };
  $b("#wan-detect").onclick = async () => { try { const r = await post("/wan/detect-ip", {}); $b("#wan-host").value = r.ip; toast(T("Adresse publique : %s", r.ip)); } catch (e) { toast(e.message); } };
  $b("#wan-invite").onclick = async () => {
    if (!(await save())) return;
    try {
      const r = await post("/wan/invite", {});
      $b("#wan-code").innerHTML = `<b class="mono">${esc(r.code)}</b> <button class="secondary small" id="wan-copy">${T("Copier")}</button><br>${esc(T("Donnez ce code à la personne qui a l'autre PS5 (message, téléphone ; il se copie depuis le web). À usage unique, valable 24 h. Il mène à %s, port %s : ce port doit être redirigé vers cette PS5.", r.host, String(r.port)))}`;
      $b("#wan-copy").onclick = async () => { try { await navigator.clipboard.writeText(r.code); toast(T("Code copié")); } catch (e) { toast(r.code); } };
    } catch (e) { toast(e.message); }
  };
  $b("#wan-join").onclick = async () => {
    const code = $b("#wan-join-code").value.trim();
    if (!code) return;
    toast(T("Connexion à l'autre PS5…"));
    try { const r = await post("/wan/join", { code }); toast(T("%s est jumelée par Internet", r.name)); close(); state.devicesAt = 0; render(); } catch (e) { toast(e.message); }
  };
  box.querySelectorAll("[data-wt]").forEach((b) => b.onclick = () => wanTest(b.dataset.wt, b.dataset.name));
}
function wanFill(key, args) { let i = 0; return T(key).replace(/%s/g, () => String((args || [])[i++] ?? "")); }
async function wanTest(inst, name) {
  toast(T("Test de la connexion avec %s…", name));
  let r;
  try { r = await post("/wan/test", { instance: inst }); } catch (e) { toast(e.message); return; }
  const icon = { ok: "✓", bad: "✕", warn: "!" };
  const html = `<div class="list">${(r.steps || []).map((st) => `<div class="row"><div class="grow"><div class="t"><span class="${st.state === "ok" ? "ok" : st.state === "bad" ? "bad" : "warn"}">${icon[st.state] || "·"}</span> ${esc(wanFill(st.key, st.args))}</div>${st.detail_key ? `<div class="d">${esc(wanFill(st.detail_key, st.detail_args))}</div>` : ""}</div></div>`).join("")}</div>`;
  await ask(r.ok ? T("Connexion avec %s : OK", name) : T("Connexion avec %s : à corriger", name), html, T("Fermer"), null);
}
async function reloadRemotes() { try { state.remotes = await api("/remotes"); } catch (e) {} refresh(true); }

// Réglages d'un appareil réseau (Switch ou FTP / NAS) : mêmes champs et mêmes actions que sur la télé.
const PORTS = { ftp: "21", smb: "445", webdav: "5006", sftp: "22", nfs: "2049" };
const titleFor = (type) => type === "smb" ? T("Ajouter un partage SMB") : type === "webdav" ? T("Ajouter un NAS en WebDAV") : type === "sftp" ? T("Ajouter un NAS en SFTP") : type === "nfs" ? T("Ajouter un NAS en NFS") : T("Ajouter un serveur FTP");
function openEditor(id, type, preset) {
  type = type || "ftp";
  const r = state.remotes.find((x) => x.id === id), c = (r && r.config) || {};
  if (r && r.type === "s3") { openS3Editor(id); return; }
  if (r && r.type === "mega") { openMegaEditor(id); return; }
  if (r && r.type === "share") { shareKeep(id); return; }
  if (r && (r.type === "gdrive" || r.type === "onedrive" || r.type === "dropbox")) { openDriveEditor(id); return; }  // stockage S3 : son propre formulaire
  if (r && (r.type === "smb" || r.type === "webdav" || r.type === "sftp" || r.type === "nfs")) type = r.type;
  const sw = type === "switch";
  let swProto = c.proto === "smb" ? "smb" : "ftp";  // Switch : FTP (ftpd, sphaira) ou SMB
  const v = preset ? { name: preset.name, host: preset.host, port: preset.port, user: "", root: preset.root, layout: "pbc" } : { name: r ? r.name : "", host: c.host || "", port: c.port ? String(c.port) : sw ? "5000" : "21", user: r ? c.user || "" : sw ? "anonymous" : "", root: c.root || "/", layout: c.layout === "platform" ? "platform" : "pbc" };
  const box = document.createElement("div");
  box.className = "modal";
  const field = (k, label, val, extra = "") => `<label class="field-row">${label}<input class="field" id="ed-${k}" value="${esc(val)}" ${extra}></label>`;
  box.innerHTML = `<div class="dialog"><div class="ed-head"><span class="dev-ico">${sw ? ICONS.switch : ICONS.nas}</span><div>
      <h2 id="ed-title">${id ? T("Régler l'appareil") : sw ? T("Ajouter une Switch") : titleFor(type)}</h2>
      <p class="hint">${sw ? T("Sur la Switch : ftpd ouvert (FTP), ou un serveur SMB ; l'adresse s'affiche sur son écran.") : T("Adresse, port et compte du serveur (NAS, PC…).")}</p></div></div>
    ${sw ? `<label class="field-row">${T("Protocole")}<select id="ed-proto"><option value="ftp" ${swProto !== "smb" ? "selected" : ""}>FTP (ftpd, sphaira…)</option><option value="smb" ${swProto === "smb" ? "selected" : ""}>SMB</option></select></label>` : `<label class="field-row">${T("Protocole")}<select id="ed-proto"><option value="ftp" ${type === "ftp" ? "selected" : ""}>FTP / FTPS</option><option value="smb" ${type === "smb" ? "selected" : ""}>SMB (Windows, Synology, QNAP…)</option><option value="webdav" ${type === "webdav" ? "selected" : ""}>WebDAV (Synology, QNAP, Nextcloud…)</option><option value="sftp" ${type === "sftp" ? "selected" : ""}>SFTP (SSH)</option><option value="nfs" ${type === "nfs" ? "selected" : ""}>NFS</option></select></label>`}
    ${field("name", T("Nom"), v.name, `placeholder="${sw ? esc(T("Switch du salon")) : "NAS"}"`)}
    ${field("host", T("Adresse IP"), v.host, 'placeholder="192.168.1.20" inputmode="decimal"')}
    ${field("port", T("Port"), v.port, 'inputmode="numeric"')}
    ${field("user", T("Utilisateur"), v.user, 'autocomplete="off"')}
    <label class="field-row">${T("Mot de passe")}<input class="field" id="ed-password" type="password" autocomplete="new-password" placeholder="${esc(id ? T("(inchangé)") : T("(aucun)"))}"></label>
    <label class="field-row">${T("Dossier")}<span class="row-inline"><input class="field" id="ed-root" value="${esc(v.root)}"><button class="secondary small" id="ed-browse" type="button">${T("Parcourir…")}</button></span></label>
    ${sw ? "" : `<label class="field-row">${T("Chiffrement (FTPS)")}<select id="ed-tls">${[["auto", T("Automatique (FTPS si le serveur le propose)")], ["on", T("Toujours (FTPS obligatoire)")], ["off", T("Jamais (FTP simple)")]].map(([k, l]) => `<option value="${k}" ${(c.tls || "auto") === k ? "selected" : ""}>${l}</option>`).join("")}</select></label>`}
    ${sw ? "" : `<label class="field-row">${T("Utilisé pour")}<select id="ed-use"><option value="both">${T("Sauvegardes et Synchro")}</option><option value="backups" ${r && r.use === "backups" ? "selected" : ""}>${T("Sauvegardes seulement")}</option><option value="sync" ${r && r.use === "sync" ? "selected" : ""}>${T("Synchro seulement")}</option></select></label>`}
    ${sw ? "" : `<label class="field-row">${T("Rangement")}<select id="ed-layout"><option value="pbc" ${v.layout === "pbc" ? "selected" : ""}>${T("Dossier PBC Backup")}</option><option value="platform" ${v.layout === "platform" ? "selected" : ""}>${T("Par plateforme (PS5 backup…)")}</option></select></label>`}
    <div class="actions"><button class="primary" id="ed-save">${T("Enregistrer")}</button><button class="secondary" id="ed-test">${T("Tester la connexion")}</button>${id ? `<button class="secondary" id="ed-adopt" title="${esc(T("Déplace « PS5 backup », « Switch backup »… de la racine dans « PBC Backup » (renommage, rien n'est copié ni effacé)"))}">${T("Ranger sous PBC Backup")}</button>` : ""}${id ? `<button class="danger" id="ed-forget">${T("Oublier")}</button>` : ""}<button class="secondary" id="ed-close">${T("Fermer sans enregistrer")}</button></div>
    <p class="hint" id="ed-status">${T("1. Saisissez l'adresse et le compte · 2. Parcourir… pour choisir le dossier · 3. Enregistrer (la connexion et l'écriture sont testées).")}</p></div>`;
  document.body.appendChild(box);
  const close = () => box.remove();
  const status = (html) => { $("#ed-status", box).innerHTML = html; };
  const busy = (on) => { $$("button", box).forEach((b) => { b.disabled = on && b.id !== "ed-close"; }); if (on) status(`${SPIN}${T("Connexion à l'appareil…")}`); };
  $("#ed-close", box).onclick = close;
  $("#ed-name", box).focus();
  if (preset && preset.hint) status(esc(preset.hint));  // service proposé par son nom : ce qu'il faut saisir
  if ($("#ed-proto", box)) $("#ed-proto", box).onchange = () => {  // FTP ↔ SMB : le port suit, le chiffrement FTPS ne sert qu'au FTP
    const p = $("#ed-port", box);
    if (sw) {  // une Switch reste une Switch : seul le protocole change (le port suit : 5000 ↔ 445)
      swProto = $("#ed-proto", box).value;
      if (p.value === (swProto === "smb" ? "5000" : "445")) p.value = swProto === "smb" ? "445" : "5000";
      if (swProto === "smb") status(T("SMB : le premier dossier est le partage (ex. /Partage/Sauvegardes)."));
      return;
    }
    const before = type;
    type = $("#ed-proto", box).value;
    if (p.value === PORTS[before]) p.value = PORTS[type];  // FTP 21, SMB 445, WebDAV 5006
    if ($("#ed-tls", box)) $("#ed-tls", box).closest("label").style.display = type === "ftp" ? "" : "none";
    if (!id) $("#ed-title", box).textContent = titleFor(type);
    if (type === "smb") status(T("SMB : le premier dossier est le partage (ex. /Partage/Sauvegardes)."));
    if (type === "webdav") status(T("WebDAV : activez « WebDAV Server » sur le NAS (Synology : port 5006 en https)."));
    if (type === "sftp") status(T("SFTP : activez SSH / SFTP sur le NAS. Mot de passe, ou clé privée collée à la place."));
    if (type === "nfs") status(T("NFS : pas de mot de passe ; autorisez l'adresse de la PS5 dans les règles NFS du NAS. Dossier : chemin complet (ex. /volume1/Jeux)."));
  };
  if (type !== "ftp" && $("#ed-tls", box)) $("#ed-tls", box).closest("label").style.display = "none";
  // Parcourir : connexion avec les réglages saisis (mot de passe gardé sur la console s'il n'est pas redonné),
  // pour choisir le dossier sans le taper — même avant d'enregistrer.
  $("#ed-browse", box).onclick = () => {
    const host = $("#ed-host", box).value.trim();
    if (!host) { status(T("Saisissez d'abord l'adresse IP.")); return; }
    const config = { type, id, host, port: parseInt($("#ed-port", box).value, 10) || 0, user: $("#ed-user", box).value.trim(), password: $("#ed-password", box).value,
      tls: $("#ed-tls", box) ? $("#ed-tls", box).value : "auto", proto: sw ? swProto : undefined };
    openBrowser({ title: $("#ed-name", box).value.trim() || host, start: $("#ed-root", box).value || "/", config, pick: (p) => { $("#ed-root", box).value = p; status(T("Dossier choisi : Enregistrer pour le garder.")); } });
  };
  const formConfig = () => ({ type, id, host: $("#ed-host", box).value.trim(), port: parseInt($("#ed-port", box).value, 10) || 0, user: $("#ed-user", box).value,
    password: $("#ed-password", box).value, root: $("#ed-root", box).value.trim() || "/", layout: sw ? "pbc" : $("#ed-layout", box).value, tls: sw ? (c.tls || "auto") : $("#ed-tls", box).value, proto: sw ? swProto : undefined });
  // Tester : connexion + écriture d'un témoin dans le dossier choisi, avec ce qui est saisi. Rien n'est gardé.
  $("#ed-test", box).onclick = async () => {
    const cfg = formConfig();
    if (!cfg.host) { status(`<span class="bad">${T("Indiquez l'adresse IP de l'appareil.")}</span>`); return; }
    busy(true);
    try { await post("/remotes/test-config", cfg); busy(false); status(`<span class="ok">${sw ? T("Connexion réussie") : esc(T("Connexion réussie : écriture possible dans « %s »", cfg.root))}</span>`); }
    catch (e) { busy(false); status(`<span class="bad">${esc(e.message)}</span>`); }
  };
  $("#ed-save", box).onclick = async () => {
    const body = { type, name: $("#ed-name", box).value.trim(), host: $("#ed-host", box).value.trim(), port: parseInt($("#ed-port", box).value, 10) || 0,
      user: $("#ed-user", box).value, password: $("#ed-password", box).value, root: $("#ed-root", box).value.trim() || "/", layout: sw ? "pbc" : $("#ed-layout", box).value, tls: sw ? (c.tls || "auto") : $("#ed-tls", box).value, proto: sw ? swProto : undefined, use: sw ? undefined : $("#ed-use", box).value };
    if (!body.host) { status(`<span class="bad">${T("Indiquez l'adresse IP de l'appareil.")}</span>`); return; }
    busy(true);
    try {
      await post(id ? `/remotes/${encodeURIComponent(id)}/update` : "/remotes", body);
      toast(T("Appareil enregistré : connexion vérifiée")); close(); reloadRemotes();
    } catch (e) {  // deux synchros dans le même dossier : le moteur dit laquelle a déjà ce dossier
      busy(false);
      const taken = e.message.startsWith("sync_taken:") ? e.message.slice(11) : "";
      status(`<span class="bad">${esc(taken ? T("Ce dossier sert déjà à la synchro de « %s ». Choisissez un autre dossier, ou « Sauvegardes seulement ».", taken) : T("Connexion impossible : %s", e.message))}</span>`);
    }
  };
  if (!id) return;
  if ($("#ed-adopt", box)) $("#ed-adopt", box).onclick = async () => {
    busy(true);
    try {
      const j = await post(`/remotes/${encodeURIComponent(id)}/adopt`);
      busy(false);
      status(j.moved + j.merged ? `<span class="ok">${j.skipped ? T("Rangé sous PBC Backup : %d dossier(s) déplacé(s), %d laissé(s) en place (déjà présents).", j.moved, j.skipped) : T("Rangé sous PBC Backup : %d dossier(s) déplacé(s).", j.moved)}</span>` : T("Rien à ranger : tout est déjà sous PBC Backup."));
    } catch (e) { busy(false); status(`<span class="bad">${esc(e.message)}</span>`); }
  };
  let armed = false;
  $("#ed-forget", box).onclick = async () => {
    if (!armed) { armed = true; $("#ed-forget", box).textContent = T("Confirmer : oublier"); status(T("Appuyez encore pour oublier cet appareil (rien n'est effacé dessus).")); return; }
    try { await post(`/remotes/${encodeURIComponent(id)}/forget`); toast(T("Appareil oublié")); close(); reloadRemotes(); } catch (e) { status(`<span class="bad">${esc(e.message)}</span>`); }
  };
}

// ---- Parties (ex-Sauvegardes, allégé) : « Où en sont mes parties ? » ---------------------------
// En haut, les JOUEURS (compte PS5 de la console, autres comptes vus dans les backups, chaque Switch sous son nom,
// Eden / ProsperoEden) ; dessous, les jeux du joueur choisi en grandes jaquettes avec leur état et leur avancée.
// Pour une Switch ou Eden : la comparaison Switch ⇄ Eden (ex-« Synchro »). À venir (moteur) : /players.
const hoursText = (sec) => sec < 3600 ? `${Math.max(1, Math.floor(sec / 60))} min` : `${Math.floor(sec / 3600)} h ${String(Math.floor(sec / 60) % 60).padStart(2, "0")}`;
const partyStatus = () => ({ console_newer: [T("À sauvegarder"), "warn"], not_backed_up: [T("Jamais sauvegardée"), "warn"], up_to_date: [T("À jour"), "ok"],
  backup_newer: [T("Copie plus récente"), "info"], backup_only: [T("Pas sur cette PS5"), "muted"], system: [T("Données système"), "muted"] });
const partyViews = () => [["all", T("Tout")], ["todo", T("À sauvegarder")], ["backup_newer", T("Sauvegarde plus récente")], ["not_backed_up", T("Jamais sauvegardée")]];  // mêmes vues que la télé
const partyKey = (e) => e.account + "|" + e.title_id;
const consoleAccounts = () => ((state.overview && state.overview.accounts) || []).filter((a) => a.on_console);
function loadEden() {
  if (state.edenProfiles) return Promise.resolve(state.edenProfiles);
  if (!loadEden.p) loadEden.p = api("/eden/profiles").then((p) => { state.edenProfiles = p || []; }).catch(() => { state.edenProfiles = []; }).finally(() => { loadEden.p = null; });
  return loadEden.p;
}
const edenRoots = () => [...new Set((state.edenProfiles || []).map((p) => p.root))];
const edenName = (root) => (root.endsWith("prosperoeden") ? "ProsperoEden" : "ProsperoEden (/data/eden)");  // /data/eden : ancien dossier de ProsperoEden
// Nombre de jeux différents dans une comparaison déjà faite avec ce côté (-1 : pas encore comparé).
function syncDiff(spec) {
  for (const [k, v] of Object.entries(state.syncCache || {})) if (k.split("|").includes(spec)) return v.data.entries.filter((e) => ["a_newer", "b_newer", "same_day"].includes(e.status)).length;
  return -1;
}
function players() {
  const ov = state.overview || { accounts: [], entries: [] }, out = [];
  for (const a of ov.accounts.slice().sort((x, y) => (y.on_console - x.on_console) || x.name.localeCompare(y.name))) {
    const todo = "to_save" in a ? a.to_save : ov.entries.filter((e) => e.account === a.key && toSave(e)).length;  // 3.2.64 : le nombre du moteur
    out.push({ id: a.key, kind: "ps5", name: a.name, sub: `${a.platform} · ${a.on_console ? T("cette console") : T("autre console")}`,
      state: todo ? T("%d jeu(x) à sauvegarder", todo) : T("à jour"), tone: todo ? "warn" : "ok", icon: ICONS.ps5, acc: a });
  }
  for (const r of state.remotes.filter((x) => x.type === "switch")) {
    const d = syncDiff("switch:" + r.id);
    out.push({ id: "switch:" + r.id, kind: "switch", name: r.name, sub: "Switch", state: d < 0 ? T("pas encore comparée") : d ? T("%d jeu(x) différent(s)", d) : T("à jour"),
      tone: d > 0 ? "warn" : d === 0 ? "ok" : "muted", icon: ICONS.switch });
  }
  for (const root of edenRoots()) {
    const n = state.edenProfiles.filter((p) => p.root === root).length;
    out.push({ id: "eden:" + root, kind: "eden", name: edenName(root), sub: T("Émulateur Switch sur la PS5"), state: T("%d profil(s)", n), tone: "muted", icon: ICONS.ps5 });
  }
  return out;
}
function partiesView() {
  const P = state.party;
  if (!state.overview || Date.now() - state.overviewAt > 15000) loadOverview().then(() => { if (loadOverview.changed && state.tab === "saves") render(); });
  if (!state.edenProfiles && !loadEden.p) loadEden().then(() => { if (state.tab === "saves") render(); });
  if (!state.overview) { $("#view").innerHTML = `<h1>${T("Parties")}</h1>${loading(T("Lecture des sauvegardes des comptes…"))}`; return; }
  const list = players();
  if (!list.some((p) => p.id === P.player)) P.player = list.length ? list[0].id : "";
  const cur = list.find((p) => p.id === P.player);
  $("#view").innerHTML = `<h1>${T("Parties")}</h1><p class="hint tab-help">${esc(T("Vos parties en cours, joueur par joueur."))}</p>
    <div class="tr-label">${T("JOUEURS")}</div>
    <div class="players" data-scroll="players">${list.map((p) => `<button class="tr-dev player ${p.id === P.player ? "chosen" : ""}" data-player="${esc(p.id)}">
      <span class="dev-ico">${p.icon}</span><span class="grow"><b>${esc(p.name)}</b><span class="hint">${esc(p.sub)}</span><span class="pstate ${p.tone}">${esc(p.state)}</span></span></button>`).join("")}</div>
    <div id="party-main"></div>`;
  $$("[data-player]").forEach((b) => b.onclick = () => { P.player = b.dataset.player; P.sel.clear(); partiesView(); });
  if (!cur) { $("#party-main").innerHTML = `<div class="empty">${T("Aucun joueur pour l'instant.")}</div>`; return; }
  if (cur.kind === "ps5") return partyGames(cur.acc);
  // Switch / Eden : la comparaison des deux côtés, jeu par jeu (le contenu est vérifié, pas seulement la date).
  const sw = state.remotes.filter((r) => r.type === "switch"), roots = edenRoots();
  if (cur.kind === "switch") { state.syncA = cur.id; if (!(state.syncB || "").startsWith("eden:")) state.syncB = roots.length ? "eden:" + roots[0] : ""; }
  else { state.syncB = cur.id; if (!(state.syncA || "").startsWith("switch:")) state.syncA = sw.length ? "switch:" + sw[0].id : ""; }
  $("#party-main").innerHTML = `<div class="acc-head"><h2>${esc(T("Les parties de %s", cur.name))}</h2><span class="hint">${esc(cur.sub)}</span></div><div id="sync-host"></div>`;
  syncView();
}
function partyGames(acc) {
  const P = state.party, ST = partyStatus();
  const mine = state.overview.entries.filter((e) => e.account === acc.key);
  const keep = (e) => P.view === "all" || (P.view === "todo" ? toSave(e) : e.status === P.view);
  const order = { console_newer: 0, not_backed_up: 1, backup_newer: 2, up_to_date: 3, backup_only: 4 };
  const shown = mine.filter(keep).sort((a, b) => (order[a.status] ?? 9) - (order[b.status] ?? 9) || a.title.localeCompare(b.title));
  for (const k of [...P.sel]) if (!mine.some((e) => partyKey(e) === k)) P.sel.delete(k);
  const nOn = shown.filter((e) => P.sel.has(partyKey(e))).length;
  // Jaquette : l'élément de la bibliothèque, sinon l'icône officielle par son numéro (jeu seulement dans un backup).
  const itemOf = (e) => state.items.find((i) => i.key === e.item) || { key: e.item, title: e.title, kind: "game_ps5", platform: "PS5", has_cover: (e.item || "").startsWith("tid:"), apps: [] };
  // Avancée écrite par le jeu (base des sauvegardes de la console) et temps de jeu compté par l'app : comme la télé.
  const adv = (e) => {
    const pg = (e.console && e.console.progress) || {};
    const h = e.progress_hint || {};  // lue dans la partie (comme Sauvegardes), ou celle de la copie la plus avancée
    let a = pg.text || (h.text ? (h.from === "copy" ? T("Copie : %s", h.text) : h.text) : "");
    const play = pg.play_time_seconds > 0 ? pg.play_time_seconds : h.play_time_seconds;
    if (play > 0 && !a.includes(":")) a += (a ? " · " : "") + T("%s de jeu", hoursText(play));
    if (e.play_time_tracked >= 60) a += (a ? " · " : "") + T("%s compté par l'app", hoursText(e.play_time_tracked));
    if (a) return a;
    if (e.console && e.console.mtime > 0)  // le jeu n'écrit pas où on en est : au moins la date de la partie (comme la télé)
      return T("Partie du %s", mgDate(e.console.mtime));
    const b = (e.backups || []).slice().sort((x, y) => y.created_unix - x.created_unix)[0];
    return b ? T("Dernière sauvegarde : %s", mgDate(b.created_unix, false)) + " · " + b.place_label : "";
  };
  $("#party-main").innerHTML = `<div class="acc-head"><h2>${esc(T("Les parties de %s", acc.name))}</h2><span class="hint">${esc(T("%d jeu(x)", mine.length))} · ${esc(acc.platform)} · ${esc(T("utilisateur %s", acc.user_id))}${acc.on_console ? "" : " · " + T("compte d'une autre console")}</span></div>
    <div class="filters"><div class="pills">${partyViews().map(([k, l]) => `<button data-pv="${k}" class="${P.view === k ? "active" : ""}">${l}</button>`).join("")}</div>
      ${allBoxHtml("party-all", nOn, shown.length)}<span class="grow"></span>${acc.on_console ? `<button class="primary" id="save-all">${T("Tout sauvegarder")}</button>` : ""}</div>
    ${shown.length ? `<div class="grid party-grid ${P.sel.size ? "selecting" : ""}">${shown.map((e) => {
      const [label, tone] = ST[e.status] || [e.status, "muted"], k = partyKey(e), on = P.sel.has(k);
      return `<div class="tile selectable party${on ? " marked" : ""}" data-pe="${esc(k)}" tabindex="0" role="button">${coverHtml(itemOf(e)).replace(/<\/div>$/, `<span class="pstate-pill ${tone}">${esc(label)}</span></div>`)}
        <span class="tile-ck">${ckHtml(`data-pk="${esc(k)}"`, on)}</span>${moreBtn(`data-pm="${esc(k)}"`)}
        <div class="name">${esc(cleanTitle(e.title))}</div><div class="meta progress-text">${esc(adv(e))}</div></div>`;
    }).join("")}</div>` : `<div class="empty">${T("Rien dans ce filtre.")}</div>`}`;
  const byKey = (k) => mine.find((e) => partyKey(e) === k);
  $$("[data-pv]").forEach((b) => b.onclick = () => { P.view = b.dataset.pv; partiesView(); });
  $$("[data-pk]").forEach((c) => c.onchange = () => { c.checked ? P.sel.add(c.dataset.pk) : P.sel.delete(c.dataset.pk); partiesView(); });
  const all = $("#party-all");
  setAllBox(all, nOn, shown.length);
  all.onchange = () => { for (const e of shown) all.checked ? P.sel.add(partyKey(e)) : P.sel.delete(partyKey(e)); partiesView(); };
  // Clic sur la jaquette : sauvegarder / restaurer (le menu actuel), comme Croix sur la télé ; « ⋯ » : le même menu.
  $$(".tile.party").forEach((t) => {
    const open = (e) => { if (e.target.closest(".ck, .tile-ck")) return; e.stopPropagation(); const en = byKey(t.dataset.pe); if (en) openMenu(e.target.closest(".more") || $(".cover", t), partyActions(acc, [en])); };
    t.onclick = open;
    t.onkeydown = (e) => { if (e.key === "Enter" && e.target === t) open(e); };
  });
  const sa = $("#save-all");
  if (sa) sa.onclick = () => queueSaves(acc, mine.filter((e) => e.console).map((e) => e.item));
  const picked = mine.filter((e) => P.sel.has(partyKey(e)));
  selBar(picked.length, partyActions(acc, picked, true), () => { P.sel.clear(); partiesView(); });
}
// Fermer l'application ouverte sur une PS5 jumelée, après confirmation nominative (comme sur la télé).
async function confirmCloseRemote(instance, consoleName, fg) {
  if (!fg || !fg.title_id) { toast(T("Aucune application ouverte sur %s", consoleName)); return; }
  const name = fg.title || fg.title_id;
  const note = fg.game ? T("C'est un jeu : la partie en cours, si elle n'est pas sauvegardée, sera perdue.") : fg.ours ? T("Le jeu envoyé apparaîtra sur l'accueil de cette console dès que l'application sera fermée.") : "";
  if (!(await ask(T("Fermer « %s » sur %s ?", name, consoleName), note ? `<p class="hint">${esc(note)}</p>` : "", T("Fermer maintenant")))) return;
  try { await post("/link/close-app", { instance, title_id: fg.title_id }); toast(T("« %s » est fermé sur %s", name, consoleName)); }
  catch (e) { toast(e.message); }
}

// Choisir le compte qui reçoit une sauvegarde : cette console (instance vide) ou une PS5 jumelée, comme sur la télé.
async function pickAccount(anchor, instance, consoleName, then) {
  anchor = anchor && anchor.isConnected ? anchor : document.body;
  let accs = [];
  try { accs = await api(instance ? `/link/peer?instance=${encodeURIComponent(instance)}&what=accounts` : "/accounts"); } catch (e) { toast(e.message); return; }
  if (!accs.length) { toast(T("Aucun compte sur %s", consoleName)); return; }
  setTimeout(() => openMenu(anchor, accs.map((a) => ({ label: a.name || a.user_id, hint: T("Sur quel compte de %s ?", consoleName), run: () => then(a.user_id, a.name || a.user_id) }))), 0);
}

// Sauvegarde actuelle d'un jeu → PS5 jumelée : console, puis compte qui la reçoit (re-signée si besoin), comme sur la télé.
async function sendSaveToPeer(anchor, item, title, uid) {
  anchor = anchor && anchor.isConnected ? anchor : document.body;
  if (!state.linkPeers) await mgLoadPeers();
  const peers = (state.linkPeers || []).filter((p) => p.paired && p.online);
  if (!peers.length) { toast(T("Aucune autre PS5 jumelée et allumée : Appareils › PlayStation 5.")); return; }
  openMenu(anchor, peers.map((p) => ({ label: p.name || p.host, run: async () => {
    let accs = [];
    try { accs = await api(`/link/peer?instance=${encodeURIComponent(p.instance)}&what=accounts`); } catch (e) { toast(e.message); return; }
    if (!accs.length) { toast(T("Aucun compte sur %s", p.name || p.host)); return; }
    setTimeout(() => openMenu(anchor, accs.map((a) => ({ label: a.name || a.user_id, hint: T("Sur quel compte de %s ?", p.name || p.host), run: async () => {
      try { await post("/link/send-current-save", { place: `peer:${p.instance}:internal`, item, account: uid || "", user_id: a.user_id });
        toast(T("La sauvegarde de « %s » part vers %s (%s) : suivie dans Tâches", title, p.name || p.host, a.name || a.user_id)); }
      catch (e) { toast(e.message); }
    } }))), 0);
  } })));
}

// Actions d'une ou plusieurs parties : Sauvegarder · Restaurer… · Toutes les versions · Ouvrir la fiche · Ignorer…
function partyActions(acc, list, bar = false) {
  const one = list.length === 1 && !bar ? list[0] : null, out = [];
  const savable = acc.on_console ? list.filter((e) => e.console) : [];
  if (savable.length) out.push({ label: T("Sauvegarder"), cls: bar ? "primary" : "", run: () => queueSaves(acc, savable.map((e) => e.item)) });
  if (one && ((one.backups_complete || 0) > 0 || (one.backups || []).some((v) => v.complete)) && /^ps[45]:/.test(acc.key)) out.push({ label: T("Restaurer…"), run: () => restoreDialog(one, consoleAccounts()) });
  if (one && (one.backups || []).length) out.push({ label: T("Détails"), run: () => openVersions({ key: one.item, title_id: one.title_id }) });
  const it = one && state.items.find((i) => i.key === one.item);
  if (it) out.push({ label: T("Ouvrir la fiche"), run: () => openItem(it) });
  if (one && one.console && /^ps[45]:/.test(acc.key)) out.push({ label: T("Envoyer la sauvegarde à une PS5…"), run: () => sendSaveToPeer(document.activeElement, one.item, one.title, acc.key.slice(4)) });
  if (one && one.console && one.title_id) out.push({ label: T("Supprimer la partie de la console…"), cls: "bad", run: () => deleteConsoleSave(document.body, one.title_id, one.title, () => { state.overview = null; refresh(true); if (state.tab === "saves") partiesView(); }) });
  const ign = list.filter((e) => e.title_id);
  if (ign.length) out.push({ label: T("Ignorer…"), cls: bar ? "danger" : "bad", run: () => ignoreDialog(ign.map((e) => ({ field: "title_id", value: e.title_id, title: e.title })), one ? (one.backups || []).length : -1,
    () => { state.party.sel.clear(); state.overview = null; refresh(true); if (state.tab === "saves") partiesView(); }) });
  return out;
}
async function queueSaves(acc, items) {
  let ok = 0;
  for (const it of items) { try { await post("/tasks", { type: "backup", item: it, parts: ["save"], account: acc.user_id, place: "" }); ok++; } catch (e) { toast(e.message); } }
  if (ok) { toast(ok > 1 ? T("%d sauvegardes ajoutées aux tâches", ok) : T("Sauvegarde ajoutée aux tâches")); state.party.sel.clear(); refresh(true); }
}

// Restaurer une sauvegarde PS5 : quelle version, sur quel compte. On vérifie d'abord (rien n'est modifié),
// puis on restaure ; si le compte diffère, le portage n'a lieu qu'après confirmation.
// 3.2.65 : la vue des parties ne donne que les 3 copies les plus récentes ; avant de restaurer, toutes celles de ce jeu.
async function restoreDialog(entry, targets) {
  if (entry.backups_total > (entry.backups || []).length && entry.title_id) {
    try {
      const full = await api("/saves/overview?title=" + encodeURIComponent(entry.title_id));
      const same = (full.entries || []).find((e) => e.account === entry.account) || (full.entries || [])[0];
      if (same) entry = same;
    } catch (e) { /* les copies déjà là */ }
  }
  return restoreDialogNow(entry, targets);
}
function restoreDialogNow(entry, targets) {
  const versions = entry.backups.filter((v) => v && v.complete).sort((a, b) => b.created_unix - a.created_unix);
  if (!versions.length) { toast(T("Aucune version complète à restaurer.")); return; }
  const box = document.createElement("div");
  box.className = "modal";
  box.innerHTML = `<div class="dialog"><h2>${esc(T("Restaurer « %s »", entry.title))}</h2>
    <label class="field-row">${T("Version")}<select id="rs-version">${versions.map((v, i) => `<option value="${i}">${mgDate(v.created_unix)} · ${esc(v.place_label)}</option>`).join("")}</select></label>
    <label class="field-row">${T("Sur le compte")}<select id="rs-user">${targets.map((a) => `<option value="${esc(a.user_id)}">${esc(a.name)}</option>`).join("")}</select></label>
    <p class="hint">${T("La sauvegarde actuelle de ce jeu est copiée avant. Le jeu doit être fermé.")}</p>
    <div id="rs-status" class="hint"></div>
    <div class="actions"><button class="primary" id="rs-go">${T("Vérifier puis restaurer")}</button><button class="secondary" id="rs-close">${T("Annuler")}</button></div></div>`;
  document.body.appendChild(box);
  const close = () => box.remove();
  $("#rs-close").onclick = close;
  const status = (t) => { $("#rs-status").textContent = t; };
  const run = async (body) => {
    const r = await post("/tasks", body);
    for (;;) {
      await new Promise((res) => setTimeout(res, 1500));
      const t = (await api("/tasks")).tasks.find((x) => x.id === r.id);
      if (t && ["done", "failed", "cancelled"].includes(t.state)) return t;
      if (t && t.progress) status(body.check_only ? T("Vérification : %d/%d image(s)…", t.progress.files_done, t.progress.files_total) : T("Restauration : %d/%d image(s)…", t.progress.files_done, t.progress.files_total));
    }
  };
  $("#rs-go").onclick = async () => {
    const v = versions[+$("#rs-version").value];
    const base = { type: "restore_save", place: v.place, bundle: v.bundle, user_id: $("#rs-user").value, title_id: entry.title_id };
    $("#rs-go").disabled = true;
    try {
      status(T("Vérification…"));
      const check = await run({ ...base, check_only: true });
      if (check.state !== "done") { status(check.error || T("Vérification refusée")); $("#rs-go").disabled = false; return; }
      const imgs = (check.report && check.report.checked) || [];
      const other = imgs.some((i) => i.match === false);
      if (other && !(await ask(T("Vérifiée · elle vient d'un autre compte"), `<p class="hint">${esc(T("Cette sauvegarde vient d'un autre compte (%s…). La porter sur ce compte (%s…) ? L'original reste dans la sauvegarde.", (imgs[0].save_account || "").slice(0, 6), (imgs[0].target_account || "").slice(0, 6)))}</p>`, T("La porter sur ce compte et la remettre")))) { status(T("Portage annulé : rien n'a été modifié.")); $("#rs-go").disabled = false; return; }
      const done = await run({ ...base, allow_resign: other });
      status(done.state === "done" ? T("Restaurée : %d image(s) vérifiée(s). Lancez le jeu pour confirmer la progression.", done.report.verified) : (done.error || T("Échec")));
      if (done.state === "done") toast(T("Sauvegarde restaurée"));
    } catch (e) { status(e.message); }
    $("#rs-go").disabled = false;
  };
}

// « Tout reprendre sur ce compte » (même écran que la télé) : pour chaque jeu, la partie de la console contre la
// meilleure copie de l'identifiant ; la plus avancée est cochée ; Valider = une restauration re-signée par jeu.
async function takeover(from) {
  const p0 = ((state.players || {}).players || [])[0];
  if (!p0) return;
  let tk;
  try { tk = await api(`/players/takeover?from=${encodeURIComponent(from)}&user_id=${encodeURIComponent(p0.user_id)}`); } catch (e) { toast(e.message); return; }
  const play = (s) => (s > 0 ? (s < 3600 ? `${Math.max(1, Math.floor(s / 60))} min` : `${Math.floor(s / 3600)} h ${String(Math.floor(s / 60) % 60).padStart(2, "0")}`) : "");
  const txt = (o) => [o.progress_text, play(o.play_time_seconds || 0)].filter(Boolean).join(" · ");
  const rows = tk.games.map((g) => `<tr><td>${ckHtml(`data-tk-tid="${esc(g.title_id)}" ${g.running ? "disabled" : ""}`, g.suggest && !g.running)}</td>
      <td><b>${esc(cleanTitle(g.title))}</b>${g.running ? `<br><span class="hint warn">${T("jeu en cours : laissé de côté")}</span>` : ""}</td>
      <td class="${g.suggest ? "hint" : "ok"}">${esc(g.console ? txt(g.console) || T("partie sans détail") : T("pas de partie"))}</td>
      <td class="${g.suggest ? "ok" : "hint"}">${esc(txt(g.copy) || g.copy.place_label)}</td></tr>`).join("");
  const sel = new Set(tk.games.filter((g) => g.suggest && !g.running).map((g) => g.title_id));
  const onChange = (e) => { const c = e.target; if (c && c.dataset && c.dataset.tkTid) c.checked ? sel.add(c.dataset.tkTid) : sel.delete(c.dataset.tkTid); };
  document.addEventListener("change", onChange);
  const ok = await ask(T("Tout reprendre sur %s", p0.name), tk.games.length
    ? `<p class="hint">${esc(T("Pour chaque jeu, la partie la plus avancée est cochée. Chaque partie actuelle est copiée avant ; rien n'est supprimé."))}</p>
      <div class="tk-wrap"><table class="tk"><thead><tr><th></th><th>${T("Jeu")}</th><th>${T("Sur la console")}</th><th>${T("Copie de cet identifiant")}</th></tr></thead><tbody>${rows}</tbody></table></div>`
    : `<p class="hint">${T("Aucune copie de cet identifiant à reprendre.")}</p>`, T("Reprendre"));
  document.removeEventListener("change", onChange);
  if (!ok) return;
  const ids = [...sel];
  if (!ids.length) { toast(T("Cochez au moins un élément.")); return; }
  try { await post("/players/takeover", { from, user_id: p0.user_id, title_ids: ids }); toast(T("%d reprise(s) ajoutée(s) aux tâches", ids.length)); refresh(true); } catch (e) { toast(e.message); }
}

// ---- Synchronisation : deux côtés (Switch, Eden… puis PS5/PS4, cartes mémoire), par jeu et par profil ----
const SYNC_STATUS = { identical: [T("Identiques"), "ok"], a_newer: [T("Plus récent à gauche"), "info"], b_newer: [T("Plus récent à droite"), "info"],
  same_day: [T("Même jour, contenu différent"), "warn"], only_a: [T("Seulement à gauche"), "muted"], only_b: [T("Seulement à droite"), "muted"] };
// Affichée dans « #sync-host » : Parties (une Switch ou Eden) et Transferts › Synchroniser.
async function syncView() {
  await loadEden();
  const remotes = state.remotes, profiles = state.edenProfiles || [];
  const main = $("#sync-host");
  if (!main) return;
  const sides = remotes.filter((r) => r.type === "switch").map((r) => ({ spec: "switch:" + r.id, label: r.name }))
    .concat([...new Set(profiles.map((p) => p.root))].map((root) => ({ spec: "eden:" + root, label: edenName(root) })));
  if (sides.length < 2) { main.innerHTML = `<div class="empty">${T("Ajoutez une Switch (ftpd + JKSV) dans les appareils pour synchroniser ses sauvegardes avec Eden.")}</div>`; return; }
  state.syncA = state.syncA && sides.find((x) => x.spec === state.syncA) ? state.syncA : sides[0].spec;
  state.syncB = state.syncB && sides.find((x) => x.spec === state.syncB) ? state.syncB : sides.find((x) => x.spec.startsWith("eden:")).spec;
  state.syncFilter = state.syncFilter || "diff";
  const opt = (sel) => sides.map((x) => `<option value="${esc(x.spec)}" ${x.spec === sel ? "selected" : ""}>${esc(x.label)}</option>`).join("");
  main.innerHTML = `<div class="sync-sides"><label class="field-row">${T("Côté gauche")}<select id="sync-a">${opt(state.syncA)}</select></label>
    <span class="sync-arrow">⇄</span><label class="field-row">${T("Côté droit")}<select id="sync-b">${opt(state.syncB)}</select></label></div>
    <div class="filters"><div class="pills">${[["diff", T("Différentes")], ["identical", T("Identiques")], ["only", T("D'un seul côté")], ["all", T("Tout")]].map(([k, l]) => `<button data-sf="${k}" class="${state.syncFilter === k ? "active" : ""}">${l}</button>`).join("")}</div>
      <button class="secondary" id="sync-again">${T("Resynchroniser")}</button><span class="hint" id="sync-when"></span></div>
    <div id="sync-list" class="list">${loading(T("Comparaison des sauvegardes… (le contenu est vérifié, pas seulement la date)"))}</div>`;
  $("#sync-again").onclick = () => { if (state.syncCache) delete state.syncCache[state.syncA + "|" + state.syncB]; state.syncData = null; syncView(); };
  $("#sync-a").onchange = (e) => { state.syncA = e.target.value; state.syncData = null; syncView(); };
  $("#sync-b").onchange = (e) => { state.syncB = e.target.value; state.syncData = null; syncView(); };
  document.querySelectorAll("[data-sf]").forEach((b) => b.onclick = () => { state.syncFilter = b.dataset.sf; syncView(); });
  const key = state.syncA + "|" + state.syncB;
  // Une comparaison déjà faite est gardée (par paire de côtés) : changer de filtre ou d'onglet ne la perd pas.
  state.syncCache = state.syncCache || {};
  if (!state.syncData || state.syncData.key !== key) state.syncData = state.syncCache[key] || null;
  if (!state.syncData) {
    $("#sync-list").innerHTML = loading(T("Lecture des sauvegardes des deux côtés… (le contenu est vérifié, pas seulement la date — environ 10 secondes)"));
    state.syncPending = state.syncPending || {};
    const pending = state.syncPending[key] || (state.syncPending[key] = api(`/sync/compare?a=${encodeURIComponent(state.syncA)}&b=${encodeURIComponent(state.syncB)}`).finally(() => { delete state.syncPending[key]; }));
    try { state.syncData = state.syncCache[key] = { key, at: Date.now(), data: await pending }; }
    catch (e) { if ($("#sync-list")) $("#sync-list").innerHTML = `<div class="empty">${esc(e.message || T("comparaison impossible"))}</div>`; return; }
    if (!$("#sync-list")) return;
    if (state.syncA + "|" + state.syncB !== key) return;
    // Nouvelle comparaison : l'état des joueurs et des synchros habituelles change aussi.
    if (state.tab === "saves") return drawSame(partiesView);
    if (state.tab === "transfers" && state.tr.screen === "sync") return trSync();
  }
  const d = state.syncData.data, A = d.a.name, Bn = d.b.name;
  if (state.syncData.at && $("#sync-when")) $("#sync-when").textContent = T("comparé à %s", mgTime(state.syncData.at / 1000));
  const keep = (e) => state.syncFilter === "all" || (state.syncFilter === "identical" ? e.status === "identical"
    : state.syncFilter === "only" ? e.status.startsWith("only") : ["a_newer", "b_newer", "same_day"].includes(e.status));
  const list = d.entries.filter(keep).sort((x, y) => x.title.localeCompare(y.title) || x.profile.localeCompare(y.profile));
  const date = (s) => s ? mgDate(s.time, false) : "—";
  const canTo = (spec) => spec.startsWith("eden:") || spec.startsWith("switch:");
  $("#sync-list").innerHTML = list.length ? list.map((e, i) => {
    const [label, tone] = SYNC_STATUS[e.status] || [e.status, "muted"];
    const it = state.items.find((x) => x.platform === "Switch" && x.title_id === e.title_id && x.has_cover)
      || { key: "tid:switch:" + e.title_id, title: e.title, kind: "rom", platform: "Switch", has_cover: /^[0-9A-Fa-f]{16}$/.test(e.title_id || "") };
    const sel = !activeState(t.state) ? `<input type="checkbox" class="tk-sel" data-tk-sel="${esc(t.id)}" ${state.taskSel && state.taskSel.has(t.id) ? "checked" : ""} aria-label="${esc(T("Cocher"))}">` : "";
  return `<div class="row">${sel}<div class="thumb">${coverHtml(it, true)}</div><div><div class="t">${esc(e.title)} <span class="hint">· ${esc(e.profile === "device" ? T("commun à la console") : e.profile)}</span> <span class="tag ${tone}">${label}</span></div>
      <div class="chips"><span>${esc(A)} : ${date(e.a)}</span><span>${esc(Bn)} : ${date(e.b)}</span></div></div>
      <div class="btns">${e.a && canTo(state.syncB) ? `<button data-sync="${i}" data-dir="ab">${esc(A)} → ${esc(Bn)}</button>` : ""}${e.b && canTo(state.syncA) ? `<button data-sync="${i}" data-dir="ba">${esc(Bn)} → ${esc(A)}</button>` : ""}</div></div>`;
  }).join("") : `<div class="empty">${T("Rien dans ce filtre.")}</div>`;
  document.querySelectorAll("[data-sync]").forEach((b) => b.onclick = () => syncTransfer(list[+b.dataset.sync], b.dataset.dir, d));
}

// Une sauvegarde d'un côté vers l'autre : vérification d'abord, confirmation si la cible est plus récente.
async function syncTransfer(e, dir, d) {
  const from = dir === "ab" ? { spec: state.syncA, side: e.a, name: d.a.name } : { spec: state.syncB, side: e.b, name: d.b.name };
  const to = dir === "ab" ? { spec: state.syncB, side: e.b, name: d.b.name } : { spec: state.syncA, side: e.a, name: d.a.name };
  let body;
  if (from.spec.startsWith("switch:") && to.spec.startsWith("eden:")) {
    const prof = to.side ? to.side.where : null;
    const profiles = await api("/eden/profiles");
    const root = to.spec.slice(5);
    const target = prof ? prof.profile : (profiles.find((p) => p.root === root && (e.profile === "device" ? p.profile === "00000000000000000000000000000000" : p.name.toLowerCase() === e.profile)) || {}).profile;
    if (!target) { toast(T("Aucun profil « %s » dans %s : créez-le d'abord", e.profile, to.name)); return; }
    body = { type: "import_switch", remote: from.spec.slice(7), game: from.side.where.game, file: from.side.where.file, title_id: e.title_id, eden_root: root, profile: target };
  } else if (from.spec.startsWith("eden:") && to.spec.startsWith("switch:")) {
    body = { type: "export_switch", remote: to.spec.slice(7), eden_root: from.side.where.eden_root, profile: from.side.where.profile, title_id: e.title_id,
      game_folder: to.side ? to.side.where.game : e.title, profile_name: to.side ? to.side.profile_name : (e.profile === "device" ? "Device" : from.side.profile_name) };
  } else { toast(T("Ce sens n'est pas encore pris en charge")); return; }
  const wait = async (id) => { for (;;) { await new Promise((r) => setTimeout(r, 1200)); const t = (await api("/tasks")).tasks.find((x) => x.id === id); if (t && ["done", "failed", "cancelled"].includes(t.state)) return t; } };
  try {
    toast(T("Vérification…"));
    const check = await wait((await post("/tasks", { ...body, check_only: true })).id);
    if (check.state !== "done") { toast(check.error || T("Vérification refusée")); return; }
    const r = check.report || {};
    const newer = r.eden_newer ? `<p class="hint warn">${esc(T("Attention : la sauvegarde dans %s est plus récente.", to.name))}</p>` : "";
    const what = body.type === "export_switch" ? T("Un nouveau fichier sera déposé sur la Switch (%s). Rien n'y est effacé : restaurez-le ensuite avec JKSV.", r.target) : T("La sauvegarde actuelle de %s est copiée avant d'être remplacée.", to.name);
    if (!(await ask(`${e.title} (${e.profile})`, `<p>${esc(from.name)} → ${esc(to.name)} · ${esc(T("%d fichier(s)", (r.files || []).length))}</p><p class="hint">${esc(what)}</p>${newer}`, T("Transférer")))) { toast(T("Annulé : rien n'a été modifié")); return; }
    // Comme la télé : « Transfert… » reste affiché pendant le transfert, boutons retenus jusqu'à la fin.
    toast(T("Transfert…"));
    const busy = setInterval(() => toast(T("Transfert…")), 3000);
    $$("[data-sync]").forEach((b) => { b.disabled = true; });
    let done;
    try { done = await wait((await post("/tasks", { ...body, force_older: !!r.eden_newer })).id); } finally { clearInterval(busy); }
    if (done.state === "done" && body.type === "export_switch") jksvGuide((done.report || r).target || r.target);
    else toast(done.state === "done" ? T("Synchronisé") : (done.error || T("Échec")));
    if (state.syncCache) delete state.syncCache[state.syncData.key];  // un transfert a changé un côté : on relit
    state.syncData = null;
    syncView();
  } catch (err) { toast(err.message); }
}

// Guide après un envoi vers la Switch : la restauration se termine dans JKSV.
function jksvGuide(target) {
  const file = target.split("/").pop(), game = target.split("/")[2] || "";
  const steps = [T("Sur la Switch, ouvrez JKSV (menu des homebrews)."), T("À gauche, choisissez votre profil (son avatar)."),
    T("À droite, allez sur « %s » et appuyez sur A.", game), T("Conseil : choisissez d'abord « Nouveau » pour garder une copie de la partie actuelle de la Switch."),
    T("Choisissez le fichier « %s » (il se termine par « PBC ») et appuyez sur Y pour le restaurer.", file), T("Lancez le jeu avec ce profil : vous retrouvez la partie envoyée depuis la PS5.")];
  const box = document.createElement("div");
  box.className = "modal";
  box.innerHTML = `<div class="dialog"><h2>${T("Dernière étape, sur la Switch")}</h2><ol class="guide">${steps.map((x) => `<li>${esc(x)}</li>`).join("")}</ol>
    <p class="hint">${T("Rien n'a été effacé sur la Switch. Si la partie ne convient pas, restaurez la copie faite à l'étape 4.")}</p><div class="actions"><button class="primary" id="g-ok">${T("Compris")}</button></div></div>`;
  document.body.appendChild(box);
  $("#g-ok").onclick = () => box.remove();
}

// ---- Tâches ---------------------------------------------------------------------------
// Comme la télé : Actives / Terminées / Échecs / Annulées / Sauvegardes automatiques (ex-« Plans programmés »).
// Plans : sauvegardes programmées (calendrier, contenu par règle ou jeux choisis, versions gardées = rotation).
const DAYS = [T("Lun."), T("Mar."), T("Mer."), T("Jeu."), T("Ven."), T("Sam."), T("Dim.")];  // avec un point : « Jeu » seul veut dire un jeu
const RULES = { "": T("Jeux choisis"), ps5_saves: T("Toutes mes sauvegardes PS5"), all_games: T("Tous mes jeux"), roms: T("Toutes mes ROM"), apps: T("Toutes mes applications"), full: T("Sauvegarde complète de cette PS5") };
const PLAN_PARTS = [["all", T("Tout (jeu et sauvegarde)"), []], ["save", T("Sauvegardes seulement"), ["save"]], ["game", T("Jeu seulement"), ["game"]]];
const PLAN_PRESETS = [
  [T("Sauvegarde complète de cette PS5, chaque dimanche à 2 h"), { name: T("Sauvegarde complète du dimanche"), timing: "weekly", weekdays: 64, minute_of_day: 120, rule: "full", keep: 4 }],
  [T("Mes sauvegardes PS5, chaque soir à 21 h"), { name: T("Sauvegardes PS5 du soir"), timing: "daily", minute_of_day: 1260, rule: "ps5_saves", parts: ["save"], keep: 5 }],
  [T("Toutes mes ROM, chaque dimanche à 3 h"), { name: T("ROM du dimanche"), timing: "weekly", weekdays: 64, minute_of_day: 180, rule: "roms", keep: 2 }],
  [T("Mes applications, chaque lundi à 3 h"), { name: T("Applications du lundi"), timing: "weekly", weekdays: 1, minute_of_day: 180, rule: "apps", keep: 2 }],
  [T("Tous mes jeux, à la demande"), { name: T("Tous mes jeux"), timing: "manual", rule: "all_games", keep: 1 }]];
const blankPlan = (extra = {}) => ({ name: T("Mon plan"), enabled: true, timing: "daily", minute_of_day: 21 * 60, weekdays: 0, rule: "", rule_arg: "", parts: [], place: "", keep: 5, items: [], ...extra });
const hhmm = (m) => `${String(Math.floor(m / 60)).padStart(2, "0")}:${String(m % 60).padStart(2, "0")}`;
function planWhen(p) { return planWhen0(p) + (p.after_game && p.rule !== "full" ? " · " + T("après chaque partie") : ""); }  // B25
function planWhen0(p) {
  const hm = hhmm(p.minute_of_day || 0);
  if (p.timing === "daily") return T("Tous les jours à %s", hm);
  if (p.timing === "weekly") return T("%s à %s", DAYS.filter((d, i) => p.weekdays & (1 << i)).join(", ") || T("aucun jour"), hm);
  if (p.timing === "once") return T("Le %s", mgDate(p.once_at));
  return T("À la demande");
}
async function loadPlans() { try { state.plans = await api("/plans"); } catch (e) { state.plans = state.plans || []; } return state.plans; }
const TASK_GROUPS = { active: ["queued", "running", "paused"], done: ["done"], failed: ["failed"], cancelled: ["cancelled"] };
const TASK_LABELS = { active: T("Actives"), done: T("Terminées"), failed: T("Échecs"), cancelled: T("Annulées") };
function taskTabs() {
  const count = (g) => state.tasks.filter((t) => TASK_GROUPS[g].includes(t.state)).length;
  const cur = state.taskTab === "plans" ? "plans" : state.taskFilter;
  return `<div class="filters"><div class="pills">${Object.keys(TASK_GROUPS).map((g) => `<button data-g="${g}" class="${cur === g ? "active" : ""}">${TASK_LABELS[g]} ${count(g)}</button>`).join("")}
    <button data-g="plans" class="${cur === "plans" ? "active" : ""}">${T("Sauvegardes automatiques")}${state.plans ? " " + state.plans.length : ""}</button></div></div>`;
}
function bindTaskTabs() {
  $$(".pills button[data-g]").forEach((b) => b.onclick = () => {
    if (b.dataset.g === "plans") state.taskTab = "plans"; else { state.taskTab = "list"; state.taskFilter = b.dataset.g; }
    tasks();
  });
}
// Détails d'une tâche finie : quand, combien de temps, à quelle vitesse, et ce qui s'est passé.
async function taskDetails(t) {
  const p = t.progress || {}, r = t.report || {}, secs = t.started > 0 && t.finished >= t.started ? t.finished - t.started : 0;
  const when = (x) => (x > 0 ? mgDate(x) : "?");
  const L = [`${STATES[t.state] || t.state} · ${T("Début :")} ${when(t.started)}${t.finished > 0 ? ` · ${T("Fin :")} ${when(t.finished)}` : ""}`,
    T("%s sur %s", size(p.bytes_done || 0), size(p.bytes_total || 0)) + (p.files_total ? " · " + T("%d/%d fichiers", p.files_done, p.files_total) : "")];
  {  // d'où → vers où, avec le service d'un lien reçu (MEGA, Google Drive…), comme la télé
    const where = (id) => { const x = state.places.find((q) => q.id === id); if (!x) return id; if (x.type === "internal") return T("Interne");
      return x.readonly && SHARE_SVC[x.service] ? `${x.label} (${SHARE_SVC[x.service]}, ${T("lien reçu")})` : x.label; };
    if (t.from_place && t.place) L.push(T("De : %s → vers : %s", where(t.from_place), where(t.place)));
    else if (t.from_place) L.push(T("De : %s", where(t.from_place)));
    else if (t.place) L.push(T("Vers : %s", where(t.place)));
  }
  if (secs > 0) L.push(`${T("Durée :")} ${duration(secs)}${p.bytes_done ? " · " + T("%s/s en moyenne", size(Math.floor(p.bytes_done / secs))) : ""}`);
  if (t.type === "files_copy" || t.type === "files_move") {
    L.push(T("Copiés : %d · déjà là : %d · renommés : %d · erreurs : %d", r.copied || 0, r.skipped || 0, (r.renamed || []).length, (r.errors || []).length));
    if (r.removed > 0) L.push(T("Originaux retirés (déplacement) : %d", r.removed));
    for (const x of (r.renamed || []).slice(0, 20)) L.push(`↪ ${x.from} → ${x.to}`);
    for (const x of (r.errors || []).slice(0, 20)) L.push(`✕ ${x.file} : ${x.error}`);
    if (r.cleaned) L.push(T("Fichiers copiés retirés : %d", r.cleaned.removed || 0));
  }
  if (t.error) L.push(`${T("Erreur :")} ${t.error}`);
  const own = t.type === "backup" && t.state === "done";  // la sauvegarde faite par cette tâche
  const html = `<div class="hint" style="white-space:pre-wrap;user-select:text">${L.map(esc).join("<br>")}</div>`
    + (own ? `<div class="actions" style="margin-top:12px">${t.full_backup ? `<button class="secondary" id="tk-bilan">${T("Voir le bilan")}</button>` : ""}<button class="secondary" id="tk-view">${T("Voir la sauvegarde (Toutes les versions)")}</button><button class="danger" id="tk-trash">${T("Mettre cette sauvegarde à la corbeille…")}</button></div>` : "");
  const finished = !activeState(t.state);
  if (own) setTimeout(() => {
    const close = () => { const m = $("#tk-view") && $("#tk-view").closest(".modal"); if (m) m.parentNode.removeChild(m); };
    if ($("#tk-bilan")) $("#tk-bilan").onclick = async () => {
      try { const j = await post(`/tasks/${t.id}/backup`); close(); frShow(j.place, j.bundle); } catch (e) { toast(e.message); }
    };
    if ($("#tk-view")) $("#tk-view").onclick = async () => {
      try { const j = await post(`/tasks/${t.id}/backup`); close(); openVersions({ key: j.item, title_id: j.title_id }); } catch (e) { toast(e.message); }
    };
    if ($("#tk-trash")) $("#tk-trash").onclick = async () => {
      try {
        const j = await post(`/tasks/${t.id}/backup`);
        close();
        if (!(await holdAsk(T("Mettre « %s » à la corbeille ?", j.title), T("La sauvegarde faite par cette tâche va dans la corbeille de son disque ou de son NAS pendant 30 jours. La tâche reste dans la liste."), T("Maintenir 5 s pour supprimer")))) return;
        await post("/backups/delete", { place: j.place, bundle: j.bundle, confirm: true });
        toast(T("Sauvegarde mise à la corbeille (30 jours)")); refresh(true);
      } catch (e) { toast(e.message); }
    };
  }, 0);
  if (await ask(t.title || TASK_KINDS[t.type] || T("Tâche"), html, finished ? T("Retirer de la liste (la sauvegarde reste)") : T("Fermer"), finished ? T("Fermer") : "") && finished) {
    try { await post(`/tasks/${t.id}/remove`); toast(T("Retirée de la liste")); refresh(true); } catch (e) { toast(e.message); }
  }
}
// « Vider la liste » (Terminées, Échecs, Annulées) : une confirmation ; seulement la liste, aucun fichier.
async function clearTasks(group) {
  const n = state.tasks.filter((t) => TASK_GROUPS[group].includes(t.state)).length;
  const note = group === "done" ? T("Seulement la liste : rien n'est retiré des disques.") : T("Seulement la liste : rien n'est retiré des disques. Ces tâches ne pourront plus être reprises.");
  if (!await ask(T("Vider « %s » (%d) ?", TASK_LABELS[group], n), `<p class="hint">${esc(note)}</p>`, T("Oui, vider la liste"))) return;
  try {
    const j = await post("/tasks/clear", { state: group });
    toast(T("%d tâche(s) retirée(s) de la liste", j.removed || 0) + (j.kept ? " · " + T("%d copie(s) gardée(s) : fichiers copiés encore à retirer", j.kept) : ""));
    refresh(true);
  } catch (e) { toast(e.message); }
}
function tasks() {
  if (state.taskTab === "plans") return plansView();
  if (!state.plans) loadPlans().then(() => { if (state.tab === "tasks") render(); });
  const active = state.tasks.filter((t) => activeState(t.state)).length;
  const list = state.tasks.filter((t) => TASK_GROUPS[state.taskFilter].includes(t.state)).reverse();
  const canClear = state.taskFilter !== "active" && list.length > 0;
  state.taskSel = new Set([...(state.taskSel || [])].filter((id) => list.some((t) => t.id === id)));
  const nsel = state.taskSel.size, nbk = list.filter((t) => state.taskSel.has(t.id) && t.type === "backup" && t.state === "done").length;
  const selBar = canClear ? `<div class="actions" style="margin:0 0 12px">${nsel ? `<b>${T("%d coché(s)", nsel)}</b><button class="secondary" id="tk-sel-remove">${T("Retirer de la liste (%d)", nsel)}</button>${nbk ? `<button class="danger" id="tk-sel-trash">${T("Mettre leurs sauvegardes à la corbeille… (%d)", nbk)}</button>` : ""}<button class="secondary" id="tk-sel-none">${T("Tout décocher")}</button>` : `<button class="secondary" id="tk-sel-all">${T("Tout cocher")}</button>`}</div>` : "";
  $("#view").innerHTML = `<h1>${T("Tâches")}</h1><p class="sub">${T("Ce qui tourne, ce qui attend, ce qui est fini.")}</p>${taskTabs()}
    ${canClear ? `<div class="actions" style="margin:0 0 12px"><button class="secondary" id="tasks-clear">${T("Vider la liste")}</button><button class="secondary" id="tasks-clear-all">${T("Tout vider : Terminées, Échecs et Annulées")}</button></div>` : ""}
    ${selBar}<div class="list">${list.length ? list.map(taskRowHtml).join("") : `<div class="empty">${esc({ active: T("Aucune tâche en cours. Choisissez un élément dans la bibliothèque pour lancer une sauvegarde."), done: T("Aucune tâche terminée."), failed: T("Aucune tâche en échec."), cancelled: T("Aucune tâche annulée.") }[state.taskFilter] || "")}</div>`}</div>`;
  bindTaskTabs();
  bindTaskButtons();
  $$("input[data-tk-sel]").forEach((c) => c.onchange = () => { if (c.checked) state.taskSel.add(c.dataset.tkSel); else state.taskSel.delete(c.dataset.tkSel); render(); });
  if ($("#tk-sel-all")) $("#tk-sel-all").onclick = () => { list.forEach((t) => state.taskSel.add(t.id)); render(); };
  if ($("#tk-sel-none")) $("#tk-sel-none").onclick = () => { state.taskSel.clear(); render(); };
  if ($("#tk-sel-remove")) $("#tk-sel-remove").onclick = async () => {
    const ids = [...state.taskSel];
    try { for (const id of ids) await post(`/tasks/${id}/remove`); toast(T("%d tâche(s) retirée(s) de la liste", ids.length)); state.taskSel.clear(); refresh(true); } catch (e) { toast(e.message); }
  };
  if ($("#tk-sel-trash")) $("#tk-sel-trash").onclick = async () => {
    const ids = list.filter((t) => state.taskSel.has(t.id) && t.type === "backup" && t.state === "done").map((t) => t.id);
    if (!(await holdAsk(T("Mettre %d sauvegarde(s) à la corbeille ?", ids.length), T("Les sauvegardes faites par ces tâches vont dans la corbeille de leur disque ou de leur NAS pendant 30 jours. Les tâches restent dans la liste."), T("Maintenir 5 s pour supprimer")))) return;
    let done = 0, failed = 0;
    for (const id of ids) {
      try { const j = await post(`/tasks/${id}/backup`); await post("/backups/delete", { place: j.place, bundle: j.bundle, confirm: true }); done++; } catch (e) { failed++; }
    }
    toast(failed ? T("%d sauvegarde(s) mise(s) à la corbeille · %d introuvable(s) ou refusée(s)", done, failed) : T("%d sauvegarde(s) mise(s) à la corbeille (30 jours)", done));
    state.taskSel.clear(); refresh(true);
  };
  if (canClear) $("#tasks-clear").onclick = () => clearTasks(state.taskFilter);
  if (canClear) $("#tasks-clear-all").onclick = async () => {
    if (!await ask(T("Tout vider : Terminées, Échecs et Annulées"), `<p class="hint">${esc(T("Seulement la liste : rien n'est retiré des disques. Ces tâches ne pourront plus être reprises."))}</p>`, T("Oui, vider la liste"))) return;
    try { for (const st of ["done", "failed", "cancelled"]) await post("/tasks/clear", { state: st }); toast(T("Listes vidées : Terminées, Échecs et Annulées")); refresh(true); } catch (e) { toast(e.message); }
  };
}
async function plansView() {
  if (!state.plans) $("#view").innerHTML = `<h1>${T("Tâches")}</h1><p class="sub">${T("Ce qui tourne, ce qui attend, ce qui est fini.")}</p>${taskTabs()}${loading(T("Lecture des plans…"))}`;
  const plans = await loadPlans();
  if (state.tab !== "tasks" || state.taskTab !== "plans") return;
  const dests = (id) => (id ? placeLabel(id) : T("Disque par défaut"));
  $("#view").innerHTML = `<h1>${T("Tâches")}</h1><p class="sub">${T("Ce qui tourne, ce qui attend, ce qui est fini.")}</p>${taskTabs()}
    <div class="actions" style="margin:0 0 12px"><button class="primary" id="plan-new">${T("Nouveau plan")}</button>
      <select id="plan-preset"><option value="">${T("Partir d'un modèle…")}</option>${PLAN_PRESETS.map(([l], i) => `<option value="${i}">${esc(l)}</option>`).join("")}</select></div>
    <p class="hint">${T("Les nouveaux jeux sont pris automatiquement par les règles ; au-delà du nombre de versions gardées, les plus anciennes sont retirées (rotation ; les versions protégées restent).")}</p>
    <div class="list">${plans.length ? plans.map((p) => `<div class="row"><div><div class="t">${esc(p.name || T("Plan"))} ${p.enabled ? "" : `<span class="tag muted">${T("en pause")}</span>`}</div>
      <div class="chips"><span>${esc(planWhen(p))}</span><span>${esc(RULES[p.rule] ?? p.rule)}${p.rule === "" ? ` (${(p.items || []).length})` : ""}${p.rule_arg ? " · " + esc(p.rule_arg) : ""} · ${T("%d élément(s)", p.item_count ?? (p.items || []).length)}</span>
      <span>${esc((PLAN_PARTS.find((x) => JSON.stringify(x[2]) === JSON.stringify(p.parts || [])) || PLAN_PARTS[0])[1])}</span><span>${esc(dests(p.place))}</span>
      <span>${p.keep ? T("%d versions gardées", p.keep) : T("toutes les versions gardées")}</span>
      ${p.next_run ? `<span>${T("Prochaine : %s", mgDate(p.next_run))}</span>` : ""}${p.last_run ? `<span>${T("Dernière : %s", mgDate(p.last_run))} · ${esc(p.last_result)}</span>` : ""}</div></div>
      <div class="btns"><button data-run="${p.id}">${T("Lancer maintenant")}</button><button data-toggle="${p.id}">${p.enabled ? T("Mettre en pause") : T("Réactiver")}</button><button data-edit="${p.id}">${T("Modifier")}</button><button data-del="${p.id}">${T("Supprimer")}</button></div></div>`).join("")
      : `<div class="empty">${T("Aucun plan. Créez-en un pour sauvegarder automatiquement, par exemple vos sauvegardes PS5 tous les soirs.")}</div>`}</div>`;
  bindTaskTabs();
  $("#plan-new").onclick = () => planDialog(blankPlan());
  $("#plan-preset").onchange = (e) => { if (e.target.value !== "") planDialog(blankPlan({ parts: [], ...PLAN_PRESETS[+e.target.value][1] })); e.target.value = ""; };
  const act = (sel, fn) => $$(sel).forEach((b) => b.onclick = async () => { b.disabled = true; try { await fn(b); } catch (e) { toast(e.message); } b.disabled = false; });
  act("[data-run]", async (b) => { const r = await post(`/plans/${b.dataset.run}/run`); toast(T("%d sauvegarde(s) ajoutée(s) aux tâches", r.queued)); refresh(true); });
  act("[data-toggle]", async (b) => { const p = plans.find((x) => x.id === b.dataset.toggle); await post("/plans", { ...p, enabled: !p.enabled }); plansView(); });
  $$("[data-edit]").forEach((b) => b.onclick = () => planDialog(plans.find((x) => x.id === b.dataset.edit)));
  act("[data-del]", async (b) => { if (await ask(T("Supprimer ce plan ?"), `<p class="hint">${T("Les sauvegardes déjà faites restent.")}</p>`, T("Supprimer"))) { await post(`/plans/${b.dataset.del}/delete`); toast(T("Plan supprimé")); plansView(); } });
}
// Éditeur complet : nom, quand (à la demande, chaque jour, certains jours, une fois), heure, contenu (règle ou jeux choisis),
// parties, destination (disque ou NAS), versions gardées (rotation), actif ; Lancer maintenant / Supprimer pour un plan existant.
async function planDialog(p) {
  p = { ...blankPlan(), ...p, items: [...(p.items || [])], parts: [...(p.parts || [])] };
  const box = document.createElement("div");
  box.className = "modal";
  box.innerHTML = `<div class="dialog wide">${loading(T("Chargement…"))}</div>`;
  document.body.appendChild(box);
  let accounts = [];
  try { accounts = (await loadOverview()).accounts.filter((a) => a.on_console); } catch (e) {}
  const platforms = [...new Set(state.items.filter((i) => i.kind === "rom").map((i) => i.platform))].sort();
  const dests = state.places.filter((x) => x.type !== "switch" && x.use !== "sync" && !x.readonly);
  const partsKey = (PLAN_PARTS.find((x) => JSON.stringify(x[2]) === JSON.stringify(p.parts)) || PLAN_PARTS[0])[0];
  const chosen = new Set(p.items);
  box.innerHTML = `<div class="dialog wide"><h2>${p.id ? T("Modifier le plan") : T("Nouveau plan")}</h2>
    <label class="field-row">${T("Nom")}<input class="field" id="pl-name" value="${esc(p.name)}" placeholder="${esc(T("Sauvegardes du soir"))}"></label>
    <div class="two">
      <label class="field-row">${T("Quand")}<select id="pl-timing">${[["manual", T("À la demande")], ["daily", T("Chaque jour")], ["weekly", T("Certains jours")], ["once", T("Une seule fois")]].map(([k, l]) => `<option value="${k}" ${p.timing === k ? "selected" : ""}>${l}</option>`).join("")}</select></label>
      <label class="field-row" id="pl-time-row">${T("Heure")}<input class="field" type="time" id="pl-time" value="${hhmm(p.minute_of_day || 0)}"></label>
      <label class="field-row" id="pl-once-row">${T("Date")}<input class="field" type="datetime-local" id="pl-once" value="${p.once_at ? new Date(p.once_at * 1000 - new Date().getTimezoneOffset() * 60000).toISOString().slice(0, 16) : ""}"></label>
    </div>
    <div class="field-row" id="pl-days">${T("Jours")}<div class="pills days">${DAYS.map((d, i) => `<button type="button" data-day="${i}" class="${p.weekdays & (1 << i) ? "active" : ""}">${d}</button>`).join("")}</div></div>
    <div class="two">
      <label class="field-row">${T("Contenu")}<select id="pl-rule">${Object.entries(RULES).map(([k, l]) => `<option value="${k}" ${p.rule === k ? "selected" : ""}>${l}</option>`).join("")}</select></label>
      <label class="field-row" id="pl-arg-row">${T("Précision")}<select id="pl-arg"></select></label>
    </div>
    <div class="field-row" id="pl-items-row">${T("Jeux choisis")} <span class="hint" id="pl-items-count"></span>
      <input type="search" class="field" id="pl-items-q" placeholder="${esc(T("Filtrer…"))}"><div class="pick-list" id="pl-items"></div></div>
    <div class="two">
      <label class="field-row">${T("Sauvegarder")}<select id="pl-parts">${PLAN_PARTS.map(([k, l]) => `<option value="${k}" ${partsKey === k ? "selected" : ""}>${l}</option>`).join("")}</select></label>
      <label class="field-row">${T("Destination")}<select id="pl-place"><option value="">${T("Par défaut")}</option>${dests.map((d) => `<option value="${esc(d.id)}" ${p.place === d.id ? "selected" : ""}>${esc(d.label)}${d.remote || d.type === "ftp" ? " · " + T("réseau") : ""}</option>`).join("")}</select></label>
      <label class="field-row">${T("Versions gardées (rotation)")}<select id="pl-keep">${[...Array(31).keys()].map((n) => `<option value="${n}" ${(p.keep ?? 5) === n ? "selected" : ""}>${n ? (n > 1 ? T("%d versions", n) : T("1 version")) : T("Toutes")}</option>`).join("")}</select></label>
    </div>
    <label class="radio"><input type="checkbox" id="pl-enabled" ${p.enabled !== false ? "checked" : ""}><span class="grow">${T("Actif")} <span class="hint">${T("(décoché : en pause)")}</span></span></label>
    <label class="radio" id="pl-after-row"><input type="checkbox" id="pl-after" ${p.after_game ? "checked" : ""}><span class="grow">${T("Après chaque partie")} <span class="hint">${T("Oui : la partie, 1 min après la fermeture du jeu")}</span></span></label>
    <div class="actions"><button class="primary" id="pl-save">${T("Enregistrer")}</button>${p.id ? `<button class="secondary" id="pl-run">${T("Lancer maintenant")}</button><button class="danger" id="pl-del">${T("Supprimer")}</button>` : ""}<button class="secondary" id="pl-cancel">${T("Annuler")}</button></div></div>`;
  let days = p.weekdays || 0;
  const drawItems = () => {
    const q = ($("#pl-items-q", box).value || "").toLowerCase();
    const list = state.items.filter((i) => !q || i.title.toLowerCase().includes(q) || chosen.has(i.key)).sort((a, b) => (chosen.has(b.key) - chosen.has(a.key)) || a.title.localeCompare(b.title)).slice(0, 200);
    $("#pl-items", box).innerHTML = list.map((i) => `<label class="pick-item"><input type="checkbox" data-it="${esc(i.key)}" ${chosen.has(i.key) ? "checked" : ""}><span class="grow">${esc(i.title)}</span><span class="hint">${esc(kindLabel(i))}</span></label>`).join("");
    $("#pl-items-count", box).textContent = "· " + T("%d coché(s)", chosen.size);
    $$("[data-it]", box).forEach((c) => c.onchange = () => { if (c.checked) chosen.add(c.dataset.it); else chosen.delete(c.dataset.it); $("#pl-items-count", box).textContent = "· " + T("%d coché(s)", chosen.size); });
  };
  const sync = () => {
    const rule = $("#pl-rule", box).value, timing = $("#pl-timing", box).value;
    const opts = rule === "ps5_saves" ? accounts.map((a) => [a.user_id, a.name]) : rule === "roms" ? [["", T("Toutes les plateformes")], ...platforms.map((x) => [x, x])] : [];
    $("#pl-arg-row", box).style.display = opts.length ? "" : "none";
    $("#pl-arg", box).innerHTML = opts.map(([v, l]) => `<option value="${esc(v)}" ${p.rule_arg === v ? "selected" : ""}>${esc(l)}</option>`).join("");
    $("#pl-items-row", box).style.display = rule === "" ? "" : "none";
    $("#pl-after-row", box).style.display = rule === "full" ? "none" : "";  // B25 : jamais pour une sauvegarde complète
    $("#pl-days", box).style.display = timing === "weekly" ? "" : "none";
    $("#pl-time-row", box).style.display = timing === "daily" || timing === "weekly" ? "" : "none";
    $("#pl-once-row", box).style.display = timing === "once" ? "" : "none";
    if (timing === "weekly" && !days) { days = 1 << 6; $$("[data-day]", box).forEach((b) => b.classList.toggle("active", !!(days & (1 << +b.dataset.day)))); }
  };
  $("#pl-rule", box).onchange = sync; $("#pl-timing", box).onchange = sync; sync(); drawItems();
  $("#pl-items-q", box).oninput = drawItems;
  $$("[data-day]", box).forEach((b) => b.onclick = () => { days ^= 1 << +b.dataset.day; b.classList.toggle("active"); });
  $("#pl-cancel", box).onclick = () => box.remove();
  const body = () => {
    const [h, m] = ($("#pl-time", box).value || "21:00").split(":").map(Number);
    const rule = $("#pl-rule", box).value;
    return { ...p, name: $("#pl-name", box).value.trim() || T("Plan"), rule, rule_arg: rule === "ps5_saves" || rule === "roms" ? $("#pl-arg", box).value || "" : "", timing: $("#pl-timing", box).value,
      minute_of_day: h * 60 + m, weekdays: days, once_at: $("#pl-once", box).value ? Math.floor(new Date($("#pl-once", box).value).getTime() / 1000) : 0,
      place: $("#pl-place", box).value, keep: +$("#pl-keep", box).value, enabled: $("#pl-enabled", box).checked,
      after_game: rule !== "full" && $("#pl-after", box).checked,
      parts: PLAN_PARTS.find((x) => x[0] === $("#pl-parts", box).value)[2], items: rule === "" ? [...chosen] : p.items };
  };
  $("#pl-save", box).onclick = async () => {
    const b = body();
    if (b.rule === "" && !b.items.length) { toast(T("Cochez au moins un jeu, ou choisissez une règle.")); return; }
    try { await post("/plans", b); box.remove(); toast(T("Plan enregistré")); await loadPlans(); if (state.tab === "tasks") render(true); } catch (e) { toast(e.message); }
  };
  if (!p.id) return;
  $("#pl-run", box).onclick = async () => { try { const r = await post(`/plans/${p.id}/run`); toast(T("%d sauvegarde(s) ajoutée(s) aux tâches", r.queued)); refresh(true); } catch (e) { toast(e.message); } };
  $("#pl-del", box).onclick = async () => {
    if (!(await ask(T("Supprimer ce plan ?"), `<p class="hint">${T("Les sauvegardes déjà faites restent.")}</p>`, T("Supprimer")))) return;
    try { await post(`/plans/${p.id}/delete`); box.remove(); toast(T("Plan supprimé")); await loadPlans(); if (state.tab === "tasks") render(true); } catch (e) { toast(e.message); }
  };
}
// Depuis la fiche : les plans de ce jeu (cocher = le jeu est sauvegardé à chaque passage du plan).
async function itemPlans(it) {
  const box = document.createElement("div");
  box.className = "modal";
  box.innerHTML = `<div class="dialog">${loading(T("Lecture des plans…"))}</div>`;
  document.body.appendChild(box);
  const draw = () => {
    const plans = state.plans || [];
    box.innerHTML = `<div class="dialog"><h2>${T("Sauvegardes automatiques de ce jeu")}</h2><p class="hint">${T("Cochez : le jeu est sauvegardé à chaque passage du plan.")}</p>
      <div class="list">${plans.map((p, i) => `<label class="radio"><input type="checkbox" data-pp="${i}" ${(p.items || []).includes(it.key) ? "checked" : ""}><span class="grow"><b>${esc(p.name)}</b><br><span class="hint">${esc(planWhen(p))}</span></span>${p.rule ? `<span class="hint">${T("inclus par sa règle")}</span>` : ""}</label>`).join("") || `<p class="hint">${T("Aucun plan pour l'instant.")}</p>`}</div>
      <div class="actions"><button class="primary" id="pp-new">${T("+ Nouveau plan avec ce jeu")}</button><button class="secondary" id="pp-close">${T("Fermer")}</button></div></div>`;
    $("#pp-close", box).onclick = () => box.remove();
    $("#pp-new", box).onclick = () => { box.remove(); planDialog(blankPlan({ name: T("Plan") + " · " + cleanTitle(it.title).slice(0, 40), items: [it.key] })); };
    $$("[data-pp]", box).forEach((c) => c.onchange = async () => {
      const p = plans[+c.dataset.pp], items = (p.items || []).filter((k) => k !== it.key);
      if (c.checked) items.push(it.key);
      try { await post("/plans", { ...p, items }); p.items = items; toast(c.checked ? T("Ajouté au plan") : T("Retiré du plan")); } catch (e) { toast(e.message); c.checked = !c.checked; }
    });
  };
  await loadPlans();
  draw();
}

// Paramètres › Réseau (16/11, comme la télé) : ports de cette console, BitTorrent, rangement des téléchargements.
function networkView() {
  const n = state.settings || {};
  const rates = [0, 256, 512, 1024, 2048, 5120, 10240, 20480, 51200];
  const rateLabel = (ko) => !ko ? T("Illimité") : ko >= 1024 ? T("%d Mo/s", ko / 1024) : T("%d Ko/s", ko);
  const rateSel = (key, def) => `<select data-net="${key}" data-num="1">${rates.map((r) => `<option value="${r}" ${(n[key] ?? def) === r ? "selected" : ""}>${esc(rateLabel(r))}</option>`).join("")}</select>`;
  const chk = (key, def) => `<input type="checkbox" data-net="${key}" ${(n[key] ?? def) ? "checked" : ""}>`;
  const pf = n.bt_port_from ?? 6891, pt = n.bt_port_to ?? 6899;
  const places = state.places.filter((p) => !p.readonly && p.type !== "switch" && p.type !== "peer" && p.use !== "sync");
  const row = (label, why, ctl) => `<div class="kv"><span>${esc(label)}${why ? `<br><span class="hint">${esc(why)}</span>` : ""}</span><b>${ctl}</b></div>`;
  const res = state.netTest && (state.netTest.ports || []).map((r) => {
    const what = { web: T("Page web et liaison"), center: "PS5 Center", discovery: T("Découverte"), wan: T("PS5 à distance") }[r.what] || "BitTorrent";
    const stt = { open: T("répond"), closed: T("ne répond pas"), off: T("désactivée") }[r.state] || T("pas encore dans le moteur");
    return `<div class="kv"><span class="${r.state === "open" ? "ok" : r.state === "closed" ? "bad" : "muted"}">${esc(what)}</span><b>${esc(r.proto)} ${r.port} : ${esc(stt)}</b></div>`;
  }).join("");
  const dlOpts = places.map((p) => { const v = p.type === "internal" ? "" : p.id; return `<option value="${esc(v)}" ${(n.dl_place || "") === v ? "selected" : ""}>${esc(p.type === "internal" ? T("Interne") : p.label)}</option>`; }).join("");
  const protoOpts = [["both", "TCP + UDP"], ["tcp", "TCP"], ["udp", "UDP (uTP)"]].map(([v, l]) => `<option value="${v}" ${(n.bt_proto || "both") === v ? "selected" : ""}>${l}</option>`).join("");
  return `<h2>${T("Réseau")}</h2><p class="sub">${T("Les ports qu'utilise Backup Center, à ouvrir sur la box ou le pare-feu si besoin, et les réglages des téléchargements.")}</p>
    <h3>${T("EN BREF")}</h3><div class="card">
      ${row(T("Page web de cette PS5"), "", esc("http://" + ((state.status || {}).address || location.hostname) + ":52370"))}
      ${row(T("Accès par Internet"), "", `<span class="${n.wan_enabled ? "ok" : ""}">${esc(n.wan_enabled ? T("activé · TCP %d", n.wan_port ?? 52373) : T("désactivé"))}</span>`)}
      ${row(T("Dernier test des ports"), "", (() => { const ps = (state.netTest && state.netTest.ports) || [], bad = ps.filter((r) => r.state === "closed").length;
        return !ps.length ? esc(T("pas encore fait")) : `<span class="${bad ? "bad" : "ok"}">${esc(bad ? T("%d ne répond(ent) pas", bad) : T("tout répond"))}</span>`; })())}
    </div>
    <h3>${T("SUR LE RÉSEAU LOCAL · RIEN À OUVRIR")}</h3><div class="card">
      ${row(T("Ports fixes"), T("page web et liaison entre PS5, PS5 Center, découverte des autres PS5"), "TCP 52370 · 52372 · UDP 52371")}
    </div>
    <h3>${T("DEPUIS INTERNET · À OUVRIR SUR LA BOX")}</h3><div class="card">
      ${row(T("PS5 à distance (par Internet)"), T("à ouvrir sur la box pour être joint de l'extérieur"), `${chk("wan_enabled", false)} TCP <input type="number" min="1024" max="65535" data-net="wan_port" data-num="1" value="${n.wan_port ?? 52373}" style="width:7em">`)}
      ${row(T("BitTorrent : protocole"), T("TCP, UDP (uTP) ou les deux"), `<select data-net="bt_proto">${protoOpts}</select>`)}
      ${row(T("BitTorrent : ports"), T("un port ou une plage : le premier libre est pris ; jamais 52370 à 52373 (ceux de Backup Center)"), `<input data-net="bt_ports" value="${pf === pt ? pf : pf + "-" + pt}" style="width:9em">`)}
      <div class="actions"><button class="secondary" id="net-test">${T("Tester les ports")}</button></div>
      <div id="net-res">${res ? res + `<p class="hint">${T("Vu depuis cette console. Depuis Internet : ouvrir le port sur la box, puis essayer depuis l'extérieur.")}</p>` : `<p class="hint">${T("Dit, pour chaque port, s'il répond sur le réseau local.")}</p>`}</div></div>
    <h3>${T("BITTORRENT (TÉLÉCHARGEMENTS, SYNCHRO)")}</h3><div class="card">
      ${row(T("Accepter les connexions entrantes"), T("depuis Internet : ouvrir aussi le port sur la box, ou UPnP ci-dessous") + " " + T("Non : la console va chercher les autres, mais personne ne peut s'y brancher ; vos liens créés ici ne marchent plus pour les autres."), chk("bt_accept_in", true))}
      ${row(T("Ouvrir le port automatiquement (UPnP / NAT-PMP)"), T("la box doit l'autoriser"), chk("bt_upnp", false))}
      ${row(T("Trouver des sources sur Internet (DHT)"), T("liens magnet ; jamais pour vos sauvegardes"), chk("bt_dht", true))}
      ${row(T("Débit maximal"), "", rateSel("bt_rate_max", 0))}
      ${row(T("Débit pendant une partie"), T("pour ne pas gêner le jeu en ligne"), rateSel("bt_rate_game", 2048))}
      ${row(T("Envoi maximal (partage)"), "", rateSel("bt_upload_max", 1024))}
      ${row(T("Téléchargements en même temps"), T("Les autres attendent leur tour, dans l'ordre de la file (≡ sur un torrent : monter, descendre, forcer le démarrage)."), `<select data-net="bt_active" data-num="1">${[1, 2, 3, 5, 8, 10].map((v) => `<option value="${v}" ${(n.bt_active ?? 3) === v ? "selected" : ""}>${v}</option>`).join("")}</select>`)}
      ${row(T("Connexions au plus"), T("Pour tous les torrents ensemble. Moins : plus léger pour la box ; plus : plus de sources à la fois."), `<select data-net="bt_connections" data-num="1">${[50, 100, 200, 400, 800].map((v) => `<option value="${v}" ${(n.bt_connections ?? 200) === v ? "selected" : ""}>${v}</option>`).join("")}</select>`)}
      ${row(T("Où ranger les téléchargements"), T("un disque de cette console : interne ou USB"), `<select data-net="dl_place">${dlOpts}</select>`)}
    </div>
    <h3>${T("OPTIONS")}</h3><div class="card">
      ${row(T("Options BitTorrent"), "", `<button class="secondary small" id="bt-opts-tg">${state.btOpts ? T("Fermer") : T("Ouvrir") + " ›"}</button>`)}
      ${row(T("Adresse publique"), T("liens de partage par Internet ; à la main : PS5 à distance"), `<span id="pub-addr">${esc(state.pubAddr || T("inconnue"))}</span> <button class="secondary small" id="pub-refresh">${T("Actualiser")}</button>`)}
    </div>
    <div class="card" id="bt-opts" ${state.btOpts ? "" : "hidden"}><h4>${T("Options BitTorrent")}</h4>
      ${row(T("Arrêter de partager après un ratio"), T("Ratio : ce qui a été envoyé divisé par la taille. 2,0 : chaque octet reçu a été renvoyé deux fois. Les liens créés ici ne s'arrêtent jamais seuls."),
        `<select data-net="bt_seed_ratio" data-num="1">${[0, 100, 150, 200, 300, 500].map((v) => `<option value="${v}" ${(n.bt_seed_ratio ?? 0) === v ? "selected" : ""}>${esc(v ? T("Ratio %s", (v / 100).toFixed(1).replace(".", I18N.decimal)) : T("Jamais"))}</option>`).join("")}</select>`)}
      ${row(T("Arrêter de partager après une durée"), T("Temps de partage une fois le téléchargement terminé. Les liens créés ici ne s'arrêtent jamais seuls."),
        `<select data-net="bt_seed_hours" data-num="1">${[0, 1, 6, 24, 72, 168].map((v) => `<option value="${v}" ${(n.bt_seed_hours ?? 0) === v ? "selected" : ""}>${esc(!v ? T("Jamais") : v >= 48 ? T("%d jours", v / 24) : T("%d h", v))}</option>`).join("")}</select>`)}
      ${row(T("Réserver tout l'espace au départ"), T("Oui : la place est prise sur le disque dès l'ajout ; le disque ne se remplit pas en cours de route. Pour les torrents ajoutés ensuite."), chk("bt_prealloc", false))}
      ${row(T("Refuser si le disque est trop plein"), T("Oui : un torrent plus gros que la place libre (moins 512 Mo) est mis en pause avec un message, au lieu de remplir le disque."), chk("bt_space_check", true))}
      ${row(T("À la fin, copier vers"), T("Une tâche de copie (Transferts en cours) se lance seule à la fin de chaque téléchargement. Jamais pour un lien créé ici.") + " " + T("Une copie vérifiée dans son dossier « Téléchargements » ; le torrent reste partagé d'ici."),
        `<select data-net="bt_done_copy"><option value="">${T("Non")}</option>${whereOptions(2, n.bt_done_copy || "")}</select>`)}
      ${row(T("À la fin, déplacer vers"), T("Par exemple : télécharger sur l'interne (rapide), puis ranger sur le disque USB. Le partage continue depuis le nouvel endroit.") + " " + T("Un disque de cette console : ses fichiers vont dans son dossier « Téléchargements » et restent partagés."),
        `<select data-net="bt_done_move"><option value="">${T("Non")}</option>${state.places.filter((p) => p.type === "internal" || p.type === "usb").map((p) => `<option value="${esc(p.id)}" ${n.bt_done_move === p.id ? "selected" : ""}>${esc(p.type === "internal" ? T("Interne") : p.label)}</option>`).join("")}</select>`)}
      ${row(T("Dossier surveillé"), T("Un fichier .torrent déposé dans « Torrents à ajouter » (par FTP, depuis un PC, une clé USB) est ajouté seul en moins d'une minute, puis renommé « .ajouté »."),
        `<select data-net="bt_watch"><option value="">${T("Non")}</option>${state.places.filter((p) => p.type === "internal" || p.type === "usb").map((p) => `<option value="${esc(p.id)}" ${n.bt_watch === p.id ? "selected" : ""}>${esc(p.type === "internal" ? T("Interne") : p.label)}</option>`).join("")}</select>`)}
      ${row(T("Chiffrement du protocole"), T("Le chiffrement cache aux fournisseurs d'accès qu'il s'agit de BitTorrent (certains le ralentissent). Obligatoire : moins de sources."),
        `<select data-net="bt_encrypt">${[["prefer", T("Préféré") + "  ·  " + T("chiffré quand l'autre sait le faire")], ["force", T("Obligatoire") + "  ·  " + T("seulement avec ceux qui chiffrent")], ["off", T("Désactivé") + "  ·  " + T("jamais chiffré")]].map(([v, l]) => `<option value="${v}" ${(n.bt_encrypt || "prefer") === v ? "selected" : ""}>${esc(l)}</option>`).join("")}</select>`)}
      ${row(T("Adresses bloquées"), T("Aucun échange avec ces adresses, pour tous les torrents. Une adresse invalide est ignorée.") + " " + T("Une par ligne : 1.2.3.4, 1.2.3.0/24 ou 1.2.3.4-1.2.3.9."),
        `<textarea data-net="bt_blocklist" rows="3" style="width:16em">${esc((n.bt_blocklist || []).join("\n"))}</textarea>`)}
      ${row(T("Plein débit la nuit"), T("Pendant ces heures (heure de la console), les téléchargements vont sans limite ; le reste du temps, le débit maximal réglé. Pendant une partie, le débit de partie reste appliqué."),
        `<select data-net="bt_night_win">${[["off", T("Non")], ...[[0, 6], [1, 7], [2, 8], [23, 7], [22, 6]].map(([f, t]) => [`${f}-${t}`, T("De %d h à %d h", f, t)])].map(([v, l]) => `<option value="${v}" ${(n.bt_night ? `${n.bt_night_from ?? 1}-${n.bt_night_to ?? 7}` : "off") === v ? "selected" : ""}>${esc(l)}</option>`).join("")}</select>`)}
    </div>`;
}

// Paramètres › Où ranger (comme la télé) : un choix par défaut par action, puis « demander à chaque fois ».
function whereView() {
  const st = state.settings || {}, n = (state.status && state.status.net) || st;
  const disks = state.places.filter((p) => p.type !== "switch");
  const row = (k, why, ctl) => `<div class="setting-row"><div class="grow"><b>${esc(k)}</b><div class="hint">${esc(why)}</div></div>${ctl}</div>`;
  return `<h2>${T("Où ranger")}</h2><p class="sub">${T("Le choix par défaut de chaque action. À chaque action, Backup Center vous le propose en premier.")}</p>
    <div class="tr-label">${T("PAR DÉFAUT, POUR CHAQUE ACTION")}</div><div class="card">
      ${row(T("Sauvegardes (jeux, parties, applis)"), T("Sauvegarder, sauvegardes de nuit, plans"), `<select id="wh-default"><option value="auto" ${st.default_place === "auto" || !st.default_place ? "selected" : ""}>${T("Choisir automatiquement")}</option>${disks.map((p) => `<option value="${esc(p.id)}" ${st.default_place === p.id ? "selected" : ""}>${esc(p.type === "internal" ? T("Interne") : p.label)}</option>`).join("")}</select>`)}
      ${row(T("Téléchargements"), T("liens de partage et BitTorrent"), `<select id="wh-dl">${state.places.filter((p) => p.type === "internal" || p.type === "usb").map((p) => { const v = p.type === "internal" ? "" : p.id; return `<option value="${esc(v)}" ${(st.dl_place || "") === v ? "selected" : ""}>${esc(p.type === "internal" ? T("Interne") : p.label)}</option>`; }).join("")}</select>`)}
      ${row(T("Envoyer vers… (Bibliothèque, Transferts)"), T("jeux cochés, copies entre appareils"), `<select id="wh-send"><option value="">${T("Demander à chaque fois")}</option>${whereOptions(2, st.send_place || "")}</select>`)}
    </div>
    <div class="tr-label">${T("À CHAQUE ACTION")}</div><div class="card">
      ${row(T("Demander où ranger"), T("à chaque sauvegarde, téléchargement ou envoi"), `<select id="wh-ask"><option value="1">${T("Oui (le défaut en premier)")}</option><option value="0" ${st.ask_where === false ? "selected" : ""}>${T("Non (toujours le défaut)")}</option></select>`)}
      ${row(T("Gérer les appareils"), T("ajouter un disque, un NAS, un nuage, une Switch"), `<button class="secondary small" data-goto="devices">${T("Appareils")}</button>`)}
    </div>
    <div class="tr-label">${T("PROPOSÉS DANS « OÙ RANGER ? »")}</div>${whereFamiliesHtml()}`;
}
// Ce que la fenêtre « Où ranger ? » propose : toutes les familles d'appareils, avec leur nombre (comme la télé).
function whereFamiliesHtml() {
  const fams = [[T("Cette PS5"), ICONS.ps5, 0], [T("Autres PS5"), ICONS.ps5, 0], ["Switch", ICONS.switch, 0], ["NAS", ICONS.nas, 0], [T("Nuage"), ICONS.cloud, 0]];
  const cloudy = (k) => ["s3", "gdrive", "onedrive", "dropbox", "mega", "share"].includes(k);
  for (const d of trDevices()) {
    if (d.kind === "internal" || d.kind === "usb") fams[0][2]++;
    else if (d.kind === "peer") fams[1][2]++;
    else if (d.kind === "switch") fams[2][2]++;
    else if (d.kind === "share" || d.kind === "ps5") continue;
    else if (cloudy(d.kind)) fams[4][2]++;
    else fams[3][2]++;
  }
  return `<div class="dev-fams where-fams">${fams.map(([name, icon, n]) => `<div class="dev-fam"><span class="dev-ico">${icon}</span><span class="grow"><span class="fam-top"><b>${esc(name)}</b></span>
    <span class="hint">${esc(n === 0 ? T("aucun") : T("%d endroit(s)", n))}</span></span></div>`).join("")}</div>`;
}
function whereBind() {
  const save = (patch) => async () => { try { state.settings = await post("/settings", patch()); toast(T("Réglage enregistré")); } catch (e) { toast(e.message); } };
  if ($("#wh-default")) $("#wh-default").onchange = save(() => ({ default_place: $("#wh-default").value }));
  if ($("#wh-dl")) $("#wh-dl").onchange = save(() => ({ dl_place: $("#wh-dl").value }));
  if ($("#wh-send")) $("#wh-send").onchange = save(() => ({ send_place: $("#wh-send").value }));
  if ($("#wh-ask")) $("#wh-ask").onchange = save(() => ({ ask_where: $("#wh-ask").value === "1" }));
}

// ---- Paramètres -----------------------------------------------------------------------
async function settings() {
  // Même ordre que la télé ; disques, Switch, NAS et téléphones associés se règlent dans l'onglet Appareils seulement.
  const sections = { news: T("Quoi de neuf"), sounds: T("Sons"), start: T("Commencer"), notices: T("Notifications"), general: T("Général"), emulators: T("Sources et émulateurs"), ignored: T("Éléments ignorés"), accounts: T("Utilisateurs"),
    devices: T("Appareils"), where: T("Où ranger"), vault: T("Coffre"), network: T("Réseau"), updates: T("Mises à jour et démarrage"), diagnostics: T("Diagnostic et à propos"), report: T("Signaler un problème"), goals: T("Projets à financer"), support: T("Soutenir le projet"), thanks: T("Remerciements") };
  if (!sections[state.settingsSection]) state.settingsSection = "general";
  // 29/11 (maquette validée, « tant qu'on perd rien ») : 11 rubriques comme PS5 Center et la télé ; chaque section d'avant
  // garde sa place, les pastilles en haut passent d'une section à l'autre de la rubrique (□ à la télé).
  const RUBRICS = [[T("Commencer"), ["start"]], [T("Général"), ["general", "sounds", "notices"]],  /* 1/12 (propriétaire) : onglets de Général ; 3.2.63 : Langue, Thème, Son, Notifications */
    [T("Sauvegarde"), ["where", "emulators", "accounts", "ignored"]], [T("Coffre"), ["vault"]], [T("Appareils et réseau"), ["devices", "network"]],
    [T("Mises à jour et démarrage"), ["updates", "news"]], [T("Dépannage"), ["diagnostics", "report"]], [T("Soutenir le projet"), ["support", "goals"]], [T("À propos"), ["thanks"]]];
  const curRub = RUBRICS.find((r) => r[1].includes(state.settingsSection)) || RUBRICS[0];
  const st = state.status || {};
  const body = {
    news: () => `<h2>${T("Nouveautés")}</h2><p class="sub">${T("Ce qui est nouveau, amélioré et corrigé dans chaque version.")}</p>
      <div class="card">${state.changelog ? changelogHtml(state.changelog) : `<p class="hint">${T("Chargement…")}</p>`}</div>`,
    general: () => { const autoLang = I18N.languages.find((l) => l.code === I18N.auto) || { name: "English" };
      return `<h2 class="sec-title">${T("Général")}</h2><p class="sub">${T("Langue et apparence.")}</p><h2>${T("Langue")}</h2><p class="sub">${T("Langue de l'app télé et du web. Automatique : celle de la console.")}</p>
      <label class="radio"><input type="radio" name="lang" value="auto" ${I18N.setting === "auto" ? "checked" : ""}><span class="grow"><b>${esc(T("Automatique (%s)", langLabel(autoLang)))}</b></span></label>
      ${I18N.languages.map((l) => `<label class="radio"><input type="radio" name="lang" value="${esc(l.code)}" ${I18N.setting === l.code ? "checked" : ""}><span class="grow"><b lang="${esc(l.code)}" dir="${l.rtl ? "rtl" : "ltr"}">${esc(l.name)}</b></span><span class="hint">${esc(langOther(l))}</span></label>`).join("")}
      <h2>${T("Thème")}</h2><p class="sub">${T("Le même sur la télé et ici, appliqué tout de suite.")}</p><div class="themes">${THEMES.map(themeSwatch).join("")}</div>
`; },
    sounds: () => `<h2 class="sec-title">${T("Sons")}</h2><p class="sub">${T("Sons de l'interface, musique d'ambiance et volume.")} ${T("Les sons sont joués par la console ; cette page ne joue rien, elle règle la télé.")}</p>
      <label class="radio"><input type="checkbox" id="snd-ui" ${state.settings.sound_ui !== false ? "checked" : ""}><span class="grow">${T("Sons de l'interface")} <span class="hint">(${T("déplacement, valider, retour, messages, fin d'une tâche")})</span></span></label>
      <label class="radio"><input type="checkbox" id="snd-music" ${state.settings.music ? "checked" : ""}><span class="grow">${T("Musique d'ambiance")}</span></label>
      <div class="kv">${T("Volume")}<b><input type="range" id="snd-vol" min="0" max="100" step="10" value="${state.settings.volume ?? 70}"> <span id="snd-vol-v">${state.settings.volume ?? 70} %</span></b></div>`,
    emulators: () => `<h2>${T("Sources et émulateurs")}</h2><p class="sub">${T("Automatique : réglages de chaque émulateur, sinon ses dossiers habituels. Réglable à la main.")}</p>
      ${state.emulators.filter((e) => e.installed).map((e) => { const app = state.items.find((i) => (e.title_ids || []).includes(i.title_id) && i.has_cover) || { title: e.name, kind: "app", has_cover: false };
        const appInstalled = state.items.some((i) => (e.title_ids || []).includes(i.title_id));
        const m = e.manual || {};
        return `<div class="card"><h4 class="emu-head"><span class="emu-icon">${coverHtml(app, true)}</span><span class="grow">${esc(e.name)}${e.is_manual ? ` <span class="tag info">${T("réglé à la main")}</span>` : ""}${appInstalled ? "" : ` <span class="hint">· ${T("dossier trouvé, aucune application installée")}</span>`}</span><button class="secondary small" data-emu="${esc(e.id)}">${T("Régler…")}</button></h4>
          ${e.roots.length ? e.roots.map((r) => `<div class="kv">${esc(r.platform || "—")}<b>${esc(r.path)} <span class="hint">(${r.source === "config" ? T("réglages de l'émulateur") : r.source === "manual" ? T("choisi") : T("dossier par défaut")})</span></b></div>`).join("") : `<div class="kv">${T("Aucun dossier de jeux trouvé")}<b>—</b></div>`}
          ${(m.config || (e.config_files || [])[0]) ? `<div class="kv">${T("Réglages")}<b>${esc(m.config || e.config_files[0])} <span class="hint">(${m.config ? T("choisi") : T("par défaut")})</span></b></div>` : ""}
          ${m.saves ? `<div class="kv">${T("Sauvegardes")}<b>${esc(m.saves)} <span class="hint">(${T("choisi")})</span></b></div>` : ""}</div>`; }).join("")}`,
    // Comptes : chaque identifiant inscrit dans les sauvegardes (/players), avec son nom ; même écran que la télé.
    // Un formatage ou une autre console donne un nouvel identifiant : on le renomme, on le rattache au même joueur.
    accounts: () => {
      const pl = state.players || { players: [], others: [] };
      const day = (t) => (t > 0 ? mgDate(t, false) : "");
      const row = (a, mine) => {
        const tag = mine ? (a.current ? [T("Sur cette console"), "ok"] : [T("Absent de cette console"), "info"]) : a.suggest_player ? [T("Probablement vous"), "warn"] : [T("Absent de cette console"), "muted"];
        const bits = [a.account_id, T("%d copie(s)", a.images || 0), T("%d jeu(x)", a.games || 0)];
        if (a.first > 0) bits.push(`${day(a.first)} → ${day(a.last)}`);
        if (!mine && a.identical_games > 0) bits.push(T("même partie : %d jeu(x)", a.identical_games));
        return `<div class="row acc-row"><div class="grow"><div class="t">${esc(a.name || T("Sans nom"))}</div><div class="d">${esc(bits.join(" · "))}</div></div>
          ${tag ? `<span class="tag ${tag[1]}">${esc(tag[0])}</span>` : "<span></span>"}
          <span class="vbtns">${!a.current && pl.players[0] ? `<button class="small" data-acc-take="${esc(a.account_id)}">${esc(T("Tout reprendre sur %s…", pl.players[0].name))}</button>` : ""}<button class="secondary small" data-acc-name="${esc(a.account_id)}" data-cur="${esc(a.name || "")}">${T("Renommer…")}</button>
          ${!mine ? `<button class="secondary small" data-acc-link="${esc(a.account_id)}" data-on="1">${T("C'est moi (même utilisateur)")}</button>` : !a.current ? `<button class="secondary small" data-acc-link="${esc(a.account_id)}" data-on="0">${T("Ce n'est pas moi")}</button>` : ""}</span></div>`;
      };
      return `<h2>${T("Utilisateurs")}</h2><p class="sub">${T("Un formatage ou une autre console donne un nouvel identifiant : on peut le renommer ou le rattacher.")}</p>
        ${pl.pending ? `<div class="loading small">${SPIN}${T("Lecture des copies…")}</div>` : ""}
        ${!state.players ? `<div class="loading small">${SPIN}${T("Lecture…")}</div>` : !pl.pending && !pl.players.some((p) => (p.accounts || []).length) && !pl.others.length ? `<p class="hint">${T("Aucun identifiant connu")}</p>` : ""}
        ${pl.players.map((p) => `<div class="card"><h4>${esc(p.name)} <span class="hint">· ${T("PS5 · cette console")}</span></h4>${p.accounts.map((a) => row(a, true)).join("")}</div>`).join("")}
        ${pl.others.length ? `<div class="card"><h4>${T("Autres identifiants vus dans vos sauvegardes")}</h4>${pl.others.map((a) => row(a, false)).join("")}</div>` : ""}`;
    },
    ignored: () => {
      // Identifiants (ou clés) des réglages, plus les éléments signalés « ignored » par le moteur (ROM, homebrews par clé).
      const rows = [];
      for (const id of state.settings.ignored || []) {
        if (rows.some((r) => r.value === id)) continue;
        const it = state.items.find((i) => i.title_id === id) || state.items.find((i) => i.key === id);
        rows.push({ field: it && it.key === id && it.title_id !== id ? "key" : "title_id", value: id, it });
      }
      for (const it of state.items) if (it.ignored) { const v = it.title_id || it.key; if (!rows.some((r) => r.value === v)) rows.push({ field: it.title_id ? "title_id" : "key", value: v, it }); }
      return `<h2>${T("Éléments ignorés")}</h2><p class="sub">${T("Jeux, applications, homebrews et ROM qui ne sont plus sauvegardés ni proposés.")}</p>
      ${rows.length ? `<div class="list">${rows.map((r) => { const it = r.it || { key: "tid:ps5:" + r.value, title: r.value, kind: "game_ps5", platform: "PS5", has_cover: r.field === "title_id", apps: [] };
        return `<div class="row"><div class="thumb">${src ? `<span class="dev-ico">${cloudIcon(src.service)}</span>` : coverHtml(it, true)}</div><div><div class="t">${esc(it.title)}</div><div class="d">${esc(r.value)}</div></div><div class="btns"><button data-unignore="${esc(r.value)}" data-field="${r.field}" data-name="${esc(it.title)}">${T("Ne plus ignorer")}</button></div></div>`; }).join("")}</div>`
        : `<div class="empty">${T("Aucun élément ignoré")}</div>`}`; },
    updates: () => updatesView(st),
    network: () => networkView(),
    where: () => whereView(),
    vault: () => vaultView(),
    start: () => startView(),
    notices: () => noticesView(),
    // Paramètres › Appareils (comme la télé) : où les régler, puis associer un téléphone ou un ordinateur.
    devices: () => `<h2>${T("Appareils")}</h2><p class="sub">${T("Disques, NAS, Switch et consoles se règlent dans l'onglet Appareils.")}</p>
      <div class="actions"><button class="secondary" data-goto="devices">${T("Appareils")} ›</button></div>
      <h2>${T("Associer un téléphone ou un ordinateur")}</h2><p class="sub">${T("Parcourez et lancez vos sauvegardes depuis un appareil du même réseau.")}</p>
      <div class="card"><div class="kv">1 · ${T("Ouvrez cette adresse dans un navigateur")}<b>${esc(location.origin)}</b></div>
        <div class="kv">2 · ${T("Saisissez ce code")}<b>${T("affiché sur la télé (Paramètres › Appareils)")}</b></div>
        <p class="hint">${T("Le code change quand le moteur redémarre. Les appareils associés le restent.")}</p></div>
      <h2>${T("Téléphones et ordinateurs associés")}</h2>
      ${(state.devices || []).length ? `<div class="list">${state.devices.map((d) => `<div class="row"><div><div class="t">${esc(d.name)}</div><div class="d">${esc(T("Depuis le %s", mgDate(new Date(d.created).getTime() / 1000, false)))}</div></div><div class="btns"><button data-forget="${esc(d.id)}">${T("Oublier")}</button></div></div>`).join("")}</div>` : `<p class="sub">${T("Aucun.")}</p>`}`,
    thanks: () => thanksView(),
    report: () => reportView(),
    goals: () => goalsView(),
    support: () => supportView(),
    diagnostics: () => `<h2>${T("Diagnostic et à propos")}</h2>
      <div class="card"><div class="kv">${T("Moteur")}<b>${esc(st.version || T("non connecté"))}</b></div><div class="kv">${T("Éléments")}<b>${st.items}</b></div>
      <div class="kv">${T("Adresse web")}<b>${esc(location.host)}</b></div>
      <div class="kv">${T("Dernier relevé")}<b>${st.last_scan ? T("%d dossiers en %d ms", st.last_scan.dirs, st.last_scan.ms) : "—"}</b></div>
      <div class="kv">${T("Démarré")}<b>${st.started_at ? mgDate(st.started_at) : "—"}</b></div></div>`,
  };
  if (state.settingsSection === "start") await loadStart();
  if (state.settingsSection === "devices") { try { state.devices = await api("/devices"); } catch (e) { state.devices = state.devices || []; } }
  if (state.settingsSection === "accounts") {
    try { state.players = await api("/players"); } catch (e) { state.players = { players: [], others: [] }; }
    // 3.2.64 : les comptes tout de suite, les copies à la lecture suivante (1,5 s, 30 fois au plus)
    if (state.players.pending && (settings.playersTries = (settings.playersTries || 0) + 1) <= 30) setTimeout(() => { if (state.tab === "settings" && state.settingsSection === "accounts") settings(); }, 1500);
    else if (!state.players.pending) settings.playersTries = 0;
  }
  if (state.settingsSection === "news" && !state.changelog) { try { state.changelog = await api("/changelog?limit=60"); } catch (e) { state.changelog = []; } }
  if (state.settingsSection === "report" && !state.statusInfo) { try { state.statusInfo = await api("/status"); } catch (e) { state.statusInfo = {}; } }
  if ((state.settingsSection === "support" || state.settingsSection === "goals") && !state.support) { try { state.support = await api("/support"); } catch (e) { state.support = { links: [], crypto: [], supporters: [], error: e.message }; } }
  if (state.settingsSection === "thanks" && !state.credits) { try { state.credits = await (await fetch("/credits.json")).json(); } catch (e) { state.credits = { used: [], thanks: [] }; } }
  if (state.tab !== "settings") return;
  $("#view").innerHTML = `<div class="eyebrow tr-crumb"><button class="link" id="set-back">‹ ${esc((() => { const b = state.prevTab && $(`#tabs [data-tab=${state.prevTab}]`); return b ? T("Retour : %s", b.textContent.replace(/\d+$/, "").trim()) : T("Retour"); })())}</button></div><h1>${T("Paramètres")}</h1><p class="sub">${T("Langue, thème, mises à jour et le reste.")}</p><div class="settings">
    <nav class="menu">${RUBRICS.map(([l, secs]) => `<button data-s="${secs[0]}" class="${curRub[1] === secs ? "active" : ""}">${esc(l)}</button>`).join("")}</nav>
    <div class="set-body">${curRub[1].length > 1 ? `<div class="pills set-pills">${curRub[1].map((k) => `<button data-s="${k}" class="${state.settingsSection === k ? "active" : ""}">${esc(sections[k])}</button>`).join("")}</div>` : ""}${body[state.settingsSection]()}</div></div>`;
  document.querySelectorAll(".menu button, .set-pills button").forEach((b) => b.onclick = () => { state.settingsSection = b.dataset.s; settings(); });
  $("#set-back").onclick = closeSettings;
  document.querySelectorAll("[data-copy]").forEach((b) => b.onclick = async () => {
    const el = document.getElementById("sup-a" + b.dataset.copy);
    try { await navigator.clipboard.writeText(el.textContent); toast(T("Adresse copiée")); }
    catch (e) { const r = document.createRange(); r.selectNodeContents(el); const sel = getSelection(); sel.removeAllRanges(); sel.addRange(r); toast(T("Adresse sélectionnée : copiez-la")); }
  });
  // La page se recharge dans la nouvelle langue ; « Langue enregistrée » s'affiche ensuite (comme la télé).
  document.querySelectorAll("input[name=lang]").forEach((r) => r.onchange = () => { try { sessionStorage.setItem("pbcLangSaved", "1"); } catch (e) {} setLanguage(r.value); });
  document.querySelectorAll("[data-theme-pick]").forEach((b) => b.onclick = async () => {
    applyTheme(b.dataset.themePick); settings();
    try { state.settings = await post("/settings", { theme: b.dataset.themePick }); } catch (e) { toast(e.message); }
  });
  // Réseau : chaque réglage est enregistré dans le moteur (la télé le suit) ; « Tester les ports ».
  if ($("#bt-opts-tg")) $("#bt-opts-tg").onclick = () => { state.btOpts = !state.btOpts; settings(); };  // comme la télé : OPTIONS › Options BitTorrent
  $$("[data-net]").forEach((el) => el.onchange = async () => {
    const k = el.dataset.net;
    const v = el.type === "checkbox" ? el.checked : el.dataset.num ? +el.value : el.value;
    const patch = {};
    let note = "";
    if (k === "bt_ports") {
      const m = String(el.value).match(/^\s*(\d+)\s*(?:[-–]\s*(\d+))?\s*$/);
      const a = m ? +m[1] : 0, b = m && m[2] ? +m[2] : a;
      if (!m || a < 1024 || b > 65535 || b < a || b - a > 1000) { toast(T("Ports entre 1024 et 65535, plage de 1000 au plus")); return; }
      if ([52370, 52371, 52372, 52373, state.settings.wan_port || 52373].some((p) => p >= a && p <= b)) { toast(T("Ces ports sont ceux de Backup Center (52370 à 52373) : choisissez-en d'autres")); return; }
      patch.bt_port_from = a; patch.bt_port_to = b;
    } else if (k === "bt_blocklist") {
      const all = String(el.value).split(/\n+/).map((x) => x.trim()).filter(Boolean);
      patch.bt_blocklist = all.slice(0, 200);
      if (all.length > 200) note = T("200 adresses au plus");  // comme la télé : on prévient que la liste est coupée
    } else if (k === "bt_night_win") {
      if (v === "off") patch.bt_night = false;
      else { const [f, t] = v.split("-").map(Number); patch.bt_night = true; patch.bt_night_from = f; patch.bt_night_to = t; }
    } else if (k === "wan_port" && (v < 1024 || v > 65535)) { toast(T("Port entre 1024 et 65535")); return; }
    else patch[k] = v;
    try { state.settings = await post("/settings", patch); toast(note || T("Réglage enregistré")); } catch (e) { toast(e.message); }
  });
  const pubRefresh = async (say) => {  // adresse publique : redemandée à l'ouverture de cette page et à la main
    try { const r = await post("/public-address", { refresh: true }); state.pubAddr = r.host || ""; } catch (e) { state.pubAddr = ""; }
    if ($("#pub-addr")) $("#pub-addr").textContent = state.pubAddr || T("inconnue");
    if (say) toast(state.pubAddr ? T("Adresse publique : %s", state.pubAddr) : T("Adresse publique inconnue : la console n'a pas pu la demander"));
  };
  if ($("#pub-refresh")) { $("#pub-refresh").onclick = () => pubRefresh(true); if (state.pubAddr === undefined) pubRefresh(false); }
  if ($("#net-test")) $("#net-test").onclick = async () => {
    $("#net-test").disabled = true; $("#net-res").innerHTML = loading(T("Test en cours…"));
    try { state.netTest = await api("/network/test"); } catch (e) { toast(T("Test impossible : moteur injoignable")); }
    $("#net-test").disabled = false; settings();
  };
  // Son de la télé : enregistré dans le moteur, la télé le suit en quelques secondes.
  const sound = async (patch) => { try { state.settings = await post("/settings", patch); toast(T("Réglage enregistré")); } catch (e) { toast(e.message); } };
  if ($("#snd-ui")) {
    $("#snd-ui").onchange = (e) => sound({ sound_ui: e.target.checked });
    $("#snd-music").onchange = (e) => sound({ music: e.target.checked });
    $("#snd-vol").oninput = (e) => { $("#snd-vol-v").textContent = `${e.target.value} %`; };
    $("#snd-vol").onchange = (e) => sound({ volume: +e.target.value });
  }
  // Comptes : renommer un identifiant, le rattacher au joueur de la console (ou l'en détacher).
  $$("[data-acc-name]").forEach((b) => b.onclick = async () => {
    const ok = await ask(T("Nom de cet identifiant"), `<p class="hint">${esc(b.dataset.accName)}</p><input id="acc-name-in" maxlength="64" value="${esc(b.dataset.cur)}">`, T("Enregistrer"));
    if (!ok) return;
    try { state.players = await post("/players/name", { account_id: b.dataset.accName, name: ($("#acc-name-in") || {}).value || "" }); toast(T("Nom enregistré")); settings(); } catch (e) { toast(e.message); }
  });
  $$("[data-acc-take]").forEach((b) => b.onclick = () => takeover(b.dataset.accTake));
  $$("[data-acc-link]").forEach((b) => b.onclick = async () => {
    try {
      state.players = await post("/players/link", { account_id: b.dataset.accLink, on: b.dataset.on === "1" });
      toast(b.dataset.on === "1" ? T("Identifiant rattaché à cet utilisateur") : T("Identifiant détaché"));
      mg.sum = null; settings();
    } catch (e) { toast(e.message); }
  });
  $$("[data-unignore]").forEach((b) => b.onclick = async () => {
    b.disabled = true; b.innerHTML = SPIN;
    const id = b.dataset.unignore;
    try {
      await post("/ignore", { [b.dataset.field || "title_id"]: id, on: false });
      toast(T("« %s » n'est plus ignoré", b.dataset.name || id));
      refresh(true);
      state.settings = await api("/settings"); state.overview = null;
    } catch (e) { toast(e.message); }
    settings();
  });
  if (state.settingsSection === "updates") bindUpdates();
  $$("[data-emu]").forEach((b) => b.onclick = () => emulatorDialog(state.emulators.find((e) => e.id === b.dataset.emu)));
  $$("[data-goto]").forEach((b) => b.onclick = () => setTab(b.dataset.goto));
  $$("[data-start]").forEach((b) => b.onclick = () => runStartStep(b.dataset.start));
  if (state.settingsSection === "notices") bindNotices();
  if ($("#first-review")) $("#first-review").onclick = () => firstReview();  // 2/12
  if ($("#start-hide")) $("#start-hide").onclick = async () => {
    try { state.start = await post("/start/hide", { hide: !(state.start || {}).hidden }); settings(); } catch (e) { toast(e.message); }
  };
  whereBind();  // Paramètres › Où ranger
  $$("[data-forget]").forEach((b) => b.onclick = async () => { try { await post(`/devices/${b.dataset.forget}/forget`); state.devicesAt = 0; state.devices = await api("/devices"); } catch (e) { toast(e.message); } settings(); });
}

// Réglages d'un émulateur : dossiers de jeux, fichier de réglages, dossier des sauvegardes (choisis dans l'explorateur de la console),
// ou retour à la détection automatique.
function emulatorDialog(e) {
  const m = e.manual || {};
  const roms = (m.roms && m.roms.length ? m.roms : e.roots.map((r) => r.path)).slice();
  const configDefault = (e.config_files || [])[0] || "";
  let config = m.config || configDefault, saves = m.saves || "";
  const parent = (p) => { const i = (p || "").lastIndexOf("/"); return i <= 0 ? "/" : p.slice(0, i); };
  const box = document.createElement("div");
  box.className = "modal";
  document.body.appendChild(box);
  const draw = () => {
    box.innerHTML = `<div class="dialog wide"><h2>${esc(T("Régler %s", e.name))}</h2><p class="hint">${T("Vos choix remplacent la détection automatique. « Revenir à l'automatique » les efface.")}</p>
      ${roms.map((r, i) => `<div class="pick-row"><span class="lbl">${T("Dossier de jeux %d", i + 1)}</span><span class="mono grow">${esc(r)}</span><button class="secondary small" data-ch="${i}">${T("Changer")}</button><button class="secondary small" data-del-rom="${i}">${T("Retirer")}</button></div>`).join("")}
      <div class="pick-row"><span class="lbl">${T("+ Ajouter un dossier")}</span><span class="hint grow">${T("choisir sur la console")}</span><button class="secondary small" id="em-add">${T("Parcourir…")}</button></div>
      <div class="pick-row"><span class="lbl">${T("Fichier de réglages")}</span><span class="mono grow">${esc(config || "—")}</span><button class="secondary small" id="em-config">${T("Changer")}</button></div>
      <div class="pick-row"><span class="lbl">${T("Sauvegardes")}</span><span class="mono grow">${esc(saves || T("automatique"))}</span><button class="secondary small" id="em-saves">${T("Changer")}</button>${saves ? `<button class="secondary small" id="em-saves-auto">${T("Automatique")}</button>` : ""}</div>
      <div class="actions"><button class="primary" id="em-save">${T("Enregistrer")}</button><button class="secondary" id="em-reset">${T("Revenir à l'automatique")}</button><button class="secondary" id="em-close">${T("Fermer sans enregistrer")}</button></div></div>`;
    $$("[data-ch]", box).forEach((b) => b.onclick = () => openBrowser({ title: T("Dossier de jeux"), start: roms[+b.dataset.ch], pick: (p) => { roms[+b.dataset.ch] = p; draw(); } }));
    $$("[data-del-rom]", box).forEach((b) => b.onclick = () => { roms.splice(+b.dataset.delRom, 1); draw(); });
    $("#em-add", box).onclick = () => openBrowser({ title: T("Ajouter un dossier de jeux"), start: roms.length ? parent(roms[roms.length - 1]) : "/mnt", pick: (p) => { roms.push(p); draw(); } });
    $("#em-config", box).onclick = () => openBrowser({ title: T("Fichier de réglages de l'émulateur"), start: config ? parent(config) : "/data", files: true, pick: (p) => { config = p; draw(); } });
    $("#em-saves", box).onclick = () => openBrowser({ title: T("Dossier des sauvegardes"), start: saves || "/data", pick: (p) => { saves = p; draw(); } });
    if ($("#em-saves-auto", box)) $("#em-saves-auto", box).onclick = () => { saves = ""; draw(); };
    $("#em-close", box).onclick = () => box.remove();
    $("#em-save", box).onclick = async () => {
      try { state.emulators = await post(`/emulators/${encodeURIComponent(e.id)}`, { roms, config: config === configDefault ? "" : config, saves }); toast(T("Réglages enregistrés : la collection est relue")); box.remove(); settings(); }
      catch (err) { toast(err.message); }
    };
    $("#em-reset", box).onclick = async () => {
      try { state.emulators = await post(`/emulators/${encodeURIComponent(e.id)}/reset`); toast(T("Retour à l'automatique : la collection est relue")); box.remove(); settings(); }
      catch (err) { toast(err.message); }
    };
  };
  draw();
}


// ---- Soutenir le projet : un code QR par moyen (dessiné à partir de la matrice du moteur), lien et copie ----
function qrSvg(rows) {
  if (!rows || !rows.length) return "";
  const n = rows.length, q = 4;
  let d = "";
  rows.forEach((r, y) => { for (let x = 0; x < r.length; x++) if (r[x] === "1") d += `M${x + q} ${y + q}h1v1h-1z`; });
  return `<svg viewBox="0 0 ${n + 2 * q} ${n + 2 * q}" shape-rendering="crispEdges" role="img"><rect width="100%" height="100%" fill="#fff"/><path d="${d}" fill="#000"/></svg>`;
}
function reportView() {
  const s = state.statusInfo || {}, repo = "https://github.com/consolecenterstudio/ps5-backup-center";
  const card = (url, title, text) => `<div class="card report-card"><b>${esc(title)}</b><p class="hint">${esc(text)}</p><a class="sup-btn" href="${url}" target="_blank" rel="noopener">${esc(T("Ouvrir"))}</a></div>`;
  return `<h2>${T("Signaler un problème")}</h2><p class="sub">${esc(T("Choisissez ce qui correspond : la page s'ouvre sur GitHub."))}</p>
    <div class="report-grid">${card(repo + "/issues/new/choose", T("Un bug"), T("Le formulaire de signalement. Recopiez les versions ci-dessous."))}
      ${card(repo + "/discussions", T("Une question, une idée"), T("Les Discussions : posez votre question ou proposez une idée."))}
      ${card(repo, T("★ Une étoile"), T("Le projet vous plaît : une étoile sur GitHub l'aide à être trouvé."))}</div>
    <div class="card"><div class="kv">${T("Version de l'appli")}<b>${esc(s.version || "—")}</b></div><div class="kv">${T("Système de la console")}<b>${esc(s.firmware || "—")}</b></div></div>`;
}
function goalsView() {
  const goals = (state.support && state.support.goals) || [];
  const card = (g) => { const pct = Math.min(100, Math.round(100 * (g.raised || 0) / Math.max(1, g.target)));
    return `<div class="card goal-card"><div class="goal-h"><b>${esc(g.name)}</b><span>$${(g.raised || 0).toLocaleString("en-US")} / $${g.target.toLocaleString("en-US")} · ${pct} %${g.supporters ? " · " + esc(T("%lld soutien(s)", g.supporters)) : ""}</span></div>
      <p class="hint accent">${esc(g.pitch || "")}</p><ul class="hint">${(g.features || []).map((f) => `<li>${esc(f)}</li>`).join("")}</ul>
      <div class="gauge"><i style="width:${pct}%"></i></div></div>`; };
  return `<h2>${T("Projets à financer")}</h2><p class="sub">${esc(T("Aidez à faire naître les prochaines applis. Pour contribuer : Soutenir le projet, en précisant le produit."))}</p>
    ${goals.length ? goals.map(card).join("") : `<p class="hint">${esc(T("Bientôt : PS5 Center et PS5 Connector, avec leurs objectifs et une jauge pour suivre la cagnotte."))}</p>`}`;
}
function supportView() {
  const s = state.support || { links: [], crypto: [], supporters: [] };
  const link = (l) => `<div class="card support-card"><div class="qr">${l.active && l.qr ? qrSvg(l.qr) : `<span class="soon">${esc(T("bientôt"))}</span>`}</div>
    <div class="grow"><b>${esc(T(l.name))}</b><div class="hint">${esc(l.detail ? T(l.detail) : "")}</div>${l.active && l.url ? `<a class="sup-btn" href="${esc(l.url)}" target="_blank" rel="noopener">${esc(T("Ouvrir"))}</a>` : ""}</div></div>`;
  const coin = (c, i) => `<div class="card support-card"><div class="qr">${qrSvg(c.qr)}</div>
    <div class="grow"><b>${esc(c.coin)}</b><div class="hint accent">${esc(c.network)}</div><code class="addr" id="sup-a${i}">${esc(c.address)}</code><button class="secondary small" data-copy="${i}">${esc(T("Copier l'adresse"))}</button></div></div>`;
  return `<h2>${T("Merci d'utiliser PS5 Backup Center")}</h2>
    <p class="sub">${esc(T("L'appli est gratuite et le restera : rien n'est bloqué, tout le monde a les mêmes fonctions et les mêmes mises à jour. Elle est faite par un développeur indépendant, sur son temps libre et ses propres consoles. Si elle a déjà sauvé une de vos parties, un petit coup de pouce aide à payer les consoles de test, les disques et les outils. Merci, vraiment."))}</p>
    <div class="support-grid">${(s.links || []).map(link).join("")}${(s.crypto || []).map(coin).join("")}</div>
    <p class="hint warn">${esc(T("Crypto : envoyez uniquement sur le réseau indiqué sous chaque code, sinon l'envoi est perdu."))}</p>
    <p><a class="sup-btn" href="https://github.com/consolecenterstudio/ps5-backup-center" target="_blank" rel="noopener">★ ${esc(T("Une étoile sur GitHub"))}</a></p>
    <h2>${T("Messages de la communauté")}</h2>
    <div class="community"><div class="grow">${(s.supporters || []).length ? (s.supporters || []).map((w) => `<div class="kv msg"><span>${esc(w.name)}${w.backer ? ` <span class="tag ok">${esc(T("a soutenu le projet"))}</span>` : ""}</span><b>${esc(w.message ? "« " + w.message + " »" : "")}${w.date ? ` <span class="hint">${esc(w.date)}</span>` : ""}</b></div>`).join("") : `<p class="hint">${esc(T("Les premiers messages apparaîtront ici. Laissez le vôtre : scannez le code."))}</p>`}</div>
    ${s.community ? `<a class="sup-btn" href="${esc(s.community.messages)}" target="_blank" rel="noopener">${esc(T("Laisser un message"))}</a>` : ""}</div>
    ${(s.follow || []).length ? `<h2>${T("Suivez-nous")}</h2><div class="follow">${s.follow.map((f) => f.active
      ? `<a class="follow-chip" href="${esc(f.url)}" target="_blank" rel="noopener" aria-label="${esc(T("Suivez-nous sur %s", f.name))}">${ICONS[f.id]}<span><b>${esc(f.name)}</b><small>${esc(f.handle)}</small></span></a>`
      : `<span class="follow-chip soon">${ICONS[f.id]}<span><b>${esc(f.name)}</b><small>${esc(T("bientôt"))}</small></span></span>`).join("")}</div>` : ""}`;
}

// ---- Remerciements : composants utilisés (licence, source) et projets à qui l'on doit beaucoup ----
function thanksView() {
  const c = state.credits || { used: [], thanks: [] };
  const link = (x) => x.url && x.url.startsWith("http") ? `<a href="${esc(x.url)}" target="_blank" rel="noopener">${esc(x.url)}</a>` : "";
  return `<h2>${T("Remerciements")}</h2><p class="sub">${esc(c.license || "")}</p>
    <h2>${T("Composants utilisés")}</h2>${c.used.map((x) => `<div class="card"><h4>${esc(x.name)}</h4>
      <div class="kv">${T("Auteur")}<b>${esc(x.author || "—")}</b></div><div class="kv">${T("Licence")}<b>${esc(x.license || "—")}</b></div>
      <div class="kv">${T("Rôle")}<b>${esc(x.role || "")}</b></div>${x.url ? `<div class="kv">${T("Source")}<b>${link(x)}</b></div>` : ""}</div>`).join("")}
    <h2>${T("Merci aussi")}</h2>${c.thanks.map((x) => `<div class="card"><h4>${esc(x.name)}${x.author ? ` <span class="hint">· ${esc(x.author)}</span>` : ""}</h4>
      <p class="hint">${esc(x.role || "")}</p>${link(x) ? `<p class="hint">${link(x)}</p>` : ""}</div>`).join("")}`;
}

// ---- Mises à jour (façon Orbit : versions, recherche, installation, redémarrage avec compte à rebours) ----
const UPDATE_STATES = { idle: T("Pas encore recherché"), checking: T("Recherche en cours…"), up_to_date: T("À jour"), available: T("Mise à jour disponible"),
  downloading: T("Téléchargement…"), installing: T("Installation…"), installed: T("Installée"), error: T("Échec") };
function updatesView(st) {
  const u = st.update || {}, s = state.settings || {};
  const pct = u.bytes_total ? Math.round((u.bytes_done / u.bytes_total) * 100) : 0;
  const busy = ["checking", "downloading", "installing"].includes(u.state);
  const countdown = state.restartAt ? Math.max(0, Math.ceil((state.restartAt - Date.now()) / 1000)) : 0;
  return `<h2>${T("Mises à jour")}</h2><p class="sub">${T("Deux parties : l'application télé et le moteur, qui continue de tourner quand vous la fermez.")}</p>
    <div class="card"><h4>${T("Versions")}</h4>
      <div class="kv">${T("Application télé / moteur")}<b>${esc((s.tv_seen_version || "—") + "  /  " + (st.version || "—"))}</b></div>
      <div class="kv">${T("Installée sur la console")}<b>${esc(u.installed || "—")}</b></div>
      <div class="kv">${T("Dernière version")}<b>${esc(u.available || "—")}${u.build ? ` <span class="hint">${esc(u.build)}</span>` : ""}</b></div>
      <div class="kv">${T("État")}<b>${esc(u.engine_restart_needed && u.installed ? T("Installée, active au redémarrage du moteur") : UPDATE_STATES[u.state] || u.state || "—")}${u.checked_at ? ` <span class="hint">· ${esc(T("recherché le %s", mgDate(u.checked_at)))}</span>` : ""}</b></div>
      ${u.message ? `<p class="hint">${esc(u.message)}</p>` : ""}
      ${u.state === "downloading" ? `<div class="bar"><span style="width:${pct}%"></span></div><p class="hint">${esc(updateProgress(u))}</p>` : ""}
      ${u.state === "available" ? `<p class="hint">${T("%d fichier(s) à télécharger, %s.", u.files, size(u.bytes_total))}</p>` : ""}
      ${(u.changelog || []).length && ["available", "installed"].includes(u.state) ? `<h4 style="margin-top:16px">${T("Ce qu'apporte cette mise à jour")}</h4>${changelogHtml(u.changelog)}`
        : (u.notes || []).length && ["available", "installed"].includes(u.state) ? `<ul class="notes">${u.notes.map((n) => `<li>${esc(n)}</li>`).join("")}</ul>` : ""}
      <div class="actions">
        <button class="secondary" data-u="check" ${busy || !s.update_source ? "disabled" : ""}>${T("Rechercher des mises à jour")}</button>
        ${u.state === "available" ? `<button data-u="install">${T("Installer la mise à jour")}</button>` : ""}
        ${u.engine_restart_needed && !state.restartAt ? `<button data-u="restart">${T("Redémarrer le moteur")}</button>` : ""}
        ${state.restartAt ? `<span class="hint">${T("Redémarrage du moteur dans %d s", countdown)}</span><button class="secondary" data-u="cancel">${T("Annuler")}</button>` : ""}
        ${u.previous && !busy ? `<button class="secondary" data-u="rollback" title="${esc(T("si la version actuelle pose problème"))}">${T("Revenir à la version %s", u.previous)}</button>` : ""}
        <button class="secondary" data-u="relaunch" title="${esc(T("L'application télé se ferme et se rouvre toute seule"))}">${T("Redémarrer l'application télé")}</button>
      </div>
      ${u.state === "installed" && u.app_changed ? `<p class="hint">${T("L'application télé a changé : sur la télé, Paramètres → Mises à jour → « Redémarrer l'application ».")}</p>` : ""}
    </div>
    ${st.suite ? `<div class="card" id="center-card"><h4>PS5 Center</h4>
      <div class="kv">${T("Installée sur la console")}<b>${esc(st.suite.PPSA99951 || T("pas installée"))}</b></div>
      <p class="hint">${esc(st.suite.PPSA99951 ? T("Version %s installée. Sa page web : l'adresse de cette PS5, port 52372.", st.suite.PPSA99951) : T("L'appli sœur pour gérer toutes vos consoles. Elle partage le moteur de Backup Center ; sa page web : l'adresse de cette PS5, port 52372."))}</p>
      <div class="actions"><button class="secondary" data-u="center">${esc(st.suite.PPSA99951 ? T("Mettre à jour PS5 Center") : T("Installer PS5 Center"))}</button>
        ${st.suite.PPSA99951 ? `<button class="secondary" data-u="center-open">${T("Ouvrir")}</button>` : ""}</div></div>` : ""}
    <div class="card" id="launch-card"><h4>${T("Démarrage du moteur")}</h4><p class="hint">${T("Chargement…")}</p></div>
    <div class="card" id="mounting-card"><h4>${T("Montage des jeux")}</h4><p class="hint">${T("Chargement…")}</p></div>
    <div class="card" id="tools-card"><h4>${T("Outils de la console")}</h4><p class="hint">${T("Chargement…")}</p></div>
    <div class="card" id="gamelibs-card"><h4>${T("Bibliothèques de jeux")}</h4><p class="hint">${T("Chargement…")}</p></div>
    <div class="card" id="versions-card"><h4>${T("Versions disponibles")}</h4>
      <p class="hint">${T("choisir une version à installer")}</p>
      <div class="btns"><button class="secondary" id="v-load">${T("Afficher la liste")}</button></div><div id="v-list"></div>
    </div>
    <div class="card"><h4>${T("Alimentation de la console")}</h4>
      <p class="hint">${T("Refusé pendant une partie ou une copie en cours.")}</p>
      <div class="btns"><button class="secondary" data-power="reboot">${T("Redémarrer la console")}</button><button class="secondary" data-power="off">${T("Éteindre la console")}</button></div>
    </div>
    <div class="card"><h4>${T("Historique des versions")}</h4><div id="history">${state.changelog ? changelogHtml(state.changelog) : `<p class="hint">${T("Chargement…")}</p>`}</div></div>
    <div class="card"><h4>${T("Source des mises à jour")}</h4>
      <p class="hint">${T("Une adresse http:// (par exemple http://192.168.1.10:8765/pbc/manifest.json) ou un dossier de la console ou d'une clé USB (par exemple /mnt/usb0/PBC-Update/manifest.json), pour mettre à jour sans réseau.")}</p>
      <div class="actions"><input class="field grow" id="u-source" value="${esc(s.update_source || "")}" placeholder="http://…/pbc/manifest.json" style="flex:1;min-width:260px">
        <button class="secondary" data-u="save">${T("Enregistrer")}</button></div>
      <label class="radio"><input type="checkbox" id="u-auto" ${s.update_auto_check !== false ? "checked" : ""}><span class="grow">${T("Rechercher automatiquement")}<br><span class="hint">${T("Au démarrage, à l'ouverture de l'appli, dans Paramètres et toutes les heures.")}</span></span></label>
      <label class="radio"><input type="checkbox" id="u-autoinst" ${s.update_auto_install ? "checked" : ""}><span class="grow">${T("Installer automatiquement (jamais pendant une partie)")}<br><span class="hint">${T("La mise à jour trouvée s'installe seule, puis le moteur redémarre quand aucune copie n'est en cours.")}</span></span></label>
      <label class="radio"><span class="grow">${T("Canal des mises à jour")}<br><span class="hint">${T("Les bêtas arrivent avant les versions stables, pour les essayer. Elles peuvent contenir des défauts ; « Revenir à la version d'avant » reste possible. Repassez en Stable à tout moment.")}</span></span><select id="u-channel"><option value="stable" ${s.update_channel !== "beta" ? "selected" : ""}>${T("Stable (recommandé)")}</option><option value="beta" ${s.update_channel === "beta" ? "selected" : ""}>${T("Bêta")}</option></select></label>
    </div>`;
}
// Nouveautés à la façon d'Orbit : par version, un titre puis Nouveautés / Améliorations / Corrections.
function changelogHtml(versions) {
  const part = (label, cls, list) => (list || []).length ? `<div class="cl-part"><span class="cl-tag ${cls}">${label}</span><ul>${list.map((x) => `<li>${esc(T(x))}</li>`).join("")}</ul></div>` : "";
  return versions.map((v) => `<div class="cl-version"><div class="cl-head"><b>${esc(T("Version %s", v.version))}</b><span class="hint">${esc(v.date ? mgDate(new Date(v.date + "T12:00:00").getTime() / 1000, false) : "")}</span></div>
    ${v.title ? `<p class="cl-title">${esc(T(v.title))}</p>` : ""}${part(T("Nouveautés"), "new", v.new)}${part(T("Améliorations"), "imp", v.improved)}${part(T("Corrections"), "fix", v.fixed)}</div>`).join("");
}
// Une fois après une mise à jour : « Quoi de neuf dans la version X ».
async function whatsNew() {
  let list = [];
  try { list = await api("/changelog?limit=10"); } catch (e) { return; }
  if (!list.length) return;
  let seen = "";
  try { seen = localStorage.getItem("pbc-seen-version") || ""; } catch (e) {}
  const latest = list[0].version;
  try { localStorage.setItem("pbc-seen-version", latest); } catch (e) {}
  if (!seen || seen === latest) return;  // première visite : pas de fenêtre
  const box = document.createElement("div");
  box.className = "modal";
  box.innerHTML = `<div class="dialog"><h2>${T("Quoi de neuf")}</h2>${changelogHtml(list.filter((v) => v.version !== seen).slice(0, 3))}<p class="hint"><span style="color:#ff5e5b">♥</span> ${esc(T("PS5 Backup Center reste gratuit. Si l'appli vous aide, vous pouvez soutenir son développement : Paramètres › Soutenir le projet."))}</p><div class="actions"><button class="primary" id="wn-ok">${T("Compris")}</button><button class="secondary" id="wn-close">${T("Fermer")}</button></div></div>`;
  document.body.appendChild(box);
  $("#wn-ok").onclick = $("#wn-close").onclick = () => box.remove();  // comme la télé : Compris, ou Fermer
  box.cancel = () => box.remove();  // Échap ferme aussi
}

// Démarrage du moteur (comme la télé) : chargeurs présents, dans l'ordre choisi, et « Démarrer avec la console ».
async function loadLaunchCard() {
  const box = $("#launch-card");
  if (!box) return;
  let st;
  try { st = await api("/launch"); } catch (e) { box.innerHTML = `<h4>${T("Démarrage du moteur")}</h4><p class="hint">${esc(e.message)}</p>`; return; }
  const pm = st.pldmgr || {}, ls = st.launchers || [];
  const ld = ls.find((l) => l.id === "elfldr") || {};
  box.innerHTML = `<h4>${T("Démarrage du moteur")}</h4>
    <p class="hint">${esc(T("À l'ouverture : si le moteur ne tourne pas quand vous ouvrez Backup Center, l'appli le démarre toute seule. Avec la console : Payload Manager lance le moteur dès l'allumage, même sans ouvrir l'appli. Une fois lancé, le moteur se relance et se met à jour seul."))}</p>
    <label class="radio"><input type="checkbox" id="l-open" ${ld.enabled ? "checked" : ""}><span class="grow">${esc(T("Démarrer le moteur à l'ouverture de l'appli : %s", ld.enabled ? T("Oui") : T("Non")))}<br><span class="hint">${esc(ld.present ? T("Disponible sur cette console.") : T("Indisponible sur cette console pour le moment."))}</span></span></label>
    ${pm.present ? `<label class="radio"><input type="checkbox" id="l-pm" ${pm.enabled ? "checked" : ""}><span class="grow">${esc(T("Démarrer le moteur avec la console (Payload Manager) : %s", pm.enabled ? T("Oui") : T("Non")))}</span></label>
      ${pm.enabled && !pm.autoload_enabled ? `<p class="hint warn">${esc(T("Ajouté. Activez aussi le démarrage automatique dans Payload Manager."))}</p>` : ""}`
      : `<p class="hint">${esc(T("Démarrer le moteur avec la console : Payload Manager absent"))}</p>`}`;
  const openBox = box.querySelector("#l-open");
  if (openBox) openBox.onchange = async () => {
    try { state.settings = await post("/settings", { launchers: openBox.checked ? ["elfldr"] : [] }); toast(T("Réglage enregistré")); } catch (e) { toast(e.message); }
    loadLaunchCard();
  };
  const pmBox = box.querySelector("#l-pm");
  if (pmBox) pmBox.onchange = async () => {
    try {
      const r = await post("/launch/autostart", { enabled: pmBox.checked });
      toast(!pmBox.checked ? T("Retiré du démarrage de Payload Manager") : r.pldmgr && !r.pldmgr.autoload_enabled ? T("Ajouté. Activez aussi le démarrage automatique dans Payload Manager.") : T("Ajouté au démarrage de Payload Manager"));
    } catch (e) { toast(e.message); }
    loadLaunchCard();
  };
}
// Montage des jeux (comme la télé) : ShadowMountPlus et Kraken Mount détectés ; pour les .pkg, le leur ou le nôtre.
async function loadMountingCard() {
  const box = $("#mounting-card");
  if (!box) return;
  let st;
  try { st = await api("/mounting"); } catch (e) { box.innerHTML = `<h4>${T("Montage des jeux")}</h4><p class="hint">${esc(e.message)}</p>`; return; }
  const stateOf = (t) => (t && t.running ? T("détecté, en marche") : t && t.installed ? T("installé, arrêté") : T("absent"));
  const o = st.ours || {};
  const versions = T("Kraken Mount %s, ampr-emu-ng %s, pgo_stub %s, dlc_emu %s", o.kraken_mount || "", o.ampr_emu_ng || "", o.pgo_stub || "", o.dlc_emu || "") + ", ShadowMountPlus " + (o.shadowmountplus || "");
  const imodes = [
    ["auto", T("Images : automatique — ShadowMountPlus s'il tourne, sinon le nôtre (ici : %s)", st.images_uses === "theirs" ? "ShadowMountPlus" : T("le nôtre"))],
    ["theirs", T("Images : toujours le ShadowMountPlus installé")],
  ];
  const modes = [
    ["auto", T("Automatique : Kraken Mount s'il tourne, sinon le nôtre (ici : %s)", st.pkg_uses === "theirs" ? "Kraken Mount" : T("le nôtre"))],
    ["theirs", T("Toujours Kraken Mount installé")],
    ["ours", T("Toujours le nôtre (Kraken Mount doit être arrêté)")],
  ];
  box.innerHTML = `<h4>${T("Montage des jeux")}</h4>
    <p class="hint">${esc(T("Par défaut, on se sert des outils installés ; sans eux, nos versions intégrées prennent le relais (%s). Jamais les deux à la fois ; un jeu ouvert n'est jamais touché.", versions))}</p>
    <p>${esc(T("Images et dossiers : ShadowMountPlus %s", stateOf(st.shadowmount)))}<br><span class="hint">${esc(st.images_blocked ? T("kstuff monte déjà les applis lui-même : notre version intégrée reste arrêtée pour ne pas se battre avec lui") : st.images_uses === "ours" ? T("Les images et les dossiers sont montés par notre version intégrée (ShadowMountPlus 1.7)") : T("Les images et les dossiers sont montés par le ShadowMountPlus installé"))}</span></p>
    ${imodes.map(([v, l]) => `<label class="radio"><input type="radio" name="img-mount" value="${v}" ${(st.img_mount === "theirs" ? "theirs" : "auto") === v ? "checked" : ""}><span class="grow">${esc(l)}</span></label>`).join("")}
    <p>${esc(T("Paquets .pkg : Kraken Mount %s", stateOf(st.krakenmount)))}<br><span class="hint">${esc(T("Notre version intégrée : %s", versions))}</span></p>
    ${modes.map(([v, l]) => `<label class="radio"><input type="radio" name="pkg-mount" value="${v}" ${st.pkg_mount === v ? "checked" : ""}><span class="grow">${esc(l)}</span></label>`).join("")}`;
  box.querySelectorAll('input[name="img-mount"]').forEach((r) => (r.onchange = async () => {
    try { state.settings = await post("/settings", { img_mount: r.value }); toast(T("Réglage enregistré")); } catch (e) { toast(e.message); }
    loadMountingCard();
  }));
  box.querySelectorAll('input[name="pkg-mount"]').forEach((r) => (r.onchange = async () => {
    try { state.settings = await post("/settings", { pkg_mount: r.value }); toast(T("Réglage enregistré")); } catch (e) { toast(e.message); }
    loadMountingCard();
  }));
}
// Bibliothèques de jeux (comme la télé) : les dossiers déclarés ; Relire, Retirer. On en ajoute depuis Fichiers.
async function loadGamelibsCard() {
  const box = $("#gamelibs-card");
  if (!box) return;
  let st;
  try { st = await api("/gamelibs"); } catch (e) { box.innerHTML = `<h4>${T("Bibliothèques de jeux")}</h4><p class="hint">${esc(e.message)}</p>`; return; }
  const libs = st.libs || [];
  const rows = libs.map((l, i) => {
    const st2 = l.scanning ? T("lecture…") : l.error === "lecture incomplète" ? T("lecture incomplète") : l.error ? T("injoignable") : l.scanned_at ? T("%d jeu(x)", l.games) : T("pas encore lu");
    return `<p>${esc((l.label || T("appareil absent")) + " · " + l.path)} <span class="hint">${esc(st2)}</span>
      <button class="secondary" data-gl-rescan="${i}">${esc(T("Relire maintenant"))}</button> <button class="secondary" data-gl-remove="${i}">${esc(T("Retirer cette bibliothèque"))}</button></p>`;
  });
  box.innerHTML = `<h4>${T("Bibliothèques de jeux")}</h4>
    <p class="hint">${esc(T("Des dossiers où sont rangés des jeux pas forcément installés (NAS, nuage, disque USB, l'autre PS5) : lus en fond, montrés dans l'Accueil et la Bibliothèque (« À installer »). Rien n'y est jamais modifié."))}</p>
    ${rows.join("") || `<p class="hint">${esc(T("Aucune pour l'instant : Transferts › Fichiers, ouvrez le dossier des jeux, puis « Utiliser comme bibliothèque de jeux »."))}</p>`}`;
  box.querySelectorAll("[data-gl-rescan]").forEach((b) => (b.onclick = async () => { const l = libs[+b.dataset.glRescan]; try { await post("/gamelibs/rescan", { place: l.place, path: l.path }); toast(T("Relecture demandée")); state.gamelibAt = 0; } catch (e) { toast(e.message); } loadGamelibsCard(); }));
  box.querySelectorAll("[data-gl-remove]").forEach((b) => (b.onclick = async () => { const l = libs[+b.dataset.glRemove]; try { await post("/gamelibs/remove", { place: l.place, path: l.path }); toast(T("Bibliothèque retirée (rien n'est effacé)")); state.gamelibAt = 0; } catch (e) { toast(e.message); } loadGamelibsCard(); }));
}
// Jeux des bibliothèques déclarées (l'index du moteur, relu au plus toutes les 60 s) et ceux absents de cette PS5.
function loadGamelib(then) {
  if (state.gamelibAt && Date.now() - state.gamelibAt < 60000) return;
  state.gamelibAt = Date.now();
  api("/gamelibs/games").then((j) => { const before = JSON.stringify((state.gamelib || {}).games || []); state.gamelib = j; if (then && before !== JSON.stringify(j.games || [])) then(); }).catch(() => {});
}
function gamelibMissing() {
  const here = new Set(state.items.filter((i) => i.title_id && !i.key.startsWith("save:")).map((i) => i.title_id)), seen = new Set();
  return ((state.gamelib || {}).games || []).filter((g) => { const k = g.title_id || g.path; if ((g.title_id && here.has(g.title_id)) || seen.has(k)) return false; seen.add(k); return true; })
    .sort((a, b) => fold(a.title).localeCompare(fold(b.title)));
}
function gamelibTile(g, i) {
  return `<div class="tile" data-gl="${i}" tabindex="0" role="button">${mgCover({ item: (g.kind === "game_ps4" ? "tid:ps4:" : "tid:ps5:") + g.title_id, title_id: g.title_id, title: g.title, kind: g.kind })}<div class="name">${esc(g.title)}</div>
    <div class="meta">${esc([g.place_label, g.dir ? T("dossier") : "." + g.container, g.size ? size(g.size) : ""].filter(Boolean).join(" · "))}</div></div>`;
}
// « fake PKG PS5 », « PKG officiel PS5 », « PKG PS4 » : ce que dit l'en-tête d'un .pkg (vide s'il n'a pas été lu).
function pkgDesc(p) {
  if (!p || !p.platform) return "";
  return (p.fake === 1 ? "fake PKG" : p.fake === 0 ? T("PKG officiel") : "PKG") + " " + p.platform.toUpperCase();
}
// Un jeu d'une bibliothèque : « Installer… » (la PS5 et le disque cibles), comme dans Fichiers.
async function openGamelibGame(anchor, g) {
  let places;
  try { places = await api("/files/places"); } catch (e) { toast(e.message); return; }
  const cut = g.path.lastIndexOf("/");
  const f = { places, src: { place: g.place, path: g.path.slice(0, cut) || "/", sel: new Set() } };
  const alt = (g.variants || []).find((v) => (v.container === "pkg") !== (g.container === "pkg") && !v.dir);
  const e = { name: g.path.slice(cut + 1), size: g.size || 0, dir: !!g.dir, alt, title: g.title, platform: g.platform };
  const onPeer = (peerGames || []).find((p) => (p.games || []).some((x) => x.title_id === g.title_id));
  // Ce que la bibliothèque a de ce jeu : son format (et PS4 / PS5, fake ou officiel pour un .pkg), l'autre format s'il
  // y en a un, ses mises à jour et ses DLC en .pkg (jamais pris pour le jeu), un backport.
  const ups = g.updates || [], dlcs = g.dlcs || [];
  const info = [T("Sur %s", g.place_label), g.dir ? T("dossier") : g.container === "pkg" && pkgDesc(g.pkg) ? pkgDesc(g.pkg) : "." + g.container, (g.platform || "").toUpperCase(),
    g.size ? size(g.size) : "", g.version ? T("Version %s", g.version) : "", g.title_id,
    alt ? T("aussi en %s", alt.container === "pkg" ? pkgDesc(alt.pkg) || ".pkg" : "." + alt.container) : "",
    ups.length === 1 ? (ups[0].version ? T("mise à jour %s en .pkg", ups[0].version) : T("une mise à jour en .pkg")) : ups.length > 1 ? T("%d mises à jour en .pkg", ups.length) : "",
    dlcs.length ? T("%d DLC en .pkg", dlcs.length) : "",
    g.backport ? (g.backport_fw ? T("backport disponible (%s)", g.backport_fw) : T("backport disponible")) : "", onPeer ? T("déjà sur %s", onPeer.name) : ""].filter(Boolean).join(" · ");
  // Ses mises à jour et ses DLC en .pkg : installés par la console, une fois le jeu installé (même parcours : la PS5, puis le format).
  const extra = (x, label, title) => {
    const c = x.path.lastIndexOf("/");
    const fx = { places, src: { place: g.place, path: x.path.slice(0, c) || "/", sel: new Set() } };
    return { label, run: () => installFrom(fx, { name: x.path.slice(c + 1), size: x.size || 0, dir: false, title, platform: g.platform }) };
  };
  const items = [{ label: T("Installer…"), hint: info, run: () => installFrom(f, e) }];
  for (const u of ups) items.push(extra(u, u.version ? T("Installer la mise à jour %s…", u.version) : T("Installer la mise à jour…"), g.title + " · " + (u.version ? T("mise à jour %s", u.version) : T("mise à jour"))));
  for (const d of dlcs) { const dn = d.path.slice(d.path.lastIndexOf("/") + 1).replace(/\.pkg$/i, ""); items.push(extra(d, T("Installer le DLC « %s »…", dn), g.title + " · DLC " + dn)); }
  openMenu(anchor, items, "", g.title);
}
// Outils de la console (comme la télé) : payloads de Payload Manager à démarrer ou arrêter, processus en marche, applis outils.
async function loadToolsCard() {
  const box = $("#tools-card");
  if (!box) return;
  let st;
  try { st = await api("/tools"); } catch (e) { box.innerHTML = `<h4>${T("Outils de la console")}</h4><p class="hint">${esc(e.message)}</p>`; return; }
  const shown = new Set();
  const rows = [];
  for (const p of st.payloads || []) {
    if (p.pid > 0) shown.add(p.pid);
    const auto = p.autoload ? " · " + T("au démarrage de la console") : "";
    if (p.protected) { rows.push(`<p>${esc(T("%s — protégé", p.name) + auto)}</p>`); continue; }
    rows.push(p.pid > 0
      ? `<p>${esc(p.name)} <span class="hint">${esc(T("en marche") + auto)}</span> <button class="secondary" data-stop="${p.pid}" data-name="${esc(p.proc || p.file)}">${esc(T("Arrêter"))}</button></p>`
      : `<p>${esc(p.name)} <span class="hint">${esc(T("arrêté") + auto)}</span> <button class="secondary" data-start="${esc(p.key)}" data-name="${esc(p.file)}">${esc(T("Démarrer"))}</button></p>`);
  }
  for (const p of st.processes || []) {
    if (shown.has(p.pid)) continue;
    rows.push(p.protected ? `<p>${esc(T("%s — protégé", p.name))}</p>`
      : `<p>${esc(p.name)} <span class="hint">pid ${p.pid}</span> <button class="secondary" data-stop="${p.pid}" data-name="${esc(p.name)}">${esc(T("Arrêter"))}</button></p>`);
  }
  for (const a of st.apps || []) rows.push(`<p>${esc(a.title)} <button class="secondary" data-open="${esc(a.title_id)}">${esc(T("Ouvrir"))}</button></p>`);
  box.innerHTML = `<h4>${T("Outils de la console")}</h4>
    <p class="hint">${esc(T("Les outils installés (Payload Manager et ses payloads), lancés ou arrêtés d'ici, sans rien modifier chez eux. Jamais pendant une partie ; kstuff et notre moteur sont protégés."))}</p>
    ${rows.join("") || `<p class="hint">${esc(T("Aucun outil trouvé (Payload Manager absent)"))}</p>`}`;
  const act = async (path, body, title, note) => {
    if (!await ask(title, `<p class="hint">${esc(note)}</p>`, T("Oui"), T("Annuler"))) return;
    try { await post(path, body); toast(T("C'est fait")); } catch (e) { toast(e.message); }
    loadToolsCard();
  };
  box.querySelectorAll("[data-start]").forEach((b) => (b.onclick = () => act("/tools/start", { key: b.dataset.start }, T("Démarrer %s ?", b.dataset.name),
    b.dataset.name === "shadowmountplus.elf" ? T("Le programme installé dans Payload Manager, lancé par notre moteur. Notre ShadowMount intégré s'arrête d'abord (jamais les deux).")
      : T("Le programme installé dans Payload Manager, lancé par notre moteur. Jamais pendant une partie."))));
  box.querySelectorAll("[data-stop]").forEach((b) => (b.onclick = () => act("/tools/stop", { pid: Number(b.dataset.stop), name: b.dataset.name }, T("Arrêter %s ?", b.dataset.name),
    b.dataset.name === "shadowmountplus.elf" ? T("Il s'arrête à sa façon (fichier STOP) : il démonte proprement les jeux avant. Notre ShadowMount intégré prend le relais.")
      : T("Le processus est arrêté tout de suite ; ce qu'il faisait est interrompu."))));
  box.querySelectorAll("[data-open]").forEach((b) => (b.onclick = async () => { try { await post("/tools/open", { title_id: b.dataset.open }); } catch (e) { toast(e.message); } }));
}
function bindUpdates() {
  loadLaunchCard();
  loadMountingCard();
  loadToolsCard();
  loadGamelibsCard();
  const vload = $("#v-load");
  if (vload) vload.onclick = async () => {
    const box = $("#v-list");
    try {
      const j = await api("/update/versions");
      const inst = j.installed, rec = j.recommended;
      box.innerHTML = `<div class="list">${(j.versions || []).slice(0, 10).map((v) => {
        const tag = v.version === inst ? T("installée") : v.version === rec ? T("recommandée") : v.channel === "beta" ? T("bêta") : !v.tested ? T("test") : "";
        return `<div class="row"><div class="grow"><div class="t">${esc(v.version)}${tag ? ` · <span class="hint">${esc(tag)}</span>` : ""}</div><div class="d">${esc(v.date ? mgDate(new Date(v.date + "T12:00:00").getTime() / 1000, false) : "")} · ${esc(T(v.title || ""))}</div></div>
          <div class="btns">${v.version === inst ? "" : `<button data-ver="${esc(v.version)}">${T("Installer")}</button>`}</div></div>`; }).join("") || `<p class="hint">${T("Aucune version dans la liste")}</p>`}</div>`;
      box.querySelectorAll("[data-ver]").forEach((b) => b.onclick = async () => {
        const ver = b.dataset.ver, older = ver.localeCompare(inst, undefined, { numeric: true }) < 0;
        const note = older ? T("Version plus ancienne : la version %s ne sera plus proposée automatiquement ; une recherche à la main la montre toujours.", inst)
                           : T("Fichiers vérifiés, retour arrière en cas d'échec ; le moteur redémarre ensuite.");
        if (!await ask(T("Installer la version %s ?", ver), `<p class="hint">${esc(note)}</p>`, T("Installer"))) return;
        try { await post("/update/version", { version: ver }); toast(T("Installation de la version %s…", ver)); refresh(true); } catch (e) { toast(e.message); }
      });
    } catch (e) { box.innerHTML = `<p class="hint">${esc(e.message)}</p>`; }
  };
  const powerTitles = { reboot: T("Redémarrer la console ?"), rest: T("Mettre la console en mode repos ?"), off: T("Éteindre la console ?") };
  document.querySelectorAll("[data-power]").forEach((b) => b.onclick = async () => {
    if (!await ask(powerTitles[b.dataset.power], `<p class="hint">${esc(T("Refusé pendant une partie ou une copie en cours."))}</p>`, T("Confirmer"))) return;
    try { await post("/power", { action: b.dataset.power }); toast(T("Dans un instant…")); } catch (e) { toast(e.message); }
  });
  if (!state.changelog) api("/changelog?limit=60").then((c) => { state.changelog = c; const h = $("#history"); if (h) h.innerHTML = changelogHtml(c); }).catch(() => {});
  document.querySelectorAll("[data-u]").forEach((b) => b.onclick = async () => {
    const a = b.dataset.u, u0 = (state.status || {}).update || {};
    try {
      if (a === "check") await post("/update/check");
      else if (a === "install") await post("/update/install");
      else if (a === "restart") { state.restartAt = Date.now() + 10000; tickRestart(); }
      else if (a === "cancel") { state.restartAt = 0; }
      else if (a === "rollback") {
        if (!await ask(T("Revenir à la version %s ?", u0.previous), `<p class="hint">${esc(T("La version d'avant est réinstallée (fichiers vérifiés), puis le moteur redémarre. La version actuelle ne sera plus proposée automatiquement ; une recherche à la main la montre toujours."))}</p>`, T("Revenir"))) return;
        await post("/update/rollback"); toast(T("Retour à la version %s…", u0.previous));
      }
      else if (a === "relaunch") { if (await ask(T("Redémarrer l'application télé ?"), `<p class="hint">${T("Elle se ferme et se rouvre toute seule dans 3 secondes. Les sauvegardes en cours continuent.")}</p>`, T("Redémarrer"))) { await post("/update/relaunch-app", { delay: 3 }); toast(T("L'application télé redémarre…")); } }
      else if (a === "save") { state.settings = await post("/settings", { update_source: $("#u-source").value.trim() }); toast(T("Source enregistrée")); }
      else if (a === "center-open") { window.open(`${location.protocol}//${location.hostname}:52372/`, "_blank", "noopener"); return; }
      else if (a === "center") {
        const has = ((state.status || {}).suite || {}).PPSA99951;
        if (!await ask(has ? T("Mettre à jour PS5 Center ?") : T("Installer PS5 Center ?"), `<p class="hint">${esc(T("Jamais pendant une partie. Rien n'est changé dans Backup Center."))}</p>`, T("Confirmer"))) return;
        await post("/apps/install", { tid: "PPSA99951" }); toast(T("PS5 Center : recherche puis installation…"));
      }
      refresh(true); settings();
    } catch (e) { toast(e.message); }
  });
  const auto = $("#u-auto");
  if (auto) auto.onchange = async () => { state.settings = await post("/settings", { update_auto_check: auto.checked }); toast(T("Réglage enregistré")); };
  const autoInst = $("#u-autoinst");
  if (autoInst) autoInst.onchange = async () => { state.settings = await post("/settings", { update_auto_install: autoInst.checked }); toast(T("Réglage enregistré")); };
  const channel = $("#u-channel");
  if (channel) channel.onchange = async () => {
    if (channel.value === "beta" && !(await ask(T("Recevoir les versions bêta ?"), `<p class="hint">${esc(T("Les bêtas arrivent avant les versions stables, pour les essayer. Elles peuvent contenir des défauts ; « Revenir à la version d'avant » reste possible. Repassez en Stable à tout moment."))}</p>`, T("Passer en bêta")))) { channel.value = "stable"; return; }
    state.settings = await post("/settings", { update_channel: channel.value }); toast(T("Réglage enregistré"));
  };
}
function tickRestart() {
  if (!state.restartAt) return;
  if (Date.now() >= state.restartAt) {
    state.restartAt = 0;
    post("/update/restart-engine").then(() => toast(T("Le moteur redémarre…"))).catch((e) => toast(e.message));
    return;
  }
  if (state.tab === "settings" && state.settingsSection === "updates") settings();
  setTimeout(tickRestart, 1000);
}


// ---- Transferts : d'un appareil à l'autre (PS5, disques, Switch, NAS) -----------------------------
// Comme la télé : DEPUIS / VERS / QUE FAIRE ?, puis le choix des éléments et des options, le suivi,
// et la sauvegarde complète de la console. Un jeu en cours d'utilisation n'est jamais touché.
const TR_ACTIONS = [[T("Copier"), T("L'original reste. Vérifié fichier par fichier (empreinte).")], [T("Déplacer"), T("Copie vérifiée, puis l'original est supprimé. Libère de la place.")],
  [T("Compresser"), T("Jeu PS5 en image .ffpfsc : souvent 30 à 40 % de place en moins.")], [T("Synchroniser"), T("Sauvegardes : garder la plus récente des deux côtés.")]];
const TR_CATS = [["game_ps5", T("Jeux PS5")], ["game_ps4", T("Jeux PS4")], ["app", T("Applications")], ["rom", "ROM"], ["pkg", T("Fichiers d'installation")]];
// Les paquets .pkg des disques, comme des éléments de Transferts › Copier (clé « pkg:<chemin> »), comme la télé.
const trPkgs = () => (state.packages || []).map((x) => ({ key: "pkg:" + x.path, kind: "pkg", title: x.title || x.title_id || x.path.split("/").pop(), title_id: x.title_id || "",
  place: (x.disk || {}).id || "", image_type: ".pkg", components: [{ part: "game", bytes: x.size || 0 }] }));
const NATIVE = "installé (.pkg)";  // jeu installé par la console depuis un .pkg : il part en paquet « Titre [ID].pkg »
const FULL_CATS = [["accounts", T("Comptes"), T("utilisateurs, identifiant de compte, activation hors ligne"), false], ["saves", T("Sauvegardes de jeux"), T("images chiffrées + versions lisibles"), false],
  ["games", T("Jeux"), T("leurs inscriptions (les images restent sur vos disques)"), false], ["images", T("Tous les jeux (images et installés)"), T("l'interne, les clés USB, l'étendu et ceux installés par la console"), false],
  ["homebrew", T("Applications homebrew et leurs données"), T("émulateurs, profils, thèmes, BIOS (/data)"), false], ["settings", T("Démarrage et réglages"), T("payloads au démarrage, shadowmount, kstuff"), false],
  ["captures", T("Captures et vidéos"), T("photos, clips"), false], ["system", T("Système (expert)"), T("registre, bases des applis · restauration guidée seulement"), true]];
const activeState = (s) => ["queued", "running", "paused"].includes(s);
const itemBytes = (it, saves) => it.components.reduce((a, c) => a + (saves || c.part !== "save" ? c.bytes : 0), 0);

function trDevices() {
  const disks = state.places.filter((p) => p.type === "usb" || p.type === "internal");
  const v = [{ id: "ps5", name: T("Cette PS5"), sub: disks.length ? disks.map((p) => p.type === "internal" ? T("Interne") : p.label).join(" · ") : T("tous ses disques"),
    kind: "ps5", icon: "ps5", free: disks.reduce((a, p) => a + p.free, 0), hasFree: false }];
  for (const p of disks) v.push({ id: p.id, name: p.type === "internal" ? T("Stockage interne") : p.label, sub: p.type === "internal" ? "PS5 · " + T("interne") : T("Disque USB") + " · " + p.mount,
    kind: p.type, icon: p.type === "usb" ? "usb" : "ps5", free: p.free, hasFree: true });
  // Rangés par famille : NAS, nuage (logo du service), Switch.
  const cloudy = (t) => t === "s3" || t === "gdrive" || t === "onedrive" || t === "dropbox" || t === "mega" || t === "share";
  const svcName = (r) => ({ gdrive: "Google Drive", dropbox: "Dropbox", onedrive: "OneDrive" })[r.type] || ({ b2: "Backblaze B2", aws: "Amazon S3" })[(r.config || {}).service] || "S3";
  const fam = (r) => r.type === "switch" ? 2 : cloudy(r.type) ? 1 : 0;
  for (const r of state.remotes.slice().sort((a, b) => fam(a) - fam(b))) {
    const c = r.config || {};
    if (r.type === "share") { v.push({ id: r.id, name: r.name, sub: T("Partage · lecture seule · %s", shareLeft(c)), kind: "share", readonly: true, icon: null, cloud: cloudIcon(c.host), free: 0, hasFree: false }); continue; }
    v.push({ id: r.id, name: r.name, sub: r.type === "switch" ? "Switch · " + (c.host || "") : cloudy(r.type) ? T("Nuage · %s", svcName(r)) : T("NAS · %s", c.host || ""),
      kind: r.type, icon: r.type === "switch" ? "switch" : cloudy(r.type) ? null : "nas", cloud: cloudy(r.type) ? cloudIcon(r.type, c.service) : "", free: 0, hasFree: false });
  }
  // Autres PS5 jumelées : chacun de leurs disques est une destination (sauvegarde vérifiée, comme vers le NAS).
  for (const p of state.places.filter((x) => x.type === "peer")) v.push({ id: p.id, name: p.label, sub: T("Autre PS5 · %s libres", size(p.free)), kind: "peer", icon: "ps5", free: p.free, hasFree: true });
  return v;
}
// Dernière carte des rangées DEPUIS / VERS : ajouter un NAS sans quitter Transferts (il apparaît ensuite ici).
const addNasCard = `<button class="tr-dev tr-add" data-add-nas><span class="dev-ico">${ICONS.cloud}</span><span class="grow"><b>${T("+ Ajouter un service")}</b><span class="hint">${T("NAS, nuage, Switch, PS5…")}</span></span></button>`;
function trFromTo() {
  const devs = trDevices(), tr = state.tr;
  let from = devs.find((d) => d.id === tr.from) || devs[0];
  tr.from = from.id;
  let to = devs.find((d) => d.id === tr.to && d.id !== from.id);
  if (!to || to.readonly) { to = devs.find((d) => d.id !== from.id && d.kind !== "switch" && d.id !== "ps5" && !d.readonly) || devs.find((d) => d.id !== from.id && !d.readonly) || from; tr.to = to.id; }
  return { devs, from, to };
}
function trItems(from) {
  const tr = state.tr;
  if (!["ps5", "usb", "internal"].includes(from.kind)) return [];
  const kind = tr.action === 2 ? "game_ps5" : TR_CATS[tr.cat][0];  // Compresser : jeux PS5 seulement
  if (kind === "pkg" && !state.packagesAt) loadPackages().then(() => { if (state.tab === "transfers" && tr.screen === "choice") render(); });
  // Paquets .pkg : aussi les jeux installés par la console (même clé que dans Jeux PS5 / PS4 : une seule sélection)
  const all = kind === "pkg" ? trPkgs().concat(state.items.filter((it) => it.image_type === NATIVE)) : state.items.filter((it) => it.kind === kind);
  return all.filter((it) => from.kind === "ps5" || it.place === from.id).sort((a, b) => a.title.localeCompare(b.title));
}
const devCard = (d, { chosen = false, disabled = false, attr = "" } = {}) => `<button class="tr-dev ${chosen ? "chosen" : ""}" ${disabled ? "disabled" : ""} ${attr}>
  <span class="dev-ico">${d.cloud || ICONS[d.icon]}</span><span class="grow"><b>${esc(d.name)}</b><span class="hint">${esc(d.sub)}</span>
  ${d.hasFree || d.free ? `<span class="hint ${chosen ? "accent" : ""}">${T("%s libres", size(d.free))}</span>` : ""}</span></button>`;

function transfers() {
  if (!state.overview) loadOverview();
  if (!state.images || Date.now() - state.imagesAt > 20000) loadImages().then(() => { if (state.tab === "transfers" && state.tr.screen === "choice") render(); });
  ({ main: trMain, choice: trChoice, progress: trProgress, full: trFull, sync: trSync, files: trFiles })[state.tr.screen]();
}
function trBack(to = "main") {
  if (state.tr.fromBackups) {  // B22 : ouvert depuis Sauvegardes › Sauvegarde complète : on y revient
    state.tr.fromBackups = false;
    if (state.tr.screen === "full" && to === "main") { state.tr.screen = "main"; mg.place = "full"; setTab("backups"); return; }
  }
  state.tr.screen = to; if (to === "progress") state.tr.mgrTab = -1; window.scrollTo(0, 0); render(true); }

// ---- Transferts › Synchroniser : synchros habituelles, puis « Nouvelle synchro » (côté A, côté B) ----------
// Côtés possibles : une Switch, Eden / ProsperoEden, un NAS, un compte PS5, un disque USB. Au début, seules les paires
// déjà prises en charge par le moteur sont actives (Switch ⇄ Eden / ProsperoEden) ; les autres sont « bientôt ».
function openSync(a = "") {
  const tr = state.tr;
  if (a) { tr.syncA = a; if (tr.syncB === a) tr.syncB = ""; if (!syncSupported(a, tr.syncB || "")) tr.syncB = ""; }
  tr.screen = "sync"; tr.action = 3;
  if (state.tab === "transfers") { window.scrollTo(0, 0); render(true); } else setTab("transfers");
}
function syncSides() {
  const out = [];
  for (const r of state.remotes.filter((x) => x.type === "switch")) out.push({ spec: "switch:" + r.id, name: r.name, sub: "Switch", icon: ICONS.switch, ok: true });
  for (const root of edenRoots()) out.push({ spec: "eden:" + root, name: edenName(root), sub: T("Émulateur Switch sur la PS5"), icon: ICONS.ps5, ok: true });
  for (const r of state.remotes.filter((x) => x.type === "ftp" || x.type === "smb" || x.type === "webdav" || x.type === "sftp" || x.type === "nfs")) out.push({ spec: "nas:" + r.id, name: r.name, sub: "NAS", icon: ICONS.nas, ok: false });
  for (const a of consoleAccounts()) out.push({ spec: "ps5:" + a.user_id, name: a.name, sub: T("Compte PS5"), icon: ICONS.ps5, ok: false });
  for (const p of state.places.filter((x) => x.type === "usb")) out.push({ spec: "usb:" + p.id, name: p.label, sub: T("Disque USB"), icon: ICONS.usb, ok: false });
  return out;
}
const syncSupported = (a, b) => (a.startsWith("switch:") && b.startsWith("eden:")) || (a.startsWith("eden:") && b.startsWith("switch:"));
const syncIsDiff = (e) => ["a_newer", "b_newer", "same_day"].includes(e.status);
// Synchros habituelles : chaque Switch ⇄ chaque Eden, plus celles gardées dans ce navigateur.
function syncPairs() {
  let kept = [];
  try { kept = JSON.parse(localStorage.getItem("pbc-sync-pairs") || "[]"); } catch (e) {}
  const keys = [];
  for (const r of state.remotes.filter((x) => x.type === "switch")) for (const root of edenRoots()) keys.push(`switch:${r.id}|eden:${root}`);
  for (const k of Array.isArray(kept) ? kept : []) { const [a, b] = k.split("|"); if (!keys.includes(k) && !keys.includes(b + "|" + a)) keys.push(k); }
  const sides = syncSides();
  return keys.map((k) => k.split("|")).filter(([a, b]) => sides.some((s) => s.spec === a) && sides.some((s) => s.spec === b));
}
function keepPair(a, b) {
  let kept = [];
  try { kept = JSON.parse(localStorage.getItem("pbc-sync-pairs") || "[]"); } catch (e) {}
  if (!Array.isArray(kept)) kept = [];
  if (!kept.includes(a + "|" + b) && !kept.includes(b + "|" + a)) kept.push(a + "|" + b);
  try { localStorage.setItem("pbc-sync-pairs", JSON.stringify(kept)); } catch (e) {}
}
function trSync() {
  const tr = state.tr;
  if (!state.edenProfiles && !loadEden.p) loadEden().then(() => { if (state.tab === "transfers" && tr.screen === "sync") trSync(); });
  const sides = syncSides(), pairs = syncPairs();
  if (tr.syncA && !sides.some((s) => s.spec === tr.syncA)) tr.syncA = "";
  if (tr.syncB && !sides.some((s) => s.spec === tr.syncB)) tr.syncB = "";
  if (tr.syncA && !tr.syncB) { const b = sides.find((s) => s.ok && syncSupported(tr.syncA, s.spec)); if (b) tr.syncB = b.spec; }  // l'autre côté le plus probable
  const A = sides.find((s) => s.spec === tr.syncA), B = sides.find((s) => s.spec === tr.syncB);
  const ready = !!(A && B && A.spec !== B.spec), supported = ready && syncSupported(A.spec, B.spec);
  const cache = state.syncCache || {};
  const pairState = (a, b) => {
    const c = cache[a + "|" + b] || cache[b + "|" + a];
    if (!c) return [T("Jamais comparées"), "muted"];
    const n = c.data.entries.filter(syncIsDiff).length;
    return n ? [T("%d sauvegarde(s) différente(s)", n), "warn"] : [T("Tout est pareil"), "ok"];  // des sauvegardes, comme la télé
  };
  const side = (spec) => sides.find((s) => s.spec === spec);
  const sideCard = (s, which) => {
    const mine = which === "a" ? tr.syncA : tr.syncB, other = which === "a" ? tr.syncB : tr.syncA;
    return `<button class="tr-dev ${mine === s.spec ? "chosen" : ""}" data-side-${which}="${esc(s.spec)}" ${s.ok && s.spec !== other ? "" : "disabled"}>
      <span class="dev-ico">${s.icon}</span><span class="grow"><b>${esc(s.name)}</b><span class="hint">${esc(s.sub)}</span>${s.ok ? "" : `<span class="tag soon">${T("bientôt")}</span>`}</span></button>`;
  };
  const kept = pairs.some(([a, b]) => (a === tr.syncA && b === tr.syncB) || (a === tr.syncB && b === tr.syncA));
  $("#view").innerHTML = `<div class="tr-sync"><div class="eyebrow tr-crumb"><button class="link" id="tr-back">‹ ${T("Retour")}</button> ${T("TRANSFERTS")} · ${T("SYNCHRONISER")}</div>
    <h1>${T("Synchroniser")}</h1>
    <p class="sub">${T("Même partie des deux côtés : jeu par jeu, l'app montre où la partie va le plus loin, puis copie dans le sens choisi, avec aperçu.")}</p>
    <div class="tr-label">${T("SYNCHROS HABITUELLES")}</div>
    ${pairs.length ? `<div class="sync-pairs">${pairs.map(([a, b], i) => { const [txt, tone] = pairState(a, b), sa = side(a), sb = side(b);
      const on = (a === tr.syncA && b === tr.syncB) || (a === tr.syncB && b === tr.syncA);
      return `<button class="sync-pair ${on ? "chosen" : ""}" data-pair="${i}"><span class="pair-imgs"><span class="dev-ico">${sa.icon}</span><span class="sync-arrow">⇄</span><span class="dev-ico">${sb.icon}</span></span>
        <span class="grow"><b>${esc(sa.name)} ⇄ ${esc(sb.name)}</b><span class="pstate ${tone}">${esc(txt)}</span><span class="hint ${on ? "accent" : ""}">${esc(T("Comparer et synchroniser ›"))}</span></span></button>`; }).join("")}</div>`
      : `<p class="hint">${T("Aucune pour l'instant : choisissez les deux côtés ci-dessous.")}</p>`}
    <div class="tr-label">${T("NOUVELLE SYNCHRO : CHOISISSEZ LES DEUX CÔTÉS")} <button class="link" id="sync-swap">⇅ ${T("Inverser")}</button></div>
    <div class="tr-label side-label">${T("CÔTÉ A")}</div><div class="tr-devs" data-scroll="sync-a">${sides.map((s) => sideCard(s, "a")).join("")}</div>
    <div class="tr-label side-label">${T("CÔTÉ B")}</div><div class="tr-devs" data-scroll="sync-b">${sides.map((s) => sideCard(s, "b")).join("")}</div>
    <p class="hint">${T("Pour l'instant, seules les paires Switch ⇄ Eden / ProsperoEden sont prises en charge ; NAS, compte PS5 et disque USB arrivent bientôt.")}</p>
    ${!ready ? "" : supported ? `<div class="actions"><b class="grow">${esc(A.name)} ⇄ ${esc(B.name)}</b>${kept ? "" : `<button class="secondary" id="sync-keep">${T("Garder en synchro habituelle")}</button>`}</div><div id="sync-host"></div>`
      : `<div class="empty">${T("Cette paire arrive bientôt.")}</div>`}</div>`;
  $("#tr-back").onclick = () => trBack();
  $$("[data-pair]").forEach((b) => b.onclick = () => { [tr.syncA, tr.syncB] = pairs[+b.dataset.pair]; trSync(); });
  $$("[data-side-a]").forEach((b) => b.onclick = () => { tr.syncA = b.dataset.sideA; if (!syncSupported(tr.syncA, tr.syncB || "")) tr.syncB = ""; trSync(); });
  $$("[data-side-b]").forEach((b) => b.onclick = () => { tr.syncB = b.dataset.sideB; trSync(); });
  $("#sync-swap").onclick = () => { [tr.syncA, tr.syncB] = [tr.syncB, tr.syncA]; trSync(); };
  if ($("#sync-keep")) $("#sync-keep").onclick = () => { keepPair(tr.syncA, tr.syncB); toast(T("Ajoutée aux synchros habituelles")); trSync(); };
  if (supported) { state.syncA = tr.syncA; state.syncB = tr.syncB; syncView(); }
}

// Bulles groupées (comme la télé) : cette PS5, chaque autre PS5, NAS, nuage, Switch ; un clic ouvre ses éléments.
function trGroups(devs) {
  const g = [];
  const add = (key, name, d) => { let x = g.find((y) => y.key === key); if (!x) g.push(x = { key, name, members: [] }); x.members.push(d); };
  for (const d of devs) {
    if (d.kind === "ps5" || d.kind === "internal" || d.kind === "usb") add("ps5", T("Cette PS5"), d);
    else if (d.kind === "peer") add(d.id.split(":").slice(0, 2).join(":"), d.name.split(" · ")[0], d);
    else if (d.kind === "share") add("share", T("Partages reçus"), d);
    else if (["s3", "gdrive", "onedrive", "dropbox", "mega"].includes(d.kind)) add("cloud", T("Nuage"), d);
    else if (d.kind === "switch") add("switch", "Switch", d);
    else add("nas", "NAS", d);
  }
  // Même ordre que la télé : Cette PS5, les autres PS5, les consoles (Switch), les NAS, le nuage.
  const rank = (k) => k === "ps5" ? 0 : k === "switch" ? 3 : k === "nas" ? 4 : k === "cloud" ? 5 : k === "share" ? 6 : 2;
  return g.map((x, i) => [x, i]).sort((a, b) => rank(a[0].key) - rank(b[0].key) || a[1] - b[1]).map((x) => x[0]);
}
function trGroupRow(devs, zone, chosen, disabledId) {
  const tr = state.tr, open = tr.open && tr.open[zone];
  const attr = (d) => zone === "from" ? `data-from="${esc(d.id)}"` : `data-to="${esc(d.id)}"`;
  const card = (d, label) => devCard(label ? { ...d, name: label } : d, { chosen: d.id === chosen, disabled: d.id === disabledId, attr: attr(d) });
  const groups = trGroups(devs);
  const rowParts = groups.map((g) => {
    if (g.members.length === 1) return card(g.members[0]);
    const has = g.members.find((d) => d.id === chosen);
    const icon = g.key === "cloud" || g.key === "share" ? ICONS.cloud : g.key === "nas" ? ICONS.nas : g.key === "switch" ? ICONS.switch : ICONS.ps5;
    return `<button class="tr-dev tr-group ${has ? "chosen" : ""} ${open === g.key ? "open" : ""}" data-group-${zone}="${esc(g.key)}"><span class="dev-ico">${icon}</span><span class="grow"><b>${esc(g.name)}</b><span class="hint">${esc(has ? has.name : g.members.map((d) => d.name.split(" · ")[0]).join(" · "))}</span></span><span class="tr-count">${g.members.length} ›</span></button>`;
  });
  const row = rowParts.join("");
  const og = groups.find((g) => g.key === open && g.members.length > 1);
  const sub = og ? `<div class="tr-sub">${og.members.map((d) => card(d, d.kind === "ps5" ? T("Tous ses disques") : d.kind === "peer" ? d.name.split(" · ").slice(1).join(" · ") || d.name : "")).join("")}</div>` : "";
  // Comme la télé : la PS5 d'abord, « + Ajouter un service » ensuite.
  const first = groups.length && groups[0].key === "ps5" ? 1 : 0;
  return `<div class="tr-devs" data-scroll="tr-${zone}">${rowParts.slice(0, first).join("")}${addNasCard}${rowParts.slice(first).join("")}</div>${sub}`;
}
// B14 : bandeau « En cours » (comme la télé) : le transfert qui tourne, %, vitesse, temps restant, et la file ; un clic ouvre le gestionnaire.
function trBand() {
  const cur = state.tasks.find((t) => t.state === "running");
  if (!cur) return "";
  const p = cur.progress || {}, q = state.tasks.filter((t) => t.state === "queued").length;
  let line = cur.title || TASK_KINDS[cur.type] || T("Tâche");
  if (p.bytes_total) {
    line += ` · ${Math.min(100, Math.round((p.bytes_done / p.bytes_total) * 100))} %`;
    if (cur.bytes_per_second > 0) line += T(" · %s/s · reste %s", size(cur.bytes_per_second), duration((p.bytes_total - p.bytes_done) / cur.bytes_per_second));
  }
  if (q) line += " · " + T("et %d en attente", q);
  return `<button class="tr-band" id="tr-band">${SPIN} <b>${T("EN COURS")}</b> · ${esc(line)}</button>`;
}
function trMain() {
  const tr0 = state.tr, simple0 = !(state.settings && state.settings.transfers_expert) && !tr0.fromSet;
  if (simple0) { const all = trFromTo().devs, ps5 = all.find((d) => d.kind === "ps5"); if (ps5 && tr0.from !== ps5.id) { tr0.from = ps5.id; if (tr0.to === tr0.from) tr0.to = ""; } }  // B13 : depuis cette PS5, tous ses disques
  const tr = state.tr, { devs, from, to } = trFromTo();
  tr.open = tr.open || {};
  const running = state.tasks.filter((t) => t.state === "running").length, waiting = state.tasks.filter((t) => activeState(t.state) && t.state !== "running").length;
  const expert = !!(state.settings && state.settings.transfers_expert);  // B13 : mode simple par défaut, comme la télé
  $("#view").innerHTML = `<h1>${T("Transferts")} <button class="secondary small" id="tr-mode">${expert ? T("Passer en mode simple") : T("Passer en mode expert")}</button></h1>
    <p class="sub">${T("Copier, déplacer ou compresser jeux, applis et ROM entre vos appareils.")}</p>
    ${trBand()}
    ${simple0 ? "" : `<div class="tr-label">${T("DEPUIS")} <button class="link" id="tr-swap">⇅ ${T("Inverser")}</button></div>
    ${trGroupRow(devs, "from", from.id, "")}`}
    <div class="tr-label">${simple0 ? T("VERS OÙ ?") : T("VERS")} ${simple0 ? `<span class="hint">${T("depuis cette PS5, tous ses disques")}</span> <button class="link" id="tr-from-pick">${T("Choisir d'où ça part…")}</button>` : expert ? "" : `<button class="link" id="tr-from-reset">${T("Repartir de cette PS5")}</button>`}</div>
    ${trGroupRow(devs.filter((d) => !d.readonly), "to", to.id, "")}
    <div class="tr-label">${T("QUE FAIRE ?")}</div>
    <div class="tr-actions ${expert ? "" : "simple"}">${TR_ACTIONS.map(([n, t], i) => expert || i < 2 ? `<button class="tr-action ${tr.action === i ? "chosen" : ""}" data-action="${i}"><b>${n}</b><span class="hint">${t}</span></button>` : "").join("")}</div>
    ${tr.sel.size ? `<p class="hint">${T("%d élément(s) déjà coché(s).", tr.sel.size)}</p>` : ""}
    <div class="tr-bottom ${expert ? "" : "simple"}">
      <button class="tr-big full" id="tr-full"><b>${T("Sauvegarde complète de la PS5")}</b><span class="hint">${T("Comptes, sauvegardes, jeux, homebrews, réglages : tout cocher, tout retrouver après une remise à zéro.")}</span></button>
      ${expert ? `<button class="tr-big" id="tr-files"><b>${T("Fichiers")}</b><span class="hint">${T("Copier ou déplacer n'importe quels fichiers ou dossiers, d'un endroit à l'autre.")}</span></button>` : ""}
      <button class="tr-big" id="tr-pkgs"><b>${T("Fichiers d'installation")}</b><span class="hint">${esc((() => { const L = state.packages || []; if (!state.packages) return T("Recherche des paquets…"); return L.length ? T("%d fichier(s) d'installation (.pkg) · %s", L.length, size(L.reduce((a, x) => a + (x.size || 0), 0))) : T("aucun sur les disques : ils servent à réinstaller un jeu sans le retélécharger"); })())}</span></button>
      <button class="tr-big" id="tr-progress"><b>${T("Transferts en cours")} ${running ? SPIN : ""}</b><span class="hint ${running ? "accent" : ""}">${T("%d en cours", running)} · ${T("%d en attente", waiting)}</span></button>
    </div>`;
  if ($("#tr-band")) $("#tr-band").onclick = () => trBack("progress");
  $("#tr-mode").onclick = async () => {
    try { state.settings = await post("/settings", { transfers_expert: !expert }); toast(expert ? T("Mode simple : Copier ou Déplacer") : T("Mode expert : compresser, synchroniser, sauvegarde complète, fichiers")); trMain(); }
    catch (e) { toast(e.message); }
  };
  $$("[data-add-nas]").forEach((b) => b.onclick = () => addService());
  $$("[data-from]").forEach((b) => b.onclick = () => { tr.from = b.dataset.from; tr.open.from = ""; if (tr.to === tr.from) tr.to = ""; tr.sel.clear(); trMain(); });
  $$("[data-to]").forEach((b) => b.onclick = () => { tr.to = b.dataset.to; tr.open.to = ""; trMain(); });
  $$("[data-group-from]").forEach((b) => b.onclick = () => { tr.open.from = tr.open.from === b.dataset.groupFrom ? "" : b.dataset.groupFrom; trMain(); });
  $$("[data-group-to]").forEach((b) => b.onclick = () => { tr.open.to = tr.open.to === b.dataset.groupTo ? "" : b.dataset.groupTo; trMain(); });
  if ($("#tr-swap")) $("#tr-swap").onclick = () => { [tr.from, tr.to] = [tr.to, tr.from]; tr.sel.clear(); trMain(); };
  if ($("#tr-from-pick")) $("#tr-from-pick").onclick = (ev) => openMenu(ev.currentTarget, devs.filter((d) => d.kind !== "add" && d.kind !== "share").map((d) => ({ label: d.name, run: () => { tr.from = d.id; tr.fromSet = true; if (tr.to === tr.from) tr.to = ""; tr.sel.clear(); trMain(); } })), "", T("D'où ça part ?"));
  if ($("#tr-from-reset")) $("#tr-from-reset").onclick = () => { tr.fromSet = false; tr.sel.clear(); trMain(); };
  $$("[data-action]").forEach((b) => b.onclick = () => {
    tr.action = +b.dataset.action;
    // Synchroniser (et toute action avec une Switch) : l'écran Synchroniser, la Switch déjà choisie comme côté A.
    if (tr.action === 3 || from.kind === "switch" || to.kind === "switch") {
      const sw = [from, to].find((d) => d.kind === "switch");
      openSync(sw ? "switch:" + sw.id : "");
      return;
    }
    if (from.id === to.id && tr.action !== 2) { toast(T("Même disque : seulement pour Compresser (l'image est écrite à côté du jeu).")); return; }
    if (from.id === to.id) toast(T("Compresser sur le même disque : l'image est écrite à côté du jeu, vérifiée, et le jeu d'origine reste en place."));
    if (from.kind === "peer") { toast(T("Depuis l'autre PS5 : ouvrez Backup Center sur elle et envoyez vers celle-ci.")); return; }
    if (to.kind === "peer" && tr.action === 2) { toast(T("Compresser vers l'autre PS5 : bientôt. Copiez, puis compressez là-bas.")); return; }
    if (from.kind === "ftp") {  // depuis le NAS : ses sauvegardes, remises sur la PS5
      if (to.kind === "ftp") { openShareFiles(from.id); toast(T("D'un NAS à l'autre : choisissez les dossiers (ex. PBC Backup), puis le NAS de destination. Copie vérifiée.")); return; }  // B9
      if (tr.action !== 0) { toast(T("Depuis le NAS, on copie (restaure) : l'original reste sur le NAS.")); tr.action = 0; }
      tr.sel.clear(); tr.backups = null;
    }
    tr.screen = "choice"; window.scrollTo(0, 0); render(true);
  });
  if ($("#tr-full")) $("#tr-full").onclick = () => {
    if (["ps5", "internal", "switch"].includes(to.kind)) { const d = devs.find((x) => x.kind === "usb" || x.kind === "ftp"); if (d) tr.to = d.id; }
    tr.fullTo = tr.fullTo || (devs.find((x) => x.kind === "usb" || x.kind === "ftp") || {}).id || "";
    trBack("full");
  };
  $("#tr-progress").onclick = () => trBack("progress");
  if ($("#tr-files")) $("#tr-files").onclick = () => trBack("files");
  $("#tr-pkgs").onclick = (ev) => openPackages(ev.currentTarget);
  if (!state.packagesAt || Date.now() - state.packagesAt > 10000) {  // le nombre sur la carte, comme la télé
    const before = JSON.stringify(state.packages || null);
    loadPackages().then(() => { if (before !== JSON.stringify(state.packages) && state.tab === "transfers" && $("#tr-pkgs") && !document.querySelector(".modal, .popmenu")) render(); });
  }
}

// ---- Transferts › Paquets .pkg (docs/PLAN-paquets-fpkg.md, lot 2) — comme la télé : la liste, puis les outils d'un paquet --
async function loadPackages() {
  try { state.packages = ((await imagesList(true)).images || []).filter((x) => x.container === "pkg"); } catch (e) { state.packages = state.packages || []; }
  state.packagesAt = Date.now();
}
function packageLine(x) {
  const v = x.validation;
  const st = x.running ? T("en cours de jeu") : v === "ok" ? T("✓ vérifié le %s", mgDate(x.validated_at).split(" ")[0]) : v === "bad" ? T("paquet abîmé") : T("jamais vérifié");
  return [x.title || x.title_id, T((x.disk || {}).label || ""), size(x.size || 0), st].join(" · ");
}
async function openPackages(anchor) {
  await loadPackages();
  const L = state.packages || [];
  if (!L.length) { toast(T("Aucun paquet .pkg sur les disques : Outils d'un jeu › Créer un paquet .pkg")); return; }
  openMenu(anchor, [...L.map((x) => ({ label: packageLine(x), run: () => openPackage(anchor, x) })), { label: T("Fermer"), run: () => {} }],
    T("Les paquets .pkg des disques de cette console (créés ici, Orbit…) : choisissez-en un pour le vérifier, le copier, le déplacer ou le supprimer."), T("Paquets .pkg"));
}
function openPackage(anchor, x) {
  const name = x.title || x.title_id;
  const task = async (body) => {
    try {
      const pl = await post("/images/plan", body);
      if (pl && pl.ok === false) { toast(pl.error || T("Opération impossible")); return; }
      await post("/tasks", body); toast(T("Ajouté aux tâches : suivez-le dans Transferts › Transferts en cours")); state.packagesAt = 0; refresh(true);
    } catch (e) { toast(e.message); }
  };
  openMenu(anchor, [
    { label: T("Vérifier le paquet"), run: () => task({ type: "validate_image", source: x.path }) },
    { label: T("Installer…"), run: () => openInstall(anchor, x.path, name, x.size || 0, true) },
    { label: T("Copier ou déplacer vers un autre disque…"), run: () => {
      const disk = x.disk || {};
      const dests = (state.places || []).filter((p) => (p.type === "internal" || p.type === "usb") && p.id !== disk.id && p.mount !== disk.mount).map((p) => ({
        label: p.label + " · " + T("%s libres", size(p.free || 0)), run: () => {
          const dir = (p.mount === "/user" ? "/data" : p.mount) + "/homebrew";
          openMenu(anchor, [{ label: T("Copier (l'original reste)"), run: () => task({ type: "transfer", source: x.path, target_dir: dir, mode: "copy" }) },
            { label: T("Déplacer (copie vérifiée, puis l'original retiré)"), run: () => task({ type: "transfer", source: x.path, target_dir: dir, mode: "move" }) },
            { label: T("Annuler"), run: () => {} }], "", T("« %s » vers %s", name, p.label));
        } }));
      if (!dests.length) { toast(T("Aucun autre disque sur cette console")); return; }
      openMenu(anchor, [...dests, { label: T("Annuler"), run: () => {} }], T("Copie vérifiée ; un paquet .pkg n'est jamais inscrit dans ShadowMount."), T("Copier ou déplacer vers un autre disque…"));
    } },
    { label: T("Envoyer vers un NAS, le nuage ou une autre PS5…"), run: () => {
      const dests = (state.places || []).filter((p) => !p.readonly && (p.type === "ftp" || p.type === "peer")).map((p) => ({ label: p.label, run: async () => {
        try { await post("/packages/send", { path: x.path, place: p.id }); toast(T("Ajouté aux tâches : suivez-le dans Transferts › Transferts en cours")); refresh(true); } catch (e) { toast(e.message); }
      } }));
      if (!dests.length) { toast(T("Aucun NAS, nuage ni autre PS5 : Appareils › + Ajouter un service")); return; }
      openMenu(anchor, [...dests, { label: T("Annuler"), run: () => {} }], T("Copie vérifiée ; l'original reste. Autre PS5 : dans son dossier de jeux ; NAS ou nuage : dans « Paquets .pkg »."), T("Envoyer « %s »", name));
    } },
    { label: T("Supprimer ce paquet…"), cls: "danger", run: async () => {
      if (!(await ask(T("Supprimer « %s » ?", name), `<p>${esc(T("Le jeu, son image ou son dossier ne sont pas touchés : seulement ce fichier .pkg."))}</p>`, T("Oui, supprimer ce paquet pour de bon")))) return;
      try { await post("/packages/delete", { path: x.path, confirm: "SUPPRIMER" }); toast(T("Paquet supprimé")); state.packagesAt = 0; render(); } catch (e) { toast(e.message); }
    } },
    { label: T("Fermer"), run: () => {} },
  ], x.path, name + " · " + T("paquet .pkg"));
}

// ---- Transferts › Fichiers : deux colonnes (DEPUIS / VERS), n'importe quels fichiers ou dossiers --------------------
// Le moteur copie ou déplace (tâche « files ») : jamais d'écrasement (identique sauté, différent gardé « (2) »),
// chaque fichier vérifié, l'original retiré seulement après une copie vérifiée de tout (Déplacer).
const FILE_KINDS = { here: "Cette PS5", peer: "Autre PS5", nas: "NAS", switch: "Switch", share: "Partage" };
const parentDir = (p) => { const i = p.lastIndexOf("/"); return i <= 0 ? "/" : p.slice(0, i); };
const childDir = (p, name) => (p === "/" ? "" : p) + "/" + name;
async function filesOpen(side, place, path) {
  const f = state.tr.files, s = f[side];
  s.place = place; s.loading = true; s.error = ""; if (side === "src") s.sel = new Set();
  const p = (f.places || []).find((x) => x.id === place) || {};
  s.path = path || p.root || "/";
  trFiles();
  try { const j = await api(`/files/list?place=${encodeURIComponent(place)}&path=${encodeURIComponent(s.path)}`); s.entries = j.entries || []; s.free = j.free; }
  catch (e) { s.entries = []; s.error = e.message; }
  s.loading = false;
  if (state.tab === "transfers" && state.tr.screen === "files") trFiles();
}
function filesUp(side) {
  const f = state.tr.files, s = f[side], p = (f.places || []).find((x) => x.id === s.place) || {}, root = p.root || "/";
  if (s.path === root || s.path === "/") return;
  const up = parentDir(s.path);
  filesOpen(side, s.place, up.length < root.length ? root : up);
}
// « Installer… » d'un jeu vu dans Fichiers, où qu'il soit (la source) : la cible est une PS5 — celle-ci ou une autre — et un
// de ses disques, jamais un NAS ; copie vérifiée, puis montée ou installée par la console (comme la télé).
async function installFrom(f, e) {
  const sp = (f.places || []).find((x) => x.id === f.src.place) || {};
  const dests = (f.places || []).filter((p) => (p.kind === "here" || p.kind === "peer") && !p.readonly && p.id !== sp.id);
  if (!dests.length) { toast(T("Aucune PS5 ni disque où l'installer")); return; }
  window.__instDst = "";
  const opts = dests.map((p) => {
    const label = p.kind === "peer" ? placeText(p.label) : T("cette PS5 · %s", placeText(p.label));
    return `<label class="radio"><input type="radio" name="inst-dst" value="${esc(p.id)}" onchange="window.__instDst=this.value"><span class="grow">${esc(T("L'installer sur %s", label))}${p.free ? ` · <span class="hint">${esc(T("%s libres", size(p.free)))}</span>` : ""}</span></label>`;
  }).join("");
  const shown = e.title || e.name;
  const ok = await ask(T("Installer « %s » · depuis %s", shown, sp.label || ""), `<p class="hint">${esc(T("Copie vérifiée vers le disque choisi, puis montée ou installée. Jamais pendant une partie ; la source reste là où elle est."))}</p>${opts}`, T("Suivant"), T("Annuler"));
  if (!ok) return;
  const dst = window.__instDst, dp = dests.find((p) => p.id === dst);
  if (!dp) { toast(T("Choisissez où l'installer")); return; }
  // L'image et le .pkg de ce jeu (le second rangé à côté, s'il y en a un) : les formats possibles sur cette cible.
  const path = childDir(f.src.path, e.name), pkg = !e.dir && /\.pkg$/i.test(e.name);
  const q = { src_place: sp.id, dst_place: dst, free: dp.free || 0, platform: e.platform || "" };
  if (pkg) { q.pkg_path = path; q.pkg_size = e.size || 0; } else { q.image_path = path; q.image_size = e.size || 0; q.image_dir = !!e.dir; }
  if (e.alt && e.alt.path) { if (pkg && e.alt.container !== "pkg" && !e.alt.dir) { q.image_path = e.alt.path; q.image_size = e.alt.size || 0; } if (!pkg && e.alt.container === "pkg") { q.pkg_path = e.alt.path; q.pkg_size = e.alt.size || 0; } }
  let r;
  try { r = await post("/install/options", q); } catch (err) { toast(err.message); return; }
  const label = dp.kind === "peer" ? placeText(dp.label) : T("cette PS5 · %s", placeText(dp.label));
  // Les .pkg nommés par ce que dit leur en-tête (fake PKG PS5, PKG PS4…) et par leur fichier : on sait lequel on prend.
  const pd = pkgDesc(r.pkg), pkgFile = (q.pkg_path || "").split("/").pop();
  const names = { image: e.dir ? T("Installer le dossier") : T("Installer l'image (.%s)", (q.image_path || "").split(".").pop()),
    pkg: pd ? T("Lancer depuis le .pkg (%s) avec Kraken", pd) : T("Lancer depuis le .pkg avec Kraken"),
    console: pd ? T("Installer le .pkg (%s) par la console", pd) : T("Installer le .pkg par la console"), convert: T("Convertir en .pkg puis l'installer") };
  const list = (r.options || []).filter((o) => names[o.as]);
  if (!list.length) { toast(T("Ce format ne s'installe pas")); return; }
  window.__instAs = (list.find((o) => o.ok) || {}).as || "";
  const radios = list.map((o) => {
    let sub = o.ok ? T("%d étapes · ~%s", o.steps.length, duration(o.eta)) + (o.as === "convert" ? " · " + T("%s libres nécessaires pendant la conversion", size(o.need)) : "") : T("impossible") + " : " + T(o.why || "");
    if ((o.as === "pkg" || o.as === "console") && pkgFile) sub += " · " + pkgFile;
    if (o.note) sub += " · " + T(o.note);
    return `<label class="radio"><input type="radio" name="inst-as" value="${o.as}" ${o.ok ? "" : "disabled"} ${o.as === window.__instAs ? "checked" : ""} onchange="window.__instAs=this.value"><span class="grow">${esc(names[o.as])} · <span class="hint">${esc(sub)}</span></span></label>`;
  }).join("");
  if (!await ask(T("%s → %s", shown, label), `${radios}<p class="hint">${esc(T("Le temps est estimé d'après les vitesses mesurées les fois d'avant ; il se précise pendant. On peut tout arrêter à n'importe quelle étape : ce qui a été copié est retiré, la source n'est jamais touchée."))}</p>`, T("Installer"), T("Annuler"))) return;
  const as = window.__instAs;
  if (!as) { toast(T("Ce format ne s'installe pas")); return; }
  const srcPath = as === "image" || as === "convert" ? q.image_path : q.pkg_path, bytes = as === "image" || as === "convert" ? q.image_size : q.pkg_size;
  try {
    await post("/install/from", { src_place: sp.id, path: srcPath, dir: as === "image" && !!e.dir, dst_place: dst, how: as === "console" ? "console" : "mount", as, size: bytes, title: shown });
    toast(T("Installation lancée : suivez ses étapes dans Transferts en cours")); if (f.src.sel) f.src.sel.clear(); refresh(true); trBack("progress");
  } catch (err) { toast(err.message); }
}
// Textes venus du moteur (raisons, notes d'une installation), traduits à l'affichage (T(o.why), T(rep.note)).
const INSTALL_ENGINE_TEXTS = [T("kstuff absent"), T("pas assez de place"), T("conversion : seulement sur cette PS5 pour l'instant"), T("l'autre PS5 ne répond pas"), T("l'autre PS5 a une version trop ancienne pour les .pkg"), T("ShadowMountPlus l'inscrit dès que l'application est fermée"),
  T("mise à jour : elle s'installe par la console, une fois le jeu installé"), T("contenu additionnel : il s'installe par la console, une fois le jeu installé"),
  T("jeu PS4 : Kraken ne lance que des .pkg PS5"), T("paquet officiel de Sony : Kraken ne lance que des fake PKG"), T("jeu PS4 : la conversion fabrique un .pkg PS5"),
  T("paquet officiel : il lui faut sa licence pour se lancer")];
// Une installation par étapes : « Étape 2 sur 4 · Conversion en .pkg · 43 % · reste ~31 min », et ses étapes en pastilles.
function jobStepName(k, rep) {
  return k === "copy" ? T("Copie depuis %s", rep.source || "") : k === "verify" ? T("Vérification") : k === "convert" ? T("Conversion en .pkg") : k === "cleanup" ? T("Rangement")
    : rep.as === "console" ? T("Installation par la console") : rep.as === "image" ? T("Montage (ShadowMount)") : T("Installation (Kraken)");
}
function jobLine(t) {
  const rep = t.report || {}, steps = rep.steps || [], cur = Math.min(rep.cur || 0, steps.length - 1), p = t.progress || {};
  if (!steps.length) return "";
  if (t.state === "done") return rep.note ? T(rep.note) : T("Installé") + " · " + placeText(rep.target);
  let line = T("Étape %d sur %d", cur + 1, steps.length) + " · " + jobStepName(steps[cur].key, rep);
  if (p.bytes_total) line += " · " + Math.min(100, Math.floor((p.bytes_done / p.bytes_total) * 100)) + " %";
  if (t.bytes_per_second > 0) line += " · " + size(t.bytes_per_second) + "/s";
  if (rep.eta > 0 && t.state === "running") line += " · " + T("reste") + " ~" + duration(rep.eta);
  return line;
}
function jobStepsHtml(t) {
  const rep = t.report || {};
  return `<div class="job-steps">${(rep.steps || []).map((s, i) => `<span class="${s.state === "done" ? "done" : i === rep.cur && t.state === "running" ? "now" : s.state === "failed" ? "bad" : ""}">${i + 1}. ${esc(jobStepName(s.key, rep))}${s.state === "done" && s.ended && s.started ? " ✓ " + duration(Math.max(1, s.ended - s.started)) : ""}</span>`).join("")}</div>`;
}
// « Installer depuis ce PC… » (navigateur seulement) : un fichier de jeu du PC (image ou .pkg) envoyé par morceaux de
// 64 Mo vers la PS5 choisie — reprise après une coupure (upload/status) — puis monté ou installé par la console.
// Un seul envoi à la fois ; le navigateur ne lit que le morceau en cours (jamais tout le fichier en mémoire).
async function installFromPc(f) {
  if (state.uploading) { toast(T("Un envoi est déjà en cours")); return; }
  const dests = (f.places || []).filter((p) => (p.kind === "here" || p.kind === "peer") && !p.readonly);
  if (!dests.length) { toast(T("Aucune PS5 ni disque où l'installer")); return; }
  window.__upFile = null; window.__instDst = ""; window.__instHow = "mount";
  const opts = dests.map((p) => `<label class="radio"><input type="radio" name="up-dst" value="${esc(p.id)}" onchange="window.__instDst=this.value"><span class="grow">${esc(T("L'installer sur %s", p.kind === "peer" ? placeText(p.label) : T("cette PS5 · %s", placeText(p.label))))}${p.free ? ` · <span class="hint">${esc(T("%s libres", size(p.free)))}</span>` : ""}</span></label>`).join("");
  const html = `<p class="hint">${esc(T("Choisissez un fichier de jeu sur ce PC (.pkg, .exfat, .ffpkg, .ffpfsc), puis la PS5 et le disque où l'installer. L'envoi reprend là où il s'est arrêté si la connexion coupe."))}</p>
    <input type="file" accept=".pkg,.exfat,.ffpkg,.ffpfsc,.ffpfs" onchange="window.__upFile=this.files[0]||null">${opts}
    <p class="hint">${esc(T("Un .pkg : le monter (lancé depuis le paquet) ou l'installer par la console."))}</p>
    <label class="radio"><input type="radio" name="up-how" value="mount" checked onchange="window.__instHow=this.value"><span class="grow">${esc(T("Le copier et le monter (lancé depuis le paquet)"))}</span></label>
    <label class="radio"><input type="radio" name="up-how" value="console" onchange="window.__instHow=this.value"><span class="grow">${esc(T("Le copier et l'installer par la console"))}</span></label>`;
  if (!await ask(T("Installer depuis ce PC"), html, T("Envoyer"), T("Annuler"))) return;
  const file = window.__upFile, place = window.__instDst, how = /\.pkg$/i.test(file ? file.name : "") ? window.__instHow : "mount";
  if (!file) { toast(T("Choisissez un fichier")); return; }
  if (!place) { toast(T("Choisissez où l'installer")); return; }
  const dp = dests.find((p) => p.id === place) || {};
  if (dp.free && file.size + 512 * 1024 * 1024 > dp.free) { toast(T("Pas assez de place sur %s", dp.label)); return; }
  state.uploading = true;
  const bar = document.createElement("div");
  bar.className = "toast"; bar.style.bottom = "70px";
  document.body.appendChild(bar);
  const q = (o) => `place=${encodeURIComponent(place)}&name=${encodeURIComponent(file.name)}` + (o === undefined ? "" : `&offset=${o}`);
  try {
    let off = (await api("/upload/status?" + q())).size || 0;  // reprise
    if (off > file.size) off = 0;
    const CH = 64 * 1024 * 1024, t0 = Date.now(), off0 = off;
    while (off < file.size) {
      const end = Math.min(file.size, off + CH);
      bar.textContent = T("Envoi de %s : %s / %s", file.name, size(off), size(file.size)) + (off > off0 ? " · " + size((off - off0) / ((Date.now() - t0) / 1000)) + "/s" : "");
      let r, tries = 0;
      for (;;) {
        try { r = await fetch("/api/v2/upload/chunk?" + q(off), { method: "PUT", headers: { "X-PBC-Token": state.token }, body: file.slice(off, end) }); }
        catch (e) { r = null; }
        if (r && r.ok) break;
        if (++tries >= 5) throw new Error(r ? (await r.json().catch(() => ({}))).error || T("Envoi interrompu") : T("Envoi interrompu : relancez-le, il reprendra là où il s'est arrêté"));
        await new Promise((ok) => setTimeout(ok, 2000 * tries));
        off = (await api("/upload/status?" + q())).size || 0;  // le moteur dit ce qu'il a vraiment reçu
      }
      off = (await r.json()).size || end;
    }
    bar.textContent = T("Envoi terminé : installation…");
    const j = await post("/upload/done", { place, name: file.name, size: file.size, how });
    toast(j.task ? T("Copie lancée : le jeu sera installé une fois la copie vérifiée (Transferts en cours)")
      : how === "console" ? T("Installation demandée : la console l'installe en arrière-plan (sa notification montre l'avancement)")
      : j.result && j.result.by === "krakenmount" ? T("Rangé dans le dossier de jeux : Kraken Mount le monte et l'inscrit")
      : /\.pkg$/i.test(file.name) ? T("Préparation lancée : le jeu apparaîtra sur l'écran d'accueil et se lancera depuis son .pkg")
      : T("Rangé dans le dossier de jeux de ce disque : ShadowMount le monte dans quelques secondes"));
    refresh(true);
  } catch (e) { toast(e.message); }
  finally { state.uploading = false; bar.remove(); }
}
function trFiles() {
  const tr = state.tr;
  if (!tr.files) tr.files = { places: null, src: { sel: new Set(), entries: [] }, dst: { entries: [] } };
  const f = tr.files;
  if (!f.places && !f.loadingPlaces) {
    f.loadingPlaces = true;
    api("/files/places").then((p) => {
      f.places = p;
      const here = p.filter((x) => x.kind === "here");
      if (f.pendingSrc && p.find((x) => x.id === f.pendingSrc)) filesOpen("src", f.pendingSrc);  // lien reçu ouvert depuis Téléchargements
      else if (here[0]) filesOpen("src", here[0].id);
      f.pendingSrc = "";
      if (here[1] || here[0]) filesOpen("dst", (here[1] || here[0]).id);
    }).catch((e) => toast(e.message)).finally(() => { f.loadingPlaces = false; });
  }
  const placeOpts = (cur) => (f.places || []).map((p) => `<option value="${esc(p.id)}" ${p.id === cur ? "selected" : ""}>${esc(T(FILE_KINDS[p.kind] || p.kind))} · ${esc(p.label)}</option>`).join("");
  const rows = (side) => {
    const s = f[side];
    if (s.loading) return `<p class="hint">${T("Chargement…")}</p>`;
    if (s.error) return `<p class="hint warn">${esc(s.error)}</p>`;
    const up = `<div class="frow"><span></span><button class="link" data-up="${side}">‹ ${T("Dossier parent")}</button><em></em></div>`;
    const list = (s.entries || []).map((e) => `<div class="frow">${side === "src" ? `<input type="checkbox" data-pick="${esc(e.name)}" ${s.sel.has(e.name) ? "checked" : ""}>` : `<span></span>`}
      ${e.dir ? `<button class="link" data-open="${side}" data-name="${esc(e.name)}">📁 ${esc(e.name)}</button>` : `<span>📄 ${esc(e.name)}</span>`}
      <em>${e.dir ? "" : size(e.size)}</em></div>`).join("");
    return up + (list || `<p class="hint">${T("Dossier vide")}</p>`);
  };
  const selSize = (f.src.entries || []).filter((e) => f.src.sel.has(e.name)).reduce((a, e) => a + (e.dir ? 0 : e.size), 0);
  const ro = !!((f.places || []).find((x) => x.id === f.src.place) || {}).readonly;  // lien reçu : on télécharge, rien d'autre
  // « Installer… » (comme la télé) : un seul élément coché, et c'est un jeu (image, .pkg ou dossier).
  const instEntry = f.src.sel.size === 1 ? (f.src.entries || []).find((e) => f.src.sel.has(e.name) && (e.dir || /\.(pkg|exfat|ffpkg|ffpfsc|ffpfs)$/i.test(e.name))) : null;
  $("#view").innerHTML = `<div class="eyebrow tr-crumb"><button class="link" id="tr-back">‹ ${T("Retour")}</button> ${T("TRANSFERTS")} · ${T("Fichiers")}</div>
    <h1>${T("Fichiers")}</h1>
    <p class="sub">${T("Rien n'est jamais écrasé : un fichier identique est sauté, un fichier différent est gardé à côté « (2) ». Chaque fichier est vérifié.")}</p>
    <div class="btns"><button class="secondary" id="f-from-pc">${T("Installer depuis ce PC…")}</button><button class="secondary" id="f-gamelib">${T("Utiliser comme bibliothèque de jeux")}</button></div>
    <div class="fpanes">
      <div class="card fpane"><h4>${T("DEPUIS")}</h4><select id="f-src-place">${placeOpts(f.src.place)}</select>
        <div class="fpath">${esc(f.src.path || "")}</div><div class="flist">${rows("src")}</div></div>
      <div class="fmid">${ro ? `<button id="f-copy" ${f.src.sel.size ? "" : "disabled"}>${T("Télécharger")} →</button><p class="hint">${T("Partage en lecture seule")}</p>` : `<button id="f-copy" ${f.src.sel.size ? "" : "disabled"}>${T("Copier")} →</button><button class="secondary" id="f-move" ${f.src.sel.size ? "" : "disabled"}>${T("Déplacer")} →</button>
        <button class="danger" id="f-delete" ${f.src.sel.size ? "" : "disabled"}>${T("Supprimer…")}</button>`}
        ${instEntry ? `<button class="secondary" id="f-install">${T("Installer…")}</button>` : ""}
        <p class="hint">${f.src.sel.size ? T("%d élément(s)", f.src.sel.size) + (selSize ? " · " + size(selSize) : "") : T("Cochez des fichiers ou des dossiers")}</p></div>
      <div class="card fpane"><h4>${T("VERS")}</h4><select id="f-dst-place">${placeOpts(f.dst.place)}</select>
        <div class="fpath">${esc(f.dst.path || "")}${f.dst.free ? ` · <span class="hint">${T("%s libres", size(f.dst.free))}</span>` : ""}</div>
        <div class="flist">${rows("dst")}</div><button class="secondary" id="f-mkdir">＋ ${T("Nouveau dossier")}</button></div>
    </div>`;
  $("#tr-back").onclick = () => trBack("main");
  $("#f-from-pc").onclick = () => installFromPc(f);
  $("#f-gamelib").onclick = async () => {
    const sp = (f.places || []).find((x) => x.id === f.src.place) || {};
    if (!f.src.path || sp.kind === "switch") { toast(T("Ouvrez d'abord le dossier des jeux, à gauche")); return; }
    if (!await ask(T("Utiliser comme bibliothèque de jeux"), `<p>${esc((sp.label || "") + " · " + f.src.path)}</p><p class="hint">${esc(T("Ses jeux (images, .pkg, dossiers de jeu) sont lus en fond et montrés dans l'Accueil et la Bibliothèque, prêts à installer. Rien n'y est modifié."))}</p>`, T("Ajouter"), T("Annuler"))) return;
    try { await post("/gamelibs/add", { place: f.src.place, path: f.src.path }); state.gamelibAt = 0; toast(T("Bibliothèque de jeux ajoutée : ses jeux apparaissent bientôt dans « À installer »")); } catch (e) { toast(e.message); }
  };
  $("#f-src-place").onchange = (e) => filesOpen("src", e.target.value);
  $("#f-dst-place").onchange = (e) => filesOpen("dst", e.target.value);
  $$("[data-up]").forEach((b) => b.onclick = () => filesUp(b.dataset.up));
  $$("[data-open]").forEach((b) => b.onclick = () => { const s = f[b.dataset.open]; filesOpen(b.dataset.open, s.place, childDir(s.path, b.dataset.name)); });
  $$("[data-pick]").forEach((c) => c.onchange = () => { if (c.checked) f.src.sel.add(c.dataset.pick); else f.src.sel.delete(c.dataset.pick); trFiles(); });
  $("#f-mkdir").onclick = async () => {
    let name = ""; window.__fNew = "";
    const ok = await ask(T("Nouveau dossier"), `<input id="f-newname" class="input" placeholder="${esc(T("Nom du dossier"))}" oninput="window.__fNew=this.value">`, T("Créer"));
    name = (window.__fNew || "").trim();
    if (!ok || !name || /[\/\\]/.test(name) || name === "." || name === "..") { if (ok) toast(T("Nom de dossier invalide")); return; }
    try { await post("/files/mkdir", { place: f.dst.place, path: childDir(f.dst.path, name) }); filesOpen("dst", f.dst.place, childDir(f.dst.path, name)); }
    catch (e) { toast(e.message); }
  };
  const go = async (move) => {
    const src = f.src, dst = f.dst, names = [...src.sel];
    const sp = (f.places || []).find((x) => x.id === src.place) || {}, dp = (f.places || []).find((x) => x.id === dst.place) || {};
    const what = `<p>${esc(T("%d élément(s)", names.length))} · ${esc(T(FILE_KINDS[sp.kind] || ""))} ${esc(sp.label || "")} ${esc(src.path)} → ${esc(T(FILE_KINDS[dp.kind] || ""))} ${esc(dp.label || "")} ${esc(dst.path)}</p>
      <p class="hint">${esc(move ? T("Déplacer : les originaux sont retirés seulement après une copie vérifiée de tout.") : T("Copier : les originaux restent."))}</p>`;
    if (sp.readonly) {  // depuis un lien reçu : un téléchargement, suivi dans Téléchargements
      if (!await ask(T("Télécharger ?"), what.replace(esc(T("Copier : les originaux restent.")), esc(T("Pause et reprise sans repartir de zéro. Chaque fichier est vérifié ; rien n'est jamais écrasé."))), T("Télécharger"))) return;
      try { await post("/files/copy", { src_place: src.place, src_dir: src.path, names, dst_place: dst.place, dst_dir: dst.path, move: false }); toast(T("Téléchargement lancé : suivez-le dans Téléchargements")); src.sel.clear(); refresh(true); setTab("downloads"); }
      catch (e) { toast(e.message); }
      return;
    }
    if (!await ask(move ? T("Déplacer ?") : T("Copier ?"), what, move ? T("Déplacer") : T("Copier"))) return;
    try {
      await post("/files/copy", { src_place: src.place, src_dir: src.path, names, dst_place: dst.place, dst_dir: dst.path, move });
      toast(move ? T("Déplacement lancé") : T("Copie lancée")); src.sel.clear(); refresh(true); trBack("progress");
    } catch (e) { toast(e.message); }
  };
  $("#f-copy").onclick = () => go(false);
  if (instEntry) $("#f-install").onclick = () => installFrom(f, instEntry);
  if (ro) return;
  $("#f-move").onclick = () => go(true);
  // « Supprimer » : trois validations — la liste, « définitif », puis taper SUPPRIMER. Le moteur refuse les endroits protégés.
  $("#f-delete").onclick = async () => {
    const src = f.src, names = [...src.sel], sp = (f.places || []).find((x) => x.id === src.place) || {};
    if (sp.kind === "peer") { toast(T("Suppression sur l'autre PS5 : pas encore possible")); return; }
    const picked = (src.entries || []).filter((e) => src.sel.has(e.name)), folders = picked.filter((e) => e.dir).length;
    const bytes = picked.reduce((a, e) => a + (e.dir ? 0 : e.size), 0);
    const list = `<ul>${names.slice(0, 12).map((n) => `<li>${esc(n)}</li>`).join("")}${names.length > 12 ? `<li>${esc(T("… et %d autre(s)", names.length - 12))}</li>` : ""}</ul>`;
    const what = `<p>${esc(T(FILE_KINDS[sp.kind] || ""))} ${esc(sp.label || "")} · ${esc(src.path)}</p>${list}
      <p class="hint">${bytes ? esc(T("Fichiers : %s", size(bytes))) + (folders ? " · " : "") : ""}${folders ? esc(T("%d dossier(s), avec tout leur contenu", folders)) : ""}</p>`;
    if (!await ask(T("Supprimer %d élément(s) ?", names.length), what, T("Continuer"))) return;
    if (!await ask(T("Définitif"), `<p>${esc(T("Définitif : pas de corbeille."))}</p>`, T("Continuer"))) return;
    window.__fDel = "";
    if (!await ask(T("Dernière confirmation"), `<p>${esc(T("Tapez SUPPRIMER pour confirmer."))}</p><input class="input" autocomplete="off" oninput="window.__fDel=this.value">`, T("Supprimer"))) return;
    if ((window.__fDel || "").trim().toUpperCase() !== "SUPPRIMER") { toast(T("Suppression annulée")); return; }
    try {
      await post("/files/delete", { place: src.place, dir: src.path, names, confirm: "SUPPRIMER" });
      toast(T("Suppression lancée : suivez-la dans Transferts en cours")); src.sel.clear(); refresh(true); trBack("progress");
    } catch (e) { toast(e.message); }
  };
}

// ---- Téléchargements : ce qui arrive d'Internet (liens reçus), à part de Transferts ----------------------------------
const dlTasks = (active) => (state.tasks || []).filter((t) => t.origin === "download" && (active ? ["running", "queued", "paused"].includes(t.state) : ["done", "failed", "cancelled"].includes(t.state)))
  .sort((a, b) => active ? 0 : (b.finished || 0) - (a.finished || 0));
const dlPlace = (id) => { const p = (state.places || []).find((x) => x.id === id); return !p ? id || "" : p.type === "internal" ? T("Interne") : p.label; };
function openShareFiles(id) {
  const tr = state.tr;
  tr.files = { places: null, pendingSrc: id, src: { sel: new Set(), entries: [] }, dst: { entries: [] } };
  tr.screen = "files";
  setTab("transfers");
}
// Notifications à lui : téléchargement fini, lien qui expire dans moins d'un jour (une fois chacun).
function dlNotify() {
  const first = !state.dlSeen;
  state.dlSeen = state.dlSeen || new Set();
  state.dlWarned = state.dlWarned || new Set();
  for (const t of dlTasks(false)) {
    if (state.dlSeen.has(t.id)) continue;
    state.dlSeen.add(t.id);
    if (first) continue;
    const p = t.progress || {}, secs = Math.max(1, (t.finished || 0) - (t.started || 0));
    toast(t.state === "done" ? T("Téléchargé : %s (%s, %s/s)", t.title, size(p.bytes_total || 0), size((p.bytes_total || 0) / secs)) : t.state === "failed" ? T("Téléchargement en échec : %s", t.title) : T("Téléchargement arrêté"));
  }
  const now = Date.now() / 1000;
  for (const r of (state.remotes || []).filter((x) => x.type === "share")) {
    const exp = (r.config || {}).expires;
    if (!exp || exp - now > 86400 || state.dlWarned.has(r.id)) continue;
    state.dlWarned.add(r.id);
    toast(T("Le lien « %s » expire bientôt : Téléchargements › Actions › Garder plus longtemps", r.name));
  }
  const n = dlTasks(true).length, c = $("#dl-count");
  if (c) c.textContent = n ? String(n) : "";
  // B14 : « ↓ 2 » dans l'en-tête, depuis tous les onglets (comme la télé) ; un clic ouvre le gestionnaire des transferts.
  const moving = (state.tasks || []).filter((t) => t.state === "running" || t.state === "queued").length, mb = $("#moving-btn");
  if (mb) {
    mb.classList.toggle("hidden", !moving);
    $("#moving-count").textContent = String(moving);
    mb.onclick = () => { setTab("transfers"); trBack("progress"); };
  }
}
// BitTorrent (comme la télé) : la liste vient du moteur ; ajouter un lien magnet ou un .torrent en choisissant le disque.
// Orbit / BlackBox (passerelle, étape 1 : voir) — comme la télé : une barre sous « POUR LES DEUX », la liste, le détail.
async function loadAppsDl() { try { state.appsDl = await api("/apps-downloads"); } catch (e) { state.appsDl = { apps: [], items: [], temps: [] }; } state.appsDlAt = Date.now(); }
function appsDlPresent() { return ((state.appsDl || {}).apps || []).some((a) => a.present); }
function appsDlState(x) {
  const pc = (a, b) => (b > 0 ? Math.floor((a * 100) / b) : 0);
  if (x.state === "done") {
    let out = T("terminé");
    if (x.installed) out += " · " + T("installé");
    if (x.shadow_mount === "confirmed") out += " · " + T("image montée"); else if (x.shadow_mount) out += " · " + T("image pas encore montée");
    return out;
  }
  if (x.state === "missing") return T("fichier introuvable");
  if (x.state === "extracting") return T("extraction %d %%", pc(x.extracted || 0, x.extract_total || 0));
  if (x.state === "queued") return T("en attente");
  if (x.state === "paused") return T("en pause · %s sur %s", size(x.received || 0), size(x.total || 0));
  if (x.state === "error") return x.error || T("en échec");
  return T("téléchargement %d %%", pc(x.received || 0, x.total || 0));
}
function appsDlSummary() {
  const d = state.appsDl || {}, items = d.items || [], temps = d.temps || [], miss = items.filter((x) => x.state === "missing").length;
  if (!items.length && !temps.length) return T("rien de leur part pour l'instant");
  let out = T("%d téléchargement(s)", items.length);
  if (miss) out += " · " + T("%d introuvable(s)", miss);
  if (temps.length) out += " · " + T("fichiers de passage : %d (%s)", temps.length, size(d.temp_bytes || 0));
  return out;
}
// Menu « Commencer » (maquette docs/maquettes/commencer.html) : sept étapes, leur état vient du moteur, comme la télé.
async function loadStart() {
  state.startAt = Date.now();
  try { state.start = await api("/start"); } catch (e) { state.start = state.start || null; }
}
// B4 : pourquoi chaque étape, et ce qu'on en fait (comme la télé).
// C24 : l'étape « suite » ne se montre que si PS5 Center manque ici et n'a pas été refusée (comme la télé).
function startHidden(x) { return x.id === "suite" && (x.state === "skip" || !(x.missing || []).includes("PPSA99951")); }
function startWhy(id) { return ({ suite: T("Voir ce que fait chaque PS5, jouer à distance, la boutique : une appli de plus, avec le même moteur."), restore: T("Après une remise à zéro, la sauvegarde complète et le coffre ramènent tout : réglages, appareils, plans."), places: T("La console seule peut lâcher : choisissez une clé USB, un NAS ou un nuage où vont les copies."), vault: T("Vos connexions (NAS, nuages, Switch) chiffrées avec la sauvegarde : après une remise à zéro, rien à retaper."), full: T("Toute la PS5 d'un coup (comptes, parties, jeux, homebrews, réglages), à remettre sur cette PS5 dans le bon ordre."), plans: T("On oublie toujours : un plan sauvegarde vos parties chaque nuit, ou après chaque partie."), pair: T("Envoyer un jeu ou une partie vers l'autre PS5, et suivre tout depuis le téléphone."), three: T("La règle 3-2-1 : la console, une clé, un NAS ou un nuage. On voit où chaque partie existe et ce qui manque."), sony: T("La copie officielle de toute la console, par Sony : le dernier recours. Deux redémarrages, lancés par vous.") })[id] || ""; }
function startText(st) {
  const d = (t) => mgDate(t, false);
  switch (st.id) {
    case "restore": return [T("Reprendre mes réglages"), st.state === "todo" ? T("Console neuve : un coffre peut tout ramener") : T("Pas nécessaire : cette PS5 est déjà réglée")];
    case "places": return [T("Où ranger les sauvegardes"), st.state === "done" ? T("%d endroit(s) hors de la console", st.count) : T("Clé USB, NAS ou nuage : au moins un endroit hors de la console")];
    case "vault": return [T("Créer le coffre"), st.state === "done" ? T("Coffre en place") : T("Vos connexions et leurs mots de passe, chiffrés")];
    case "full":
      if (!st.at) return [T("Sauvegarde complète de cette PS5"), T("Jamais faite")];
      if (st.old) return [T("Sauvegarde complète de cette PS5"), T("Dernière : %s, il y a plus d'un mois", d(st.at))];
      if (st.state === "warn") return [T("Sauvegarde complète de cette PS5"), T("Dernière : %s, sans coffre : connexions à retaper", d(st.at))];
      return [T("Sauvegarde complète de cette PS5"), st.vault ? T("Dernière : %s, avec le coffre", d(st.at)) : T("Dernière : %s", d(st.at))];
    case "plans": return [T("Parties sauvegardées toutes seules"), st.state === "done" ? T("%d plan(s) automatique(s)", st.count) : T("Aucun plan automatique")];
    case "pair": return [T("Une autre PS5 ou un téléphone"), st.state === "done" ? T("%d PS5 jumelée(s), %d appareil(s) associé(s)", st.ps5, st.phones) : T("Rien de jumelé ni d'associé")];
    case "three": return [T("Copie à trois endroits (conseil)"), T("%d sur 3 : la console, puis une clé USB et un NAS ou un nuage", st.count)];
    case "suite": return [T("PS5 Center, l'appli sœur"), T("Conseil : toutes vos PS5 sur un seul écran, à installer en un geste")];  // C24
    case "sony":
      if (!st.at) return [T("Sauvegarde Sony sur clé USB"), T("Conseil : toute la console copiée par Sony, sur une clé")];
      return [T("Sauvegarde Sony sur clé USB"), st.state === "done" ? T("Confirmée le %s", d(st.at)) : T("Dernière confirmée le %s, il y a plus de 3 mois", d(st.at))];
  }
  return [st.id, ""];
}
// Chaque étape ouvre l'écran qui la fait ; rien ne se lance d'ici. Le coffre se crée et s'ouvre à la télé.
function runStartStep(id) {
  state.startAt = 0;
  if (id === "restore" || id === "vault") { state.settingsSection = "vault"; settings(); }
  else if (id === "places" || id === "three") setTab("devices");
  else if (id === "full") { setTab("transfers"); trBack("full"); }  // l'écran lui-même (aussi en mode simple)
  else if (id === "plans") { state.taskTab = "plans"; setTab("tasks"); }
  else if (id === "pair") { state.settingsSection = "devices"; settings(); }
  else if (id === "sony") sonyFlow();
  else if (id === "suite") {  // C24 : installer PS5 Center, ou ne plus le proposer
    openMenu(document.body, [
      { label: T("Installer PS5 Center…"), run: async () => { if (!await ask(T("Installer PS5 Center ?"), `<p class="hint">${esc(T("Jamais pendant une partie. Rien n'est changé dans Backup Center."))}</p>`, T("Confirmer"))) return; try { await post("/apps/install", { tid: "PPSA99951" }); toast(T("PS5 Center : recherche puis installation…")); } catch (e) { toast(e.message); } } },
      { label: T("Ne plus proposer"), run: async () => { try { state.settings = await post("/settings", { suite_suggest_off: true }); toast(T("Ne sera plus proposé (Paramètres › Mises à jour pour l'installer)")); state.startAt = 0; render(); } catch (e) { toast(e.message); } } },
      { label: T("Fermer"), run: () => {} }], startWhy("suite"), T("PS5 Center, l'appli sœur"));
  }
}
// ---- Reprise guidée, lot 0 : la sauvegarde système de Sony sur une clé USB (comme la télé) ----------------------------
// Lecture seule : guide jusqu'à l'écran de Sony, relevé de ce qui est déjà sur la clé, nouvelle archive reconnue à son nom
// au retour, confirmation par l'utilisateur qui a vu « Sauvegarde terminée ». Rien n'est écrit sur la clé.
function sonyGuide() {
  openMenu(document.body, [{ label: T("Compris"), run: () => {} }],
    [T("Paramètres › Système › Logiciel système › Sauvegarde et restauration › Sauvegarder votre PS5."), T("La console redémarre deux fois : c'est normal. À la fin, elle affiche « Sauvegarde terminée »."),
      T("Revenez ensuite ici : Paramètres › Commencer › Sauvegarde Sony sur clé USB."), T("Pas dedans : les trophées et les jeux du stockage étendu.")].join("\n"), T("Lancer la sauvegarde de la console"));
}
async function sonyFlow() {
  let j;
  try { j = await api("/sony-backup"); } catch (e) { toast(e.message); return; }
  if (j.error) { toast(j.error); return; }
  if (!(j.disks || []).length) { toast(T("Branchez une clé USB en FAT32 ou exFAT (pas le stockage étendu), puis rouvrez cette étape.")); return; }
  const hasBefore = "before_at" in j, lines = [], items = [];
  items.push({ label: T("Préparer : noter ce qui est déjà sur la clé"), run: async () => { try { await post("/sony-backup/before", {}); sonyGuide(); } catch (e) { toast(e.message); } } });
  items.push({ label: T("Le chemin dans les Paramètres de la console"), run: () => sonyGuide() });
  let offered = false, offeredCopy = false;
  for (const b of j.backups || []) {
    const date = b.date || b.dir, sz = size(b.bytes), confirmed = (b.confirmed_at || 0) > 0;
    if (lines.length < 4) {
      lines.push(`${b.label}  ·  ${date}  ·  ${sz}${confirmed ? "  ·  " + T("confirmée terminée") : b.new ? "  ·  " + T("nouvelle") : ""}`);
      for (const c of b.copies || []) lines.push("    " + (c.state === "done" ? T("copie vérifiée sur %s", c.label) : c.state === "failed" || c.state === "cancelled" ? T("copie sur %s : échouée", c.label) : T("copie en cours vers %s", c.label)));
    }
    // Lot 2 + B17 : une archive confirmée se copie n'importe où (interne, autre clé, NAS, nuage, l'autre PS5), comme la télé.
    if (confirmed && !offeredCopy) {
      offeredCopy = true;
      items.push({ label: T("Copier vers… (copie vérifiée)"), run: () => setTimeout(() => openMenu(document.body, (state.places || []).filter((p) => p.type !== "switch" && !p.readonly && p.id !== b.place).map((p) => ({
        label: p.label + (p.type === "internal" ? "  ·  " + T("perdue si la console est effacée : gardez aussi une copie ailleurs") : ""),
        run: async () => {
          try { await post("/sony-backup/copy", { place: b.place, dir: b.dir, dst: p.id }); toast(T("Copie de la sauvegarde Sony vers %s lancée : suivez-la dans Tâches", p.label)); }
          catch (e) { toast(e.message); }
        } })), "", T("Copier la sauvegarde Sony vers…")), 0) });
    }
    // Confirmer : une nouvelle (absente du relevé « avant ») ; sans relevé, la plus récente seulement.
    if (!confirmed && (b.new || (!hasBefore && !offered))) {
      offered = true;
      items.push({ label: T("Je confirme : « Sauvegarde terminée » (%s, %s)", date, sz), run: async () => {
        try { await post("/sony-backup/confirm", { place: b.place, dir: b.dir }); toast(T("Sauvegarde Sony confirmée. Gardez la clé à part, ailleurs que la console.")); state.startAt = 0; }
        catch (e) { toast(e.message); }
      } });
    }
  }
  // B17 : une copie remise sur une clé, là où la console la cherche pour restaurer.
  for (const c of j.copies || []) items.push({ label: T("Remettre sur une clé USB : %s (copie sur %s)", c.date || c.dir, c.label), run: () => setTimeout(() => openMenu(document.body, j.disks.map((d) => ({
    label: d.label + ("free" in d ? "  ·  " + T("%s libres", size(d.free)) : ""),
    run: async () => {
      try { await post("/sony-backup/put-back", { dst: c.dst, dir: c.dir, usb: d.place }); toast(T("La sauvegarde Sony revient sur %s : suivez-la dans Tâches", d.label)); }
      catch (e) { toast(e.message); }
    } })), "", T("Sur quelle clé USB ?")), 0) });
  if (!lines.length) lines.push(T("Aucune sauvegarde Sony sur la clé pour l'instant."));
  for (const d of j.disks) if ("total" in d) lines.push(T("%s : %s libres sur %s", d.label, size(d.free), size(d.total)));
  lines.push(T("Confirmez seulement après avoir vu « Sauvegarde terminée » à l'écran de la console. L'archive est chiffrée : on vérifie sa présence et sa taille, pas son contenu."));
  openMenu(document.body, items, lines.join("\n"), T("Sauvegarde Sony sur clé USB"));
}
// B12 / C23 : le journal des notifications (comme la télé et PS5 Center) ; lu à l'ouverture.
function noticesView() {
  if (!state.noticesAt || Date.now() - state.noticesAt > 10000) {
    state.noticesAt = Date.now();
    api("/notices").then((j) => { state.notices = j; if (state.tab === "settings" && state.settingsSection === "notices") settings(); }).catch(() => {});  // 1/12 : rien n'est marqué vu d'office
  }
  const n = state.notices;
  if (!n) return `<h2>${T("Notifications")}</h2><div class="loading small">${SPIN}${T("Lecture…")}</div>`;
  const r = n.rules || {};
  const why = (w) => w === "silent" ? T("tue : silencieux") : w === "quiet" ? T("tue : heures calmes") : w === "game" ? T("tue : pendant une partie") : "";
  // le moteur range les plus récentes en premier ; 1/12 (propriétaire) : chacune se marque vue ou s'efface
  const rows = (n.items || []).slice(0, 30).map((e) => `<div class="row${e.read ? " muted" : ""}"><div class="grow"><div class="t">${e.grave ? `<span class="tag warn">!</span> ` : e.read ? "" : `<span class="tag info">•</span> `}${esc(e.title)}</div><div class="d">${esc(e.detail || "")}</div></div><span class="hint">${esc(mgDate(e.at, true))}${e.why ? " · " + esc(why(e.why)) : ""}</span>${e.read ? "" : `<button class="secondary small" data-nack="${e.id}">${T("Marquer comme vue")}</button>`}<button class="secondary small" data-ndis="${e.id}">${T("Effacer cette notification")}</button></div>`).join("");
  return `<h2>${T("Notifications")}</h2><p class="sub">${esc(T("%d non lue(s)", n.unread || 0))}</p>
    <div class="card">
      <label class="radio"><input type="checkbox" data-nrule="silent" ${r.silent ? "checked" : ""}><span>${T("Rendre les notifications silencieuses")}</span></label>
      <label class="radio"><input type="checkbox" data-nrule="quiet" ${r.quiet ? "checked" : ""}><span>${T("Heures calmes de 22 h à 8 h")}</span></label>
      <label class="radio"><input type="checkbox" data-nrule="in_game" data-invert="1" ${r.in_game === false ? "checked" : ""}><span>${T("Rien pendant une partie")}</span></label>
      <p class="hint">${T("Les alertes graves (disque plein, tâche échouée, chaleur, sauvegarde incomplète) passent toujours.")}</p>
      <div class="actions"><button class="secondary" id="n-test">${T("Envoyer une notification d'essai")}</button>${n.unread ? `<button class="secondary" id="n-read">${T("Tout marquer comme vu")}</button>` : ""}<button class="secondary" id="n-clear">${T("Vider le journal…")}</button>${(() => { const h = (state.settings || {}).home_ack || {}; const n = (h.bc_home || []).length + ((h.sync || []).length ? 1 : 0); return n ? `<button class="secondary" id="n-unhide">${esc(T("Remettre les tuiles masquées (%d)", n))}</button>` : ""; })()}</div></div>
    <div class="list">${rows || `<div class="empty">${T("Aucune notification pour l'instant.")}</div>`}</div>`;
}
function bindNotices() {
  $$("[data-nrule]").forEach((b) => b.onchange = async () => {
    const v = b.dataset.invert ? !b.checked : b.checked;
    try { state.notices = await post("/notices/rules", { [b.dataset.nrule]: v }); toast(T("Réglage enregistré")); settings(); } catch (e) { toast(e.message); }
  });
  if ($("#n-test")) $("#n-test").onclick = async () => { try { await post("/notices/test", {}); toast(T("Envoyée")); } catch (e) { toast(e.message); } };
  if ($("#n-unhide")) $("#n-unhide").onclick = async () => {  // 29/11 : les tuiles masquées de l'Accueil reviennent
    try { for (const card of ["bc_home", "sync"]) await post("/home-ack", { card, keys: [] }); state.settings = await api("/settings"); toast(T("Les tuiles masquées reviennent sur l'Accueil")); settings(); } catch (e) { toast(e.message); }
  };
  $$("[data-nack], [data-ndis]").forEach((b) => b.onclick = async () => {
    const ack = !!b.dataset.nack;
    try { state.notices = await post(ack ? "/notices/ack" : "/notices/dismiss", { id: Number(ack ? b.dataset.nack : b.dataset.ndis) }); toast(ack ? T("Marquée comme vue") : T("Notification effacée")); settings(); } catch (e) { toast(e.message); }
  });
  if ($("#n-read")) $("#n-read").onclick = async () => { try { state.notices = await post("/notices/read", {}); toast(T("Tout est marqué comme vu")); settings(); } catch (e) { toast(e.message); } };
  if ($("#n-clear")) $("#n-clear").onclick = async () => {
    if (!await ask(T("Vider le journal des notifications ?"), "", T("Oui, vider"))) return;
    try { state.notices = await post("/notices/clear", {}); toast(T("Journal vidé")); settings(); } catch (e) { toast(e.message); }
  };
}
// ---- 2/12 : l'écran de départ commun aux deux applis (la télé : app/src/window_kit.hpp, first_screen) -----------------
// Seulement si le moteur est né sans réglage (première installation) ; après une mise à jour, c'est « Quoi de neuf ». L'état
// (écrans passés) est dans le moteur : PS5 Center ne repose pas ce qui est passé ici. Une étape qui mène ailleurs le laisse
// attendre ; il revient au retour à l'Accueil (comme la télé).
const FIRST_ALL = ["welcome", "essentials", "sister", "phone"];
async function firstMaybe() {
  if (state.firstAsked) return;
  state.firstAsked = true;
  let j;
  try { j = await api("/start/screen?app=PPSA99950&look=1"); } catch (e) { return; }  // moteur d'avant : rien
  if (!j || !j.open || !(j.left || []).length) return;
  state.first = { data: j, list: j.left, i: 0, review: false, auto: true, hold: false };  // 2/12 (propriétaire) : activé par défaut, décochable
  if (!state.startAt) await loadStart();
  firstOpen();
}
function firstReview() {
  state.first = { data: {}, list: FIRST_ALL.slice(), i: 0, review: true, auto: !!(state.settings || {}).update_auto_install, hold: false };
  setTab("home");
  firstOpen();
}
function firstClose() { const b = $("#first-box"); if (b) b.parentNode.removeChild(b); }
// Une étape qui mène ailleurs : la fenêtre attend (elle revient sur l'Accueil).
function firstHold() { if (state.first) state.first.hold = true; firstClose(); }
function firstRows(f) {
  const id = f.list[f.i], rows = [];  // [pastille, titre, aide, bouton, sorte (0 bouton, 1 principal, 2 fait, 3 aucun), action]
  if (id === "welcome") {
    const v = f.data.vaults || 0, n = f.data.fulls || 0;
    if ((v || n) && !f.review) rows.push(["↺", T("Reprendre mes réglages"), v ? T("Un coffre est sur cette console : NAS, nuages, appareils, plans et réglages reviennent.") : T("Une sauvegarde complète est sur cette console : toute la PS5 peut revenir, dans le bon ordre."), T("Reprendre"), 1, () => { firstHold(); runStartStep(v ? "restore" : "full"); }]);
    const l = (I18N.languages || []).find((x) => x.code === I18N.setting);
    rows.push(["Aa", T("Langue"), I18N.setting === "auto" || !l ? T("Automatique (%s)", langLabel(I18N.languages.find((x) => x.code === I18N.auto) || { name: "English" })) : langLabel(l), T("Changer"), 0, () => { firstHold(); state.settingsSection = "general"; setTab("settings"); }]);
  } else if (id === "essentials") {
    const steps = (state.start || {}).steps || [];
    ["places", "plans", "full"].forEach((w) => {
      const x = steps.find((s) => s.id === w);
      if (!x) return;
      const [t, line] = startText(x), done = x.state === "done";
      rows.push([w === "places" ? "↓" : w === "plans" ? "✓" : "■", t, line, done ? T("fait") : w === "places" ? T("Choisir") : w === "plans" ? T("Activer") : T("Voir"), done ? 2 : 0, () => { firstHold(); runStartStep(w); }]);
    });
  } else if (id === "sister") {
    const cv = ((state.status || {}).suite || {}).PPSA99951;
    rows.push(["C", cv ? "PS5 Center " + cv : T("Installer aussi PS5 Center"), T("Toutes vos PS5 sur un écran : jeux, santé, mises à jour. Le même moteur, rien à régler en plus."), cv ? T("installé") : T("Installer"), cv ? 2 : 1, async () => {
      if (!await ask(T("Installer PS5 Center ?"), `<p class="hint">${esc(T("Jamais pendant une partie. Rien n'est changé dans Backup Center."))}</p>`, T("Confirmer"))) return;
      try { await post("/apps/install", { tid: "PPSA99951" }); toast(T("PS5 Center : recherche puis installation…")); } catch (e) { toast(e.message); }
    }]);
    rows.push(["↻", T("Mettre à jour les deux applis toutes seules"), T("Jamais pendant une partie ni une copie."), f.auto ? T("Activé") : T("Désactivé"), 0, () => { f.auto = !f.auto; firstOpen(); }]);
  } else {
    const h = location.hostname;
    rows.push(["@", T("Adresse de la page"), T("Backup Center : %s · PS5 Center : %s", `http://${h}:52370`, `http://${h}:52372`), "", 3, null]);
    rows.push(["#", T("Code à 6 chiffres"), T("La première fois, la page demande le code à 6 chiffres affiché à la télé. Les appareils associés le restent."), "", 3, null]);
  }
  return rows;
}
// Un écran passé (« Plus tard » compris) : noté dans le moteur pour les deux applis ; sa tuile reste dans Commencer.
// 3.2.60 : « Plus tard » (et Échap) ferme, comme ○ à la télé ; les écrans qui restent sont notés passés (« Revoir l'écran de
// départ » les remontre). La case de mise à jour des deux applis n'est écrite que si son écran est affiché.
async function firstLater() {
  const f = state.first;
  if (!f) return;
  if (f.list[f.i] === "sister") { try { state.settings = await post("/settings", { update_auto_install: !!f.auto }); } catch (e) { toast(e.message); } }
  if (!f.review) f.list.slice(f.i).forEach((id) => post("/start/screen", { app: "PPSA99950", seen: id }).catch(() => null));
  state.first = null;
  firstClose();
}
async function firstNext() {
  const f = state.first;
  if (!f) return;
  const id = f.list[f.i];
  if (id === "sister") { try { state.settings = await post("/settings", { update_auto_install: !!f.auto }); } catch (e) { toast(e.message); } }
  if (!f.review) post("/start/screen", { app: "PPSA99950", seen: id }).catch(() => null);
  if (++f.i >= f.list.length) { state.first = null; firstClose(); state.startAt = 0; return; }
  firstOpen();
}
function firstOpen() {
  const f = state.first;
  if (!f) return;
  f.hold = false;
  const id = f.list[f.i], last = f.i + 1 >= f.list.length, rows = firstRows(f);
  const title = id === "welcome" ? T("Bienvenue dans %s", "Backup Center") : id === "essentials" ? T("L'essentiel") : id === "sister" ? T("L'appli sœur") : T("Sur votre téléphone");
  const sub = id === "welcome" ? T("Vos parties, jeux et réglages, gardés ailleurs que sur la console.") : id === "essentials" ? T("Ce qui protège vos parties dès aujourd'hui. Ce qui est passé reste dans la tuile « Commencer ».")
    : id === "sister" ? T("Deux applis distinctes, le même moteur : ce qui est réglé ici sert aux deux.") : T("La page s'ouvre dans un navigateur du même réseau, sans rien installer.");
  let box = $("#first-box");
  if (!box) { box = document.createElement("div"); box.id = "first-box"; box.className = "modal"; box.setAttribute("role", "dialog"); box.setAttribute("aria-modal", "true"); document.body.appendChild(box); }
  box.setAttribute("aria-label", title);
  const btn = (r, i) => r[4] === 3 || !r[3] ? "" : r[4] === 2 ? `<span class="first-done">✓ ${esc(r[3])}</span>` : `<button class="${r[4] === 1 ? "primary" : "secondary"} small" data-first-row="${i}">${esc(r[3])}</button>`;
  box.innerHTML = `<div class="dialog first"><div class="first-top"><h2>${esc(title)}</h2><span class="hint">${esc(T("%d sur %d", f.i + 1, f.list.length))}</span><span class="first-dots">${f.list.map((x, i) => `<i class="${i === f.i ? "on" : ""}"></i>`).join("")}</span></div>
    <p class="hint">${esc(sub)}</p><div class="first-rows">${rows.map((r, i) => `<div class="first-row"><span class="first-ic">${esc(r[0])}</span><div><b>${esc(r[1])}</b><small>${esc(r[2])}</small></div>${btn(r, i)}</div>`).join("")}</div>
    <div class="actions">${last ? `<button class="primary" data-first="next">${esc(T("Commencer"))}</button>` : `<button class="secondary" data-first="later">${esc(T("Plus tard"))}</button><button class="primary" data-first="next">${esc(T("Suivant"))}</button>`}</div></div>`;
  box.querySelectorAll("[data-first-row]").forEach((b) => b.onclick = () => { const r = rows[Number(b.dataset.firstRow)]; if (r && r[5]) r[5](); });
  box.querySelectorAll("[data-first]").forEach((b) => b.onclick = () => (b.dataset.first === "later" ? firstLater() : firstNext()));
  box.cancel = () => firstLater();  // Échap : « Plus tard » ferme, comme ○ à la télé
  const fb = box.querySelector("[data-first-row], [data-first]");
  if (fb) fb.focus({ preventScroll: true });
}

function startView() {
  const sp = state.start;
  if (!sp) return `<h2>${T("Commencer")}</h2><div class="loading small">${SPIN}${T("Lecture…")}</div>`;
  const mark = (st) => (st === "done" || st === "skip" ? `<span class="tag ok">✓</span>` : st === "warn" ? `<span class="tag warn">!</span>` : st === "tip" ? `<span class="tag muted">·</span>` : `<span class="tag info">•</span>`);
  const rows = (sp.steps || []).filter((x) => !startHidden(x)).map((x) => {
    const [t, line] = startText(x);
    const btn = x.id === "restore" && x.state === "skip" ? "" : x.id === "vault" || x.id === "restore" ? T("Voir à la télé") : x.state === "done" ? T("Voir") : T("Ouvrir");
    return `<div class="row"><div><div class="t">${mark(x.state)} ${esc(t)}</div><div class="d ${x.state === "warn" ? "warn" : ""}">${esc(line)}</div><div class="d hint">${esc(startWhy(x.id))}</div></div>${btn ? `<span class="btns"><button data-start="${esc(x.id)}">${esc(btn)}</button></span>` : "<span></span>"}</div>`;
  }).join("");
  return `<h2>${T("Commencer")}</h2><p class="sub">${esc(T("%d étape(s) sur %d", sp.done || 0, sp.total || 0))}</p>
    <div class="card"><div class="list">${rows}</div></div>
    <p class="hint">${esc(T("Le coffre se crée et s'ouvre à la télé : son mot de passe ne passe jamais par cette page."))}</p>
    <div class="actions"><button class="secondary" id="start-hide">${esc(sp.hidden ? T("Remettre la carte sur l'Accueil") : T("Ne plus afficher sur l'Accueil"))}</button><button class="secondary" id="first-review">${esc(T("Revoir l'écran de départ"))}</button></div>
    <p class="hint">${esc(T("Les quatre écrans du premier lancement : langue, l'essentiel, l'appli sœur, le téléphone."))}</p>`;
}
async function loadArrivals() {
  state.arrivalsAt = Date.now();
  try { state.arrivals = await api("/arrivals"); } catch (e) { state.arrivals = state.arrivals || { items: [] }; }
}
// Bulle « Arrivés par Orbit » de l'Accueil (comme la télé) : des jeux, pas des parties — rien n'oblige à les sauvegarder.
function openArrivals(anchor) {
  const un = ((state.arrivals || {}).items || []).filter((a) => !a.later);
  const apps = [...new Set(un.map((a) => a.app_name))], who = apps.length === 1 ? apps[0] : "Orbit / BlackBox";
  const images = un.filter((a) => !a.pkg && a.format !== "FPKG").length, unsaved = un.filter((a) => !a.saved).length;
  const go = async (place) => {
    try {
      const j = await post("/arrivals/backup", { place });
      let msg = T("%d sauvegarde(s) ajoutée(s) aux tâches", (j.tasks || []).length);
      if ((j.skipped || []).length) msg += " · " + T("%d pas sauvegardé(s) : %s", j.skipped.length, j.skipped[0].error);
      toast(msg); state.arrivalsAt = 0; refresh(true);
    } catch (e) { toast(e.message); }
  };
  const toDl = () => { setTab("downloads"); loadAppsDl().then(() => openAppsDl(anchor)); };
  const acts = [];
  if (unsaved) acts.push({ label: T("Sauvegarder…"), run: () => {
    const dests = [{ label: T("Endroit habituel (%s)", destName((state.settings || {}).default_place || "auto")), run: () => go("") },
      ...state.places.filter((p) => !p.readonly).map((p) => ({ label: p.label, run: () => go(p.id) })), { label: T("Annuler"), run: () => {} }];
    openMenu(anchor, dests, T("Un jeu installé se sauvegarde comme les autres ; un .pkg pas installé est copié tel quel vers un NAS, le nuage ou une autre PS5."), T("Sauvegarder vers…"));
  } });
  acts.push({ label: T("Installer…"), run: toDl });
  acts.push({ label: T("Déplacer vers…"), run: toDl });
  if (images) acts.push({ label: T("Compresser en .pkg (Kraken)…"), run: toDl });
  acts.push({ label: T("Voir dans Téléchargements › Orbit et BlackBox"), run: toDl });
  acts.push({ label: T("Vu"), run: async () => { try { await post("/arrivals/later", {}); } catch (e) { /* rien */ } state.arrivals = { ...(state.arrivals || {}), new_count: 0 }; state.arrivalsAt = 0; refresh(true); } });
  openMenu(anchor, acts, T("Les laisser où ils sont, les sauvegarder, les ranger ou les compresser : à vous de voir. Rien n'est touché chez Orbit ni chez BlackBox."), T("%d jeu(x) arrivé(s) par %s", un.length, who));
}
function openAppsDl(anchor) {
  const d = state.appsDl || {}, acts = [];
  (d.items || []).forEach((x) => acts.push({ label: [x.title, x.app_name, appsDlState(x), T(x.place_label || "")].concat(x.bytes != null ? [size(x.bytes)] : []).join(" · "), run: () => openAppsDlItem(anchor, x) }));
  (d.temps || []).forEach((t) => {
    const what = t.kind === "archive" ? T("archive gardée après l'extraction") : t.kind === "partial" ? T("téléchargement en cours") : T("reste d'un téléchargement");
    acts.push({ label: [T("Fichier de passage : %s", (t.path || "").split("/").pop()), what, t.app_name, T(t.place_label || ""), size(t.bytes || 0)].join(" · "), run: () => openAppsDlItem(anchor, t) });
  });
  if (!acts.length) { toast(T("rien de leur part pour l'instant")); return; }
  acts.push({ label: T("Fermer"), run: () => {} });
  openMenu(anchor, acts, T("Ce qu'Orbit et BlackBox ont téléchargé sur cette console, lu dans leurs fichiers : rien n'est changé chez eux."), T("Orbit et BlackBox"));
}
function openAppsDlItem(anchor, x) {
  const temp = x.kind != null, back = () => openAppsDl(anchor), acts = [];
  // Ranger (étape 2), comme la télé : déplacer un jeu terminé vers un autre disque ; libérer la place d'un fichier de passage.
  if (!temp && x.state === "done") acts.push({ label: T("Installer…"), run: () => openInstall(anchor, x.path, x.title, x.bytes || 0, /\.pkg$/i.test(x.path || "")) });
  if (!temp && x.state === "done") acts.push({ label: T("Déplacer vers…"), run: () => {
    const dests = (state.places || []).filter((p) => (p.type === "internal" || p.type === "usb") && p.id !== x.place)
      .map((p) => ({ label: p.label + " · " + T("%s libres", size(p.free || 0)), run: async () => {
        if (!(await ask(T("Déplacer « %s » vers %s ?", x.title, p.label), `<p>${esc(T("%s ne le retrouvera plus à son ancien endroit ; Backup Center le montre à sa nouvelle place.", x.app_name))}</p>`, T("Oui, déplacer (copie vérifiée, puis l'original retiré)")))) return;
        try { await post("/apps-downloads/move", { app: x.app, id: x.id, place: p.id }); toast(T("Déplacement lancé : il suit dans Tâches")); state.appsDlAt = 0; refresh(true); } catch (e) { toast(e.message); }
      } }));
    if (!dests.length) { toast(T("Aucun autre disque sur cette console")); return; }
    dests.push({ label: T("Annuler"), run: () => {} });
    openMenu(anchor, dests, "", T("Déplacer vers…"));
  } });
  // Une image .exfat terminée : la compresser à côté, en .pkg (Kraken) ou en .ffpfsc ; l'image d'Orbit reste (comme la télé).
  if (!temp && x.state === "done" && /\.exfat$/i.test(x.path || "")) {
    const compress = async (body) => {
      try { const pl = await post("/images/plan", body); if (pl && pl.ok === false) { toast(pl.error || T("Opération impossible")); return; }
        await post("/tasks", body); toast(T("Ajouté aux tâches : suivez-le dans Transferts › Transferts en cours")); } catch (e) { toast(e.message); }
    };
    acts.push({ label: T("Compresser en .pkg (Kraken)"), run: () => compress({ type: "make_pkg", source: x.path, pkg_level: 1 }) });
    acts.push({ label: T("Compresser en .ffpfsc"), run: () => compress({ type: "compress", source: x.path }) });
  }
  if (temp && x.kind !== "partial") acts.push({ label: T("Libérer la place…"), run: async () => {
    const name = (x.path || "").split("/").pop();
    if (!(await ask(T("Supprimer « %s » ?", name), `<p>${esc(T("Un fichier de passage : le jeu n'en a plus besoin. Il ne passe pas par la corbeille."))}</p>`, T("Oui, supprimer pour de bon (%s libérés)", size(x.bytes || 0))))) return;
    try { await post("/apps-downloads/free", { path: x.path, confirm: "SUPPRIMER" }); toast(T("Suppression lancée : elle suit dans Tâches")); state.appsDlAt = 0; refresh(true); } catch (e) { toast(e.message); }
  } });
  const info = (t) => acts.push({ label: t, run: back });  // une ligne d'information : retour à la liste (comme la télé)
  info(T("Appli : %s", x.app_name));
  if (!temp) info(T("État : %s", appsDlState(x)));
  info(T("Disque : %s", T(x.place_label || "")));
  info(T("Fichier : %s", x.path || ""));
  if (x.bytes != null) info(T("Taille : %s", size(x.bytes)));
  if (!temp && x.format) info(T("Format : %s", x.format + (x.compression ? " (" + x.compression + ")" : "")));
  if (!temp && x.title_id) info(x.installed ? T("Installé sur cette console") : T("Pas installé sur cette console"));
  acts.push({ label: T("Fermer"), run: () => {} });
  openMenu(anchor, acts, "", x.title);
}
async function loadTorrents() { try { state.torrents = await api("/torrents"); } catch (e) { state.torrents = { available: false, torrents: [] }; } }
async function addTorrent(source) {
  const def = (state.settings || {}).dl_place || (state.places.find((p) => p.type === "internal") || {}).id || "";
  const id = await askWhere(T("Où ranger ce téléchargement ?"), T("Sur un disque de cette console. Pour le NAS ou le nuage : le copier ensuite (Transferts)."), def, 1);
  const disk = state.places.find((p) => p.id === id);
  if (!disk) return;
  const save = (disk.type === "internal" ? "/data" : disk.mount) + "/Téléchargements";
  try { await post("/torrents", { source, save }); toast(T("Ajouté : il apparaît dans « En cours »")); await loadTorrents(); render(); } catch (e) { toast(e.message); }
}
// BitTorrent : un lien magnet (collé) ou un fichier .torrent (chemin sur la console) ; puis le choix du disque.
async function addMagnet() {
  if (!(await ask(T("Lien magnet (magnet:?xt=…)"), `<input id="mag-in" style="width:100%" placeholder="magnet:?xt=urn:btih:…">`, T("Continuer")))) return;
  const v = (($("#mag-in") || {}).value || "").trim();
  if (!v.startsWith("magnet:")) { toast(T("Ce n'est pas un lien magnet (il commence par « magnet: »)")); return; }
  return addTorrent(v);
}
// Comme la télé : parcourir les dossiers de la console et toucher le fichier .torrent.
function addTorrentFile() {
  openBrowser({ title: T("Choisir un fichier .torrent"), start: "/data", files: true, pick: (v) => {
    if (!v.endsWith(".torrent")) { toast(T("Choisissez un fichier .torrent")); return; }
    addTorrent(v);
  } });
}
// Créer un lien : un fichier ou un dossier de la console devient un torrent partagé depuis là où il est (rien n'est copié).
async function createLink() {
  const html = `<p class="hint">${esc(T("Chemin du fichier ou du dossier sur la console (par exemple /data/Téléchargements/mon-dossier)"))}</p><input id="cl-in" style="width:100%" value="/data/">
    <p class="hint">${esc(T("La console calcule les empreintes (quelques minutes pour un gros jeu), puis le partage depuis là où il est : rien n'est copié. Le code QR du lien magnet est dans sa fiche ; le partage dure tant qu'il reste dans la liste."))}</p>`;
  if (!(await ask(T("Créer un lien"), html, T("Oui, créer le lien")))) return;
  const v = (($("#cl-in") || {}).value || "").trim();
  try { await post("/torrents/create", { path: v }); toast(T("Préparation du lien : suivez-la dans « En cours »")); await loadTorrents(); render(); } catch (e) { toast(e.message); }
}
async function cancelLink(job, failed) {
  try { await post("/torrents/create", { cancel: job }); toast(failed ? T("Retiré de la liste") : T("Création du lien annulée")); await loadTorrents(); render(); } catch (e) { toast(e.message); }
}
function creatingRow(c) {
  const f = c.total ? Math.min(1, c.done / c.total) : 0, failed = c.state === "error";
  const right = failed ? (c.error || T("erreur")) : c.total ? T("%d %% · %s sur %s", Math.round(100 * f), size(c.done), size(c.total)) : T("liste des fichiers…");
  return `<div class="card dl-row"><div class="dl-top"><b>${esc(c.name)}</b><span class="${failed ? "bad" : "accent"}">${esc(right)}</span></div>
    <div class="hint">${esc(T("Créer un lien"))} · ${esc(T("calcul des empreintes, rien n'est copié"))} · ${esc(c.path)}</div>
    <div class="bar"><span style="width:${Math.max(1, Math.round(f * 100))}%"></span></div>
    <div class="actions"><button class="secondary" data-cl-cancel="${esc(c.job)}" data-failed="${failed ? 1 : 0}">${failed ? T("Retirer de la liste") : T("Annuler la création du lien")}</button></div></div>`;
}
async function downloadTorrentFile(t) {
  try {
    const r = await fetch(`/api/v2/torrents/${t.id}/torrent`, { headers: { "X-PBC-Token": state.token } });
    if (!r.ok) { let m = r.statusText; try { m = (await r.json()).error || m; } catch (e) {} throw new Error(m); }
    const a = document.createElement("a");
    a.href = URL.createObjectURL(await r.blob());
    a.download = (t.name || "lien") + ".torrent";
    document.body.appendChild(a); a.click(); a.remove();
    setTimeout(() => URL.revokeObjectURL(a.href), 5000);
  } catch (e) { toast(e.message); }
}
const torWhat = (t) => {
  let w = { metadata: T("recherche des informations du lien"), waiting: T("en attente de sources"), queued: T("attend son tour dans la file"), checking: T("vérification de ce qui est déjà là"), seeding: T("terminé · partagé"), complete: T("terminé · partage arrêté"), paused: T("en pause"), error: T("erreur") }[t.state] || T("téléchargement");
  if (t.state === "queued" && t.queue >= 0) w = T("attend son tour (n° %d dans la file)", t.queue + 1);
  if (t.forced) w += " · " + T("démarrage forcé");
  // Un lien créé ici qui cherche à télécharger : ses fichiers ne sont plus là où ils étaient (il ne partage rien).
  if (t.created && ["waiting", "downloading", "metadata"].includes(t.state)) w = T("fichiers introuvables");
  if (t.created) w = T("lien créé ici") + " · " + w;
  return w;
};
async function torAct(id, what, body, done) {
  try { await post(`/torrents/${id}/${what}`, body || {}); if (done) toast(done); await loadTorrents(); render(); if (torDetail.id === id) torDetailLoad(); } catch (e) { toast(e.message); }
}
function torFilePrio(anchor, id, index, current) {
  const prios = [[7, T("Haute")], [4, T("Normale")], [1, T("Basse")], [0, T("Ne pas télécharger")]];
  openMenu(anchor, prios.map(([p, l]) => ({ label: (current === p ? "● " : "○ ") + l, run: () => torAct(id, index >= 0 ? "file" : "files", index >= 0 ? { index, priority: p } : { priority: p }, p === 0 ? T("Ne sera pas téléchargé") : T("Priorité changée")) })),
    T("Haute : ses morceaux passent en premier. « Ne pas télécharger » : il est sauté (ce qui est déjà là reste)."));
}
// Toutes les actions d'un torrent (comme ≡ à la télé).
function torMenu(anchor, t, fromDetail) {
  const acts = [];
  if (!fromDetail) acts.push({ label: T("Voir la fiche (fichiers, pairs, lien magnet)"), run: () => openTorDetail(t.id) });
  acts.push({ label: t.state === "complete" ? T("Partager à nouveau (sans arrêt automatique)") : t.paused ? T("Reprendre") : T("Mettre en pause"), run: () => torAct(t.id, t.paused ? "resume" : "pause", {}, t.paused ? T("Reprise là où il s'était arrêté") : T("En pause : il reprendra là où il s'est arrêté")) });
  if (t.state !== "seeding" && t.state !== "complete" && !t.forced) acts.push({ label: T("Forcer le démarrage (sans attendre son tour)"), run: () => torAct(t.id, "force", {}, T("Démarré sans attendre son tour")) });
  if (t.forced) acts.push({ label: T("Remettre dans la file (attendre son tour)"), run: () => torAct(t.id, "resume", {}, T("Remis dans la file")) });
  acts.push({ label: T("Chercher des pairs maintenant"), run: () => torAct(t.id, "reannounce", {}, T("Recherche de pairs lancée (trackers et DHT)")) });
  acts.push({ label: T("Ajouter un pair à la main (ip:port)…"), run: async () => {
    const pr = ask(T("Ajouter un pair à la main (ip:port)…"), `<input id="tor-peer" style="width:100%" placeholder="192.168.1.20:6891">`, T("Ajouter"));
    let addr = "";  // gardé pendant la saisie : la fenêtre est retirée avant la réponse
    const inp = $("#tor-peer"); if (inp) inp.oninput = () => { addr = inp.value; };
    if (!(await pr)) return;
    torAct(t.id, "add_peer", { addr: addr.trim() }, T("Connexion à ce pair demandée : il apparaît dans Pairs s'il répond"));
  } });
  if (t.queue >= 0) {
    acts.push({ label: T("Passer en premier dans la file"), run: () => torAct(t.id, "queue_top", {}, T("En tête de la file")) });
    acts.push({ label: T("Monter dans la file"), run: () => torAct(t.id, "queue_up", {}, T("Monté d'une place")) });
    acts.push({ label: T("Descendre dans la file"), run: () => torAct(t.id, "queue_down", {}, T("Descendu d'une place")) });
  }
  if (t.state !== "seeding" && t.state !== "complete") acts.push({ label: t.sequential ? T("Télécharger dans l'ordre : oui (changer)") : T("Télécharger dans l'ordre : non (changer)"),
    run: () => torAct(t.id, "sequential", { on: !t.sequential }, !t.sequential ? T("Dans l'ordre : le début des fichiers arrive en premier") : T("Dans le désordre : le plus rapide d'abord")) });
  if (t.state !== "seeding" && t.state !== "complete") acts.push({ label: t.first_last ? T("Premiers et derniers morceaux d'abord : oui (changer)") : T("Premiers et derniers morceaux d'abord : non (changer)"),
    run: () => torAct(t.id, "first_last", { on: !t.first_last }, !t.first_last ? T("Le début et la fin de chaque fichier arrivent en premier (aperçu d'une vidéo, archive lisible plus tôt)") : T("Morceaux dans l'ordre habituel")) });
  if (t.state === "seeding" || t.state === "complete") acts.push({ label: t.superseed ? T("Super-seed : oui (changer)") : T("Super-seed : non (changer)"),
    run: () => torAct(t.id, "superseed", { on: !t.superseed }, !t.superseed ? T("Super-seed : chaque pair reçoit des morceaux différents (premier partage, envoi économe)") : T("Partage normal")) });
  acts.push({ label: T("Renommer…"), run: async () => {
    const pr = ask(T("Renommer…"), `<label>${T("Nouveau nom du torrent (son dossier ou son fichier)")}<br><input id="tor-name" style="width:22em" value="${esc(t.name || "")}"></label>`, T("Renommer"));
    let typed = t.name || "";  // gardé pendant la saisie : la fenêtre est retirée avant la réponse
    const inp = $("#tor-name"); if (inp) inp.oninput = () => { typed = inp.value; };
    if (!(await pr)) return;
    const name = typed.trim();
    if (name) torAct(t.id, "rename", { name }, T("Renommé"));
  } });
  acts.push({ label: T("Limiter ce torrent…"), run: async () => {
    const rates = [0, 256, 512, 1024, 2048, 5120, 10240], lbl = (r) => (r <= 0 ? T("Sans limite") : r >= 1024 ? T("%d Mo/s", r / 1024) : T("%d Ko/s", r));
    const cur = t.limit_down || 0;
    if (!(await ask(T("Réception de « %s »", t.name), `<select id="tor-lim" style="width:100%">${rates.map((r) => `<option value="${r}" ${cur === r ? "selected" : ""}>${esc(lbl(r))}</option>`).join("")}</select><p class="hint">${esc(T("En plus du débit de Paramètres › Réseau, qui vaut pour tous les torrents."))}</p>`, T("Enregistrer")))) return;
    torAct(t.id, "limits", { down: +(($("#tor-lim") || {}).value || 0), up: t.limit_up > 0 ? t.limit_up : 0 }, T("Limite de ce torrent changée"));
  } });
  acts.push({ label: T("Revérifier les fichiers sur le disque"), run: () => torAct(t.id, "recheck", {}, T("Vérification lancée")) });
  acts.push({ label: T("Télécharger le fichier .torrent"), run: () => downloadTorrentFile(t) });
  acts.push({ label: T("Enregistrer le fichier .torrent (à côté des fichiers)"), run: async () => {
    try { const j = await post(`/torrents/${t.id}/export`, {}); toast(T("Enregistré : %s", j.path)); } catch (e) { toast(e.message); }
  } });
  if (t.created) {  // lien créé ici : il partage les fichiers d'origine, jamais effacés d'ici
    acts.push({ label: T("Arrêter de partager (rien n'est effacé)"), run: () => { closeTorDetail(); torAct(t.id, "remove", {}, T("Partage arrêté : vos fichiers restent")); } });
    openMenu(anchor, acts);
    return;
  }
  acts.push({ label: T("Retirer de la liste (garder les fichiers)"), run: () => { closeTorDetail(); torAct(t.id, "remove", {}, T("Retiré : les fichiers restent")); } });
  acts.push({ label: T("Supprimer aussi les fichiers…"), cls: "bad", run: async () => {
    if (!(await ask(T("Supprimer « %s » et ses fichiers ?", t.name), `<p class="hint">${esc(T("Ce qui a été téléchargé est effacé du disque."))}</p>`, T("Supprimer")))) return;
    closeTorDetail(); torAct(t.id, "remove", { files: true }, T("Supprimé"));
  } });
  openMenu(anchor, acts);
}
// Fiche d'un torrent (comme la télé) : Général avec le code QR du lien magnet, Fichiers, Pairs, Trackers ; relue toutes les 1,5 s.
const torDetail = { id: "", tab: 0, data: null, timer: 0, box: null };
function closeTorDetail() { if (torDetail.box) torDetail.box.remove(); clearInterval(torDetail.timer); torDetail.id = ""; torDetail.box = null; }
async function torDetailLoad() {
  if (!torDetail.id) return;
  try { torDetail.data = await api(`/torrents/${torDetail.id}`); } catch (e) { toast(e.message); closeTorDetail(); return; }
  torDetailDraw();
}
function openTorDetail(id) {
  closeTorDetail();
  torDetail.id = id; torDetail.tab = 0; torDetail.data = null;
  const box = document.createElement("div");
  box.className = "modal";
  box.setAttribute("role", "dialog"); box.setAttribute("aria-modal", "true");
  box.cancel = () => closeTorDetail();
  box.onclick = (e) => { if (e.target === box) closeTorDetail(); };
  box.innerHTML = `<div class="dialog wide tor-detail"><h2>${T("Chargement…")}</h2></div>`;
  document.body.appendChild(box);
  torDetail.box = box;
  torDetail.timer = setInterval(() => { if (!$("#popmenu") && !document.querySelector(".modal:not(.tor-modal) .dialog:not(.tor-detail)")) torDetailLoad(); }, 1500);
  torDetailLoad();
}
function torDetailDraw() {
  const t = torDetail.data, box = torDetail.box;
  if (!t || !box) return;
  const st = t.state, pct = t.total ? Math.round(100 * t.done / t.total) : 0;
  const rate = (k) => (k <= 0 ? T("sans limite") : k >= 1024 ? T("%d Mo/s", Math.round(k / 1024)) : T("%d Ko/s", k));
  const prio = (p) => (p === 0 ? T("ne pas télécharger") : p >= 7 ? T("haute") : p <= 3 ? T("basse") : T("normale"));
  let sub = "BitTorrent · " + torWhat(t);
  if (t.queue >= 0 && st !== "seeding") sub += " · " + T("n° %d dans la file", t.queue + 1);
  if (st === "error") sub += " · " + (t.error || "");
  const tabs = [T("Général"), T("Fichiers · %d", (t.files || []).length), T("Pairs · %d", (t.peer_list || []).length), T("Trackers · %d", (t.trackers || []).length)];
  const kv = (k, v) => `<div class="kv"><span>${esc(k)}</span><b>${esc(v)}</b></div>`;
  let body = "";
  if (torDetail.tab === 0) {
    body = `<div class="row-inline" style="gap:20px;align-items:flex-start;flex-wrap:wrap"><div class="grow" style="min-width:280px">
      ${kv(T("Progression"), t.total ? T("%s sur %s (%d %%)", size(t.done), size(t.total), pct) : T("taille encore inconnue"))}
      ${kv(T("Vitesse"), `↓ ${size(t.down)}/s   ↑ ${size(t.up)}/s`)}
      ${kv(T("Temps restant"), st === "seeding" ? T("terminé") : t.eta >= 0 ? duration(t.eta) : T("inconnu (aucune réception)"))}
      ${kv(T("Reçu · envoyé · ratio"), `${size(t.downloaded)} · ${size(t.uploaded)} · ${(t.ratio || 0).toFixed(2)}`)}
      ${kv(T("Sources · pairs (connectés)"), `${t.seeds} · ${t.peers}`)}
      ${kv(T("Dans le réseau (selon les trackers)"), t.swarm_seeds >= 0 ? T("%d sources · %d pairs", t.swarm_seeds, Math.max(0, t.swarm_peers)) : T("inconnu"))}
      ${kv(T("Disponibilité (copies complètes)"), t.availability >= 0 ? t.availability.toFixed(2) : T("inconnue"))}
      ${kv(T("Morceaux"), String(t.pieces))}
      ${kv(T("Limites de ce torrent"), `↓ ${rate(t.limit_down)}   ↑ ${rate(t.limit_up)}`)}
      ${kv(T("Dans l'ordre"), t.sequential ? T("oui") : T("non"))}
      ${kv(T("Rangé dans"), t.save)}</div>
      <div style="width:220px"><div class="qr" style="width:220px;height:220px;background:#fff;border-radius:10px;overflow:hidden">${(t.magnet_qr || []).length ? qrSvg(t.magnet_qr) : `<p class="hint" style="color:#333;padding:12px">${esc(T("Lien trop long pour un code QR"))}</p>`}</div>
      <p class="hint">${esc(T("Lien magnet : scannez-le pour le partager"))}</p>
      <p class="hint">${esc(t.public ? T("Marche à la maison et depuis Internet (%s), si le port est ouvert sur la box", t.public) : T("Marche sur le réseau de la maison ; depuis Internet, dès que l'adresse publique est connue"))}</p>
      <button class="secondary small" id="tor-copy">${T("Copier le lien magnet")}</button></div></div>`;
  } else if (torDetail.tab === 1) {
    body = (t.files || []).length ? `<div class="list">${t.files.map((f) => { const fp = f.size ? Math.round(100 * f.done / f.size) : 0;
      return `<div class="card dl-row"><div class="dl-top"><span class="${f.priority === 0 ? "muted" : ""}">${esc(f.path)}</span><span class="hint">${esc(size(f.size))} · ${fp} % · </span><button class="secondary small" data-tor-prio="${f.index}" data-cur="${f.priority}">${esc(prio(f.priority))} ▾</button></div>
        <div class="bar"><span style="width:${Math.max(1, fp)}%"></span></div></div>`; }).join("")}</div>
      <div class="actions"><button class="secondary" id="tor-prio-all">${T("Priorité de tous les fichiers…")}</button></div>`
      : `<p class="hint">${T("La liste des fichiers arrive avec les informations du lien.")}</p>`;
  } else if (torDetail.tab === 2) {
    body = (t.peer_list || []).length ? (t.peer_list || []).map((q) => kv(`${q.ip}  ${q.client}${q.seed ? " · " + T("source") : ""}${q.utp ? " · uTP" : ""}`, `↓ ${size(q.down)}/s  ↑ ${size(q.up)}/s  ${Math.round(100 * q.progress)} %`)).join("")
      : `<p class="hint">${T("Aucun pair connecté pour l'instant.")}</p>`;
  } else {
    const stt = (x) => ({ ok: T("répond"), updating: T("contact en cours"), error: T("erreur") }[x] || T("pas encore contacté"));
    body = ((t.trackers || []).length ? t.trackers.map((r) => `<div class="kv"><span>${esc(r.url)}<br><span class="hint">${esc(stt(r.status) + (r.seeds >= 0 ? " · " + T("%d sources · %d pairs", r.seeds, Math.max(0, r.peers)) : "") + (r.message ? " · " + r.message : ""))}</span></span>
        <b><button class="secondary small" data-trk-edit="${esc(r.url)}">${T("Modifier")}</button> <button class="secondary small" data-trk-del="${esc(r.url)}">${T("Retirer ce tracker")}</button></b></div>`).join("")
      : `<p class="hint">${T("Aucun tracker : les sources viennent du DHT.")}</p>`) + `<div class="actions"><button class="secondary" id="trk-add">${T("Ajouter un tracker…")}</button></div>`;
  }
  const scroll = box.querySelector(".tor-body") ? box.querySelector(".tor-body").scrollTop : 0;
  box.querySelector(".dialog").innerHTML = `<h2>${esc(t.name)}</h2><p class="hint ${st === "error" ? "bad" : ""}">${esc(sub)}</p>
    <div class="cmp-filters">${tabs.map((x, i) => `<button class="${i === torDetail.tab ? "on" : ""}" data-tor-tab="${i}">${esc(x)}</button>`).join("")}</div>
    <div class="tor-body" style="max-height:55vh;overflow-y:auto;margin-top:12px">${body}</div>
    <div class="actions"><button class="secondary" id="tor-pause">${t.paused ? T("Reprendre") : T("Mettre en pause")}</button><button class="secondary" id="tor-more">${T("Actions")} ▾</button><button class="primary" id="tor-close">${T("Fermer")}</button></div>`;
  box.querySelector(".tor-body").scrollTop = scroll;
  $$("[data-tor-tab]", box).forEach((b) => b.onclick = () => { torDetail.tab = +b.dataset.torTab; torDetailDraw(); });
  $$("[data-tor-prio]", box).forEach((b) => b.onclick = () => torFilePrio(b, t.id, +b.dataset.torPrio, +b.dataset.cur));
  if ($("#tor-prio-all", box)) $("#tor-prio-all", box).onclick = (e) => torFilePrio(e.currentTarget, t.id, -1, -1);
  if ($("#tor-copy", box)) $("#tor-copy", box).onclick = async () => { try { await navigator.clipboard.writeText(t.magnet); toast(T("Lien magnet copié")); } catch (e) { toast(T("Copie impossible : sélectionnez le lien à la main")); } };
  const trkAsk = async (title, val) => { if (!(await ask(title, `<input id="trk-in" style="width:100%" value="${esc(val)}">`, T("Enregistrer")))) return ""; return (($("#trk-in") || {}).value || "").trim(); };
  if ($("#trk-add", box)) $("#trk-add", box).onclick = async () => { const u = await trkAsk(T("Adresse du tracker (udp://…, http://…, https://…)"), "udp://"); if (u && u !== "udp://") torAct(t.id, "tracker_add", { url: u }, T("Tracker ajouté")); };
  $$("[data-trk-edit]", box).forEach((b) => b.onclick = async () => { const u = await trkAsk(T("Nouvelle adresse du tracker"), b.dataset.trkEdit); if (u && u !== b.dataset.trkEdit) torAct(t.id, "tracker_edit", { url: b.dataset.trkEdit, to: u }, T("Adresse du tracker changée")); });
  $$("[data-trk-del]", box).forEach((b) => b.onclick = () => torAct(t.id, "tracker_remove", { url: b.dataset.trkDel }, T("Tracker retiré")));
  $("#tor-pause", box).onclick = () => torAct(t.id, t.paused ? "resume" : "pause", {}, t.paused ? T("Reprise là où il s'était arrêté") : T("En pause : il reprendra là où il s'est arrêté"));
  $("#tor-more", box).onclick = (e) => torMenu(e.currentTarget, t, true);
  $("#tor-close", box).onclick = () => closeTorDetail();
}
function torrentRow(t) {
  const st = t.state, f = t.total ? Math.min(1, t.done / t.total) : 0;
  const right = st === "error" ? (t.error || T("erreur")) : st === "paused" ? T("en pause · %s sur %s", size(t.done), size(t.total)) : st === "queued" ? T("en attente · %s sur %s", size(t.done), size(t.total)) : st === "seeding" || st === "complete" ? "✓ " + size(t.total)
    : t.down > 0 && t.total > t.done ? size(t.down) + "/s · " + T("reste") + " " + duration((t.total - t.done) / t.down) : t.total ? T("%s sur %s", size(t.done), size(t.total)) : T("taille encore inconnue");
  return `<div class="card dl-row"><div class="dl-top"><b>${esc(t.name)}</b><span class="${st === "paused" ? "warn" : st === "seeding" ? "ok" : st === "error" ? "bad" : st === "queued" ? "muted" : "accent"}">${esc(right)}</span></div>
    <div class="hint">BitTorrent · ${esc(torWhat(t))} · ${esc(T("%d source(s), %d pair(s)", t.seeds, t.peers))} · ${esc(t.save)}</div>
    <div class="bar"><span style="width:${Math.max(1, Math.round(f * 100))}%"></span></div>
    <div class="actions"><button class="primary" data-tor-open="${esc(t.id)}">${T("Voir la fiche")}</button><button class="secondary" data-tor-toggle="${esc(t.id)}" data-paused="${t.paused ? 1 : 0}">${t.paused ? T("Reprendre") : T("Mettre en pause")}</button><button class="secondary" data-tor-menu="${esc(t.id)}">${T("Actions")} ▾</button></div></div>`;
}
function bindTorrentButtons() {
  $$("[data-tor-toggle]").forEach((b) => b.onclick = async () => {
    const paused = b.dataset.paused === "1";
    try { await post(`/torrents/${b.dataset.torToggle}/${paused ? "resume" : "pause"}`); toast(paused ? T("Reprise là où il s'était arrêté") : T("En pause : il reprendra là où il s'est arrêté")); await loadTorrents(); render(); } catch (e) { toast(e.message); }
  });
  $$("[data-tor-open]").forEach((b) => b.onclick = () => openTorDetail(b.dataset.torOpen));
  $$("[data-tor-menu]").forEach((b) => b.onclick = () => { const t = ((state.torrents || {}).torrents || []).find((x) => x.id === b.dataset.torMenu); if (t) torMenu(b, t, false); });
}
// B14 : gestionnaire des téléchargements (comme la télé, □) : liens reçus et BitTorrent en quatre onglets.
// Les deux vues de Téléchargements (comme la télé) : Vue d'ensemble · Gestionnaire (N), en pastilles sobres.
function dlViewPills(active) {
  const tors = (state.torrents && state.torrents.torrents) || [];
  const n = dlTasks(true).length + tors.filter((t) => !["seeding", "complete", "error"].includes(t.state)).length;
  return `<div class="pills" id="dl-views"><button data-dlview="0" class="${active === 0 ? "active" : ""}">${T("Vue d'ensemble")}</button><button data-dlview="1" class="${active === 1 ? "active" : ""}">${n ? T("Gestionnaire (%d)", n) : T("Gestionnaire")}</button></div>`;
}
function bindDlViews() { for (const b of document.querySelectorAll("#dl-views button")) b.onclick = () => { state.dlMgr = b.dataset.dlview === "1"; state.dlMgrTab = -1; render(); }; }
function dlTabOfTor(st) { return st === "queued" ? 1 : st === "seeding" || st === "complete" ? 2 : st === "error" ? 3 : 0; }
function dlTabOfTask(st) { return st === "queued" ? 1 : st === "done" || st === "cancelled" ? 2 : st === "failed" ? 3 : 0; }
function dlMgrView() {
  const tors = (state.torrents && state.torrents.torrents) || [], creating = (state.torrents && state.torrents.creating) || [];
  const tasks = (state.tasks || []).filter((t) => t.origin === "download");
  const list = (tab) => [...creating.filter((c) => (c.state === "error" ? 3 : 0) === tab).map((c) => ({ job: c })),
    ...tors.filter((t) => dlTabOfTor(t.state) === tab).map((t) => ({ tor: t })), ...tasks.filter((t) => dlTabOfTask(t.state) === tab).map((t) => ({ task: t }))];
  const counts = [0, 1, 2, 3].map((i) => list(i).length);
  const tab = state.dlMgrTab >= 0 ? state.dlMgrTab : counts[0] ? 0 : counts[1] ? 1 : 2;
  const none = [T("Rien ne télécharge en ce moment."), T("Rien en attente."), T("Aucun téléchargement terminé."), T("Aucun échec.")][tab];
  const rowHtml = (e) => {
    if (e.task) return taskRowHtml(e.task);
    if (e.job) return `<div class="card dl-row"><div class="dl-top"><b>${esc(e.job.name || "")}</b><span class="${e.job.state === "error" ? "bad" : "hint"}">${esc(e.job.state === "error" ? e.job.error || "" : T("calcul des empreintes, rien n'est copié"))}</span></div></div>`;
    return torrentRow(e.tor);
  };
  const L = list(tab);
  $("#view").innerHTML = `<h1>${T("Téléchargements")}</h1>${dlViewPills(1)}
    <div class="pills" id="dlm-tabs">${TR_TABS.map((l, i) => `<button data-tab="${i}" class="${tab === i ? "active" : ""}">${T(l, counts[i])}</button>`).join("")}</div>
    <div class="list">${L.length ? L.map(rowHtml).join("") : `<div class="empty">${none}</div>`}</div>`;
  bindDlViews();
  for (const b of document.querySelectorAll("#dlm-tabs button")) b.onclick = () => { state.dlMgrTab = +b.dataset.tab; render(); };
  bindTaskButtons();
  bindTorrentButtons();
}
function downloadsView() {
  if (!state.torrents) { loadTorrents().then(() => { if (state.tab === "downloads") render(); }); }
  if (state.dlMgr) { dlMgrView(); return; }
  const tors = (state.torrents && state.torrents.torrents) || [], creating = (state.torrents && state.torrents.creating) || [];
  const shares = (state.remotes || []).filter((r) => r.type === "share"), active = dlTasks(true), done = dlTasks(false);
  const card = (r) => { const c = r.config || {}; return `<div class="dev"><div class="dev-ico">${cloudIcon(c.host)}</div><div class="dev-body">
      <div class="title"><b>${esc(r.name)}</b><span class="tag share">${T("Partage")}</span></div>
      <div class="hint">${esc(SHARE_SVC[c.host] || c.host || "")} · ${T("lecture seule")}</div>
      <div class="dev-line"><span class="tag share">${esc(shareLeft(c))}</span></div>
      <div class="dev-actions"><button class="go" data-dl-open="${esc(r.id)}">${T("Ouvrir ses fichiers")}</button><button data-share-keep="${esc(r.id)}">${T("Garder plus longtemps")}</button><button class="danger" data-share-drop="${esc(r.id)}" data-name="${esc(r.name)}">${T("Retirer ce partage")}</button></div></div></div>`; };
  const row = (t) => {
    const p = t.progress || {}, f = p.bytes_total ? Math.min(1, p.bytes_done / p.bytes_total) : 0;
    const right = t.state === "paused" ? T("en pause · %s sur %s", size(p.bytes_done || 0), size(p.bytes_total || 0)) : t.state === "queued" ? T("en attente")
      : t.bytes_per_second > 0 ? size(t.bytes_per_second) + "/s · " + T("reste") + " " + duration(((p.bytes_total || 0) - (p.bytes_done || 0)) / t.bytes_per_second) : T("%s sur %s", size(p.bytes_done || 0), size(p.bytes_total || 0));
    return `<div class="card dl-row"><div class="dl-top"><b>${esc(t.title)}</b><span class="${t.state === "paused" ? "warn" : "accent"}">${esc(right)}</span></div>
      <div class="hint">${esc(dlPlace(t.from_place))} → ${esc(dlPlace(t.place))}</div>
      <div class="bar"><span style="width:${Math.max(1, Math.round(f * 100))}%"></span></div>
      <div class="actions"><button class="secondary" data-dl-toggle="${esc(t.id)}" data-st="${esc(t.state)}">${t.state === "paused" ? T("Reprendre") : T("Pause")}</button><button class="secondary danger" data-dl-stop="${esc(t.id)}" data-title="${esc(t.title)}">${T("Arrêter…")}</button></div></div>`;
  };
  const doneRow = (t) => { const p = t.progress || {}, secs = Math.max(1, (t.finished || 0) - (t.started || 0));
    const right = t.state === "done" ? "✓ " + size(p.bytes_total || 0) + " · " + T("%s/s moyen", size((p.bytes_total || 0) / secs)) : t.state === "cancelled" ? T("annulé") : (t.error || T("en échec"));
    return `<div class="row"><div class="grow"><div class="t">${esc(t.title)}</div><div class="d">${esc(dlPlace(t.from_place))} → ${esc(dlPlace(t.place))}</div></div><span class="${t.state === "done" ? "ok" : t.state === "failed" ? "bad" : "hint"}">${esc(right)}</span><button class="secondary small" data-dl-remove="${esc(t.id)}">${T("Retirer de la liste")}</button></div>`; };
  const expert = !!(state.settings && state.settings.transfers_expert);  // B14 : comme la télé, BitTorrent en mode expert
  $("#view").innerHTML = `<h1>${T("Téléchargements")}</h1>${dlViewPills(0)}
    <p class="sub">${T("Ce qui arrive d'Internet : liens reçus, PS5 à distance.")}</p>
    <div class="tr-label">${T("EN COURS · %d", active.length + tors.length + creating.length)}</div>
    ${creating.map(creatingRow).join("")}${tors.map(torrentRow).join("")}${active.length ? active.map(row).join("") : tors.length || creating.length ? "" : `<p class="hint">${T("Rien en cours. Ouvrez un lien reçu, ou ajoutez un lien magnet ou un .torrent.")}</p>`}
    <div class="tr-label">${T("LIENS DE PARTAGE")} <span class="hint">${T("MEGA, Google Drive, Dropbox, OneDrive : s'ouvrent comme un disque")}</span></div>
    <div class="devs">${shares.map(card).join("")}<button class="add" id="dl-add"><span class="dev-ico">${ICONS.cloud}</span><b>${T("+ Ajouter")}</b><span class="hint">${T("lien de partage, lien magnet, fichier .torrent")}</span></button></div>
    ${true ? `    <div class="tr-label">${T("BITTORRENT")} <span class="hint">${T("liens magnet et fichiers .torrent")}</span></div>
    <div class="devs devs-5"><button class="add" id="bt-magnet"><b>${T("+ Lien magnet")}</b><span class="hint">${T("magnet:?xt=… (clavier)")}</span></button>
      <button class="add" id="bt-file"><b>${T("+ Fichier .torrent")}</b><span class="hint">${T("sur l'interne ou une clé USB")}</span></button>
      <button class="add" id="bt-create"><b>${T("Partager…")}</b><span class="hint">${T("jeu, ROM, appli, sauvegarde")}</span></button>
      <button class="add" id="bt-links"><b>${T("Mes liens")}</b><span class="hint ${(state.links || []).some((l) => l.state === "preparing") ? "warn" : ""}">${esc((() => { const L = state.links || [], prep = L.filter((l) => l.state === "preparing").length;
        return prep ? T("%d en préparation", prep) : L.length ? T("%d lien(s) donné(s)", L.length) : T("aucun pour l'instant"); })())}</span></button>
      <button class="add" id="bt-settings"><b>${T("Réglages BitTorrent")}</b><span class="hint">${T("ports, file, connexions, trackers")}</span></button></div>` : ""}
    ${(() => { const n = state.settings || {}, rate = (k) => (k <= 0 ? T("Illimité") : k >= 1024 ? T("%d Mo/s", Math.round(k / 1024)) : T("%d Ko/s", k));
      const pl = state.places.find((x) => n.dl_place && x.id === n.dl_place), where = (pl ? pl.label : T("Interne")) + " › " + T("Téléchargements");
      return `<button class="card both-bar" id="dl-both"><b class="accent">${T("POUR LES DEUX")}</b> <span>${esc(T("Rangés dans %s", where))} · ${esc(T("Débit : %s", rate(n.bt_rate_max ?? 0)))} · ${esc(T("Pendant une partie : %s", rate(n.bt_rate_game ?? 2048)))} ›</span></button>`; })()}
    ${appsDlPresent() ? `<button class="card both-bar" id="dl-apps"><b class="accent">${T("ORBIT ET BLACKBOX")}</b> <span class="${((state.appsDl || {}).items || []).some((x) => x.state === "missing") ? "warn" : ""}">${esc(appsDlSummary())} ›</span></button>` : ""}
    <div class="tr-label">${T("TERMINÉS")}</div>
    ${done.length ? `<div class="list">${done.slice(0, 30).map(doneRow).join("")}</div>` : `<p class="hint">${T("Aucun téléchargement terminé pour l'instant.")}</p>`}`;
  bindDlViews();
  // B14 : un seul « + Ajouter » (comme la télé) ; en mode simple, le reste de BitTorrent est dans ce menu.
  $("#dl-add").onclick = (ev) => {
    const b = ev.currentTarget, items = [{ label: T("Lien de partage (MEGA, Google Drive, Dropbox, OneDrive)…"), run: () => openShareEditor() },
      { label: T("Lien magnet…"), run: () => addMagnet() }, { label: T("Fichier .torrent…"), run: () => addTorrentFile() }];
    if (false) items.push({ label: T("Partager…"), run: () => shareHub(b) }, { label: T("Mes liens"), run: () => myShares(b) },
      { label: T("Réglages BitTorrent"), run: () => { state.settingsSection = "network"; setTab("settings"); } });
    openMenu(b, items, "", T("+ Ajouter"));
  };
  if ($("#bt-magnet")) $("#bt-magnet").onclick = () => addMagnet();
  if ($("#bt-file")) $("#bt-file").onclick = () => addTorrentFile();
  if ($("#bt-create")) $("#bt-create").onclick = (ev) => shareHub(ev.currentTarget);  // quoi, où, puis la liste (comme la télé)
  if ($("#bt-links")) $("#bt-links").onclick = (ev) => myShares(ev.currentTarget);  // Mes liens : tous les liens donnés (comme la télé)
  if (!state.linksAt || Date.now() - state.linksAt > 5000) {  // le nombre sur la carte « Mes liens »
    state.linksAt = Date.now();
    api("/links").then((r) => { const before = JSON.stringify(state.links || []); state.links = r.links || [];
      if (before !== JSON.stringify(state.links) && state.tab === "downloads" && $("#bt-links") && !document.querySelector(".modal, .popmenu")) render(); }).catch(() => {});
  }
  $$("[data-cl-cancel]").forEach((b) => b.onclick = () => cancelLink(b.dataset.clCancel, b.dataset.failed === "1"));
  $("#dl-both").onclick = () => { state.settingsSection = "network"; setTab("settings"); };
  if ($("#bt-settings")) $("#bt-settings").onclick = $("#dl-both").onclick;
  if ($("#dl-apps")) $("#dl-apps").onclick = (ev) => openAppsDl(ev.currentTarget);
  if (!state.appsDlAt || Date.now() - state.appsDlAt > 5000) {  // comme la télé : relu toutes les 5 s sur cet onglet
    const before = JSON.stringify(state.appsDl || null);
    loadAppsDl().then(() => { if (before !== JSON.stringify(state.appsDl) && state.tab === "downloads" && !document.querySelector(".modal, .popmenu")) render(); });
  }
  bindTorrentButtons();
  $$("[data-dl-open]").forEach((b) => b.onclick = () => openShareFiles(b.dataset.dlOpen));
  $$("[data-share-keep]").forEach((b) => b.onclick = () => shareKeep(b.dataset.shareKeep));
  $$("[data-share-drop]").forEach((b) => b.onclick = () => shareDrop(b.dataset.shareDrop, b.dataset.name));
  menuizeDevActions($("#view"));  // comme la télé : Croix ouvre ses fichiers, ≡ garde plus longtemps ou retire
  $$("[data-dl-toggle]").forEach((b) => b.onclick = async () => {
    const pause = b.dataset.st !== "paused";
    try { await post(`/tasks/${encodeURIComponent(b.dataset.dlToggle)}/${pause ? "pause" : "resume"}`); toast(pause ? T("En pause : il reprendra là où il s'est arrêté") : T("Reprise là où il s'était arrêté")); refresh(true); } catch (e) { toast(e.message); }
  });
  $$("[data-dl-stop]").forEach((b) => b.onclick = async () => {
    if (!(await ask(T("Arrêter « %s » ?", b.dataset.title), `<p>${esc(T("Oui, arrêter (ce qui est déjà arrivé et vérifié reste)"))}</p>`, T("Arrêter")))) return;
    try { await post(`/tasks/${encodeURIComponent(b.dataset.dlStop)}/cancel`); toast(T("Téléchargement arrêté")); refresh(true); } catch (e) { toast(e.message); }
  });
  $$("[data-dl-remove]").forEach((b) => b.onclick = async () => { try { await post(`/tasks/${encodeURIComponent(b.dataset.dlRemove)}/remove`); refresh(true); } catch (e) { toast(e.message); } });
}

function trChoice() {
  const tr = state.tr, { from, to } = trFromTo();
  if (from.kind === "ftp") return trRestore(from, to);
  const compress = tr.action === 2;
  if (compress) tr.cat = 0;
  const items = trItems(from);
  const count = (k) => (k === "pkg" ? trPkgs().concat(state.items.filter((it) => it.image_type === NATIVE)) : state.items.filter((it) => it.kind === k)).filter((it) => from.kind === "ps5" || it.place === from.id).length;
  const imgs = state.images;
  const sub = (it) => {
    const g = imgs && imgs.get(it.key);
    if (!g) return [placeLabel(it.place), it.image_type === NATIVE ? T("installé (.pkg)") : it.image_type].filter(Boolean).join(" · ");
    let disk = g.disk && g.disk.label ? T(g.disk.label) : placeLabel(it.place);
    let s = `${disk} · ${storageText(g)}`;
    if (g.container === "ffpfsc") s += " · " + T("déjà compressée");
    else if (g.storage === "folder" && it.kind === "game_ps5") s += " · " + T("compressible");
    if (g.running) s += " · " + T("en cours de jeu"); else if (g.mounted) s += " · " + T("monté");
    return s;
  };
  const chosen = state.items.concat(trPkgs()).filter((it) => tr.sel.has(it.key));
  const total = chosen.reduce((a, it) => a + itemBytes(it, tr.saves || it.kind === "pkg"), 0);
  const tight = to.hasFree && total > to.free;
  tr.format = tr.format || "ffpfsc"; if (tr.pkgLevel === undefined) tr.pkgLevel = 1;
  const pkg = tr.format === "pkg";
  const opts = [["compress", T("Compresser avant l'envoi"), pkg ? T("jeu ou image → paquet .pkg (Kraken)") : T("dossiers PS5 → image .ffpfsc"), tr.compress || compress], ["saves", T("Avec les sauvegardes"), T("les sauvegardes du jeu suivent"), tr.saves],
    ["verify", tr.verify ? T("Vérification complète") : T("Vérification rapide"), tr.verify ? T("SHA-256 de chaque fichier copié") : T("présence et taille ; original gardé si déplacement"), tr.verify]];
  const allOn = items.length && items.every((it) => tr.sel.has(it.key));
  $("#view").innerHTML = `<div class="eyebrow tr-crumb"><button class="link" id="tr-back">‹ ${T("Retour")}</button> ${T("TRANSFERTS")} · ${esc(from.name)} → ${esc(to.name)} · ${TR_ACTIONS[tr.action][0]}</div>
    <h1>${compress ? T("Quels jeux compresser") : T("Quoi transférer")}</h1>
    <div class="filters"><div class="pills">${TR_CATS.filter((_, i) => !compress || !i).map(([k, n], i) => `<button data-cat="${i}" class="${tr.cat === i ? "active" : ""}">${n} · ${count(k)}</button>`).join("")}</div>
      <button class="secondary" id="tr-all" ${items.length ? "" : "disabled"}>${allOn ? T("Tout décocher") : T("Tout cocher")}</button>
      <button class="secondary" id="tr-browse">${T("Parcourir les fichiers du disque…")}</button>
      ${imgs ? "" : `<span class="hint">${SPIN}${T("Lecture des images…")}</span>`}</div>
    <div class="tr-split">
      <div class="list">${items.length ? items.map((it) => `<label class="row pick ${tr.sel.has(it.key) ? "on" : ""}"><input type="checkbox" data-sel="${esc(it.key)}" ${tr.sel.has(it.key) ? "checked" : ""}>
        <div class="thumb">${coverHtml(it, true)}</div><div><div class="t">${esc(it.title)}</div><div class="d">${esc(sub(it))}</div></div><div class="size">${size(itemBytes(it, tr.saves))}</div>${canUninstall(it) ? `<button class="secondary small" data-tr-uninstall="${esc(it.key)}">${T("Désinstaller…")}</button>` : ""}</label>`).join("")
        : `<div class="empty">${from.kind === "switch" ? T("Le contenu de cet appareil se choisit dans sa synchronisation (Transferts › Synchroniser).") : T("Rien de ce type sur cet appareil.")}</div>`}</div>
      <div><div class="tr-label">${T("OPTIONS")}</div>${opts.map(([k, n, t, on]) => `<label class="toggle-card"><span class="grow"><b>${n}</b><span class="hint">${t}</span></span>
        <input type="checkbox" class="switch" data-opt="${k}" ${on ? "checked" : ""} ${k === "compress" && compress ? "disabled" : ""}></label>`).join("")}
        ${compress || tr.compress ? `<div class="toggle-card tr-format"><span class="grow"><b>${T("Format")}</b>
          <span class="seg" style="margin-top:6px"><button class="${pkg ? "" : "chosen"}" data-fmt="ffpfsc">${T("Image ShadowMount (.ffpfsc)")}</button><button class="${pkg ? "chosen" : ""}" data-fmt="pkg">${T("Paquet Kraken (.pkg)")}</button></span>
          ${pkg ? `<span class="hint">${T("Compression du paquet")} : <select data-pkglvl>${[[1, T("Rapide (conseillé)")], [0, T("Sans compression (le plus sûr)")], [2, T("Plus petit (plus lent)")]].map(([v, l]) => `<option value="${v}" ${tr.pkgLevel === v ? "selected" : ""}>${l}</option>`).join("")}</select></span>
            ${tr.action === 1 ? `<span class="hint warn">${T("En .pkg, on copie : l'original reste (le jeu continue de se lancer depuis lui).")}</span>` : ""}` : `<span class="hint">${T("se monte telle quelle par ShadowMount")}</span>`}</span></div>` : ""}</div>
    </div>
    <div class="summary"><div class="grow"><b>${chosen.length > 1 ? T("%d éléments", chosen.length) : T("%d élément", chosen.length)} · ${size(total)} → ${esc(to.name)}</b>
      <div class="hint ${tight ? "bad" : ""}">${tight ? T("Pas assez de place : %s libres", size(to.free)) : to.hasFree ? T("Place libre : %s", size(to.free)) : T("Place libre vérifiée par le moteur avant de commencer")}</div></div>
      <button class="primary" id="tr-go" ${chosen.length && !tight ? "" : "disabled"}>${compress ? T("Compresser") : T("Lancer le transfert")}</button></div>`;
  $("#tr-back").onclick = () => trBack();
  if ($("#tr-browse")) $("#tr-browse").onclick = () => trBack("files");  // le propriétaire (28/11) : parcourir le disque aussi en mode simple
  $$("[data-cat]").forEach((b) => b.onclick = () => { tr.cat = +b.dataset.cat; trChoice(); });
  $("#tr-all").onclick = () => { if (allOn) items.forEach((it) => tr.sel.delete(it.key)); else items.forEach((it) => tr.sel.add(it.key)); trChoice(); };
  $$("[data-sel]").forEach((c) => c.onchange = () => { if (c.checked) tr.sel.add(c.dataset.sel); else tr.sel.delete(c.dataset.sel); trChoice(); });
  // Un jeu ou une appli installés ici se désinstallent d'ici, comme dans la Bibliothèque (la télé : Options).
  $$("[data-tr-uninstall]").forEach((b) => b.onclick = (e) => { e.preventDefault(); e.stopPropagation(); const it = items.find((x) => x.key === b.dataset.trUninstall); if (it) uninstallGame("", "", it.title_id, it.title, it.image_type || ""); });
  $$("[data-opt]").forEach((c) => c.onchange = () => { tr[c.dataset.opt] = c.checked; trChoice(); });
  $$("[data-fmt]").forEach((b) => b.onclick = () => { tr.format = b.dataset.fmt; trChoice(); });
  const lv = $("[data-pkglvl]"); if (lv) lv.onchange = () => { tr.pkgLevel = +lv.value; };
  $("#tr-go").onclick = () => trLaunch(to);
}
async function trLaunch(to) {
  const tr = state.tr, keys = [...tr.sel];
  if (!keys.length) { toast(T("Cochez au moins un élément.")); return; }
  $("#tr-go").disabled = true;
  let ok = 0, pkgs = 0;
  const moving = [];  // Déplacer des jeux installés : une confirmation pour tous, plus bas
  for (const key of keys) {
    // Un paquet .pkg d'un disque, ou un jeu installé par la console (son app.pkg) : vers un disque d'ici, copie (ou
    // déplacement du paquet) vérifiée ; vers le NAS, le nuage ou une autre PS5, copie vérifiée, l'original reste.
    const native = state.items.find((it) => it.key === key && it.image_type === NATIVE);
    if (key.startsWith("pkg:") || native) {
      const path = native ? "" : key.slice(4);
      if (tr.action === 2) { toast(native ? T("Jeu installé par la console : il ne se compresse pas, il se copie en paquet .pkg.") : T("Un paquet .pkg est déjà compressé : copiez-le ou déplacez-le.")); continue; }
      if (to.kind === "ps5") { toast(T("Choisissez un disque précis, le NAS, le nuage ou une autre PS5.")); continue; }
      if (native && tr.action === 1) {  // Déplacer : copie vérifiée, puis désinstallé ici
        if (to.kind === "internal" || to.kind === "usb") { toast(T("Pour changer de disque sur cette PS5 : Paramètres de la console › Stockage (elle déplace ses jeux elle-même).")); continue; }
        moving.push(native);
        continue;
      }
      try {
        if (!native && (to.kind === "internal" || to.kind === "usb")) {
          const p = state.places.find((x) => x.id === to.id) || {};
          await post("/tasks", { type: "transfer", source: path, target_dir: (p.mount === "/user" ? "/data" : p.mount) + "/homebrew", mode: tr.action === 1 ? "move" : "copy" });
        } else await post("/packages/send", native ? { installed: native.title_id, place: to.id } : { path, place: to.id });
        ok++; pkgs++;
      } catch (e) { toast(e.message); }
      continue;
    }
    let body;
    if ((to.kind === "ftp" || to.kind === "peer") && tr.action !== 2)  // vers le NAS ou une autre PS5 : une sauvegarde vérifiée, rangée comme les autres
      body = { type: "backup", item: key, parts: tr.saves ? [] : ["game", "update", "dlc", "app", "state", "config"], place: to.id };
    else if (tr.action === 2) body = { type: "compress", item: key, target: to.id, format: tr.format || "ffpfsc", pkg_level: tr.pkgLevel ?? 1 };
    else body = { type: "transfer", mode: tr.action === 1 && !(tr.compress && tr.format === "pkg") ? "move" : "copy", item: key, to: to.id, saves: tr.saves, verify: true, verify_mode: tr.verify ? "full" : "quick", compress: tr.compress,
      ...(tr.compress ? { format: tr.format || "ffpfsc", pkg_level: tr.pkgLevel ?? 1 } : {}) };
    try { await post("/tasks", body); ok++; } catch (e) { toast(e.message); }
  }
  if (moving.length) {
    const peer = to.kind === "peer";
    const what = moving.length === 1 ? moving[0].title : T("%d jeux installés", moving.length);
    const note = `<p>${esc(peer ? T("Copie vérifiée, installation là-bas, puis désinstallé ici.") : T("Copie vérifiée du .pkg, puis désinstallé ici pour être installé ailleurs."))}</p>` +
      `<p>${esc(T("Vos parties sont sauvegardées d'abord et restent sur la console. Si une étape échoue, rien n'est désinstallé."))}</p>`;
    window.__unOk = "";
    const yes = await ask(T("Déplacer %s vers %s ?", what, to.name || ""), note + `<p>${esc(T("Tapez DESINSTALLER pour confirmer."))}</p><input class="input" autocomplete="off" oninput="window.__unOk=this.value">`, T("Déplacer"));
    if (yes && (window.__unOk || "").trim().toUpperCase() === "DESINSTALLER") {
      for (const n of moving) {
        try { await post("/packages/send", { installed: n.title_id, place: to.id, move: true, install: peer, confirm: "DESINSTALLER" }); ok++; pkgs++; } catch (e) { toast(e.message); }
      }
      if (ok) toast(T("Déplacement lancé : suivez-le dans Tâches"));
    } else toast(T("Déplacement annulé"));
  }
  if (!ok) { $("#tr-go").disabled = false; return; }
  tr.sel.clear();
  if (pkgs) { state.packagesAt = 0; toast(tr.action === 1 ? T("Paquets .pkg : déplacés vers un disque ; vers le NAS, le nuage ou une autre PS5, copiés (l'original reste).") : T("Paquets .pkg : copie vérifiée, l'original reste.")); refresh(true); trBack("progress"); return; }
  if (to.kind === "ftp" && tr.action === 1) toast(T("Vers le NAS : copie vérifiée, l'original reste sur la console."));
  if (to.kind === "peer") toast(T("Vers l'autre PS5 : copie vérifiée dans son « PBC Backup », l'original reste ici."));
  else toast(ok > 1 ? T("Transferts ajoutés à la file") : T("Transfert ajouté à la file"));
  refresh(true); trBack("progress");
}

// Depuis un NAS : choisir des sauvegardes et les remettre sur la PS5.
function trRestore(from, to) {
  const tr = state.tr, here = to.kind === "ps5";
  if (!tr.backups || tr.backups.place !== from.id) {
    tr.backups = { place: from.id, loading: true, data: null };
    api("/backups?place=" + encodeURIComponent(from.id)).then((d) => { tr.backups.data = d; }).catch((e) => { tr.backups.data = { error: e.message, backups: [] }; })
      .finally(() => { tr.backups.loading = false; if (state.tab === "transfers" && tr.screen === "choice") render(true); });
  }
  const list = ((tr.backups.data && tr.backups.data.backups) || []).filter((b) => b.complete !== false)
    .sort((a, b) => (a.title || "").localeCompare(b.title || "") || (b.created_unix || 0) - (a.created_unix || 0));
  const err = tr.backups.data && tr.backups.data.error;
  const chosen = list.filter((b) => tr.sel.has("bk:" + b.bundle));
  const total = chosen.reduce((a, b) => a + (b.bytes || 0), 0);
  $("#view").innerHTML = `<div class="eyebrow tr-crumb"><button class="link" id="tr-back">‹ ${T("Retour")}</button> ${T("TRANSFERTS")} · ${esc(from.name)} → ${esc(to.name)} · ${T("Restaurer")}</div>
    <h1>${T("Quoi remettre sur la PS5")}</h1>
    <div class="tr-split">
      <div class="list">${tr.backups.loading ? loading(T("Lecture des sauvegardes du NAS…")) : list.length ? list.map((b) => {
        const it = state.items.find((i) => i.key === b.key);
        return `<label class="row pick ${tr.sel.has("bk:" + b.bundle) ? "on" : ""}"><input type="checkbox" data-bk="${esc(b.bundle)}" ${tr.sel.has("bk:" + b.bundle) ? "checked" : ""}>
          ${it ? `<div class="thumb">${coverHtml(it, true)}</div>` : '<div class="thumb"></div>'}<div><div class="t">${esc(b.title)}</div>
          <div class="d">${esc((b.created || "").slice(0, 16).replace("T", " "))} · ${(b.parts || []).map((p) => PARTS[p] || p).join(", ")}</div></div><div class="size">${b.bytes ? size(b.bytes) : T("taille ?")}</div></label>`;
      }).join("") : `<div class="empty">${err ? `<span class="bad">${esc(T("NAS injoignable : %s", err))}</span><br><span class="hint">${T("Vérifiez qu'il est allumé et que la PS5 peut le joindre (réseau, pare-feu).")}</span>` : T("Aucune sauvegarde sur cet appareil pour l'instant.")}</div>`}</div>
      <div><div class="tr-label">${T("OÙ ÇA VA")}</div><div class="card"><h4>${here ? T("À sa place d'origine") : T("Dans un dossier du disque")}</h4>
        <p class="hint">${here ? T("Jeu, mises à jour, applis : chaque fichier revient où il était, inscription comprise. Rien n'est écrasé.") : esc(T("Copié dans « PBC Restaurés » sur %s : les fichiers, sans inscription du jeu.", to.name))}</p>
        <p class="hint warn">${T("Les sauvegardes de jeu (saves) se remettent sur un compte depuis l'onglet Parties.")}</p></div></div>
    </div>
    <div class="summary"><div class="grow"><b>${chosen.length > 1 ? T("%d sauvegardes", chosen.length) : T("%d sauvegarde", chosen.length)} · ${size(total)} → ${esc(to.name)}</b><div class="hint">${T("Chaque fichier est vérifié à l'arrivée (empreinte).")}</div></div>
      <button class="primary" id="tr-go" ${chosen.length ? "" : "disabled"}>${T("Restaurer")}</button></div>`;
  $("#tr-back").onclick = () => trBack();
  $$("[data-bk]").forEach((c) => c.onchange = () => { const k = "bk:" + c.dataset.bk; if (c.checked) tr.sel.add(k); else tr.sel.delete(k); trRestore(from, to); });
  $("#tr-go").onclick = async () => {
    let queued = 0, savesOnly = 0;
    for (const b of chosen) {
      const parts = (b.parts || []).filter((p) => p !== "save");  // les saves passent par un compte (onglet Parties)
      if (!parts.length) { savesOnly++; continue; }
      let target = "";
      if (!here) { const p = state.places.find((x) => x.id === to.id); target = `${p && p.type !== "internal" ? p.mount : "/data"}/PBC Restaurés/${b.title}`; }
      try { await post("/tasks", { type: "restore", place: from.id, bundle: b.bundle, parts, target, overwrite: false }); queued++; } catch (e) { toast(e.message); }
    }
    if (!queued && !savesOnly) return;
    tr.sel.clear();
    if (savesOnly) toast(queued ? T("Restaurations lancées ; les saves seules se remettent depuis l'onglet Parties.") : T("Ce sont des saves : remettez-les sur un compte depuis l'onglet Parties."));
    else toast(queued > 1 ? T("Restaurations ajoutées à la file") : T("Restauration ajoutée à la file"));
    if (queued) { refresh(true); trBack("progress"); }
  };
}

// « Fichiers » : étape à part (relecture de la copie, ou comparaison avec un fichier déjà là), avec sa propre avancée.
function taskPhase(t) {
  const p = t.progress || {};
  if (t.state !== "running" || !p.phase || !p.phase_total) return null;
  const f = Math.min(1, p.phase_done / p.phase_total), pct = Math.floor(f * 100);
  const eta = p.phase_eta ? " · " + T("reste") + " " + duration(p.phase_eta) : "";
  return { f, text: (p.phase === "verify" ? T("Vérification %d %%", pct) : T("Comparaison avec la copie déjà là %d %%", pct)) + eta, done: p.phase_done, total: p.phase_total };
}
// Suivi : les tâches actives puis les dernières terminées (7 au plus), avec pause / reprise / annulation.
function taskRowHtml(t) {
  if (t.type === "install_job") return jobRowHtml(t);
  const p = t.progress || {}, pct = p.bytes_total ? Math.min(100, Math.round((p.bytes_done / p.bytes_total) * 100)) : t.state === "done" ? 100 : 0;
  const eta = t.state === "running" && t.bytes_per_second > 0 && p.bytes_total ? duration((p.bytes_total - p.bytes_done) / t.bytes_per_second) : "";
  const btns = { running: ["pause", "cancel"], queued: ["first", "pause", "cancel"], paused: ["resume", "cancel"], failed: ["resume", "details", "remove"], done: ["details", "remove"], cancelled: ["details", "remove"] }[t.state] || [];
  if ((t.type === "files_copy" || t.type === "files_move") && (t.state === "cancelled" || t.state === "failed") && !(t.report && (t.report.cleaned || t.report.cleaning))) btns.unshift("cleanup");
  if (t.state === "running" && (t.progress || {}).phase === "verify") btns.unshift("skip-verify");  // arrêter la vérification seule
  const names = { first: T("Passer en premier"), pause: T("Pause"), resume: T("Reprendre"), cancel: T("Arrêter la tâche"), remove: T("Retirer de la liste"), cleanup: T("Retirer les fichiers copiés…"), details: T("Détails"), "skip-verify": T("Arrêter la vérification (garder la copie)") };
  const sw = t.type === "import_switch" || t.type === "export_switch";
  const title = (t.title || "").split(" · ").pop();
  const it = state.items.find((i) => i.key === t.item || (t.title_id && i.title_id === t.title_id))
    || state.items.find((i) => i.has_cover && i.title === title)
    || { key: "", title: title || TASK_KINDS[t.type] || T("Tâche"), kind: sw ? "rom" : "game_ps5", platform: sw ? "Switch" : "PS5", has_cover: false };
  const ph = taskPhase(t);
  // D'où → vers où (logos) et qui l'a lancée, comme la télé.
  const plc = (id) => {
    const p = state.places.find((x) => x.id === id);
    if (!p) return id ? `<span class="route-dev">${esc(id)}</span>` : "";
    const cl = ["s3", "gdrive", "onedrive", "dropbox", "mega"].includes(p.protocol);
    const ico = p.readonly ? cloudIcon(p.service) : p.type === "ftp" ? (cl ? cloudIcon(p.protocol, p.service) : ICONS.nas) : p.type === "usb" ? ICONS.usb : ICONS.ps5;
    return `<span class="route-dev">${ico}${esc(p.type === "internal" ? T("Interne") : p.label)}</span>`;
  };
  const here = `<span class="route-dev">${ICONS.ps5}${T("Cette PS5")}</span>`;
  const route = t.type === "backup" && t.place ? `${here} → ${plc(t.place)}` : (t.type === "restore_save" || t.type === "restore") && t.from_place ? `${plc(t.from_place)} → ${here}` : (t.type === "files_copy" || t.type === "files_move") && t.from_place && t.place ? `${plc(t.from_place)} → ${plc(t.place)}` : "";
  const by = (t.origin || "").startsWith("plan:") ? T("Plan « %s »", t.origin.slice(5)) : t.origin === "sync" ? T("Synchro") : t.origin === "download" ? T("Téléchargement") : "";
  // Téléchargement depuis un lien reçu : le logo de son service (MEGA, Drive…) à la place d'une jaquette inventée.
  const src = !t.item && t.from_place ? state.places.find((x) => x.id === t.from_place && x.readonly) : null;
  const what = t.state === "running" && t.report && t.report.waiting === "folder" ? `${TASK_KINDS[t.type] || T("Tâche")} · ${esc(T("en attente : une autre écriture dans ce dossier"))}` : `${TASK_KINDS[t.type] || T("Tâche")} · ${ph ? `${esc(ph.text)} · ${T("%s sur %s", size(Math.min(ph.done, ph.total)), size(ph.total))}` : t.state === "running" && t.step ? esc(t.step) : STATES[t.state] || t.state}`;
  return `<div class="row"><div class="thumb">${coverHtml(it, true)}</div><div><div class="t">${esc(t.title || TASK_KINDS[t.type] || T("Tâche"))}<span class="state ${t.state}">${t.state === "running" ? SPIN : ""}${STATES[t.state] || t.state}</span></div>
    <div class="d">${what}${p.bytes_total ? ` · ${pct} % · ${T("%s sur %s", size(p.bytes_done), size(p.bytes_total))}` : ""}${p.files_total ? ` · ${T("%d/%d fichiers", p.files_done, p.files_total)}` : ""}${t.state === "running" && !ph && t.bytes_per_second > 0 ? ` · ${size(t.bytes_per_second)}/s${eta ? " · " + T("reste") + " " + eta : ""}` : ""}${t.error ? ` · <span class="bad">${esc(t.error)}</span>` : ""}${(t.type === "files_copy" || t.type === "files_move") && (t.state === "cancelled" || t.state === "failed") && !(t.report && (t.report.cleaned || t.report.cleaning)) ? ` · ${esc(T("Les fichiers déjà copiés sont restés à destination."))}` : ""}${t.state === "done" && t.report && t.report.mount_deferred ? ` · ${T("apparaît sur l'accueil une fois l'application fermée")}` : ""}${t.state === "done" && t.report && t.report.bytes_per_second && t.report.seconds ? ` · ${T("lecture %s/s", size(t.report.bytes_per_second))}${t.report.note ? " · " + T("jeu trop petit : mesure peu fiable") : ""}` : ""}</div>${route || by ? `<div class="d route">${route}${by ? `${route ? " · " : ""}${esc(by)}` : ""}</div>` : ""}</div>
    <div class="btns">${t.type === "link_send" && t.state === "done" && t.report && t.report.foreground && t.report.foreground.title_id ? `<button data-close-remote="${esc(t.id)}">${esc(T("Fermer « %s » là-bas", t.report.foreground.title || t.report.foreground.title_id))}</button>` : ""}${btns.map((a) => `<button data-id="${t.id}" data-a="${a}">${names[a]}</button>`).join("")}</div>
    ${ph ? `<div class="bar done"><span style="width:${Math.round(ph.f * 100)}%"></span></div>` : activeState(t.state) || (t.state === "done" && p.bytes_total) ? `<div class="bar ${t.state === "done" ? "done" : ""}"><span style="width:${pct}%"></span></div>` : ""}</div>`;
}
// Une installation par étapes : sa ligne, ses étapes, sa barre (l'étape en cours) ; Arrêter tant qu'elle tourne.
function jobRowHtml(t) {
  const p = t.progress || {}, pct = p.bytes_total ? Math.min(100, Math.round((p.bytes_done / p.bytes_total) * 100)) : t.state === "done" ? 100 : 0;
  const it = state.items.find((i) => i.title === t.title) || { key: "", title: t.title, kind: "game_ps5", platform: "PS5", has_cover: false };
  const btns = activeState(t.state) ? `<button data-id="${t.id}" data-a="cancel">${T("Arrêter la tâche")}</button>` : "";
  return `<div class="row"><div class="thumb">${coverHtml(it, true)}</div><div><div class="t">${esc(T("Installer %s → %s", t.title || "", (t.report || {}).target || ""))}<span class="state ${t.state}">${t.state === "running" ? SPIN : ""}${STATES[t.state] || t.state}</span></div>
    <div class="d">${esc(jobLine(t))}${t.error ? ` · <span class="bad">${esc(t.error)}</span>` : ""}</div>${jobStepsHtml(t)}</div>
    <div class="btns">${btns}</div>${activeState(t.state) || t.state === "done" ? `<div class="bar ${t.state === "done" ? "done" : ""}"><span style="width:${pct}%"></span></div>` : ""}</div>`;
}
function bindTaskButtons() {
  $$(".btns button[data-close-remote]").forEach((b) => b.onclick = () => {
    const t = (state.tasks || []).find((x) => x.id === b.dataset.closeRemote);
    if (t) confirmCloseRemote(t.report.instance, t.report.peer, t.report.foreground);
  });
  $$(".btns button[data-a]").forEach((b) => b.onclick = async () => {
    if (b.dataset.a === "details") { const t = (state.tasks || []).find((x) => x.id === b.dataset.id); if (t) taskDetails(t); return; }
    const t = (state.tasks || []).find((x) => x.id === b.dataset.id) || {};
    if (b.dataset.a === "cleanup") {  // deux confirmations : on retire des fichiers
      const copied = Number((t.report || {}).copied) || 0;
      if (!await ask(T("Retirer les fichiers que cette copie a créés ?"), `<p class="hint">${copied > 0 ? esc(T("%d fichier(s) créé(s) par cette copie.", copied)) + " " : ""}${esc(T("Seulement ce que cette copie a créé : un fichier qui était déjà là n'est jamais touché, ni rien d'autre."))}</p>`, T("Continuer"))) return;
      if (!await ask(T("Confirmer le retrait"), `<p>${esc(T("Les fichiers créés par cette copie vont être retirés de la destination."))}</p>`, T("Oui, retirer ces fichiers"))) return;
    }
    if (b.dataset.a === "cancel"  // comme la télé : « Arrêter « … » ? », Oui / Non, et ce qui reste après
      && !await ask(T("Arrêter « %s » ?", t.title || TASK_KINDS[t.type] || T("Tâche")), `<p class="hint">${esc(T("Ce qui est déjà copié reste vérifié ; la tâche pourra être relancée."))}</p>`, T("Oui, arrêter la tâche"), T("Non, continuer"))) return;
    if (b.dataset.a === "skip-verify"
      && !await ask(T("Vérification en cours"), `<p class="hint">${esc(T("Pause et redémarrage ne perdent rien : le transfert reprend là où il s'est arrêté. Un déplacement non vérifié garde l'original."))}</p>`, T("Arrêter la vérification (garder la copie)"), T("Fermer"))) return;
    b.disabled = true;
    try {
      await post(`/tasks/${b.dataset.id}/${b.dataset.a}`);
      const done = { first: T("Passe juste après celui en cours"), cancel: T("Tâche arrêtée"), remove: T("Retirée de la liste"), cleanup: T("Retrait en cours…"), "skip-verify": T("Vérification arrêtée : la copie est gardée, marquée non vérifiée") }[b.dataset.a];
      if (done) toast(done);
      refresh(true);
    } catch (e) { toast(e.message); b.disabled = false; }
  });
}
// Gestionnaire des transferts (B14, comme la télé) : quatre onglets ; En attente dans l'ordre où ils partiront.
const TR_TABS = [N_("En cours (%d)"), N_("En attente (%d)"), N_("Terminés (%d)"), N_("Échecs (%d)")];
function trTabOf(t) { return t.state === "running" || t.state === "paused" ? 0 : t.state === "queued" ? 1 : t.state === "failed" ? 3 : 2; }
function trProgress() {
  const tr = state.tr;
  const count = [0, 0, 0, 0];
  for (const t of state.tasks) count[trTabOf(t)]++;
  const tab = tr.mgrTab >= 0 ? tr.mgrTab : count[0] ? 0 : count[1] ? 1 : 2;
  let list = state.tasks.filter((t) => trTabOf(t) === tab);
  if (tab === 1) list = list.map((t, i) => [t, i]).sort((a, b) => (b[0].first || 0) - (a[0].first || 0) || a[1] - b[1]).map((x) => x[0]);
  else if (tab >= 2) list = list.slice().reverse();
  const none = [T("Rien ne tourne en ce moment."), T("Rien en attente."), T("Aucun transfert terminé."), T("Aucun échec.")][tab];
  const pause = state.tasks.filter((t) => t.state === "running" || t.state === "queued"), resume = state.tasks.filter((t) => t.state === "paused");
  const finished = count[2] + count[3];
  $("#view").innerHTML = `<div class="eyebrow tr-crumb"><button class="link" id="tr-back">‹ ${T("Retour")}</button> ${T("TRANSFERTS")}</div><h1>${T("Transferts en cours")}</h1>
    <p class="sub">${T("Ils continuent même si l'app est fermée.")}</p>
    <div class="pills" id="tr-tabs">${TR_TABS.map((l, i) => `<button data-tab="${i}" class="${tab === i ? "active" : ""}">${T(l, count[i])}</button>`).join("")}</div>
    <div class="actions">${pause.length ? `<button class="secondary" id="tr-pause-all">${T("Tout mettre en pause (%d)", pause.length)}</button>` : ""}${resume.length ? `<button class="secondary" id="tr-resume-all">${T("Tout reprendre (%d)", resume.length)}</button>` : ""}${finished ? `<button class="secondary" id="tr-clear-done">${T("Vider les terminés (%d)", finished)}</button>` : ""}</div>
    <div class="list">${list.length ? list.map((t, i) => (tab === 1 ? `<div class="hint">${i + 1}.${t.first ? " " + T("passe en premier") : ""}</div>` : "") + taskRowHtml(t)).join("") : `<div class="empty">${none}</div>`}</div>
    <p><button class="link" id="tr-all-tasks">${T("Tout l'historique dans Tâches ›")}</button></p>`;
  $("#tr-back").onclick = () => trBack();
  $("#tr-all-tasks").onclick = () => setTab("tasks");
  for (const b of document.querySelectorAll("#tr-tabs button")) b.onclick = () => { tr.mgrTab = +b.dataset.tab; render(); };
  const all = async (ids, what, msg) => { try { for (const t of ids) await post(`/tasks/${t.id}/${what}`); toast(msg); refresh(true); } catch (e) { toast(e.message); } };
  if ($("#tr-pause-all")) $("#tr-pause-all").onclick = () => all(pause, "pause", T("Transferts en pause"));
  if ($("#tr-resume-all")) $("#tr-resume-all").onclick = () => all(resume, "resume", T("Transferts repris"));
  if ($("#tr-clear-done")) $("#tr-clear-done").onclick = async () => {
    if (!await ask(T("Vider les transferts terminés ?"), `<p class="hint">${esc(T("Seulement la liste : rien n'est retiré des disques. Les transferts en cours ne sont pas touchés."))}</p>`, T("Oui, vider la liste"))) return;
    try { for (const st of ["done", "failed", "cancelled"]) await post("/tasks/clear", { state: st }); toast(T("Transferts terminés retirés de la liste")); refresh(true); }
    catch (e) { toast(e.message); }
  };
  bindTaskButtons();
}

// Sauvegarde complète : cases à cocher par catégorie, tailles calculées par le moteur.
// Fiches de récupération (comme la télé) : pour Jelly5, Mortalfin, RetroArch, Crux2, ce qu'il faut garder, ce qui est là,
// et par où ça revient (sauvegarde complète ou coffre). Lecture seule.
const CARD_TEXTS = [N_("Appli"), N_("Données de l'appli (/user/download)"), N_("l'appli s'ouvre comme avant"), N_("Compte et serveurs"), N_("lisible seulement appli ouverte ; remis en entier"), N_("la bibliothèque du bon serveur s'affiche"),
  N_("Serveur"), N_("Utilisateur"), N_("Identifiant d'utilisateur"), N_("Identifiant de l'appareil"), N_("Session (jeton)"), N_("sans coffre : se reconnecter"),
  N_("le compte est accepté sans se reconnecter"), N_("Réglages"), N_("Réglages par cœur"), N_("Listes de jeux"), N_("Cœurs"),
  N_("les listes de jeux s'affichent et un jeu démarre"), N_("remis à leur place exacte"), N_("un jeu PS2 démarre avec son BIOS")];
// B6 : les fiches de récupération des applis, fichier par fichier, dans CETTE archive (comme la télé).
function fullCardsHtml(rep) {
  const all = (rep && rep.cards) || [];
  if (!all.length) return "";
  const autoOk = all.filter((c) => c.auto && !c.missing).length, cards = all.filter((c) => !(c.auto && !c.missing));  // B18 : complètes, comptées
  const st = { in: [T("dans l'archive"), "ok"], vault: [T("par le coffre"), "ok"], no_vault: [T("coffre absent : à refaire"), "warn"], missing: [T("absent de l'archive"), "bad"] };
  return `<h3>${T("Fiches de récupération")}</h3><div class="full-grid">${cards.map((c) => `<div class="card"><b>${esc(c.name)}</b> <span class="hint">· ${esc(T("%d sur %d", c.ok, c.ok + c.missing))}</span>
    <ul class="hint">${c.files.map((f) => `<li>${esc(T(f.label))} · <span class="${st[f.state][1]}">${esc(st[f.state][0])}</span></li>`).join("")}</ul></div>`).join("")}</div>${autoOk ? `<p class="hint">${esc(T("%d autre(s) appli(s) : tout est dans l'archive", autoOk))}</p>` : ""}`;
}
async function recoveryCards() {
  let j;
  try { j = await api("/recovery-cards"); } catch (e) { toast(e.message); return; }
  if (j.error) { toast(j.error); return; }
  const line = (f) => {
    const how = f.via === "vault" ? (j.vault ? T("par le coffre") : T("coffre absent : à refaire")) : T("par la sauvegarde complète");
    const st = f.present ? (f.via === "vault" || f.bytes == null ? T("présent") : T("présent · %s", size(f.bytes || 0))) : T("absent sur cette console");
    return `<li><b>${esc(T(f.label))}</b> · ${esc(st)} · <span class="hint">${esc(how)}${f.note ? " · " + esc(T(f.note)) : ""}</span></li>`;
  };
  const autoOk = (j.cards || []).filter((c) => c.auto && !c.missing).length;  // B18 : tout est là, seulement comptées
  const html = (j.cards || []).filter((c) => !(c.auto && !c.missing)).map((c) => `<h3>${esc(c.name)} ${c.installed || c.files.some((f) => f.present) ? "" : `<span class="hint">· ${esc(T("pas sur cette console"))}</span>`}</h3>
    ${c.files.length ? `<ul>${c.files.map(line).join("")}</ul>` : ""}
    <p class="hint">${esc(T("Après la remise : %s", T(c.check)))}</p>`).join("") + (autoOk ? `<p class="hint">${esc(T("%d autre(s) appli(s) : tout est présent", autoOk))}</p>` : "");
  await ask(T("Fiches de récupération des applis"), `<p class="hint">${esc(T("Ce qu'il faut garder pour que ces applis reviennent comme avant, et par où ça revient. Les secrets ne sont jamais lus ni montrés."))}</p>${html}`, T("Fermer"), "");
}
function trFull() {
  const tr = state.tr;
  if (!tr.fullLoading && (!tr.full || Date.now() - tr.fullAt > (tr.full.computing ? 3000 : 60000))) {
    tr.fullLoading = true;
    api("/fullbackup").then((j) => { tr.full = j; }).catch(() => { tr.full = tr.full || { computing: true }; })
      .finally(() => { tr.fullLoading = false; tr.fullAt = Date.now(); if (state.tab === "transfers" && tr.screen === "full") { render(); if (tr.full.computing) setTimeout(() => { if (state.tab === "transfers" && tr.screen === "full") render(); }, 3000); } });
  }
  const info = (tr.full && tr.full.categories) || {}, computing = !tr.full || tr.full.computing;
  const dests = trDevices().filter((d) => d.kind === "usb" || d.kind === "ftp" || d.kind === "peer");
  if (!dests.some((d) => d.id === tr.fullTo)) tr.fullTo = dests.length ? dests[0].id : "";
  const dest = dests.find((d) => d.id === tr.fullTo);
  let total = 0, checked = 0;
  tr.fullExcl = tr.fullExcl || new Map();  // dossiers de /data écartés (→ taille)
  const exclBytes = [...tr.fullExcl.values()].reduce((n, b) => n + b, 0);
  const exclOf = (id) => [...tr.fullExcl.entries()].filter(([k]) => id === "homebrew" ? k.startsWith("/") : k.startsWith(id + ":"));  // B21
  for (const [id] of FULL_CATS) if (!tr.fullOff.has(id)) { checked++; if (info[id]) total += Math.max(0, (info[id].bytes || 0) - exclOf(id).reduce((n, [, b]) => n + b, 0)); }
  const modes = [T("Sauvegarder"), T("Restaurer"), T("Vers une autre PS5")];
  const tight = dest && dest.hasFree && total > dest.free;
  if (tr.fullMode === 1) { trFullRestore(modes); return; }
  $("#view").innerHTML = `<div class="eyebrow tr-crumb"><button class="link" id="tr-back">‹ ${T("Retour")}</button> ${tr.fromBackups ? T("SAUVEGARDES") : T("TRANSFERTS")} · ${T("SAUVEGARDE COMPLÈTE")}</div>
    <h1>${T("Tout ce qui est à vous sur cette PS5")}</h1>
    <p class="sub">${T("Cochez ce que vous voulez garder. Après une remise à zéro, rouvrez l'app : tout revient dans le bon ordre.")}</p>
    <div class="filters"><div class="pills">${modes.map((m, i) => `<button data-mode="${i}" class="${tr.fullMode === i ? "active" : ""}">${m}</button>`).join("")}</div>
      <button class="secondary" id="full-cards">${T("Fiches de récupération des applis")}</button></div>
    <div class="full-grid">${FULL_CATS.map(([id, name, text, expert]) => {
      const c = info[id], on = !tr.fullOff.has(id);
      return `<label class="toggle-card ${on ? "on" : ""}"><input type="checkbox" data-full="${id}" ${on ? "checked" : ""}><span class="grow"><b>${name}</b>
        <button class="link" data-fdet="${id}">${["homebrew", "images", "saves", "captures", "accounts"].includes(id) ? T("Choisir les éléments…") : T("Détails")}</button>
        <span class="hint ${expert ? "warn" : ""}">${esc((exclOf(id).length ? T("%d élément(s) décoché(s)", exclOf(id).length) + " · " : "") + (id === "images" && c && c.where ? T("%d jeu(x) · interne %s · disques externes %s · installés par la console %s · paquets .pkg %s", c.count || 0, size(c.where.internal || 0), size(c.where.usb || 0), size(c.where.installed || 0), size(c.where.pkg || 0)) : c && c.detail ? c.detail : text)
          + (id === "homebrew" && !tr.fullExcl.size && c && (c.big || []).length ? " · " + T("le plus gros : %s (%s)", c.big[0].id, size(c.big[0].bytes)) : "")
          + (c && c.secrets ? " · " + T("%d identifiant(s) non copié(s)", c.secrets) : ""))}</span></span><span class="size">${c ? size(c.bytes) : ""}${!c || computing ? SPIN : ""}</span></label>`;
    }).join("")}</div>
    <div class="summary"><div class="grow"><b>${checked > 1 ? T("%d catégories", checked) : T("%d catégorie", checked)} · ${total ? size(total) : T("taille en calcul")} → ${esc(dest ? dest.name : "?")} / PBC Backup / ${T("Cette PS5")}</b>
      <div class="hint ${tight ? "bad" : ""}">${tight ? T("Pas assez de place : %s libres", size(dest.free))
        : (total ? T("≈ %s", duration(total / (((tr.full || {}).speeds || {})[dest && dest.id] > 1e5 ? tr.full.speeds[dest.id] : 30e6))) + " · " : "") + (tr.full && tr.full.vault ? T("Avec le coffre : connexions gardées.") + " " : tr.full && tr.full.vault === false ? T("Sans coffre : connexions pas gardées.") + " " : "") + T("Une seule sauvegarde datée, vérifiée fichier par fichier.")}</div></div>
      <select id="full-dest">${dests.length ? dests.map((d) => `<option value="${esc(d.id)}" ${d.id === tr.fullTo ? "selected" : ""}>${esc(d.name)}${d.hasFree ? " · " + T("%s libres", size(d.free)) : " · " + T("réseau")}</option>`).join("") : `<option value="">${T("Aucun disque USB ni NAS")}</option>`}</select>
      <button class="primary" id="full-go" ${checked && dest ? "" : "disabled"}>${[T("Tout sauvegarder"), T("Restaurer"), T("Transférer")][tr.fullMode]}</button></div>`;
  $("#tr-back").onclick = () => trBack();
  $$("[data-mode]").forEach((b) => b.onclick = () => { tr.fullMode = +b.dataset.mode; trFull(); });
  $("#full-cards").onclick = () => recoveryCards();
  $$("[data-fdet]").forEach((b) => b.onclick = (ev) => { ev.preventDefault(); ev.stopPropagation(); fullDetails(b.dataset.fdet); });
  $$("[data-full]").forEach((c) => c.onchange = () => { if (c.checked) tr.fullOff.delete(c.dataset.full); else tr.fullOff.add(c.dataset.full); trFull(); });
  $("#full-dest").onchange = (e) => { tr.fullTo = e.target.value; trFull(); };
  $("#full-go").onclick = async () => {
    if (tr.fullMode !== 0) { toast(T("Vers une autre PS5 : jumelez-la (Appareils › PlayStation 5), puis choisissez un de ses disques comme destination.")); return; }
    if (!dest) { toast(T("Choisissez une destination (disque USB, NAS ou autre PS5).")); return; }
    if (tr.full && tr.full.vault === false && !(await ask(T("Les connexions ne seront pas gardées"), `<p>${esc(T("Aucun coffre ici : vos NAS, Switch, nuages et PS5 jumelées devront être reconnectés à la main après une réinitialisation. Un coffre les garde, chiffrés, dans cette sauvegarde."))} ${esc(T("À la télé : Paramètres › Coffre."))}</p>`, T("Sauvegarder sans les connexions")))) return;
    try {
      const r = await post("/tasks", { type: "full_backup", categories: FULL_CATS.map(([id]) => id).filter((id) => !tr.fullOff.has(id)), place: dest.id, exclude: [...tr.fullExcl.keys()] });
      toast(r && r.vault ? T("Sauvegarde complète lancée, avec le coffre") : T("Sauvegarde complète lancée")); refresh(true); trBack("progress");
    } catch (e) { toast(e.message); }
  };
}

// Sauvegarde complète › Restaurer : l'archive (disques, NAS), son bilan, le plan en lecture seule, puis la restauration.
const FR_STEPS = { settings: T("Réglages et démarrage"), accounts: T("Comptes"), saves: T("Sauvegardes de jeux"), homebrew: T("Applications homebrew et leurs données"),
  games: T("Jeux"), images: T("Images des jeux"), captures: T("Captures et vidéos"), system: T("Système (expert)") };
// △ Détails d'une catégorie (comme la télé) : une ligne par jeu, appli, compte ou dossier.
async function fullDetails(cat, arc) {
  let q = "/fullbackup/details?cat=" + encodeURIComponent(cat);
  if (arc) q += "&place=" + encodeURIComponent(arc.place) + "&bundle=" + encodeURIComponent(arc.bundle) + (state.tr.frOn ? "&on=" + encodeURIComponent(state.tr.frOn) : "");
  let j;
  try { j = await api(q); } catch (e) { toast(e.message); return; }
  if (j.computing && !(j.entries || []).length) { toast(T("Calcul des détails… réessayez dans un instant.")); return; }
  const devs = trDevices(), name = (FULL_CATS.find(([id]) => id === cat) || [])[1] || FR_STEPS[cat] || cat;
  const rows = (j.entries || []).map((x) => {
    let line = x.label;
    if (arc) line += (x.state === "manual" ? " · " + T("à la main") : " · " + T("%d déjà là (même taille, même date) · %d à remettre", x.same || 0, x.restore || 0) + (x.newer_here ? " · " + T("%d plus récent(s) ici, gardé(s)", x.newer_here) : ""))
      + (x.to_check ? " · " + T("à voir") + " : " + (x.to_check === "no_image" ? T("pas d'image dans l'archive") : x.to_check === "empty" ? T("image vide") : T("non vérifiée")) : "");
    else {
      line += " · " + size(x.bytes || 0);
      if (x.state === "elsewhere") line += " · " + T("déjà sur %s, pas recopiée", (devs.find((d) => d.id === x.place) || { name: x.place }).name);
      else if (x.state === "copy") line += " · " + T("copiée (seulement sur l'interne)");
    }
    if (!arc && ["homebrew", "images", "saves", "captures", "accounts"].includes(cat)) {  // B21 : mode sélection, décoché = écarté de cette sauvegarde
      const p = cat === "homebrew" ? (x.id.startsWith("user/") ? "/" : "/data/") + x.id : cat + ":" + x.id, excl = state.tr.fullExcl || new Map();
      return `<li><label><input type="checkbox" data-fx="${esc(p)}" data-sz="${x.bytes || 0}" ${excl.has(p) ? "" : "checked"}> ${esc(line + (excl.has(p) ? " · " + T("écarté") : ""))}</label></li>`;
    }
    return `<li>${esc(line)}</li>`;
  });
  if (!arc && ["homebrew", "images", "saves", "captures", "accounts"].includes(cat) && rows.length) {
    const tr = state.tr;
    const shown = ask(name, `<p class="hint">${T("Décochez ce que vous ne voulez pas dans cette sauvegarde ; tout est coché au départ.")}</p><ul class="hint" style="max-height:60vh;overflow:auto;list-style:none;padding:0">${rows.join("")}</ul>`, T("Fermer"), "");
    document.querySelectorAll("[data-fx]").forEach((c) => c.onchange = () => toast(c.checked ? T("Remis dans la sauvegarde") : T("Écarté de cette sauvegarde")));
    await shown;
    const keepOthers = [...tr.fullExcl.entries()].filter(([k]) => !(cat === "homebrew" ? k.startsWith("/") : k.startsWith(cat + ":")));  // les autres catégories gardent leurs choix
    tr.fullExcl = new Map(keepOthers);
    document.querySelectorAll("[data-fx]").forEach((c) => { if (!c.checked) tr.fullExcl.set(c.dataset.fx, +c.dataset.sz || 0); });
    trFull();
    return;
  }
  const newer = arc ? (j.entries || []).reduce((n, x) => n + (x.newer_here || 0), 0) : 0;
  const body = rows.length ? `<ul class="hint" style="max-height:60vh;overflow:auto">${rows.join("")}</ul>` : `<p class="hint">${T("Rien dans cette catégorie.")}</p>`;
  if (!newer) { await ask(name, body, T("Fermer"), ""); return; }
  // « Remplacer quand même » : les plus récents ici sont aussi remis (leur état actuel d'abord mis de côté sur la console).
  const tr = state.tr, on = tr.frForce && tr.frForce.has(cat);
  if (await ask(name, body, on ? T("Garder les %d plus récent(s) ici", newer) : T("Remplacer quand même les %d plus récent(s) ici", newer), T("Fermer"))) {
    if (!tr.frForce) tr.frForce = new Set();
    if (on) tr.frForce.delete(cat); else tr.frForce.add(cat);
    toast(on ? T("Les plus récents ici seront gardés") : T("Ils seront remplacés ; leur état actuel est d'abord mis de côté sur la console"));
    trFull();
  }
}
// Le plan de l'archive choisie, vu par cette PS5 ou par la PS5 jumelée qui restaurera (tr.frOn).
function frLoadPlan() {
  const tr = state.tr, x = tr.frPick;
  tr.frPlan = null; tr.frMap = null; tr.frPeer = null; tr.frPeerLive = false;
  const q = "?place=" + encodeURIComponent(x.place) + "&bundle=" + encodeURIComponent(x.bundle) + (tr.frOn ? "&on=" + encodeURIComponent(tr.frOn) : "");
  api("/fullbackup/restore-plan" + q).then((j) => { tr.frPlan = j; }).catch((e) => { tr.frPlan = { error: e.message }; }).finally(() => { if (state.tab === "transfers") trFull(); });
}
function frPollPeer() {  // sa restauration, suivie d'ici toutes les 2 s tant qu'elle tourne
  const tr = state.tr;
  if (tr.frPeerPoll || !tr.frOn || !tr.frPeerLive) return;
  tr.frPeerPoll = setTimeout(async () => {
    tr.frPeerPoll = null;
    if (state.tab !== "transfers" || tr.screen !== "full" || !tr.frOn) return;
    try { tr.frPeer = await api("/fullbackup/peer-restore"); } catch (e) { tr.frPeer = { error: e.message }; }
    if ((tr.frPeer.tasks || []).length && !tr.frPeer.active) tr.frPeerLive = false;
    trFull();
  }, 2000);
}
// Système (expert), comme la télé : licences manquantes ajoutées (jamais remplacées) ; bases et registre à la main.
async function frSystem(a, st) {
  const tr = state.tr, add = st.licenses_add || 0, fa = st.firmware_archive || "", fh = st.firmware_here || "";
  const why = !(tr.frPlan || {}).same_console ? T("propres à l'autre PS5 : jamais remis ici") : !fa ? T("version du système inconnue (archive trop ancienne)")
    : fa === fh ? T("même système (%s)", fa) : T("système différent : archive %s, ici %s", fa, fh);
  const lic = (add ? T("Licences des jeux · %d à ajouter", add) : T("Licences des jeux · toutes déjà là")) + (st.licenses_skipped ? " · " + T("%d licence(s) PSN d'une autre PS5, non remise(s)", st.licenses_skipped) : "");
  const later = T("Pas encore par l'assistant : il faut d'abord prouver sur une console que le système garde ce qui est remis.");
  const html = `<div class="card"><b>${esc(lic)}</b>${add ? ` <button class="primary" data-syslic>${T("Ajouter")}</button>` : ""}</div>
    <div class="card"><b>${esc(T("Bases des applis · à la main"))}</b><div class="hint">${esc(why)} · ${esc(later)}</div></div>
    <div class="card"><b>${esc(T("Registre système · à la main"))}</b><div class="hint">${esc(why)} · ${esc(later)}</div></div>`;
  const shown = ask(T("Système (expert)"), html, T("Fermer"), "");
  const btn = document.querySelector("[data-syslic]");
  if (btn) btn.onclick = async () => {
    if (!await holdAsk(T("Ajouter %d licence(s) ?", add), esc(T("Seules celles qui manquent sont copiées et vérifiées ; aucune licence déjà là n'est remplacée. Si un jeu ne se lance pas ensuite, redémarrez la PS5.")), T("Maintenir 5 s pour confirmer"))) return;
    try {
      const r = await post("/fullbackup/licenses", { place: a.place, bundle: a.bundle, ...(tr.frOn ? { on: tr.frOn } : {}) });
      toast(T("%d licence(s) ajoutée(s)", r.added || 0) + (r.failed ? " · " + T("%d en échec", r.failed) : ""));
      frLoadPlan();
    } catch (e) { toast(e.message); }
  };
  await shown;
}
// B8 : trophées de l'archive (profil d'origine choisi) vers un profil de cette console (choisi), comme la télé.
async function frTrophies(a, from = "", to = "", sel = new Set(), journal = "") {
  const q = "?place=" + encodeURIComponent(a.place) + "&bundle=" + encodeURIComponent(a.bundle) + (from ? "&from=" + encodeURIComponent(from) : "") + (to ? "&to=" + encodeURIComponent(to) : "");
  let j;
  try { j = await api("/fullbackup/trophies" + q); } catch (e) { toast(e.message); return; }
  const opts = (list, cur) => list.map((p) => `<option value="${esc(p.uid)}" ${p.uid === cur ? "selected" : ""}>${esc(p.name)}${p.sets != null ? " · " + esc(T("%d liste(s)", p.sets)) : ""}</option>`).join("");
  const what = { missing: T("absente ici : à remettre"), ahead: T("plus avancée dans l'archive"), same: T("identique"), keep: T("plus avancée ici : jamais touchée"), bad: T("abîmée dans l'archive : écartée") };
  const sets = j.sets || [], can = sets.filter((s) => s.state === "missing" || s.state === "ahead");
  const rows = sets.map((s) => `<label class="card"><input type="checkbox" data-trset="${esc(s.id)}" ${s.state === "missing" || s.state === "ahead" ? "" : "disabled"} ${sel.has(s.id) ? "checked" : ""}> <b>${esc(s.id)}</b> · ${esc(what[s.state] || s.state)}${s.earned_archive >= 0 ? " · " + esc(T("%d trophée(s) dans l'archive", s.earned_archive)) : ""}${s.earned_here >= 0 ? " · " + esc(T("%d ici", s.earned_here)) : ""}</label>`).join("");
  const html = `<p>${T("Profil d'origine")} <select id="tro-from">${opts(j.from_profiles || [], j.from)}</select> → ${T("Vers quel profil ?")} <select id="tro-to">${opts(j.to_profiles || [], j.to)}</select></p>
    ${j.console_ready ? "" : `<p class="warn">${esc(T("La console n'a pas encore créé ses dossiers de trophées : lancez une fois un jeu qui a des trophées, puis revenez ici"))}</p>`}
    ${j.same_console ? "" : `<p class="hint">${esc(j.same_account ? T("Autre PS5, même compte : ses trophées peuvent venir ici") : T("Autre PS5 et autre compte : rien ne sera remis sur ce profil"))}</p>`}
    ${j.has_conf ? "" : `<p class="hint">${esc(T("Sauvegarde d'avant le 26/11 : sans les définitions, la console devra les retrouver en lançant chaque jeu"))}</p>`}
    ${rows || `<p class="hint">${esc(T("Aucun trophée de ce profil dans l'archive"))}</p>`}
    ${journal ? `<p><button class="secondary" id="tro-undo">${T("Revenir à avant (dernière remise)")}</button></p>` : ""}`;
  const shown = ask(T("Trophées · %d liste(s) à remettre", can.length), html, j.console_ready && j.to ? T("Remettre la sélection…") : T("Fermer"), T("Fermer"));
  const closeAsk = () => { const m = [...document.querySelectorAll(".modal")].pop(); if (m && m.cancel) m.cancel(); };
  const reload = () => { const f = $("#tro-from").value, t = $("#tro-to").value; closeAsk(); frTrophies(a, f, t, new Set(), journal); };
  $("#tro-from").onchange = reload;
  $("#tro-to").onchange = reload;
  document.querySelectorAll("[data-trset]").forEach((c) => (c.onchange = () => { if (c.checked) sel.add(c.dataset.trset); else sel.delete(c.dataset.trset); }));
  if ($("#tro-undo")) $("#tro-undo").onclick = async () => {
    closeAsk();
    if (!await holdAsk(T("Revenir à avant la dernière remise de trophées ?"), esc(T("Les fichiers ajoutés sont retirés, les fichiers remplacés remis à l'identique.")), T("Maintenir 5 s pour confirmer"))) return;
    try { await post("/fullbackup/trophies/undo", { journal }); toast(T("Revenu à avant : redémarrez la PS5")); frTrophies(a, j.from, j.to); } catch (e) { toast(e.message); }
  };
  if (!await shown || !j.console_ready || !j.to) return;
  if (!sel.size) { toast(T("Rien à remettre pour cette liste")); return; }
  if (!await holdAsk(T("Remettre %d liste(s) de trophées ?", sel.size), esc(T("L'état actuel est copié avant. Chaque fichier est relu ; au moindre écart, tout revient comme avant. Redémarrez ensuite la PS5 et regardez le jeu.")), T("Maintenir 5 s pour confirmer"))) return;
  try {
    const r = await post("/fullbackup/trophies/restore", { place: a.place, bundle: a.bundle, from: j.from, to: j.to, sets: [...sel] });
    const res = r.sets || [], bad = res.filter((x) => x.result === "failed").length;
    toast(bad ? T("Une relecture a échoué : tout est revenu comme avant") : T("%d liste(s) remise(s) : redémarrez la PS5 puis regardez le jeu", res.filter((x) => x.result === "restored").length));
    frTrophies(a, j.from, j.to, new Set(), r.journal || "");
  } catch (e) { toast(e.message); }
}
// « À faire vous-même » (comme la télé) : chaque étape dit quoi faire ; Vérifier relit l'état sur la console qui restaure.
async function frTodo(a) {
  const tr = state.tr, on = tr.frOn ? "&on=" + encodeURIComponent(tr.frOn) : "";
  let j;
  try { j = await api("/fullbackup/todo?place=" + encodeURIComponent(a.place) + "&bundle=" + encodeURIComponent(a.bundle) + on); } catch (e) { toast(e.message); return; }
  const steps = j.steps || [], counted = steps.filter((s) => s.state !== "info");
  const who = tr.frOn ? ((state.linkPeers || []).find((p) => p.instance === tr.frOn) || {}).name || tr.frOn : T("cette PS5");
  const rows = steps.map((s, i) => {
    let name, detail, extra = "";
    if (s.id === "boot") {
      name = T("Chaîne de démarrage");
      detail = s.state === "done" ? T("en place sur cette console") : !s.data_here ? T("pas encore remise : restaurez « Réglages et démarrage »") : T("sur la clé USB : %s · à copier", (s.usb_names || []).join(", "));
      if (s.usb_files && !s.usb_here) extra = (s.usbs || []).length ? `<select data-tdusb>${s.usbs.map((u) => `<option value="${esc(u.id)}">${esc(u.label)}${u.has_chain ? " · " + T("déjà en place") : ""}</option>`).join("")}</select> <button class="primary" data-tdcopy>${T("Copier sur la clé USB")}</button>`
        : `<span class="hint">${T("Branchez une clé USB sur la console qui restaure, puis réessayez")}</span>`;
    } else if (s.id === "activation") { name = T("Activation hors ligne"); detail = s.todo ? T("%d identifiant(s) à réactiver : étape « Comptes »", s.todo) : T("rien à refaire"); }
    else if (s.id === "video") { name = T("Sortie vidéo et mode repos"); detail = T("pas dans la sauvegarde : à régler dans Paramètres de la PS5 (Écran et vidéo, Économie d'énergie)"); }
    else if (s.id === "name") { name = T("Nom de la console"); detail = s.state === "done" ? T("« %s », comme dans la sauvegarde", s.expected) : s.state === "todo" ? T("ici « %s », la sauvegarde dit « %s » : Paramètres › Système › Logiciel système › Informations sur la console", s.here, s.expected) : T("pas de nom dans cette sauvegarde"); }  // B5
    else if (s.id === "apps") { name = T("Applis et leurs données"); detail = s.state === "done" ? T("fiches de récupération complètes") : s.state === "todo" ? T("à revoir : %s (≡ Fiches de récupération)", (s.missing || []).join(", ")) : T("fiches pas encore lues : Vérifier"); }
    else if (s.id === "saves") { name = T("Parties"); detail = s.state === "done" ? T("déjà sur cette console") : s.state === "todo" ? T("à remettre : étape « Sauvegardes de jeux »") : T("rien à remettre de cette sauvegarde"); }
    else if (s.id === "captures") {  // B7
      name = T("Captures et vidéos");
      detail = s.state === "done" ? T("déjà dans la galerie") : s.state === "todo" ? T("%d fichier(s) à remettre", s.restore || 0) : T("pas de captures dans cette sauvegarde");
      if (s.state === "todo") extra = `<button class="primary" data-tdcap="${s.restore || 0}">${T("Remettre seulement les captures")}</button>`;
    }
    else if (s.id === "connections") { name = T("Connexions (NAS, Switch, nuages)"); detail = s.state === "done" ? T("%d connexion(s) revenue(s) avec le coffre", s.count) : !s.vault ? T("coffre absent : remettez les réglages de Backup Center de cette sauvegarde") : T("aucune connexion enregistrée ici"); }
    else if (s.id === "devices") { name = T("Appareils de jeu à distance"); detail = T("Switch et Mac : refaites l'association dans PS5 Center › Switch › Configurer pour jouer à distance"); }
    else if (s.id === "sony") { name = T("Sauvegarde Sony sur clé USB"); detail = s.state === "done" ? T("faite il y a moins de 3 mois") : T("conseil : Commencer › Sauvegarde Sony sur clé USB"); }
    else if (s.id === "nanodns") { name = "NanoDNS"; detail = s.resolves ? T("répond : un vrai nom a été résolu") : s.in_archive ? T("ne répond pas : relancez-le avec la chaîne de démarrage, puis Vérifier") : T("pas utilisé dans cette sauvegarde"); }
    else { name = T("Lecture à distance"); detail = s.listening ? T("activée ; réassociez chaque appareil depuis lui (code à 8 chiffres)") : T("pas activée : Paramètres › Système › Lecture à distance, puis Vérifier"); }
    const tag = s.state === "done" ? `<span class="tag ok">${T("vérifié")}</span>` : s.state === "todo" ? `<span class="tag warn">${T("à faire")}</span>` : `<span class="tag muted">${T("consignes")}</span>`;
    return `<div class="card">${tag} <b>${i + 1} · ${esc(name)}</b><div class="hint">${esc(detail)}</div>${extra}</div>`;
  }).join("");
  const shown = ask(T("À faire vous-même · %s (%d / %d)", who, counted.filter((s) => s.state === "done").length, counted.length), rows, T("Vérifier"), T("Fermer"));
  const btn = document.querySelector("[data-tdcopy]");
  if (btn) btn.onclick = async () => {
    const sel = document.querySelector("[data-tdusb]"), label = sel.options[sel.selectedIndex].text;
    if (!await holdAsk(T("Copier la chaîne de démarrage sur %s ?", label), esc(T("Les fichiers de la clé de l'archive y sont copiés et vérifiés. Ce qui y est déjà est renommé (mis de côté), jamais effacé.")), T("Maintenir 5 s pour confirmer"))) return;
    try {
      const r = await post("/fullbackup/todo/usb", { place: a.place, bundle: a.bundle, usb: sel.value, ...(tr.frOn ? { on: tr.frOn } : {}) });
      toast(T("%d fichier(s) copié(s) sur %s", r.copied || 0, label) + (r.failed ? " · " + T("%d en échec", r.failed) : "") + ((r.set_aside || []).length ? " · " + T("l'ancien contenu est mis de côté") : ""));
    } catch (e) { toast(e.message); }
  };
  const cap = document.querySelector("[data-tdcap]");
  if (cap) cap.onclick = async () => {  // B7 : la galerie seule
    if (!await holdAsk(T("Remettre %d capture(s) et vidéo(s) dans la galerie ?", +cap.dataset.tdcap), esc(T("Seules les captures et vidéos de cette sauvegarde reviennent ; rien d'autre n'est touché. Ce qui est déjà dans la galerie est gardé.")), T("Maintenir 5 s pour confirmer"))) return;
    try { await post("/tasks", { type: "full_restore", place: a.place, bundle: a.bundle, categories: ["captures"], profiles: {}, force_newer: [], ...(tr.frOn ? { on: tr.frOn } : {}) }); toast(T("Remise des captures lancée : suivez-la dans Tâches")); } catch (e) { toast(e.message); }
  };
  if (await shown) frTodo(a);  // Vérifier : relire
}
function frShow(place, bundle) {
  const tr = state.tr;
  tr.frArchives = null; tr.frPick = { place, bundle }; tr.frReport = null; tr.frPlan = null; tr.frOff = new Set(); tr.frMap = null; tr.frForce = new Set(); tr.frOn = "";
  tr.screen = "full"; tr.fullMode = 1;
  const q = "?place=" + encodeURIComponent(place) + "&bundle=" + encodeURIComponent(bundle);
  api("/fullbackup/report" + q).then((j) => { tr.frReport = j; }).catch((e) => { tr.frReport = { error: e.message }; }).finally(() => { if (state.tab === "transfers") trFull(); });
  api("/fullbackup/restore-plan" + q).then((j) => { tr.frPlan = j; }).catch((e) => { tr.frPlan = { error: e.message }; }).finally(() => { if (state.tab === "transfers") trFull(); });
  setTab("transfers");
}
function frCheckWarn(c) { return !!c && ((c.state === "done" && (c.missing || 0) + (c.bad || 0) > 0) || c.state === "failed"); }
function frCheckText(c) {
  if (!c || !c.state) return "";
  if (c.state === "running") return " · " + T("Vérification en cours : %s", (c.bytes_total ? Math.floor(100 * (c.bytes_done || 0) / c.bytes_total) : 0) + " %");
  if (c.state === "done") { const n = (c.missing || 0) + (c.bad || 0); return " · " + (n ? T("Relue : %s fichier(s) manquant(s) ou abîmé(s)", String(n)) : T("Relue : tout est intact")); }
  if (c.state === "stopped") return " · " + T("Vérification arrêtée");
  return " · " + T("Vérification impossible : %s", c.error || "");
}
function trFullRestore(modes) {
  const tr = state.tr;
  tr.frOff = tr.frOff || new Set();
  if (!tr.frArchives && !tr.frLoading) {
    tr.frLoading = true;
    api("/fullbackup/archives").then((j) => { tr.frArchives = j.archives || []; }).catch(() => { tr.frArchives = []; })
      .finally(() => { tr.frLoading = false; if (state.tab === "transfers" && tr.screen === "full") trFull(); });
  }
  const devs = trDevices(), placeName = (id) => (devs.find((d) => d.id === id) || { name: id }).name;
  const head = `<div class="eyebrow tr-crumb"><button class="link" id="tr-back">‹ ${T("Retour")}</button> ${tr.fromBackups ? T("SAUVEGARDES") : T("TRANSFERTS")} · ${T("SAUVEGARDE COMPLÈTE")}</div>
    <h1>${T("Tout ce qui est à vous sur cette PS5")}</h1>
    <div class="filters"><div class="pills">${modes.map((m, i) => `<button data-mode="${i}" class="${tr.fullMode === i ? "active" : ""}">${m}</button>`).join("")}</div></div>`;
  const bind = () => { $("#tr-back").onclick = () => trBack(); $$("[data-mode]").forEach((b) => b.onclick = () => { tr.fullMode = +b.dataset.mode; trFull(); }); };
  const a = tr.frPick && ((tr.frArchives || []).find((x) => x.place === tr.frPick.place && x.bundle === tr.frPick.bundle)
    || (tr.frReport && !tr.frReport.error ? { ...tr.frPick, created_unix: tr.frReport.created_unix, console: tr.frReport.console } : null));
  if (!a) {
    const list = tr.frArchives || [];
    $("#view").innerHTML = head + `<p class="sub">${T("Quelle sauvegarde complète ? Trouvées sur l'interne, vos disques, vos NAS et vos nuages.")}</p>
      ${!tr.frArchives ? loading(T("Recherche des sauvegardes complètes…")) : !list.length ? `<p class="hint">${T("Aucune sauvegarde complète pour l'instant : faites-en une avec « Sauvegarder ».")}</p>`
        : list.map((x, i) => `<button class="card row-card" data-arc="${i}"><span class="grow"><b>${esc((x.console && x.console.name) || "PS5")} · ${mgDate(x.created_unix)}</b>
          <span class="hint ${frCheckWarn(x.check) ? "warn" : ""}">${esc(placeName(x.place))} · ${size(x.bytes || 0)}${esc(frCheckText(x.check))} · <span class="link" data-fv="${i}">${x.check && x.check.state === "running" ? T("Arrêter la vérification") : T("Vérifier l'archive")}</span></span></span>${x.state === "partial" ? `<span class="tag warn">${T("partielle")}</span>` : x.state === "legacy" ? `<span class="tag warn">${T("ancienne version : lue en partie")}</span>` : `<span class="tag ok">${T("complète")}</span>`}</button>`).join("")}`;
    bind();
    $$("[data-fv]").forEach((b) => b.onclick = async (ev) => {  // relire chaque fichier de l'archive, ou arrêter
      ev.preventDefault(); ev.stopPropagation();
      const x = list[+b.dataset.fv], running = x.check && x.check.state === "running";
      try { await post("/fullbackup/verify", { place: x.place, bundle: x.bundle, cancel: running }); toast(running ? T("Vérification arrêtée") : T("Vérification lancée : chaque fichier est relu")); }
      catch (e) { toast(e.message); }
      tr.frArchives = null; trFull();
    });
    if (list.some((x) => x.check && x.check.state === "running") && !tr.frPoll)  // une relecture en cours : la liste se relit toutes les 2 s
      tr.frPoll = setTimeout(() => { tr.frPoll = null; if (state.tab === "transfers" && tr.screen === "full" && tr.fullMode === 1 && !tr.frPick) { tr.frArchives = null; trFull(); } }, 2000);
    $$("[data-arc]").forEach((b) => b.onclick = () => {
      const x = list[+b.dataset.arc];
      tr.frPick = { place: x.place, bundle: x.bundle }; tr.frReport = null; tr.frOff = new Set(); tr.frForce = new Set(); tr.frOn = "";
      const q = "?place=" + encodeURIComponent(x.place) + "&bundle=" + encodeURIComponent(x.bundle);
      api("/fullbackup/report" + q).then((j) => { tr.frReport = j; }).catch((e) => { tr.frReport = { error: e.message }; }).finally(() => trFull());
      frLoadPlan();
      if (!state.linkPeers) mgLoadPeers().then(() => { if (state.tab === "transfers" && tr.screen === "full") trFull(); });
      trFull();
    });
    return;
  }
  const rep = tr.frReport || {}, plan = tr.frPlan, lost = rep.lost_games || [];
  const manual = (rep.manual || []).map((m) => m === "boot" ? T("la chaîne de démarrage") : m === "accounts" ? T("les comptes") : T("les réglages de démarrage")).join(", ");
  const steps = (plan && plan.steps) || [];
  const rows = steps.map((st, i) => {
    const man = st.state === "manual", on = !man && !tr.frOff.has(st.id);
    const todo = ((plan && plan.activations) || []).filter((x) => !x.same).length;
    const sub = man ? (st.id === "system" ? (st.licenses_add ? T("%d licence(s) à ajouter · bases et registre : à la main", st.licenses_add) : T("licences déjà là · bases et registre : à la main")) : st.id === "accounts" && todo ? T("%d identifiant(s) à réactiver", todo) : T("à faire vous-même : « Détails » pour être guidé"))
      : st.id === "games" && st.games_found !== undefined ? T("%d déjà là · %d retrouvé(s) sur leurs disques · %d introuvable(s)", st.games_here || 0, st.games_found || 0, st.games_missing || 0)
        + (st.games_reinstall ? " · " + T("%d à réinstaller (Store, disque)", st.games_reinstall) : "")
      : T("%d déjà là (même taille, même date) · %d à remettre", st.same || 0, st.restore || 0) + (st.id === "saves" && st.to_check ? " · " + T("%d partie(s) à voir", st.to_check) : "") + (st.newer_here ? " · " + (tr.frForce && tr.frForce.has(st.id) ? T("%d plus récent(s) ici, remplacé(s)", st.newer_here) : T("%d plus récent(s) ici, gardé(s)", st.newer_here)) : "")
        + (st.backup_center && st.backup_center.plans ? " · " + T("Backup Center : %d plan(s) à ajouter", st.backup_center.plans) : "")
        + (st.backup_center && (st.backup_center.reconnect || []).length ? " · " + T("à reconnecter : %s", st.backup_center.reconnect.join(", ")) : "")
        + (st.by_hand ? " · " + T("%d sur clé USB : à remettre à la main", st.by_hand) : "");
    const tag = man ? `<span class="tag muted">${T("à la main")}</span>` : st.restore ? `<span class="tag info">${size(st.bytes || 0)}</span>` : `<span class="tag ok">${T("déjà là")}</span>`;
    return `<label class="toggle-card ${on ? "on" : ""}"><button class="link" data-frdet="${esc(st.id)}" style="order:9">${T("Détails")}</button><input type="checkbox" data-fr="${esc(st.id)}" ${on ? "checked" : ""} ${man ? "disabled" : ""}><span class="grow"><b>${i + 1} · ${esc(FR_STEPS[st.id] || st.id)}</b>
      <span class="hint">${esc(sub)}</span></span>${tag}</label>`;
  }).join("");
  const picked = steps.filter((st) => st.state !== "manual" && !tr.frOff.has(st.id) && st.restore);
  const profs = (plan && plan.profiles) || [], locals = (plan && plan.local_profiles) || [];
  if (plan && !tr.frMap) {  // association par défaut : même console = même profil ; autre = même nom
    tr.frMap = {};
    for (const p of profs) tr.frMap[p.uid] = p.suggest || "";  // même numéro ici, sinon un seul profil du même nom ; plusieurs : à choisir
  }
  const acts = ((plan && plan.activations) || []).filter((x) => !x.same);
  const actHtml = acts.length ? `<div class="card"><b>${T("Identifiants de compte")}</b>${acts.map((x, i) => `<div class="row-line"><span class="grow">${esc(x.name)}${x.ambiguous ? " · " + T("plusieurs profils de ce nom : renommez-en un") : x.user_id ? "" : " · " + T("aucun profil de ce nom ici")}</span>
    <button class="secondary" data-fact="${i}" ${x.user_id ? "" : "disabled"}>${T("Réactiver l'identifiant de « %s »", x.name)}</button></div>`).join("")}</div>` : "";
  const profHtml = profs.length ? `<div class="card"><b>${T("Associer les profils")}</b>${profs.map((p) => `<div class="row-line"><span class="grow">${T("Parties de « %s » vers…", p.name)}${p.ambiguous ? ` <span class="warn">${T("plusieurs profils de ce nom ici : choisissez")}</span>` : ""}</span>
    <select data-fmap="${esc(p.uid)}">${locals.map((l) => `<option value="${esc(l.uid)}" ${tr.frMap[p.uid] === l.uid ? "selected" : ""}>${esc(l.name)}</option>`).join("")}
    <option value="" ${!tr.frMap[p.uid] ? "selected" : ""}>${T("Ne pas remettre ses parties")}</option></select></div>`).join("")}</div>` : "";
  const peers = (state.linkPeers || []).filter((p) => p.paired), onName = (peers.find((p) => p.instance === tr.frOn) || {}).name || tr.frOn;
  const whereHtml = peers.length ? `<div class="filters"><span class="hint">${T("Où la remettre ?")}</span> <div class="pills"><button data-fon="" class="${!tr.frOn ? "active" : ""}">${T("Sur cette PS5")}</button>${peers.map((p) => {
    const cap = (p.caps || []).includes("full_restore"), nm = p.name || p.instance;
    return `<button data-fon="${esc(p.instance)}" data-fok="${p.online && cap ? 1 : 0}" data-fnm="${esc(nm)}" data-fwhy="${!p.online ? "off" : cap ? "" : "old"}" class="${tr.frOn === p.instance ? "active" : ""}">${esc(T("Sur %s", nm))} · ${!p.online ? T("injoignable") : !cap ? T("à mettre à jour d'abord") : T("c'est elle qui restaure")}</button>`;
  }).join("")}</div></div>` : "";
  const pt = (tr.frOn && tr.frPeer && tr.frPeer.tasks) || [];
  let peerLine = "";
  if (tr.frOn && pt.length) {
    const done = pt.filter((t) => t.state === "done").length, failed = pt.filter((t) => t.state === "failed" || t.state === "cancelled").length;
    const cur = pt.find((t) => t.state === "running"), pg = cur && cur.progress || {};
    peerLine = T("%s restaure : %d / %d terminée(s)", onName, done, pt.length) + (failed ? " · " + T("%d en échec ou annulée(s)", failed) : "")
      + (cur ? " · " + cur.title + (pg.bytes_total ? " · " + Math.floor(100 * (pg.bytes_done || 0) / pg.bytes_total) + " %" : "") : "");
  } else if (tr.frOn && tr.frPeer && tr.frPeer.error) peerLine = T("%s ne répond pas : %s", onName, tr.frPeer.error);
  frPollPeer();
  const frSkip = (rep.skipped || []).map((id) => T((rep.categories && rep.categories[id] && rep.categories[id].label) || id));  // archive partielle : jamais « Tout revient »
  const frPart = frSkip.length ? T("Seulement ce qui a été choisi. Pas dans cette archive : %s.", frSkip.join(", ")) : "";
  $("#view").innerHTML = head + `<p class="sub"><button class="link" id="fr-back">‹ ${T("Autre sauvegarde")}</button> ${esc((a.console && a.console.name) || "PS5")} · ${mgDate(a.created_unix)} · ${esc(placeName(a.place))}</p>${whereHtml}
    <div class="full-grid">
      <div class="card" style="border-color:var(--ok)"><b class="ok">${T("Si votre SSD est intact")}</b><div class="hint">${tr.frReport && frPart ? esc(frPart) : tr.frReport ? T("Tout revient. Les jeux sont déjà sur leurs disques : il suffit de les réinscrire.") : T("Lecture du bilan…")}</div></div>
      <div class="card" style="border-color:var(--warn)"><b class="warn">${T("Si votre SSD est perdu")}</b><div class="hint">${esc((frPart ? frPart : lost.length ? T("Tout revient sauf %d jeu(x) resté(s) seulement sur l'interne.", lost.length) : T("Tout revient.")) + " " + T("À refaire à la main : %s.", manual) + (rep.vault === true ? " " + T("Coffre joint : connexions à reprendre avec son mot de passe.") + " " + T("Ouvrez-le à la télé : Paramètres › Coffre › Reprendre mes réglages.") : rep.vault === false ? " " + T("Pas de coffre : connexions à refaire.") : "") + ((rep.left_out || []).length ? " " + T("%d identifiant(s) à ressaisir (jamais copiés)", rep.left_out.length) : "") + ((rep.changed || []).length ? " " + T("%d fichier(s) changé(s) pendant la copie, pas dans l'archive", rep.changed.length) : "") + ((rep.unreadable || []).length ? " " + T("%d fichier(s) illisible(s) sur la console, pas dans l'archive", rep.unreadable.length) : ""))}</div>${lost.length ? `<button class="secondary" id="fr-copy" style="margin-top:8px">${T("Copier ces jeux…")}</button>` : ""}</div>
    </div>
    ${fullCardsHtml(rep)}
    ${!plan ? loading(T("Comparaison avec la console, sans rien toucher…")) : plan.error ? `<p class="hint bad">${esc(plan.error)}</p>` : `<div class="full-grid">${rows}</div>${profHtml}${actHtml}`}
    <div class="summary"><div class="grow"><b>${esc(tr.frOn ? T("Sur %s : c'est elle qui lit l'archive et restaure ; son état actuel est mis de côté chez elle.", onName) : plan && plan.same_console === false ? T("Venant d'une autre PS5 : les parties vont sur les profils associés ; les jeux se réinstallent.") : T("Sur cette PS5. Avant d'écrire, l'état actuel est mis de côté sur la console."))}</b>
      <div class="hint ${peerLine && tr.frPeer && (tr.frPeer.error || pt.some((t) => t.state === "failed" || t.state === "cancelled")) ? "warn" : ""}">${esc(peerLine || T("Jamais pendant une partie. Un fichier plus récent ici est gardé."))}</div></div>
      ${tr.frPeer && tr.frPeer.active ? `<button class="secondary" id="fr-stop">${T("Arrêter chez elle")}</button>` : ""}
      ${plan && !plan.error ? `<button class="secondary" id="fr-todo">${T("À faire vous-même")}</button>` : ""}
      ${plan && !plan.error ? `<button class="secondary" id="fr-tro">${T("Trophées (remise guidée)")}</button>` : ""}
      <button class="primary" id="fr-go" ${picked.length ? "" : "disabled"}>${T("Restaurer")}</button></div>`;
  $$("[data-fon]").forEach((b) => b.onclick = () => {
    if (b.dataset.fon && b.dataset.fok !== "1") { toast(b.dataset.fwhy === "off" ? T("%s ne répond pas : allumez-la, puis réessayez", b.dataset.fnm) : T("Mettez %s à jour pour qu'elle puisse restaurer", b.dataset.fnm)); return; }
    tr.frOn = b.dataset.fon; frLoadPlan(); trFull();
  });
  if ($("#fr-stop")) $("#fr-stop").onclick = async () => {
    if (!await ask(T("Arrêter la restauration sur %s ?", onName), `<p class="hint">${esc(T("Ce qui est déjà remis reste remis ; le reste n'est pas touché."))}</p>`, T("Arrêter chez elle"))) return;
    try { await post("/fullbackup/peer-restore", { cancel: true }); toast(T("Arrêtée chez elle")); tr.frPeerLive = true; frPollPeer(); } catch (e) { toast(e.message); }
  };
  bind();
  $("#fr-back").onclick = () => { tr.frPick = null; tr.frArchives = null; trFull(); };
  if ($("#fr-copy")) $("#fr-copy").onclick = async () => {
    if (!await ask(T("Copier %d jeu(x) restés seulement sur l'interne ?", lost.length), `<p class="hint">${esc(T("Une copie vérifiée de chaque jeu, à côté de la sauvegarde complète. L'original reste sur la console."))}</p>
      <ul class="hint">${lost.map((g) => `<li>${esc(g.title)}</li>`).join("")}</ul>`, T("Copier"))) return;
    try { for (const g of lost.filter((x) => x.key)) await post("/tasks", { type: "backup", item: g.key, parts: ["app"], place: a.place }); toast(T("Copies lancées : suivez-les dans Tâches")); refresh(true); }
    catch (e) { toast(e.message); }
  };
  $$("[data-frdet]").forEach((b) => b.onclick = (ev) => {
    ev.preventDefault(); ev.stopPropagation();
    const st = steps.find((x) => x.id === b.dataset.frdet);
    if (st && st.state === "manual" && st.id === "system") frSystem(a, st); else if (st && st.state === "manual") frTodo(a); else fullDetails(b.dataset.frdet, a);
  });
  if ($("#fr-todo")) $("#fr-todo").onclick = () => frTodo(a);
  if ($("#fr-tro")) $("#fr-tro").onclick = () => frTrophies(a);
  $$("[data-fmap]").forEach((c) => c.onchange = () => { tr.frMap[c.dataset.fmap] = c.value; });
  $$("[data-fact]").forEach((b) => b.onclick = async () => {
    const x = acts[+b.dataset.fact];
    if (!(await holdAsk(T("Réactiver l'identifiant de « %s » ?", x.name), T("L'identifiant que ce profil avait dans la sauvegarde est réécrit (comme OffAct). L'état d'avant est gardé sur la console. Les parties faites depuis sous l'identifiant actuel deviendront étrangères. Redémarrez la PS5 ensuite."), T("Maintenir 5 s pour confirmer")))) return;
    try { await post("/fullbackup/activate", { place: a.place, bundle: a.bundle, name: x.name, confirm: true, ...(tr.frOn ? { on: tr.frOn } : {}) }); toast(T("Identifiant réactivé : redémarrez la PS5 pour finaliser")); }
    catch (e) { toast(e.message); }
  });
  $$("[data-fr]").forEach((c) => c.onchange = () => { if (c.checked) tr.frOff.delete(c.dataset.fr); else tr.frOff.add(c.dataset.fr); trFull(); });
  $("#fr-go").onclick = async () => {
    if (!picked.length) { toast(T("Rien à remettre : tout est déjà là.")); return; }
    if (tr.frOn) {  // chez elle : suivie ici, sur cet écran
      if (!await ask(T("Restaurer la sauvegarde complète du %s sur %s ?", mgDate(a.created_unix), onName), `<p class="hint">${esc(T("C'est elle qui lit l'archive et restaure. Son état actuel est d'abord mis de côté chez elle. Un fichier plus récent chez elle est gardé."))}</p>`, T("Restaurer"))) return;
      try {
        await post("/tasks", { type: "full_restore", on: tr.frOn, place: a.place, bundle: a.bundle, categories: picked.map((st) => st.id), profiles: tr.frMap || {}, force_newer: [...(tr.frForce || [])] });
        toast(T("Restauration lancée sur %s : suivie ici", onName)); tr.frPeerLive = true; frPollPeer();
      } catch (e) { toast(e.message); }
      return;
    }
    if (!await ask(T("Restaurer la sauvegarde complète du %s ?", mgDate(a.created_unix)), `<p class="hint">${esc(T("L'état actuel de ce qui sera remplacé est d'abord mis de côté sur la console. Un fichier plus récent ici est gardé."))}</p>`, T("Restaurer"))) return;
    try {
      await post("/tasks", { type: "full_restore", place: a.place, bundle: a.bundle, categories: picked.map((st) => st.id), profiles: tr.frMap || {}, force_newer: [...(tr.frForce || [])] });
      toast(T("Restauration lancée : suivez-la dans Tâches")); refresh(true); trBack("progress");
    } catch (e) { toast(e.message); }
  };
}

// ---- Démarrage ----
if (!linkPage()) refresh(true);
document.getElementById("support-btn").onclick = () => { state.settingsSection = "support"; setTab("settings"); };
setTimeout(() => { if (state.token) whatsNew(); }, 1500);
setTimeout(() => { if (state.token) firstMaybe(); }, 1500);  // 2/12 : l'écran de départ (première installation seulement)
setTimeout(autoCheckUpdates, 2000);  // ouverture de la page
// Ouverte depuis le code QR de la télé (« …/#cloud ») : directement l'ajout d'un stockage dans le nuage, dès que
// l'appareil est associé (un téléphone qui scanne pour la première fois saisit d'abord le code).
// « …/#torrent=<id> » (code QR de la télé : Actions › Télécharger le .torrent) : proposer d'enregistrer le fichier.
if (location.hash.startsWith("#torrent=")) {
  const tid = decodeURIComponent(location.hash.slice(9));
  let tries = 0;
  const wait = setInterval(async () => {
    if (++tries > 600) { clearInterval(wait); return; }
    if (!state.token) return;
    clearInterval(wait);
    history.replaceState(null, "", location.pathname);
    setTab("downloads");
    await loadTorrents();
    const t = ((state.torrents || {}).torrents || []).find((x) => x.id === tid) || { id: tid, name: "lien" };
    if (await ask(T("Télécharger le .torrent"), `<p>${esc(t.name)}.torrent</p>`, T("Enregistrer"))) downloadTorrentFile(t);
  }, 1000);
}
if (location.hash === "#devices") {  // depuis PS5 Center (Switch) : l'onglet Appareils, une fois connecté
  let tries = 0;
  const wait = setInterval(() => {
    if (++tries > 600) { clearInterval(wait); return; }
    if (!state.token || !state.remotes) return;
    clearInterval(wait);
    history.replaceState(null, "", location.pathname);
    setTab("devices");
  }, 1000);
}
if (location.hash === "#cloud" || location.hash === "#share" || location.hash === "#magnet") {
  const share = location.hash === "#share", magnet = location.hash === "#magnet";
  let tries = 0;
  const wait = setInterval(() => {
    if (++tries > 600) { clearInterval(wait); return; }
    if (!state.token || !state.remotes) return;
    clearInterval(wait);
    history.replaceState(null, "", location.pathname);
    if (magnet) { setTab("downloads"); addMagnet(); return; }
    setTab("devices");
    if (share) openShareEditor(); else cloudPick();
  }, 1000);
}
// Retour de « Langue » (Paramètres › Général) : la page vient de se recharger dans la langue choisie.
try { if (sessionStorage.getItem("pbcLangSaved")) { sessionStorage.removeItem("pbcLangSaved"); setTimeout(() => toast(T("Langue enregistrée")), 300); } } catch (e) {}
