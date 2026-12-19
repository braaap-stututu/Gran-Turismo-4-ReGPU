"use strict"
// The launcher's page: state from the host (Bridge.cs) drawn; every change saved back to gt4.ini.
// The same page as the FM2 and PGR4 launchers', with GT4's settings.

const $ = (id) => document.getElementById(id)
let state = null
let update = null
let nextId = 1
const pending = new Map()

// ---- host calls

// (host: wwwroot/host.js, the window's message channel)
if (host) host.addEventListener("message", (e) => {
  const m = e.data
  if (m.event === "progress") return onProgress(m.data)
  if (m.event === "specii") return onSpecIIProgress(m.data)
  if (m.event === "wheel") return wmEvent(m.data)
  const p = pending.get(m.id)
  if (!p) return
  pending.delete(m.id)
  m.ok ? p.resolve(m.result) : p.reject(new Error(m.error))
})

function call(cmd, args) {
  if (!host) return Promise.reject(new Error("Not running inside the launcher."))
  const id = nextId++
  return new Promise((resolve, reject) => {
    pending.set(id, { resolve, reject })
    host.postMessage({ id, cmd, args })
  })
}

// ---- helpers

function el(tag, cls, text) {
  const e = document.createElement(tag)
  if (cls) e.className = cls
  if (text !== undefined) e.textContent = text
  return e
}
function size(bytes) {
  if (bytes >= 1073741824) return (bytes / 1073741824).toFixed(2) + " GB"
  if (bytes >= 1048576) return (bytes / 1048576).toFixed(1) + " MB"
  return Math.max(1, Math.round(bytes / 1024)) + " KB"
}
function toast(text, good) {
  const t = $("toast")
  t.textContent = text
  t.className = "toast" + (good ? " good" : "")
  t.hidden = false
  clearTimeout(toast.timer)
  toast.timer = setTimeout(() => { t.hidden = true }, 5000)
}
function confirmBox(title, text, yes) {
  return askBox(title, text, yes).then((v) => v !== null)
}
// The same dialog with a text box (opts.input: its starting text) or a list (opts.options: [{value, name}]):
// resolves to what was entered or picked, or null when cancelled.
function askBox(title, text, yes, opts) {
  opts = opts || {}
  return new Promise((resolve) => {
    $("confirm-title").textContent = title
    $("confirm-text").textContent = text
    $("confirm-yes").textContent = yes || "OK"
    const input = $("confirm-input"), select = $("confirm-select")
    input.hidden = opts.input === undefined
    select.hidden = !opts.options
    if (!input.hidden) input.value = opts.input
    if (opts.options) fill(select, opts.options, opts.options.length ? opts.options[0].value : "")
    const box = $("confirm")
    box.hidden = false
    if (!input.hidden) { input.focus(); input.select() }
    const done = (ok) => {
      box.hidden = true
      input.onkeydown = null
      resolve(!ok ? null : !input.hidden ? input.value.trim() : opts.options ? select.value : true)
    }
    input.onkeydown = (e) => { if (e.key === "Enter") done(true); if (e.key === "Escape") done(false) }
    box.onclick = (e) => {
      const c = e.target.dataset && e.target.dataset.choice
      if (!c && e.target !== box) return
      done(c === "yes")
    }
  })
}
async function guarded(fn) {
  try { return await fn() } catch (e) { toast(e.message) }
}

// ---- tooltips: any element with data-tip, shown after a short hover

let tipTimer = 0
let tipFor = null
document.addEventListener("mouseover", (e) => {
  const t = e.target.closest && e.target.closest("[data-tip]")
  if (t === tipFor) return
  hideTip()
  if (!t) return
  tipFor = t
  tipTimer = setTimeout(() => showTip(t), 450)
})
document.addEventListener("mousedown", hideTip)
document.addEventListener("scroll", hideTip, true)
function showTip(t) {
  const tip = $("tooltip")
  tip.textContent = t.dataset.tip
  tip.hidden = false
  const r = t.getBoundingClientRect()
  const w = tip.offsetWidth, h = tip.offsetHeight
  let x = r.left + Math.min(r.width / 2, 120) - 20
  let y = r.bottom + 8
  if (y + h > innerHeight - 8) y = r.top - h - 8
  x = Math.max(8, Math.min(x, innerWidth - w - 8))
  tip.style.left = x + "px"
  tip.style.top = y + "px"
  requestAnimationFrame(() => tip.classList.add("on"))
}
function hideTip() {
  clearTimeout(tipTimer)
  tipFor = null
  const tip = $("tooltip")
  tip.classList.remove("on")
  tip.hidden = true
}

// ---- tabs

const PAGES = ["play", "specii", "saves", "graphics", "triple", "vr", "enhancements", "mods", "wheel", "settings", "report", "updates"]
$("tabs").onclick = (e) => {
  const b = e.target.closest("button")
  if (!b) return
  for (const t of $("tabs").children) t.classList.toggle("on", t === b)
  for (const p of PAGES) $("page-" + p).hidden = p !== b.dataset.tab
  if (b.dataset.tab === "saves") loadSaves()
  else if (b.dataset.tab === "specii") loadSpecII()
  else if (b.dataset.tab === "report") loadReport()
  else if (b.dataset.tab === "wheel") { refresh(); wheelTab(true) }
  else refresh()
  if (b.dataset.tab === "enhancements") { gt2Status(""); loadGt2() }
  if (b.dataset.tab === "mods") { if (!modsBusy) modsSay(""); loadMods() }
  if (b.dataset.tab !== "wheel") wheelTab(false)
}

// ---- drawing

function fill(select, items, value) {
  select.replaceChildren()
  for (const it of items) {
    const o = el("option", "", it.name)
    o.value = String(it.value)
    select.append(o)
  }
  select.value = String(value)
  if (select.selectedIndex < 0 && select.options.length) select.selectedIndex = select.options.length - 1
}
const fpsName = (f) => f ? f + " fps" : "Unlimited"
const res = (r) => r.replace("x", " × ")

