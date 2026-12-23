"use strict";
// The admin page. Everything from the service is shown with textContent,
// never as HTML: reports and names are player-written.

const $ = (id) => document.getElementById(id);

function el(tag, props, ...children) {
  const node = document.createElement(tag);
  for (const [k, v] of Object.entries(props || {})) {
    if (k === "class") node.className = v;
    else if (k.startsWith("on")) node.addEventListener(k.slice(2), v);
    else node.setAttribute(k, v);
  }
  for (const child of children.flat()) {
    if (child === null || child === undefined || child === false) continue;
    node.append(child instanceof Node ? child : document.createTextNode(String(child)));
  }
  return node;
}

function say(text, bad) {
  const m = $("message");
  m.textContent = text || "";
  m.className = bad ? "bad" : "";
}

const when = (s) => (s ? new Date(s).toLocaleString() : "");

async function api(method, path, body) {
  const response = await fetch("/admin/api" + path, {
    method,
    headers: body === undefined ? {} : { "Content-Type": "application/json" },
    body: body === undefined ? undefined : JSON.stringify(body),
    credentials: "same-origin",
  });
  let data = null;
  try { data = await response.json(); } catch { /* empty */ }
  if (response.status === 401 && path !== "/sign-in/finish") {
    showSignedOut();
    throw new Error("Signed out.");
  }
  if (!response.ok) throw new Error((data && data.error) || "HTTP " + response.status);
  return data;
}

// --- Passkeys ---------------------------------------------------------------------------------------

function fromB64u(s) {
  s = s.replace(/-/g, "+").replace(/_/g, "/");
  while (s.length % 4) s += "=";
  return Uint8Array.from(atob(s), (c) => c.charCodeAt(0)).buffer;
}

function toB64u(buffer) {
  let s = "";
  for (const b of new Uint8Array(buffer)) s += String.fromCharCode(b);
  return btoa(s).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}

async function enrol(code) {
  say("");
  try {
    const begin = await api("POST", "/enrol/begin", { code });
    const o = begin.options;
    o.challenge = fromB64u(o.challenge);
    o.user.id = fromB64u(o.user.id);
    (o.excludeCredentials || []).forEach((c) => (c.id = fromB64u(c.id)));
    const cred = await navigator.credentials.create({ publicKey: o });
    const credential = {
      id: cred.id,
      rawId: toB64u(cred.rawId),
      type: cred.type,
      response: {
        attestationObject: toB64u(cred.response.attestationObject),
        clientDataJSON: toB64u(cred.response.clientDataJSON),
        transports: cred.response.getTransports ? cred.response.getTransports() : [],
      },
      clientExtensionResults: cred.getClientExtensionResults(),
    };
    await api("POST", "/enrol/finish", { ceremony: begin.ceremony, code, credential });
    history.replaceState(null, "", "/admin");
    say("Passkey added.");
    await start();
  } catch (e) {
    say("Couldn't add the passkey: " + e.message, true);
  }
}

async function signIn() {
  say("");
  try {
    const begin = await api("POST", "/sign-in/begin", {});
    const o = begin.options;
    o.challenge = fromB64u(o.challenge);
    (o.allowCredentials || []).forEach((c) => (c.id = fromB64u(c.id)));
    const cred = await navigator.credentials.get({ publicKey: o });
    const credential = {
      id: cred.id,
      rawId: toB64u(cred.rawId),
      type: cred.type,
      response: {
        authenticatorData: toB64u(cred.response.authenticatorData),
        clientDataJSON: toB64u(cred.response.clientDataJSON),
        signature: toB64u(cred.response.signature),
        userHandle: cred.response.userHandle ? toB64u(cred.response.userHandle) : null,
      },
      clientExtensionResults: cred.getClientExtensionResults(),
    };
    await api("POST", "/sign-in/finish", { ceremony: begin.ceremony, credential });
    await start();
  } catch (e) {
    say("Sign-in failed: " + e.message, true);
  }
}

function showSignedOut() {
  $("tabs").hidden = true;
  $("sign-out").hidden = true;
  $("who").textContent = "";
  document.querySelectorAll(".tab").forEach((t) => (t.hidden = true));
  $("signed-out").hidden = false;
  const code = new URLSearchParams(location.hash.slice(1)).get("enrol");
  $("enrol").hidden = !code;
}

async function start() {
  let me;
  try {
    me = await api("GET", "/me");
  } catch {
    showSignedOut();
    return;
  }
  $("signed-out").hidden = true;
  $("tabs").hidden = false;
  $("sign-out").hidden = false;
  $("who").textContent = me.name;
  show("reports");
}

// --- Tabs ---------------------------------------------------------------------------------------------

function show(tab) {
  document.querySelectorAll("#tabs button").forEach((b) => b.classList.toggle("on", b.dataset.tab === tab));
  document.querySelectorAll(".tab").forEach((t) => (t.hidden = t.id !== tab));
  say("");
  if (tab === "reports") loadReports();
  if (tab === "servers") loadServers();
  if (tab === "audit") loadAudit(true);
}

