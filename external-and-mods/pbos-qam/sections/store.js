// The App Store in PB-OS's Quick Access tab: emulators and apps from the
// catalog that ships with PB-OS, installed on request (daemon/store.cpp),
// and Barry Launcher apps where Barry Launcher is (installed by its own
// installer; they go on its home screen, not in Steam's library).
// Follows Armada's Armada Store (armada-os/armada, GPL-2.0-or-later,
// decky/armada-store), with the stock DS and 3DS emulators. The loader
// (src/loader.js) gives P: @decky/ui as DFL, Steam's React and JSX,
// callable(), addEventListener(), openFilePicker() and plugin().
window.__pbosQam.section("store", (P) => {
const { DFL, SP_REACT, SP_JSX, callable } = P;
const { useEffect, useState, useCallback } = SP_REACT;
const jsx = SP_JSX.jsx;
const jsxs = SP_JSX.jsxs;

const getCatalog = callable("get_catalog");
const getStatus = callable("get_status");
const checkUpdates = callable("check_updates");
const checkUpdatesOnOpen = callable("check_updates_on_open");
const install = callable("install");
const uninstall = callable("uninstall");
const cancel = callable("cancel");
const dismiss = callable("dismiss");
const recordShortcut = callable("record_shortcut");
const clearShortcut = callable("clear_shortcut");
const prepareShortcut = callable("prepare_shortcut");
const getArtwork = callable("artwork");
const recordArt = callable("record_art");
const sourcePlaces = callable("source_places");
const sourceLists = callable("source_lists");
const closeSourcePlaces = callable("close_source_places");
const previewSourceList = callable("preview_source_list");
const addSourceList = callable("add_source_list");
const addSourceUrl = callable("add_source_url");
const removeSource = callable("remove_source");
const removeUserApp = callable("remove_user_app");

const CATEGORIES = [
    { key: "emulators", title: "Emulators" },
    { key: "applications", title: "Apps" },
    { key: "barry", title: "Barry apps" },
];
const isBarry = (app) => !!app && app.installType === "barry";
const PHASES = {
    queued: "Waiting", resolving: "Finding the download", downloading: "Downloading", installing: "Installing",
    removing: "Removing", cancelled: "Cancelled", done: "Done", checking: "Checking",
};
const ACTIVE = ["queued", "resolving", "downloading", "installing", "removing", "checking"];
// The job that checks a source the user adds (daemon: SOURCES_JOB).
const SOURCES_JOB = "sources";
const active = (job) => !!job && ACTIVE.includes(job.phase);
const jobText = (job) => job.phase === "error" ? (job.error || "Failed")
    : `${PHASES[job.phase] || job.phase}${job.percent != null ? ` ${job.percent}%` : "…"}`;

const toast = (title, body) => { try { P.toaster.toast({ title, body }); } catch (e) { /* no toaster */ } };

// ------------------------------------------------------- Steam shortcuts ---
const steamApps = () => window.SteamClient && window.SteamClient.Apps;

async function addToSteam(launch) {
    const apps = steamApps();
    if (!apps || !apps.AddShortcut) throw new Error("Steam can't add shortcuts here.");
    const appid = Number(await apps.AddShortcut(launch.name, launch.exe, launch.startDir, launch.launchOptions || ""));
    if (!appid) throw new Error("Steam didn't make the shortcut.");
    // A new shortcut is named after its program at first.
    try { apps.SetShortcutName(appid, launch.name); } catch (e) { /* kept Steam's */ }
    try { if (launch.launchOptions) apps.SetShortcutLaunchOptions(appid, launch.launchOptions); } catch (e) { /* in AddShortcut */ }
    return appid;
}

function removeFromSteam(appid) {
    const apps = steamApps();
    if (!apps || !apps.RemoveShortcut) throw new Error("Steam can't remove shortcuts here.");
    apps.RemoveShortcut(appid);
}

// The app's own artwork (store/art/ID/, from the backend) on its shortcut:
// capsule, wide, hero and logo through Steam's custom artwork, the icon by
// path. A shortcut the user already gave a capsule keeps all of theirs.
async function applyArt(id, appid) {
    const apps = steamApps();
    if (!apps || !apps.SetCustomArtworkForApp) return;
    const art = await getArtwork(id, appid);
    if (!art.hasOwn) {
        for (const img of art.images) {
            try { await apps.SetCustomArtworkForApp(appid, img.data, img.ext, img.type); } catch (e) { /* the rest still */ }
        }
        try { if (art.icon && apps.SetShortcutIcon) apps.SetShortcutIcon(appid, art.icon); } catch (e) { /* no icon */ }
    }
    await recordArt(id, appid);
}

// A non-Steam shortcut starts by its 64-bit game id: (appid << 32) | 0x02000000.
function launch(appid) {
    const gameid = ((BigInt(appid >>> 0) << 32n) | 0x02000000n).toString();
    const apps = steamApps();
    if (apps && apps.RunGame) apps.RunGame(gameid, "", -1, 100);
    else if (window.SteamClient && window.SteamClient.URL) window.SteamClient.URL.ExecuteSteamURL(`steam://rungameid/${gameid}`);
}

// Whether Steam still has the shortcut (the user may remove it in Steam's
// library); true when Steam's app store can't be asked.
function inSteam(appid) {
    try {
        const store = window.appStore;
        return !store || typeof store.GetAppOverviewByAppID !== "function" || !!store.GetAppOverviewByAppID(appid);
    } catch (e) {
        return true;
    }
}

// What finished installing gets its shortcut here, whether or not the page
// is open (the backend keeps the list until a shortcut is recorded).
let catalog = null;
const tried = new Set();
async function addPending() {
    try {
        if (!catalog) catalog = await getCatalog();
        const st = await getStatus();
        for (const id of st.pending || []) {
            if (tried.has(id)) continue;
            const app = catalog.apps.find((a) => a.id === id);
            if (!app || !app.launch || !(st.installed[id] || {}).installed) continue;
            tried.add(id);  // AddShortcut may have run before a failure: never twice
            try {
                const appid = await addToSteam(app.launch);
                await recordShortcut(id, appid);
                try { await applyArt(id, appid); } catch (e) { P.fail("artwork", e); }
                toast(app.name, "Added to your Steam library");
            } catch (e) {
                toast(app.name, String(e.message || e));
            }
        }
        await artPass(st);
    } catch (e) {
        P.fail("shortcuts", e);
    }
}

// Shortcuts made before their artwork shipped get it once. Steam's library
// fills in after Steam starts: one it doesn't know yet waits for Steam's
// next library change (a removed shortcut just stays waiting).
let artWaiting = [];
let artTimer = null;
async function artPass(st) {
    const waiting = [];
    for (const [id, appid] of Object.entries(st.shortcuts || {})) {
        if ((st.art || {})[id] === appid) continue;
        if (!inSteam(appid)) { waiting.push([id, appid]); continue; }
        try { await applyArt(id, appid); } catch (e) { P.fail("artwork", e); }
    }
    artWaiting = waiting;
}
function onLibraryChange() {
    if (!artWaiting.length || artTimer) return;
    // Changes come in bursts: one look after the burst.
    artTimer = setTimeout(async () => {
        artTimer = null;
        const ready = artWaiting.filter(([, appid]) => inSteam(appid));
        artWaiting = artWaiting.filter(([, appid]) => !inSteam(appid));
        for (const [id, appid] of ready) {
            try { await applyArt(id, appid); } catch (e) { P.fail("artwork", e); }
        }
    }, 1000);
}

// --------------------------------------------------------------- state ---
let jobs = [];
const jobWatchers = new Set();
P.addEventListener("jobs", (list) => {
    const before = new Map(jobs.map((j) => [j.appId, j]));
    jobs = list || [];
    for (const j of jobs) {
        const was = before.get(j.appId);
        if (!was || !active(was) || active(j)) continue;
        if (j.appId === SOURCES_JOB) {
            if (j.phase === "error") toast("Add a source", j.error || "Failed");
            else if (j.phase === "done" && j.result) {
                const n = j.result.added || 0;
                toast("Add a source", n ? `${n} app${n > 1 ? "s" : ""} added to Barry apps` : "Nothing added");
            }
            reloadCatalog();
            continue;
        }
        const app = catalog && catalog.apps.find((a) => a.id === j.appId);
        const name = app ? app.name : j.appId;
        if (j.phase === "error" && j.needsConsent && app && view.app === app.id) askConsent(app);
        else if (j.phase === "error") toast(name, j.error || "Failed");
        else if (j.phase === "done" && isBarry(app)) toast(name, j.action === "uninstall"
            ? "Removed from Barry Launcher" : "Installed: it is on Barry Launcher's home screen");
        else if (j.phase === "done") toast(name, j.action === "uninstall" ? "Uninstalled" : "Installed");
    }
    if (jobs.some((j) => j.phase === "done" && j.action === "install")) addPending();
    for (const fn of jobWatchers) fn(jobs);
});

// The catalog with the user's own apps; read again when they change.
const catWatchers = new Set();
function reloadCatalog() {
    return getCatalog().then((c) => { catalog = c; for (const fn of catWatchers) fn(c); }).catch(() => {});
}

function useStore() {
    const [cat, setCat] = useState(catalog);
    const [st, setSt] = useState(null);
    const [ups, setUps] = useState({});
    const [jobList, setJobs] = useState(jobs);
    const refresh = useCallback(() => getStatus().then((s) => { setSt(s); setJobs(s.jobs || []); }).catch(() => {}), []);
    useEffect(() => {
        if (!catalog) getCatalog().then((c) => { catalog = c; setCat(c); }).catch(() => setCat({ apps: [], error: true }));
        refresh();
        // Each time the App Store opens: a fresh update lookup (unless one ran in the last two
        // minutes); it also finds apps published since (hideUntilRelease): the list again after it.
        checkUpdatesOnOpen().then((u) => { setUps(u); reloadCatalog(); }).catch(() => {});
        const w = (list) => { setJobs(list); refresh(); };
        jobWatchers.add(w);
        catWatchers.add(setCat);
        return () => { jobWatchers.delete(w); catWatchers.delete(setCat); };
    }, []);
    return { cat, st, ups, jobList, refresh, setUps };
}

// A Barry app with a service runs a program of its own: asked first, as
// the Barry section asks (sections/barry.js). The backend refuses one
// without this (the job's needsConsent).
function askConsent(app) {
    DFL.showModal(jsx(DFL.ConfirmModal, {
        strTitle: `Install ${app.name}?`,
        strDescription: `${app.name} comes with a program that runs on this device while the app is open, `
            + "with the same access to your files and network as you. Install it only if you trust where it came from.",
        strOKButtonText: "Install",
        onOK: () => {
            dismiss(app.id).catch(() => {}).then(() => install(app.id, true))
                .catch((e) => toast(app.name, String(e.message || e)));
        },
    }));
}

// ------------------------------------------------------------------ UI ---
const row = (child, key) => jsx(DFL.PanelSectionRow, { children: child }, key);
const note = (text, key) => row(jsx("div", { style: { fontSize: "12px", opacity: 0.75 }, children: text }), key);
const button = (label, onClick, key, disabled) => row(jsx(DFL.ButtonItem, { layout: "below", onClick, disabled, children: label }), key);

const iconStyle = { width: "32px", height: "32px", borderRadius: "6px", flex: "0 0 auto", objectFit: "contain" };
function AppRow({ app, info, job, update, onClick }) {
    let state = "";
    if (active(job)) state = job.percent != null ? `${job.percent}%` : "…";
    else if (job && job.phase === "error") state = "!";
    else if (info && info.installed && update) state = "Update";
    else if (info && info.installed) state = "✓";
    return row(jsx(DFL.ButtonItem, { layout: "below", onClick, children: jsxs("div", {
        style: { display: "flex", alignItems: "center", gap: "10px", width: "100%" }, children: [
            app.icon ? jsx("img", { src: app.icon, style: iconStyle, loading: "lazy" }, "i")
                : jsx("div", { style: { ...iconStyle, background: "#ffffff22" } }, "i"),
            jsxs("div", { style: { flex: "1 1 auto", textAlign: "left", minWidth: 0 }, children: [
                jsx("div", { children: app.name }, "n"),
                jsx("div", { style: { fontSize: "11px", opacity: 0.7 }, children: app.summary }, "s"),
            ] }, "t"),
            state && jsx("div", { style: { fontSize: "12px", opacity: 0.85 }, children: state }, "st"),
        ] }) }), app.id);
}

function AppPage({ app, store }) {
    const { st, ups, jobList, refresh, setUps } = store;
    const job = jobList.find((j) => j.appId === app.id);
    const info = (st && st.installed[app.id]) || {};
    const shortcut = st && st.shortcuts[app.id];
    const update = info.installed && info.managed && ups[app.id];
    const run = (p, done) => p.then(() => { if (done) done(); refresh(); }).catch((e) => toast(app.name, String(e.message || e)));
    const items = [note(app.summary, "sum")];
    if (app.note) items.push(note(app.note, "note"));
    if (app.user) {
        items.push(note(`From ${app.sourceUrl}.${app.direct ? " A direct download: no update checks." : ""}`, "from"));
    }
    if (job) items.push(note(jobText(job), "job"));
    if (active(job)) {
        items.push(button("Cancel", () => run(cancel(app.id)), "cancel"));
        return jsx(DFL.PanelSection, { title: app.name, children: items });
    }
    if (job && job.phase === "error" && job.needsConsent) items.push(button("Install…", () => askConsent(app), "consent"));
    if (job && job.phase === "error") items.push(button("Clear the error", () => run(dismiss(app.id)), "dismiss"));
    if (info.installed && shortcut != null && !app.desktopOnly && inSteam(shortcut)) items.push(button("Play", () => launch(shortcut), "play"));
    if (!info.installed) items.push(button("Install", () => run(install(app.id)), "install"));
    else if (update) items.push(button(`Update${update.latest ? ` to ${update.latest}` : ""}`, () => run(install(app.id), () => setUps((u) => { const n = { ...u }; delete n[app.id]; return n; })), "update"));
    if (info.installed && !info.managed)
        items.push(note("Installed outside the App Store (by EmuDeck, for example): it updates and uninstalls there.", "foreign"));
    if (app.desktopOnly && info.installed) items.push(note("Open it in Desktop Mode.", "desk"));
    if (isBarry(app) && info.installed) items.push(note(`On Barry Launcher's home screen${info.version ? ` (version ${info.version})` : ""}.`, "barry"));
    if (info.installed && info.managed)
        items.push(button("Uninstall", () => DFL.showModal(jsx(DFL.ConfirmModal, {
            strTitle: `Uninstall ${app.name}?`,
            strDescription: isBarry(app) ? "The app and everything it saved are deleted, and it leaves Barry Launcher."
                : "The program is removed. Its settings and saves stay in your home folder.",
            strOKButtonText: "Uninstall",
            onOK: () => {
                if (shortcut != null) { try { removeFromSteam(shortcut); clearShortcut(app.id, shortcut); } catch (e) { /* kept */ } }
                run(uninstall(app.id));
            },
        })), "uninstall"));
    if (app.user)
        items.push(button("Remove from your sources", () => DFL.showModal(jsx(DFL.ConfirmModal, {
            strTitle: `Remove ${app.name} from your sources?`,
            strDescription: REMOVE_SOURCE_TEXT,
            strOKButtonText: "Remove",
            onOK: () => removeUserApp(app.id).then(() => { store.back(); reloadCatalog(); })
                .catch((e) => toast(app.name, String(e.message || e))),
        })), "unlist"));
    return jsx(DFL.PanelSection, { title: app.name, children: items });
}

// ------------------------------------------------------- your sources ---
const REMOVE_SOURCE_TEXT = "The App Store stops listing and updating it. Removing a source never uninstalls "
    + "anything: an app you installed stays in Barry Launcher (uninstall it here first, or remove it in Barry Launcher).";
const PLACES_TEXT = "Looks in Downloads, on the SD card and on USB drives, up to four folders deep "
    + "(hidden folders and links are skipped).";
const CSV_TEXT = "A source list is a .csv file with one app per line: url, then optionally a name and an asset "
    + "pattern (a regular expression for the release file). Lines starting with # are skipped.";
const plural = (n, one, many) => `${n} ${n === 1 ? one : many}`;
const linkSummary = (links, skipped) => (links ? plural(links, "app link", "app links") : "No app links found")
    + (skipped ? ` · ${plural(skipped, "line", "lines")} skipped` : "");
const size = (n) => (n >= 1048576 ? `${(n / 1048576).toFixed(1)} MB` : n >= 1024 ? `${Math.round(n / 1024)} KB` : `${n} bytes`);
const day = (t) => { try { return new Date(t * 1000).toLocaleDateString(); } catch (e) { return ""; } };

function UrlModal({ closeModal }) {
    const [url, setUrl] = useState("");
    const [err, setErr] = useState("");
    const [busy, setBusy] = useState(false);
    const check = () => {
        setBusy(true);
        addSourceUrl(url.trim()).then(() => closeModal()).catch((e) => { setErr(String(e.message || e)); setBusy(false); });
    };
    const b = (label, onClick, disabled) => jsx(DFL.DialogButton, { style: { width: "auto", minWidth: "120px" }, onClick, disabled, children: label });
    return jsx(DFL.ModalRoot, { closeModal, onCancel: closeModal, children: jsxs("div", { children: [
        jsx("h3", { children: "One app by URL" }, "h"),
        jsx(DFL.TextField, { label: "Repository or download URL", value: url, onChange: (e) => { setUrl(e.target.value); setErr(""); } }, "f"),
        jsx("div", { style: { fontSize: "12px", opacity: 0.75, margin: "8px 0" }, children:
            "A GitHub, GitLab, Codeberg, Forgejo or Gitea repository (https://host/owner/repository), or an https link to a "
            + ".zip, .tar.gz, .tgz, .tar.xz, .tar.bz2 or .tar file. Its newest release is downloaded and checked by Barry Launcher first." }, "t"),
        err && jsx("div", { style: { color: "#ff8a80", marginBottom: "8px" }, children: err }, "e"),
        jsxs(DFL.Focusable, { "flow-children": "horizontal", style: { display: "flex", gap: "8px", justifyContent: "flex-end" }, children: [
            b("Cancel", closeModal),
            b(busy ? "Checking…" : "Check and add", check, busy || !url.trim()),
        ] }, "b"),
    ] }) });
}

// What a source's check found: each line added (name, version, id) or not, and why.
function resultItems(job) {
    const r = job.result || {};
    const items = [note(`${r.source || "Your source"}: ${plural(r.added || 0, "app", "apps")} added.`, "rs")];
    for (const l of r.lines || []) {
        items.push(note(l.ok ? `Line ${l.line}: added ${l.name} ${l.version} (${l.id})`
            : `Line ${l.line}: not added: ${l.why} (${l.url})`, `l${l.line}`));
    }
    for (const l of r.skipped || []) items.push(note(`Line ${l.line}: skipped: ${l.why}${l.url ? ` (${l.url})` : ""}`, `k${l.line}`));
    return items;
}

function AddSourcePage({ store, go }) {
    const job = store.jobList.find((j) => j.appId === SOURCES_JOB);
    const items = [];
    if (job && active(job)) {
        items.push(note(jobText(job), "job"), button("Cancel", () => cancel(SOURCES_JOB).catch(() => {}), "cancel"));
        return jsx(DFL.PanelSection, { title: "Add a source", children: items });
    }
    if (job && job.phase === "error") items.push(note(job.error || "Failed", "err"));
    if (job && job.result) items.push(...resultItems(job));
    if (job) items.push(button("Clear", () => dismiss(SOURCES_JOB).then(store.refresh).catch(() => {}), "clear"));
    items.push(
        button("One app by URL…", () => DFL.showModal(jsx(UrlModal, {})), "url"),
        button("A source list (.csv)…", () => go({ category: "barry", app: null, sub: "lists" }), "lists"),
        note("Each app is downloaded and checked by Barry Launcher before it is added; only Barry Launcher apps are added. "
            + "Apps you add show in Barry apps as \u201cAdded by you \u00b7 not checked by PB-OS\u201d.", "how"),
    );
    return jsx(DFL.PanelSection, { title: "Add a source", children: items });
}

function SourceListsPage({ go }) {
    const [places, setPlaces] = useState(null);
    const [place, setPlace] = useState(null);
    const [files, setFiles] = useState(null);
    useEffect(() => {
        sourcePlaces().then((p) => {
            setPlaces(p);
            const first = p.find((x) => x.present);
            if (first) setPlace(first.id);
        }).catch(() => setPlaces([]));
    }, []);
    useEffect(() => {
        if (!place) return;
        setFiles(null);
        sourceLists(place).then(setFiles).catch(() => setFiles([]));
    }, [place]);
    const items = [];
    for (const p of places || [])
        items.push(button(`${p.label}${p.id === place ? " ✓" : ""}${p.present ? "" : " (none)"}`, () => setPlace(p.id), `p-${p.id}`, !p.present));
    if (!places) items.push(note("Looking…", "wait"));
    else if (!place) items.push(note("No Downloads folder, SD card or USB drive to look in.", "none"));
    else if (!files) items.push(note("Looking…", "wait2"));
    else if (!files.length) items.push(note("No .csv files here.", "nofiles"));
    for (const f of files || []) {
        const ok = f.links > 0;
        items.push(row(jsx(DFL.ButtonItem, { layout: "below", disabled: !ok, onClick: () => go({ category: "barry", app: null, sub: "preview", path: f.path }),
            children: jsxs("div", { style: { textAlign: "left", opacity: ok ? 1 : 0.5 }, children: [
                jsx("div", { children: f.name }, "n"),
                jsx("div", { style: { fontSize: "11px", opacity: 0.7 }, children:
                    [f.folder, size(f.size), day(f.mtime), f.error || linkSummary(f.links, f.skipped)].filter(Boolean).join(" · ") }, "d"),
            ] }) }), f.path));
    }
    items.push(note(PLACES_TEXT, "where"), note(CSV_TEXT, "csv"));
    return jsx(DFL.PanelSection, { title: "A source list", children: items });
}

function PreviewPage({ path, go }) {
    const [q, setQ] = useState(null);
    const [err, setErr] = useState("");
    useEffect(() => { previewSourceList(path).then(setQ).catch((e) => setErr(String(e.message || e))); }, [path]);
    if (err) return jsx(DFL.PanelSection, { title: "A source list", children: [note(err, "err")] });
    if (!q) return jsx(DFL.PanelSection, { title: "A source list", children: [note("Reading…", "wait")] });
    const items = [note(`${q.file}: ${linkSummary(q.links, q.skipped.length)}.`, "sum")];
    for (const l of q.skipped) items.push(note(`Line ${l.line}: ${l.why}${l.url ? ` (${l.url})` : ""}`, `k${l.line}`));
    items.push(button("Continue", () => addSourceList(path).then(() => go({ category: "barry", app: null, sub: "add" }))
        .catch((e) => setErr(String(e.message || e))), "go", !q.links));
    items.push(note("Continue downloads each app's newest release and checks it with Barry Launcher; "
        + "only the apps that pass are added.", "how"));
    return jsx(DFL.PanelSection, { title: "A source list", children: items });
}

function YourSourcesPage({ cat }) {
    const items = [];
    for (const src of cat.sources || []) {
        items.push(row(jsx(DFL.ButtonItem, { layout: "below", onClick: () => DFL.showModal(jsx(DFL.ConfirmModal, {
            strTitle: "Remove this source?",
            strDescription: `${src.label}: ${REMOVE_SOURCE_TEXT}`,
            strOKButtonText: "Remove",
            onOK: () => removeSource(src.id).then(reloadCatalog).catch((e) => toast("Your sources", String(e.message || e))),
        })), children: jsxs("div", { style: { textAlign: "left" }, children: [
            jsx("div", { children: src.label }, "n"),
            jsx("div", { style: { fontSize: "11px", opacity: 0.7 }, children:
                `${src.kind === "list" ? "Source list" : "One app"} · added ${(src.added || "").slice(0, 10)} · ${src.apps.join(", ")}` }, "d"),
        ] }) }), src.id));
    }
    if (!items.length) items.push(note("You have added no sources.", "none"));
    items.push(note("Select a source to remove it. " + REMOVE_SOURCE_TEXT, "how"));
    return jsx(DFL.PanelSection, { title: "Your sources", children: items });
}

// The page and category shown, kept while Steam runs (Quick Access redraws
// the panel whenever a modal takes the focus).
let view = { category: null, app: null };

function StorePage() {
    const store = useStore();
    const [v, setV] = useState(view);
    const go = (next) => {
        // Drives mounted for the source list picker go when it is left.
        const picking = (x) => x.sub === "lists" || x.sub === "preview";
        if (picking(view) && !picking(next)) closeSourcePlaces().catch(() => {});
        view = next;
        setV(next);
    };
    // The frame's back arrow and B go up one level here: app, list, App Store.
    useEffect(() => {
        if (!P.setBack) return undefined;
        const up = () => {
            if (view.sub === "preview") { go({ category: view.category, app: null, sub: "lists" }); return true; }
            if (view.sub === "lists") { go({ category: view.category, app: null, sub: "add" }); return true; }
            if (view.sub) { go({ category: view.category, app: null }); return true; }
            if (view.app) { go({ category: view.category, app: null }); return true; }
            if (view.category) { go({ category: null, app: null }); return true; }
            return false;
        };
        P.setBack(up);
        return () => P.setBack(null, up);
    }, []);
    const { cat, st, ups, jobList } = store;
    if (!cat) return jsx(DFL.PanelSection, { children: note("Loading…") });
    if (cat.error) return jsx(DFL.PanelSection, { children: note("The App Store's list can't be read.") });
    const jobOf = (id) => jobList.find((j) => j.appId === id);
    if (v.sub === "add") return jsx(AddSourcePage, { store, go });
    if (v.sub === "lists") return jsx(SourceListsPage, { go });
    if (v.sub === "preview") return jsx(PreviewPage, { path: v.path, go });
    if (v.sub === "sources") return jsx(YourSourcesPage, { cat });
    const app = v.app && cat.apps.find((a) => a.id === v.app);
    const back = () => go({ category: view.category, app: null });
    if (app) return jsx(AppPage, { app, store: { ...store, back } });
    const category = CATEGORIES.find((c) => c.key === v.category);
    if (category) {
        const apps = cat.apps.filter((a) => a.category === category.key)
            .sort((a, b) => a.name.localeCompare(b.name, undefined, { sensitivity: "base" }));
        return jsx(DFL.PanelSection, { title: category.title, children: [
            ...apps.map((a) => jsx(AppRow, { app: a, info: st && st.installed[a.id], job: jobOf(a.id), update: ups[a.id],
                onClick: () => go({ category: category.key, app: a.id }) }, a.id)),
            category.key === "barry" && button("Add a source", () => go({ category: "barry", app: null, sub: "add" }), "add"),
            category.key === "barry" && (cat.sources || []).length > 0
                && button(`Your sources (${cat.sources.length})`, () => go({ category: "barry", app: null, sub: "sources" }), "sources"),
            category.key === "barry" && note("Project Barry's apps for Barry Launcher come from their GitHub releases; "
                + "Add a source adds apps from elsewhere. They go on Barry Launcher's home screen.", "barry-src"),
        ] });
    }
    const addFile = async () => {
        let picked;
        try { picked = await P.openFilePicker(0, cat.home, true, true, undefined, [], false); } catch (e) { return; }
        const path = picked && (picked.realpath || picked.path);
        if (!path) return;
        try {
            const spec = await prepareShortcut(path);
            await addToSteam(spec);
            toast(spec.name, "Added to your Steam library");
        } catch (e) {
            toast("Not added", String(e.message || e));
        }
    };
    // Only categories with apps: Barry apps where Barry Launcher is (the backend lists them only there).
    return jsx(DFL.PanelSection, { title: "App Store", children: [
        ...CATEGORIES.filter((c) => cat.apps.some((a) => a.category === c.key)).map((c) => {
            const busy = cat.apps.filter((a) => a.category === c.key).map((a) => jobOf(a.id)).find(active);
            const n = cat.apps.filter((a) => a.category === c.key && st && (st.installed[a.id] || {}).installed && ups[a.id]).length;
            return button(`${c.title}${busy ? ` · ${jobText(busy)}` : n ? ` · ${n} update${n > 1 ? "s" : ""}` : ""}`,
                () => go({ category: c.key, app: null }), c.key);
        }),
        button("Add a Non-Steam Game", addFile, "file"),
        note("PB-OS ships no emulators: these download from Flathub or the project's own releases when you pick them.", "src"),
    ] });
}

// A shopping bag.
const StoreIcon = () => jsx("svg", {
    width: 22, height: 22, viewBox: "0 0 24 24", fill: "none", stroke: "currentColor",
    strokeWidth: 1.6, strokeLinecap: "round", strokeLinejoin: "round", children: [
        jsx("path", { d: "M5 8h14l-1 12.5a1.5 1.5 0 0 1-1.5 1.5h-9A1.5 1.5 0 0 1 6 20.5z" }, "bag"),
        jsx("path", { d: "M9 10V6.5a3 3 0 0 1 6 0V10" }, "handle"),
    ],
});

P.plugin({ id: "store", title: "App Store", icon: StoreIcon, content: StorePage, group: "App Store", order: 10 });
// Installs that ended while Steam was closed get their shortcuts now.
addPending();
try { steamApps().RegisterForAppOverviewChanges(onLibraryChange); } catch (e) { P.fail("artwork", e); }
});