function render() {
  const s = state, set = s.settings, o = s.options, c = s.checks
  $("version").textContent = "Version " + s.version + " · native PC port"

  const chips = $("chips")
  chips.replaceChildren()
  const chip = (cls, text, tip) => { const ch = el("span", "chip " + cls); ch.append(el("span", "dot"), text); if (tip) ch.dataset.tip = tip; chips.append(ch) }
  chip(c.exe ? "ok" : "bad", c.exe ? "gt4pc.exe" : "gt4pc.exe missing", "The PC port of the game, in this install.")
  chip(c.disc ? "ok" : "bad", c.disc ? "Disc image" : "No disc image", "Your own Gran Turismo 4 disc as an .iso: the game reads its data from it.")
  chip(c.save ? "ok" : "warn", c.save ? "Save data" : "No save yet", "Your GT4 save on the memory card (made the first time you play).")
  chip(c.running ? "warn" : "ok", c.running ? "Game running" : "Not running")

  // play page
  $("disc-name").textContent = c.discName || "None picked"
  $("disc-name").classList.toggle("missing", !c.disc)
  $("disc-note").textContent = c.discName && !c.disc ? "That disc image isn't there any more: choose it again." : ""
  $("disc-pick").disabled = c.running

  $("summary").replaceChildren()
  const line = (label, value) => { const d = el("div"); d.append(label + ": "); d.append(el("b", "", value)); $("summary").append(d) }
  line("Display", set.fullscreen ? "Fullscreen" : `${res(set.resolution)} window`)
  line("Aspect", (o.aspects.find((a) => a.value === set.aspect) || { name: "Fill the screen" }).name)
  line("Internal resolution", (o.renderScale.find((r) => r.value === set.renderScale) || { name: set.renderScale + "x" }).name)
  const free = set.physicsHz > 60 // races run uncapped then, and the high frame rate option is off (gt4_race_free)
  line("Frame rate", `${fpsName(set.maxFps)}, VSync ${set.vsync ? "on" : "off"}${free ? ", uncapped races" : set.frameInterpolation ? ", high frame rate races" : ""}`)
  line("Physics", set.physicsHz === 60 ? "60 Hz (PS2)" : `${set.physicsHz} Hz`)
  line("Sharp UI", set.sharpUi ? "On" : "Off")
  line("Ultracam", set.chaseCamera ? "On" : "Off")
  line("Race gauge", (o.raceGauges.find((g) => g.value === set.raceGauge) || o.raceGauges[0]).name)

  const cl = $("checklist")
  cl.replaceChildren()
  const item = (ok, text) => { const d = el("div", "check-item " + (ok ? "ok" : "bad")); d.append(el("span", "dot"), text); cl.append(d) }
  item(c.exe, c.exe ? "gt4pc.exe found" : "gt4pc.exe is missing from this install")
  item(c.disc, c.disc ? `Disc image: ${c.discName}` : "Choose your Gran Turismo 4 disc image")
  $("launch").disabled = !c.exe || !c.disc || c.running
  $("launch").textContent = c.running ? "Running" : "Play"

  // graphics page
  const names = { original: "Original (1×)", original_hd: "Original HD", enhanced: "Enhanced" }
  const choices = o.profiles.map(p => ({ value: p.profile, name: names[p.profile] }))
  const match = o.profiles.find(p => Object.entries(p).every(([key, value]) => set[key] === value))
  if (!match) choices.unshift({ value: "", name: "Custom" })
  fill($("profile"), choices, match?.profile ?? "")
  fill($("resolution"), o.resolutions.map((r) => ({ value: r, name: res(r) })), set.resolution)
  $("resolution").disabled = set.fullscreen
  for (const b of $("display").children) b.classList.toggle("on", (b.dataset.full === "1") === set.fullscreen)
  fill($("aspect"), o.aspects, set.aspect)
  fill($("renderScale"), o.renderScale, set.renderScale)
  fill($("carDetail"), o.carDetails, set.carDetail)
  fill($("maxFps"), o.fps.map((f) => ({ value: f, name: fpsName(f) })), o.fps.includes(set.maxFps) ? set.maxFps : 0)
  const hzName = (h) => h === 60 ? "60 Hz (PS2)" : h + " Hz"
  const hz = o.physicsHz.includes(set.physicsHz) ? o.physicsHz : [...o.physicsHz, set.physicsHz].sort((x, y) => x - y) // a rate set by hand
  fill($("physicsHz"), hz.map((h) => ({ value: h, name: hzName(h) })), set.physicsHz)
  fill($("gridCars"), o.gridCars.map((n) => ({ value: n, name: n === 6 ? "6 cars (GT4's own)" : n + " cars" })), set.gridCars)
  const laps = o.lapMultipliers.includes(set.lapMultiplier) ? o.lapMultipliers : [...o.lapMultipliers, set.lapMultiplier].sort((x, y) => x - y) // one set by hand
  fill($("lapMultiplier"), laps.map((m) => ({ value: m, name: m === 1 ? "1x (GT4's own laps)" : m + "x" })), set.lapMultiplier)
  fill($("startType"), o.startTypes, set.startType)
  fill($("drivingAids"), o.drivingAids, set.drivingAids)
  if (!o.fps.includes(set.maxFps)) { const x = el("option", "", fpsName(set.maxFps)); x.value = String(set.maxFps); $("maxFps").append(x); $("maxFps").value = String(set.maxFps) }
  for (const k of ["vsync", "frameInterpolation", "clarity", "texturePacks", "deflicker", "sharpUi", "clearSound", "triggerEffects", "lookCamera", "showroomRotate", "gt3Camera", "chaseCamera", "skipMissionWait", "ultrawide", "ffbInvert", "tonemap", "hdr", "ssLighting", "ssShadows", "rtShadows", "oldRenderer", "game32", "telemetry", "discordStatus"]) $(k).classList.toggle("on", !!set[k])
  fill($("telemetryFormat"), [{ value: "fm7", name: "Forza Motorsport 7" }, { value: "horizon", name: "Forza Horizon 4 / 5" }], set.telemetryFormat)
  if (document.activeElement !== $("telemetryTarget")) $("telemetryTarget").value = set.telemetryTarget
  for (const id of ["telemetryFormat-field", "telemetryTarget-field"]) $(id).classList.toggle("off", !set.telemetry)
  for (const e of document.querySelectorAll(".sslight-only")) e.classList.toggle("off", !set.ssLighting || set.oldRenderer)
  for (const e of document.querySelectorAll(".new-renderer-only")) e.classList.toggle("off", set.oldRenderer)
  $("game32-row").hidden = !state.checks.has32 // only an install with both builds
  document.body.classList.toggle("linux", state.platform === "linux")
  if (document.activeElement !== $("ssLightingStrength")) $("ssLightingStrength").value = set.ssLightingStrength
  $("ssLightingStrength-v").textContent = set.ssLightingStrength.toFixed(2).replace(/0$/, "")
  if (document.activeElement !== $("paintCoat")) $("paintCoat").value = set.paintCoat
  $("paintCoat-v").textContent = set.paintCoat ? Math.round(set.paintCoat * 100) + "%" : "Off (GT4's)"
  for (const e of document.querySelectorAll(".hdr-only")) e.classList.toggle("off", !set.hdr)
  for (const e of document.querySelectorAll(".colour-only")) e.classList.toggle("off", !set.tonemap && !set.hdr)
  for (const k of ["vibrance", "wideGamut"]) {
    if (document.activeElement !== $(k)) $(k).value = set[k]
    $(k + "-v").textContent = set[k] ? Math.round(set[k] * 100) + "%" : "Off"
  }
  const gt7 = Math.abs(set.vibrance - 0.3) < 0.01 && Math.abs(set.wideGamut - 0.6) < 0.01
  $("gt7look-v").textContent = gt7 ? "On: GT7-like vibrance and gamut" : "Custom"
  $("gt7look").disabled = gt7
  if (document.activeElement !== $("hdrHighlights")) $("hdrHighlights").value = set.hdrHighlights
  $("hdrHighlights-v").textContent = set.hdrHighlights ? `${set.hdrHighlights}x white` : "Off"
  if (document.activeElement !== $("hdrPaperWhite")) $("hdrPaperWhite").value = set.hdrPaperWhite
  $("hdrPaperWhite-v").textContent = `${set.hdrPaperWhite} nits`
  const peaks = [0, 400, 600, 800, 1000, 1400, 2000, 4000]
  if (!peaks.includes(set.hdrPeak)) peaks.push(set.hdrPeak)
  if (document.activeElement !== $("hdrPeak")) fill($("hdrPeak"), peaks.sort((x, y) => x - y).map((p) => ({ value: p, name: p ? p + " nits" : "Auto (as the system reports)" })), set.hdrPeak)
  $("frameInterpolation").disabled = free
  if (free) $("frameInterpolation").classList.remove("on")
  $("hfr-sub").textContent = free ? `Off: races run uncapped at ${set.physicsHz} Hz physics` : "Pictures between the game's steps"

  renderWheel()

  // enhancements page
  const custom = set.stickDeadzoneLeft >= 0 || set.stickDeadzoneRight >= 0 // (one left at auto by hand: shown at the start size)
  $("stickDeadzones").classList.toggle("on", custom)
  $("stickDeadzones-sub").textContent = custom ? "Set below, in percent of the stick's travel" : "Off: the usual size for your controller"
  for (const k of ["stickDeadzoneLeft", "stickDeadzoneRight"]) {
    const v = set[k] >= 0 ? set[k] : stickDeadzoneStart
    $(k).disabled = !custom
    $(k).closest("label").hidden = !custom
    if (document.activeElement !== $(k)) $(k).value = v
    $(k + "-v").textContent = set[k] >= 0 ? v + " %" : "auto"
  }
  const gauges = $("raceGauge")
  if (gauges.children.length !== o.raceGauges.length)
    gauges.replaceChildren(...o.raceGauges.map((g) => {
      const b = el("button", "gauge"), img = el("img")
      b.dataset.value = g.value
      b.setAttribute("role", "radio")
      img.src = `gauge_${g.value}.jpg`
      img.alt = ""
      b.append(img, el("span", "gauge-name", g.name), el("span", "gauge-about", g.about))
      return b
    }))
  for (const b of gauges.children) {
    const on = b.dataset.value === set.raceGauge
    b.classList.toggle("on", on)
    b.setAttribute("aria-checked", String(on))
  }

  // settings page
  const kv = (box, rows) => { box.replaceChildren(); for (const [k, v] of rows) box.append(el("div", "k", k), el("div", "v", v)) }
  kv($("memcard"), [["Card", c.card], ["Folder", s.paths.memcard], ["GT4 save", c.save ? "Yes" : "Not yet"]])
  kv($("folders"), [["Install", s.paths.root], ["Game", s.paths.game], ["Settings", s.paths.settings]])

  // triple screens and VR pages (triple.js)
  if (typeof tripleRender === "function") tripleRender()
}