// --- Reports ------------------------------------------------------------------------------------------

function chatBlock(lines) {
  if (!lines || lines.length === 0) return null;
  return el("div", { class: "chat" },
    lines.map((l) => `[${new Date(l.at * 1000).toLocaleTimeString()}] (${l.channel}) ${l.name}: ${l.text}\n`));
}

function reportCard(r, onChange) {
  const note = el("input", { placeholder: "Note (optional)", maxlength: "500", size: "40" });
  const close = (status) => async () => {
    try {
      await api("POST", `/reports/${r.id}`, { status, note: note.value });
      say(`Report ${r.id} ${status}.`);
      onChange();
    } catch (e) { say(e.message, true); }
  };
  return el("div", { class: "card" },
    el("h3", {}, `#${r.id} ${r.category}: ${r.reported_name} (account ${r.reported_id})`),
    el("div", { class: "dim" },
      `Reported by ${r.reporter_name} (account ${r.reporter_id}) ${when(r.created_at)}`,
      r.server_name ? ` on ${r.server_name}` : " (outside a game)"),
    r.details ? el("p", {}, r.details) : null,
    chatBlock(r.chat),
    r.status !== "open"
      ? el("div", { class: "dim" }, `${r.status} by ${r.handled_by || "?"} ${when(r.handled_at)}`,
          r.note ? `: ${r.note}` : "")
      : el("div", { class: "row" },
          el("button", { onclick: () => lookUp(String(r.reported_id), r.id) }, "Open account"),
          note,
          el("button", { onclick: close("actioned") }, "Mark actioned"),
          el("button", { onclick: close("dismissed") }, "Dismiss")));
}

async function loadReports() {
  const status = document.querySelector("input[name=report-status]:checked").value;
  const list = $("report-list");
  try {
    const data = await api("GET", "/reports?status=" + status);
    list.replaceChildren(...(data.reports.length
      ? data.reports.map((r) => reportCard(r, loadReports))
      : [el("p", { class: "dim" }, status === "open" ? "No open reports." : "No closed reports.")]));
  } catch (e) { say(e.message, true); }
}

// --- Accounts -----------------------------------------------------------------------------------------

async function lookUp(q, fromReport) {
  show("accounts");
  $("account-q").value = q;
  const view = $("account-view");
  try {
    const data = await api("GET", "/accounts?q=" + encodeURIComponent(q));
    view.replaceChildren(accountView(data, fromReport));
  } catch (e) {
    view.replaceChildren();
    say(e.message === "no_such_account" ? "No such account." : e.message, true);
  }
}

function accountView(data, fromReport) {
  const a = data.account;
  const now = Date.now();
  const live = (s) => !s.lifted_at && (!s.ends_at || new Date(s.ends_at).getTime() > now);

  const kind = el("select", {}, el("option", { value: "mute" }, "Mute"), el("option", { value: "ban" }, "Ban"));
  const length = el("select", {},
    ...[["60", "1 hour"], ["1440", "1 day"], ["10080", "7 days"], ["43200", "30 days"], ["", "Until lifted"]]
      .map(([v, t]) => el("option", { value: v }, t)));
  const reason = el("input", { placeholder: "Reason (shown to the player)", maxlength: "300", size: "50" });
  const impose = async () => {
    if (!reason.value.trim()) { say("Give a reason.", true); return; }
    const body = { account_id: a.id, kind: kind.value, reason: reason.value, minutes: length.value ? Number(length.value) : null };
    if (fromReport) body.report_id = fromReport;
    if (!confirm(`${kind.value === "ban" ? "Ban" : "Mute"} ${a.name}?`)) return;
    try {
      await api("POST", "/sanctions", body);
      say(`${kind.value === "ban" ? "Banned" : "Muted"} ${a.name}.`);
      lookUp(String(a.id), fromReport);
    } catch (e) { say(e.message, true); }
  };
  const lift = (s) => async () => {
    if (!confirm(`Lift this ${s.kind}?`)) return;
    try {
      await api("POST", `/sanctions/${s.id}/lift`);
      say(`Lifted.`);
      lookUp(String(a.id), fromReport);
    } catch (e) { say(e.message, true); }
  };

  return el("div", {},
    el("div", { class: "card" },
      el("h3", {}, `${a.name} (account ${a.id})`),
      el("div", { class: "dim" }, `Created ${when(a.created_at)}${a.disabled ? " · disabled" : ""}`),
      el("div", { class: "row" }, kind, length, reason, el("button", { class: "danger", onclick: impose }, "Apply"))),
    el("h3", {}, "Mutes and bans"),
    data.sanctions.length === 0 ? el("p", { class: "dim" }, "None.") :
      el("table", {},
        el("tr", {}, el("th", {}, "Kind"), el("th", {}, "Reason"), el("th", {}, "From"), el("th", {}, "Until"),
           el("th", {}, "By"), el("th", {}, "")),
        data.sanctions.map((s) => el("tr", {},
          el("td", { class: live(s) ? "live" : "" }, s.kind + (live(s) ? " (in force)" : "")),
          el("td", {}, s.reason),
          el("td", {}, when(s.created_at)),
          el("td", {}, s.lifted_at ? `lifted ${when(s.lifted_at)} by ${s.lifted_by || "?"}` : s.ends_at ? when(s.ends_at) : "until lifted"),
          el("td", {}, s.created_by || ""),
          el("td", {}, live(s) ? el("button", { onclick: lift(s) }, "Lift") : "")))),
    el("h3", {}, "Reports about or by this account"),
    data.reports.length === 0 ? el("p", { class: "dim" }, "None.") :
      data.reports.map((r) => reportCard(r, () => lookUp(String(a.id), fromReport))));
}

// --- Servers ------------------------------------------------------------------------------------------

async function loadServers() {
  const list = $("server-list");
  try {
    const data = await api("GET", "/servers?status=" + $("server-status").value);
    const act = (s, action) => async () => {
      if (!confirm(`${action} server ${s.id} (${s.name})?`)) return;
      try {
        const r = await api("POST", `/servers/${s.id}`, { action });
        say(`Server ${s.id}: ${action}.` + (r.recalculated.length ? ` Ranks recalculated for ${r.recalculated.join(", ")}.` : ""));
        loadServers();
      } catch (e) { say(e.message, true); }
    };
    list.replaceChildren(data.servers.length === 0 ? el("p", { class: "dim" }, "No servers.") :
      el("table", {},
        el("tr", {}, el("th", {}, "Id"), el("th", {}, "Name"), el("th", {}, "Status"), el("th", {}, "Address"),
           el("th", {}, "Owner"), el("th", {}, "Last heard"), el("th", {}, "")),
        data.servers.map((s) => el("tr", {},
          el("td", {}, s.id),
          el("td", {}, s.name + (s.official ? " (official)" : "")),
          el("td", {}, s.status),
          el("td", {}, `${s.host}:${s.port}` + (s.verified_address ? ` (proved at ${s.verified_address})` : "")),
          el("td", {}, s.owner ?? "none"),
          el("td", {}, when(s.heard)),
          el("td", {},
            // What the service allows from each status (ServerStore.DecideAsync).
            [...(s.status === "pending" || s.status === "revoked" ? ["approve"] : []),
             ...(s.status !== "refused" ? ["refuse"] : []),
             ...(s.status !== "revoked" ? ["revoke"] : []),
             s.official ? "unofficial" : "official"]
              .map((a) => el("button", { onclick: act(s, a) }, a)))))));
  } catch (e) { say(e.message, true); }
}

// --- Audit log ----------------------------------------------------------------------------------------

let auditBefore = 0;

async function loadAudit(fresh) {
  if (fresh) { auditBefore = 0; $("audit-list").replaceChildren(); }
  try {
    const data = await api("GET", "/audit?before=" + auditBefore);
    const rows = data.entries.map((e) => el("tr", {},
      el("td", {}, when(e.at)), el("td", {}, e.actor), el("td", {}, e.action), el("td", {}, e.target || ""),
      el("td", {}, e.detail ? JSON.stringify(e.detail) : "")));
    let table = $("audit-list").querySelector("table");
    if (!table) {
      table = el("table", {}, el("tr", {}, el("th", {}, "When"), el("th", {}, "Who"), el("th", {}, "What"),
                                  el("th", {}, "On"), el("th", {}, "Details")));
      $("audit-list").append(table);
    }
    table.append(...rows);
    if (data.entries.length) auditBefore = data.entries[data.entries.length - 1].id;
    $("audit-more").hidden = data.entries.length < 100;
  } catch (e) { say(e.message, true); }
}

// --- Wiring -------------------------------------------------------------------------------------------

document.addEventListener("DOMContentLoaded", () => {
  document.querySelectorAll("#tabs button").forEach((b) => b.addEventListener("click", () => show(b.dataset.tab)));
  $("sign-in").addEventListener("click", signIn);
  $("enrol-button").addEventListener("click", () => enrol(new URLSearchParams(location.hash.slice(1)).get("enrol")));
  $("sign-out").addEventListener("click", async () => {
    try { await api("POST", "/sign-out"); } catch { /* signed out anyway */ }
    showSignedOut();
  });
  document.querySelectorAll("input[name=report-status]").forEach((r) => r.addEventListener("change", loadReports));
  $("reports-refresh").addEventListener("click", loadReports);
  $("servers-refresh").addEventListener("click", loadServers);
  $("server-status").addEventListener("change", loadServers);
  $("audit-more").addEventListener("click", () => loadAudit(false));
  $("account-search").addEventListener("submit", (e) => {
    e.preventDefault();
    if ($("account-q").value.trim()) lookUp($("account-q").value.trim());
  });
  start();
});