function renderUpdate() {
  const u = update
  $("v-installed").textContent = (u && u.installed) || (state && state.version) || "-"
  $("v-latest").textContent = (u && u.latest) || "-"
  $("update-badge").hidden = !(u && u.available)
  const us = $("update-state")
  if (!u || !u.latest) { us.textContent = ""; us.className = "update-state" }
  else if (u.available) {
    // Linux: no patch to install from here (it is the Windows install's), the release page has the Linux package
    us.textContent = state && state.platform === "linux" ? `Version ${u.latest} is available: download GT4-ReGPU-Linux from the release page and unpack it over this folder.` : `Version ${u.latest} is available.`
    us.className = "update-state new"
  }
  else { us.textContent = "You're on the latest version."; us.className = "update-state ok" }
  $("update-apply").disabled = !(u && u.available && u.hasPatch) || (state && state.checks.running)
  $("update-apply").textContent = u && u.patchBytes ? `Download & install (${size(u.patchBytes)})` : "Download & install"
  $("notes-title").textContent = u && u.name ? u.name : "Release notes"
  if (!u) return // still asking GitHub (or it failed: checkUpdates says so)
  const n = $("notes")
  n.replaceChildren()
  if (u.notes) n.append(...markdown(u.notes))
  else n.append(el("div", "empty", "No notes for this release."))
}

// A small Markdown subset (what the release notes use): headings, bullet lists, **bold**, `code`, paragraphs.
function markdown(text) {
  const out = []
  let list = null
  const inline = (s, into) => {
    for (const part of s.split(/(\*\*[^*]+\*\*|`[^`]+`)/)) {
      if (part.startsWith("**") && part.endsWith("**")) into.append(el("b", "", part.slice(2, -2)))
      else if (part.startsWith("`") && part.endsWith("`")) into.append(el("code", "", part.slice(1, -1)))
      else if (part) into.append(part.replace(/\[([^\]]+)\]\([^)]+\)/g, "$1"))
    }
    return into
  }
  for (const raw of text.replace(/\r/g, "").split("\n")) {
    const line = raw.trim()
    if (/^[-*] /.test(line)) {
      if (!list) { list = el("ul"); out.push(list) }
      list.append(inline(line.slice(2), el("li")))
      continue
    }
    list = null
    if (!line || line.startsWith("🤖")) continue
    const h = line.match(/^#+\s*(.*)$/)
    out.push(h ? inline(h[1], el("h3")) : inline(line, el("p")))
  }
  return out
}

// ---- settings changes

let saveTimer = 0
const stickDeadzoneStart = 15 // where the sliders start when the custom deadzones are turned on
function change(patch) {
  Object.assign(state.settings, patch)
  render()
  clearTimeout(saveTimer)
  // (saveTimer stays set until the save is answered: the 5 s refresh leaves the settings alone meanwhile, or it
  // put the old value back, as the FM2 launcher found on Linux)
  saveTimer = setTimeout(() => guarded(async () => { try { state = await call("save", state.settings); render() } finally { saveTimer = 0 } }), 250)
}
$("profile").onchange = (e) => {
  const preset = state.options.profiles.find(p => p.profile === e.target.value)
  if (preset) change(preset)
}
$("resolution").onchange = (e) => change({ resolution: e.target.value })
$("aspect").onchange = (e) => change({ aspect: e.target.value })
$("renderScale").onchange = (e) => change({ renderScale: +e.target.value })
$("carDetail").onchange = (e) => change({ carDetail: e.target.value })
$("maxFps").onchange = (e) => change({ maxFps: +e.target.value })
$("physicsHz").onchange = (e) => change({ physicsHz: +e.target.value })
$("raceGauge").onclick = (e) => { const b = e.target.closest("button"); if (b) change({ raceGauge: b.dataset.value }) }
$("gridCars").onchange = (e) => change({ gridCars: +e.target.value })
$("lapMultiplier").onchange = (e) => change({ lapMultiplier: +e.target.value })
$("startType").onchange = (e) => change({ startType: e.target.value })
$("drivingAids").onchange = (e) => change({ drivingAids: e.target.value })
$("stickDeadzones").onclick = () => {
  const s = state.settings, v = s.stickDeadzoneLeft >= 0 || s.stickDeadzoneRight >= 0 ? -1 : stickDeadzoneStart
  change({ stickDeadzoneLeft: v, stickDeadzoneRight: v })
}
for (const k of ["stickDeadzoneLeft", "stickDeadzoneRight"]) $(k).oninput = (e) => change({ [k]: +e.target.value })
$("display").onclick = (e) => { const b = e.target.closest("button"); if (b) change({ fullscreen: b.dataset.full === "1" }) }
for (const k of ["vsync", "frameInterpolation", "clarity", "texturePacks", "deflicker", "sharpUi", "clearSound", "triggerEffects", "lookCamera", "showroomRotate", "gt3Camera", "chaseCamera", "skipMissionWait", "ultrawide", "ffbInvert", "tonemap", "hdr", "ssLighting", "ssShadows", "rtShadows", "oldRenderer", "game32", "telemetry", "discordStatus"]) $(k).onclick = () => change({ [k]: !state.settings[k] })
$("telemetryFormat").onchange = (e) => change({ telemetryFormat: e.target.value })
$("telemetryTarget").onchange = (e) => change({ telemetryTarget: e.target.value })
$("ssLightingStrength").oninput = (e) => change({ ssLightingStrength: +e.target.value })
$("paintCoat").oninput = (e) => change({ paintCoat: +e.target.value })
$("hdrHighlights").oninput = (e) => change({ hdrHighlights: +e.target.value })
$("hdrPaperWhite").oninput = (e) => change({ hdrPaperWhite: +e.target.value })
$("vibrance").oninput = (e) => change({ vibrance: +e.target.value })
$("wideGamut").oninput = (e) => change({ wideGamut: +e.target.value })
$("gt7look").onclick = () => change({ vibrance: 0.3, wideGamut: 0.6 })
$("hdrPeak").onchange = (e) => change({ hdrPeak: +e.target.value })

// ---- wheel page

let wheels = null // the devices gt4pc --wheel-watch sees (wheelmap.js)
function renderWheel() {
  if (!state) return // the first state is still on its way (render() draws this page again then)
  const set = state.settings
  const devs = (wheels && wheels.devices) || []
  const items = [{ value: "auto", name: "Auto (the first wheel)" }, { value: "off", name: "Off (no wheel)" }]
  for (const d of devs) items.push({ value: d.name, name: d.name + (d.forceFeedback ? "" : " (no force feedback)") })
  if (!items.some((i) => i.value === set.wheel)) items.push({ value: set.wheel, name: set.wheel })
  fill($("wheel"), items, set.wheel)
  // as the game picks (src/host/wheel.cpp Open): a wheel with force feedback, any wheel, anything with force feedback
  const auto = devs.find((d) => d.wheel && d.forceFeedback) || devs.find((d) => d.wheel) || devs.find((d) => d.forceFeedback)
  $("wheel-note").textContent = !wheels ? "Looking for wheels…"
    : set.wheel === "off" ? "Off: the game sees no wheel."
    : !devs.length ? "No wheel or game controller found. Plug the wheel in: this page picks it up within a couple of seconds."
    : set.wheel === "auto" ? (auto ? `Uses ${auto.name}.` : "None of the controllers found is a wheel.")
    : devs.some((d) => d.name.toLowerCase().includes(set.wheel.toLowerCase())) ? `Uses ${set.wheel}.` : `${set.wheel} isn't plugged in.`
  const sliders = { wheelRotation: (v) => v + "°", wheelDeadzone: (v) => v + " %", ffbGain: (v) => v + " %", ffbConstant: (v) => v + " %", ffbDamper: (v) => v + " %", ffbSpring: (v) => v + " %" }
  for (const [k, fmt] of Object.entries(sliders)) {
    if (document.activeElement !== $(k)) $(k).value = set[k]
    $(k + "-v").textContent = fmt(set[k])
  }
  if (typeof wmRender === "function") wmRender()
}
$("wheel").onchange = (e) => change({ wheel: e.target.value })
for (const k of ["wheelRotation", "wheelDeadzone", "ffbGain", "ffbConstant", "ffbDamper", "ffbSpring"]) $(k).oninput = (e) => change({ [k]: +e.target.value })

// ---- actions

$("launch").onclick = () => guarded(async () => {
  const status = $("status")
  $("launch").disabled = true
  status.className = "status"
  status.textContent = "Starting…"
  try {
    clearTimeout(saveTimer); saveTimer = 0
    await call("launch", { settings: state.settings })
    status.className = "status done"
    status.textContent = "Game started."
    setTimeout(refresh, 2500)
  } catch (e) {
    status.className = "status error"
    status.textContent = e.message
    $("launch").disabled = false
  }
})
$("disc-pick").onclick = () => guarded(async () => {
  const had = state.settings.disc
  state = await call("disc.pick")
  render()
  if (state.settings.disc && state.settings.disc !== had) toast("Disc image set.", true)
})
for (const b of document.querySelectorAll("[data-open]")) b.onclick = () => guarded(() => call("open", b.dataset.open))
$("open-log").onclick = () => guarded(() => call("log"))

// ---- report a bug

async function loadReport() {
  const r = await call("report.preview")
  const s = r.system
  $("bug-system").textContent = "Also sent: " + ["the game version", s.os, s.gpu, s.driver && "driver " + s.driver].filter(Boolean).join(", ") + "."
  const log = r.log
  // the end matters most (where it went wrong); the whole log (up to 4 MB) is sent
  $("log-preview").textContent = log ? (log.length > 60000 ? "…\n" + log.slice(-60000) : log) : "No gt4.log yet: it's written when the game runs."
  if (log) $("log-preview").scrollTop = $("log-preview").scrollHeight
}
$("bug-log").onclick = () => $("bug-log").classList.toggle("on")
$("bug-send").onclick = () => guarded(async () => {
  $("bug-send").disabled = true
  $("bug-status").className = "status"
  $("bug-status").textContent = "Sending…"
  try {
    const id = await call("report.send", { title: $("bug-title").value, description: $("bug-text").value, contact: $("bug-contact").value, withLog: $("bug-log").classList.contains("on") })
    $("bug-title").value = $("bug-text").value = ""
    $("bug-status").className = "status done"
    $("bug-status").textContent = `Sent: report ${id}. Thanks!`
    toast("Report sent. Thanks!", true)
  } catch (e) {
    $("bug-status").textContent = ""
    throw e
  } finally {
    $("bug-send").disabled = false
  }
})

async function checkUpdates(quiet) {
  try {
    update = await call("update.check")
    renderUpdate()
  } catch (e) {
    const none = e.message.startsWith("No releases")
    if (!quiet) toast(none ? e.message : "Couldn't reach GitHub: " + e.message)
    $("notes").replaceChildren(el("div", "empty", none ? e.message : "Couldn't reach GitHub. Check your connection and try again."))
  }
}
$("update-check").onclick = () => checkUpdates(false)
$("update-page").onclick = () => guarded(() => call("url", (update && update.page) || "https://github.com/zer0ducksgiven/Gran-Turismo-4-ReGPU/releases"))
$("update-apply").onclick = () => guarded(async () => {
  if (!await confirmBox(`Install ${update.latest}?`, "The patch is downloaded from GitHub and installed over this install. Your save, disc image and settings are kept.", "Install")) return
  $("update-apply").disabled = true
  $("update-check").disabled = true
  $("progress").classList.add("on")
  $("update-status").className = "status"
  try {
    const r = await call("update.apply")
    update = r.update
    state = r.state
    render()
    renderUpdate()
    $("update-status").className = "status done"
    $("update-status").textContent = `Installed ${r.files} file${r.files === 1 ? "" : "s"}.`
    if (r.launcherChanged && await confirmBox("Restart the launcher?", "The update includes a new launcher. Restart it now to use the new version.", "Restart")) await call("restart")
  } catch (e) {
    $("update-status").className = "status error"
    $("update-status").textContent = e.message
    renderUpdate()
  } finally {
    $("update-check").disabled = false
    $("progress").classList.remove("on")
  }
})
function onProgress(d) {
  $("progress").querySelector(".bar").style.width = Math.round(d.p * 100) + "%"
  $("update-status").textContent = d.text
}

async function refresh() {
  await guarded(async () => { state = await call("state"); render(); renderUpdate() })
}


// ---- mods: files in place of the disc's (Mods.cs; docs/MODS.md)

let mods = null
let modsBusy = false
async function loadMods() {
  await guarded(async () => {
    const now = await call("mods.state")
    if (modsBusy || JSON.stringify(now) === JSON.stringify(mods)) return // (the tab asks again every few seconds)
    mods = now
    renderMods()
  })
}
// How the last install went (kind: "done", "error"), until the next one or another tab.
let modsSaid = ["", ""]
function modsSay(text, kind) {
  modsSaid = [text, kind || ""]
  if (mods) modsStatus()
}
function modsStatus() {
  const [text, kind] = modsSaid[0] ? modsSaid
    : mods.running ? ["The game is running: close it to add, switch or remove mods.", ""]
    : mods.disc ? ["", ""] : ["Pick your disc image on the Play page first: its list of files tells where a mod's files go.", ""]
  $("mods-status").textContent = text
  $("mods-status").className = "status " + kind
}
function renderMods() {
  const list = $("mod-list"), stop = modsBusy || mods.running
  list.replaceChildren()
  if (!mods.mods.length) list.append(el("div", "empty", "No mods installed. Add zip or files… installs one."))
  for (const m of mods.mods) {
    const it = el("div", "item" + (m.on ? "" : " off"))
    const main = el("div", "main")
    const title = el("div", "title", m.title)
    const facts = [m.author && "by " + m.author, m.version && "version " + m.version, (m.files || !m.adds.length) && `${m.files} file${m.files === 1 ? "" : "s"}`, size(m.bytes)].filter(Boolean).join(" · ")
    main.append(title, el("div", "meta", facts))
    if (m.about) main.append(el("div", "meta", m.about))
    if (m.adds.length) main.append(el("div", "meta", "Adds " + m.adds.map((a) => ({ car: "the car ", maker: "the maker ", rim: "the rim " })[a.kind] + a.name).join(", ") + "."))
    if (m.beaten) main.append(el("div", "meta", `${m.beaten === m.files ? "Not used" : `${m.beaten} of its files not used`}: ${m.by} changes the same ${m.beaten === 1 ? "file" : "files"}.`))
    const sw = el("button", "switch" + (m.on ? " on" : ""))
    sw.setAttribute("role", "switch")
    sw.setAttribute("aria-checked", m.on)
    sw.setAttribute("aria-label", m.title)
    sw.dataset.tip = m.on ? "On. Switch it off to play without it; its files are kept." : "Off. Switch it on to use it from the next start."
    sw.disabled = stop
    sw.onclick = () => guarded(async () => { mods = await call("mods.set", { name: m.name, on: !m.on }); renderMods() })
    const del = el("button", "ghost small danger", "Remove")
    del.disabled = stop
    del.onclick = () => guarded(async () => {
      if (!await confirmBox(`Remove ${m.title}?`, m.adds.some((a) => a.kind === "car") ? "Its files are deleted from the mods folder, and its cars leave the game. One that is in your garage stays there, with the looks of one of GT4's own cars until you install the mod again." : "Its files are deleted from the mods folder, and GT4's own come back. To use it again, install it again.", "Remove")) return
      mods = await call("mods.remove", { name: m.name })
      renderMods()
      toast(`${m.title} removed.`, true)
    })
    it.append(main, sw, del)
    list.append(it)
  }
  $("mods-loose").hidden = !mods.loose
  $("mods-loose").textContent = mods.loose ? `${mods.loose} file${mods.loose === 1 ? " was" : "s were"} put straight into the mods folder by hand. GT4 uses ${mods.loose === 1 ? "it" : "them"} before any mod's; Open folder to take ${mods.loose === 1 ? "it" : "them"} out.` : ""
  for (const id of ["mods-files", "mods-folder"]) $(id).disabled = stop || !mods.disc
  modsStatus()
}
async function addMod(folder) {
  if (modsBusy || !mods) return
  modsBusy = true
  modsSaid = ["Installing…", ""]
  renderMods()
  try {
    let r = await call("mods.add", { folder })
    while (r && r.ask) {
      const q = r.ask
      let value = null
      if (q.kind === "place") value = await askBox(`Which ${q.name}?`, `GT4 has ${q.places.length} files named ${q.name}. Pick the one ${q.source ? q.source + "'s" : "yours"} takes the place of; the mod's page or read-me should say. Its other files go to the same folder where they can.`, "Use this one", { options: q.places.map((x) => ({ value: x, name: x })) })
      else if (q.kind === "name") value = await askBox("Name this mod", "These files are installed together as one mod. What is it called?", "Install", { input: q.name })
      else if (await confirmBox(`Replace ${q.name}?`, "A mod with this name is already installed. Its files are replaced by the new ones.", "Replace")) value = "yes"
      if (!value) { await call("mods.cancel"); r = null; break }
      r = await call("mods.answer", { kind: q.kind, file: q.file, value })
    }
    if (r) {
      const left = r.leftCount ? ` Left out, not files of GT4's: ${r.left.join(", ")}${r.leftCount > r.left.length ? ` and ${r.leftCount - r.left.length} more` : ""}.` : ""
      modsSaid = [`Installed ${r.installed.join(", ")}. Used from the next start.${left}${(r.warnings || []).map((w) => " " + w).join("")}`, "done"]
    } else modsSaid = ["", ""]
  } catch (e) { modsSaid = [e.message, "error"] }
  try { mods = await call("mods.state") } catch { }
  modsBusy = false
  renderMods()
}
$("mods-files").onclick = () => addMod(false)
$("mods-folder").onclick = () => addMod(true)
$("mods-guide").onclick = $("mods-make").onclick = (e) => guarded(() => call("url", e.currentTarget.dataset.url))

// ---- saves: the memory cards, one folder each in memcard; backups, imports and exports (Saves.cs)

let saves = null
let cardSel = null
async function loadSaves() {
  await guarded(async () => { saves = await call("saves.list"); state = await call("state"); render(); renderSaves() })
}
function selectedCard() { return saves && saves.cards.find((x) => x.name === cardSel) }
function specCard(x) { return !(state && state.platform === "linux") && (x.specii || (x.speciiActive && !x.active)) && !x.gt4 } // (no Spec II on Linux)
const CHEATS = { "cheat-money": "money", "cheat-licenses": "licenses", "cheat-arcade": "arcade" }
function cheatsOn(x) { return !!x.cheats && Object.values(CHEATS).some((k) => x.cheats[k]) }
function when(d) { return d ? new Date(d).toLocaleString() : "never" }
// the "Playing" badge: which game plays the card
function playing(badge, x) {
  badge.hidden = !(x && (x.active || x.speciiActive))
  if (x) badge.textContent = x.active && x.speciiActive ? "Playing in both" : x.active ? "Playing" : "Playing in Spec II"
}

function renderSaves() {
  const cs = saves.cards, running = saves.running
  if (!cs.some((x) => x.name === cardSel)) cardSel = (cs.find((x) => x.active) || cs[0] || {}).name || null
  const list = $("card-list")
  list.replaceChildren()
  for (const x of cs) {
    const it = el("button", "item pick" + (x.name === cardSel ? " on" : ""))
    const main = el("div", "main")
    const title = el("div", "title", x.name)
    if (x.specii || x.speciiActive) title.append(el("span", "badge-spec", "Spec II"))
    if (x.active) title.append(el("span", "badge-on", x.speciiActive ? "Playing in both" : "Playing"))
    else if (x.speciiActive) title.append(el("span", "badge-on", "Playing in Spec II"))
    if (cheatsOn(x)) title.append(el("span", "badge-spec", "Cheats"))
    const others = x.saves.length - (x.gt4 ? 1 : 0) - (x.specii ? 1 : 0)
    const what = [x.gt4 && "GT4 save", x.specii && "Spec II save", others > 0 && `${others} other save${others === 1 ? "" : "s"}`].filter(Boolean).join(", ") || "Empty"
    main.append(title, el("div", "meta", `${what} · ${x.bytes ? size(x.bytes) : "0 KB"} · ${x.lastSaved ? "saved " + new Date(x.lastSaved).toLocaleDateString() : "never saved"}`))
    it.append(main)
    it.onclick = () => {
      cardSel = x.name
      renderSaves()
      const later = running ? " the next time the game starts" : ""
      // a Spec II card (a Spec II save and no GT4 one) is picked for Spec II, any other for GT4
      if (specCard(x)) { if (!x.speciiActive) savesCall("saves.useSpecII", { name: x.name }, `Spec II plays the ${x.name} card${later}.`) }
      else if (!x.active) savesCall("saves.use", { name: x.name }, `Playing the ${x.name} card${later}.`)
    }
    list.append(it)
  }

  const x = selectedCard()
  $("card-title").textContent = x ? x.name : "Card"
  for (const id of ["card-active", "card-modal-active"]) playing($(id), x)
  $("card-spec").hidden = !(x && (x.specii || x.speciiActive))
  const info = $("card-info")
  info.replaceChildren()
  if (x) {
    const rows = [["GT4 save", x.gt4 ? "Yes" : "None yet"]]
    if (x.specii || x.speciiActive) rows.push(["Spec II save", x.specii ? "Yes" : "None yet"])
    rows.push(["Last saved", when(x.lastSaved)], ["Size", x.bytes ? size(x.bytes) : "Empty"])
    if (x.saves.length) rows.push(["On the card", x.saves.join(", ")])
    for (const [k, v] of rows) info.append(el("div", "k", k), el("div", "v", v))
  }
  for (const id of ["card-manage", "card-open"]) $(id).disabled = !x
  $("card-delete").disabled = !x || running
  for (const id of ["card-import", "card-import-folder"]) $(id).disabled = running
  $("card-status").textContent = running ? "The game is running: close it to change, delete or restore cards. A card picked now is played next time." : ""

  for (const id in CHEATS) {
    const on = !!(x && x.cheats && x.cheats[CHEATS[id]])
    $(id).classList.toggle("on", on)
    $(id).setAttribute("aria-checked", on)
    $(id).disabled = !x
  }

  $("card-modal-title").textContent = x ? x.name : "Card"
  for (const id of ["card-backup", "card-export"]) $(id).disabled = !x || !x.bytes
  for (const id of ["card-duplicate", "card-rename"]) $(id).disabled = !x || running
  $("card-use-gt4").disabled = !x || x.active
  $("card-use-specii").hidden = !saves.speciiInstalled
  $("card-use-specii").disabled = !x || x.speciiActive
  $("card-export-psu").disabled = !x || !x.gt4
  $("card-copy").disabled = !x || !x.gt4 || running || cs.length < 2
  $("card-modal-status").textContent = running ? "The game is running: close it to duplicate, rename or copy saves." : ""

  const bl = $("card-backups")
  bl.replaceChildren()
  if (!saves.backups.length) bl.append(el("div", "empty", "No backups yet. Manage… › Back up now makes one; deleting a card or restoring over it makes one too."))
  for (const b of saves.backups) {
    const it = el("div", "item")
    const main = el("div", "main")
    main.append(el("div", "title", b.card + (b.tag ? ` (${b.tag})` : "")), el("div", "meta", `${when(b.made)} · ${size(b.bytes)}`))
    const restore = el("button", "ghost small", "Restore")
    restore.dataset.tip = "Puts this backup back as the card it came from. That card's current contents are backed up first."
    restore.disabled = running
    restore.onclick = () => guarded(async () => {
      if (!await confirmBox(`Restore ${b.card}?`, `The ${b.card} card goes back to this backup from ${when(b.made)}. Its current contents are backed up first.`, "Restore")) return
      const r = await call("saves.restore", { file: b.file })
      saves = r.state; cardSel = r.name; renderSaves()
      toast(`${r.name} restored.`, true)
    })
    const del = el("button", "ghost small danger", "✕")
    del.dataset.tip = "Deletes this backup."
    del.onclick = () => guarded(async () => {
      if (!await confirmBox("Delete this backup?", `${b.card}, from ${when(b.made)}. It can't be undone.`, "Delete")) return
      saves = await call("saves.deleteBackup", { file: b.file }); renderSaves()
    })
    it.append(main, restore, del)
    bl.append(it)
  }
}
async function savesCall(cmd, args, done) {
  await guarded(async () => {
    const r = await call(cmd, args)
    if (r && r.cards) saves = r
    else if (r && r.state) { saves = r.state; if (r.name) cardSel = r.name }
    state = await call("state")
    render()
    renderSaves()
    const t = typeof done === "function" ? done(r) : done
    if (t) toast(t, true)
  })
}
for (const id in CHEATS) $(id).onclick = () => {
  const x = selectedCard(), key = CHEATS[id]
  if (!x) return
  return savesCall("saves.cheats", { name: x.name, cheats: { ...x.cheats, [key]: !(x.cheats && x.cheats[key]) } }, saves.running ? "Takes effect the next time the game starts." : "")
}
$("card-manage").onclick = () => { $("card-modal").hidden = false }
$("card-modal-close").onclick = () => { $("card-modal").hidden = true }
$("card-modal").onclick = (e) => { if (e.target === $("card-modal")) $("card-modal").hidden = true }
$("card-new").onclick = async () => {
  const name = await askBox("New memory card", "A name of up to 32 letters.", "Create", { input: "" })
  if (name) await savesCall("saves.create", { name }, `${name} made. Pick it in the list to play it.`)
}
$("card-use-gt4").onclick = () => savesCall("saves.use", { name: cardSel }, `GT4 plays the ${cardSel} card${saves.running ? " the next time it starts" : ""}.`)
$("card-use-specii").onclick = () => savesCall("saves.useSpecII", { name: cardSel }, `Spec II plays the ${cardSel} card${saves.running ? " the next time it starts" : ""}.`)
$("card-backup").onclick = () => savesCall("saves.backup", { name: cardSel }, `${cardSel} backed up.`)
$("card-duplicate").onclick = async () => {
  const newName = await askBox(`Duplicate ${cardSel}`, "The copy's name. It gets everything on the card.", "Duplicate", { input: cardSel.slice(0, 28) + " 2" })
  if (newName) await savesCall("saves.duplicate", { name: cardSel, newName }, `${newName} made.`)
}
$("card-rename").onclick = async () => {
  const newName = await askBox(`Rename ${cardSel}`, "The new name. The save on it keeps working.", "Rename", { input: cardSel })
  if (newName && newName !== cardSel) await savesCall("saves.rename", { name: cardSel, newName }, `Renamed to ${newName}.`)
}
$("card-export").onclick = () => guarded(async () => { if (await call("saves.export", { name: cardSel })) toast("Card exported.", true) })
$("card-export-psu").onclick = () => guarded(async () => { if (await call("saves.exportPsu", { name: cardSel })) toast("GT4 save exported.", true) })
$("card-copy").onclick = async () => {
  const others = saves.cards.filter((x) => x.name !== cardSel).map((x) => ({ value: x.name, name: x.name + (x.gt4 ? " (has a GT4 save: backed up, then replaced)" : "") }))
  const into = await askBox(`Copy ${cardSel}'s GT4 save`, "Onto which card? Its own GT4 save, if it has one, is backed up first and then replaced.", "Copy", { options: others })
  if (into) await savesCall("saves.copy", { from: cardSel, into }, `GT4 save copied to ${into}.`)
}
const imported = (r) => `Imported as ${r.name}. Pick it in the list to play it.`
$("card-import").onclick = () => savesCall("saves.import", {}, (r) => r ? imported(r) : null)
$("card-import-folder").onclick = () => savesCall("saves.importFolder", {}, (r) => r ? imported(r) : null)
$("card-open").onclick = () => guarded(() => call("saves.open", { name: cardSel }))
$("card-backups-open").onclick = () => guarded(() => call("saves.open", {}))
$("card-delete").onclick = async () => {
  if (!await confirmBox("Are you sure you want to delete this card?", `${cardSel}: everything on it is deleted. A backup is made first, so you can restore it from the Backups list.`, "Delete")) return
  await savesCall("saves.delete", { name: cardSel }, "Deleted (a backup was kept).")
}

// ---- the Enhancements page's sections

$("enh-nav").onclick = (e) => {
  const b = e.target.closest("button")
  if (!b) return
  for (const x of $("enh-nav").querySelectorAll("button")) x.classList.toggle("on", x === b)
  for (const x of document.querySelectorAll(".enh-body > section")) x.hidden = x.dataset.enh !== b.dataset.enh
}

// ---- the GT2 music pack, on the Enhancements page (Gt2Music.cs)

let gt2Busy = false
async function loadGt2() {
  await guarded(async () => renderGt2(await call("gt2.state")))
}
function renderGt2(m) {
  $("gt2-on").hidden = !m.installed
  $("gt2-disc").textContent = m.installed || m.incomplete ? m.disc : "Not installed"
  $("gt2-disc").classList.toggle("missing", !m.installed)
  $("gt2-pick").textContent = m.installed ? "Install again…" : "Choose and install…"
  $("gt2-remove").hidden = !m.installed && !m.incomplete
  if (m.incomplete) gt2Status("Some of the songs are missing from the music folder. Install them again.", "error")
}
function gt2Status(text, kind) {
  $("gt2-status").textContent = text
  $("gt2-status").className = "status" + (kind ? " " + kind : "")
}
async function gt2Task(cmd, doing, done) {
  if (gt2Busy) return
  gt2Busy = true
  for (const b of ["gt2-pick", "gt2-remove"]) $(b).disabled = true
  gt2Status(doing)
  try {
    const m = await call(cmd)
    gt2Status("")
    if (m) { renderGt2(m); gt2Status(done + (m.running ? " Restart the game to hear the change." : ""), "done") }
  } catch (e) {
    gt2Status(e.message, "error")
  } finally {
    gt2Busy = false
    for (const b of ["gt2-pick", "gt2-remove"]) $(b).disabled = false
  }
}
$("gt2-pick").onclick = () => gt2Task("gt2.install", "Choose your GT2 disc image…", "All nine GT2 songs are installed.")
$("gt2-remove").onclick = async () => {
  if (await confirmBox("Remove the GT2 music?", "GT4's menus go back to their own songs. You can install the GT2 songs again from your disc image at any time.", "Remove"))
    gt2Task("gt2.remove", "", "The GT2 songs are removed.")
}

// ---- Spec II: its own exe and disc image (SpecII.cs)

let spec = null
let specBusy = false // a disc check or download running: the page's buttons wait for it
let specMaking = false // a Spec II disc image being made: Stop shows
async function loadSpecII() {
  await guarded(async () => { spec = await call("specii.state"); state = await call("state"); render(); renderSpecII() })
}
function renderSpecII() {
  const p = spec
  if (!p) return
  const running = p.running || (state && state.checks.running)
  const mk = p.make || {}
  $("sp-disc-name").textContent = p.discName || "Not made yet"
  $("sp-disc-name").classList.toggle("missing", !p.disc)
  $("sp-disc-note").textContent = p.discChanged ? "That disc image was moved or changed since it was checked: make it again, or choose it again."
    : p.disc ? "Checked: Spec II 1.10." : "Already patched the beta with Spec II 1.10 yourself? Choose that image instead."
  // making it: shown until there's a checked image (and while one is being made)
  $("sp-make").hidden = p.disc && !mk.making
  $("sp-beta-name").textContent = mk.beta || "None picked"
  $("sp-beta-name").classList.toggle("missing", !mk.beta)
  $("sp-mod-name").textContent = mk.mod || "None picked"
  $("sp-mod-name").classList.toggle("missing", !mk.mod)
  $("sp-make-note").textContent = mk.output ? `Makes ${mk.output} (${size(p.discBytes)}), beside the beta disc image.`
    : "The new image goes beside the beta disc image and needs about 3.7 GB free there."
  for (const b of ["sp-disc-pick", "sp-beta-pick", "sp-mod-pick"]) $(b).disabled = specBusy || running
  $("sp-make-go").disabled = specBusy || running || !mk.beta || !mk.mod
  $("sp-stop").hidden = !(mk.making || specMaking)
  const cl = $("sp-checklist")
  cl.replaceChildren()
  const item = (ok, text) => { const d = el("div", "check-item " + (ok ? "ok" : "bad")); d.append(el("span", "dot"), text); cl.append(d) }
  item(p.disc, p.disc ? `Disc image: ${p.discName}` : "Choose your Spec II 1.10 disc image")
  // the game itself: Play sets it up (game: ready, copy, download or none)
  const canPlay = p.game !== "none"
  item(canPlay, p.game === "ready" ? "Spec II's game is set up"
    : p.game === "copy" ? "Spec II's game is set up when you press Play"
    : p.game === "download" ? `Spec II's game downloads when you press Play${p.downloadBytes ? ` (${size(p.downloadBytes)})` : ""}`
    : !p.releaseKnown ? "Couldn't reach GitHub for Spec II's game: check your connection (tried again every minute)"
    : "Spec II's game isn't in a release yet")
  $("sp-launch").disabled = !canPlay || !p.disc || running || specBusy
  $("sp-launch").textContent = running ? "Running" : "Play Spec II"
  // "Spec II started." stays while it runs; a launch error stays until the next try
  if (!running && $("sp-status").classList.contains("done") && !$("sp-launch").disabled) { $("sp-status").textContent = ""; $("sp-status").className = "status" }
  $("sp-log").disabled = !p.log
}
function onSpecIIProgress(d) {
  $("sp-progress").querySelector(".bar").style.width = Math.round(d.p * 100) + "%"
  $("sp-progress-text").textContent = d.text
}
async function specTask(cmd, done) {
  specBusy = true
  specMaking = cmd === "specii.make"
  $("sp-status").textContent = ""
  $("sp-status").className = "status"
  renderSpecII()
  $("sp-progress").querySelector(".bar").style.width = "0%"
  $("sp-progress-text").className = "status"
  $("sp-progress-text").textContent = ""
  $("sp-progress").classList.add("on")
  try {
    const before = spec || {}
    spec = await call(cmd)
    const changed = cmd === "specii.beta" ? spec.make.beta && spec.make.beta !== (before.make || {}).beta
      : cmd === "specii.mod" ? spec.make.mod && spec.make.mod !== (before.make || {}).mod
      : spec.disc && (!before.disc || before.discName !== spec.discName)
    $("sp-progress-text").className = "status done"
    $("sp-progress-text").textContent = changed ? done : ""
  } catch (e) {
    $("sp-progress-text").className = "status error"
    $("sp-progress-text").textContent = e.message
  } finally {
    specBusy = false
    specMaking = false
    $("sp-progress").classList.remove("on")
    renderSpecII()
  }
}
$("sp-disc-pick").onclick = () => specTask("specii.disc", "Disc image checked: Spec II 1.10.")
$("sp-beta-pick").onclick = () => specTask("specii.beta", "Beta disc image checked.")
$("sp-mod-pick").onclick = () => specTask("specii.mod", "Spec II 1.10 download checked.")
$("sp-make-go").onclick = () => specTask("specii.make", "Spec II disc image made and checked.")
$("sp-stop").onclick = () => guarded(() => call("specii.stop"))
$("sp-log").onclick = () => guarded(() => call("specii.log"))
$("sp-launch").onclick = () => guarded(async () => {
  const status = $("sp-status")
  specBusy = true // the game may download first: progress shows on the left, under the disc image
  renderSpecII()
  status.className = "status"
  status.textContent = "Starting…"
  $("sp-progress-text").textContent = ""
  $("sp-progress").querySelector(".bar").style.width = "0%"
  if (spec && spec.game === "download") $("sp-progress").classList.add("on")
  try {
    clearTimeout(saveTimer); saveTimer = 0
    await call("specii.launch", { settings: state.settings })
    status.className = "status done"
    status.textContent = "Spec II started."
    if (spec) spec.running = true // until the next state says otherwise (a game that closed early shows then)
    setTimeout(loadSpecII, 2500)
  } catch (e) {
    status.className = "status error"
    status.textContent = e.message
  } finally {
    specBusy = false
    $("sp-progress").classList.remove("on")
    $("sp-progress-text").textContent = ""
    renderSpecII()
  }
})

// ---- the header cube: GT4's menu chime (read from the user's disc, DiscSound.cs), then the About box

let chime = null // { disc, audio }: per picked disc ("" lets the host find one in the install)
async function loadChime(quiet) {
  const disc = state ? state.settings.disc || "" : ""
  if (!chime || chime.disc !== disc || (!chime.audio && !quiet)) {
    try { chime = { disc, audio: new Audio(await call("sound.ok")) } }
    catch (e) { chime = { disc, audio: null }; if (!quiet) toast(e.message) }
  }
  return chime.audio
}
$("mark-btn").addEventListener("click", async () => {
  $("about-version").textContent = "Version " + (state ? state.version : "-")
  $("about").hidden = false
  const audio = await loadChime(false)
  if (audio) { audio.currentTime = 0; audio.play().catch((e) => toast("Couldn't play the chime: " + e.message)) }
})
$("about").addEventListener("click", (e) => {
  if (e.target.dataset.url) return call("url", e.target.dataset.url).catch((x) => toast(x.message))
  if (e.target === $("about") || e.target.hasAttribute("data-close")) $("about").hidden = true
})
document.addEventListener("keydown", (e) => { if (e.key === "Escape") { $("about").hidden = true; $("card-modal").hidden = true } })

// (once every script is in: wheelmap.js, after this one, has the Wheel tab's wheelTab)
document.addEventListener("DOMContentLoaded", () => {
  const startTab = document.querySelector(`#tabs [data-tab="${location.hash.slice(1)}"]`)
  if (startTab) startTab.click()
})
refresh().then(() => { loadChime(true); checkUpdates(true) })
setInterval(() => {
  if (document.hidden || saveTimer || !$("confirm").hidden || !$("about").hidden || !$("card-modal").hidden || document.activeElement.tagName === "SELECT") return
  if (!$("page-saves").hidden) loadSaves(); else if (!$("page-specii").hidden) { if (!specBusy) loadSpecII() } else { refresh(); if (!$("page-mods").hidden && !modsBusy) loadMods() }
}, 5000)
