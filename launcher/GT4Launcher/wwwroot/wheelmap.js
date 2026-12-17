"use strict"
// The Wheel tab's controls: live inputs from gt4pc --wheel-watch (Bridge.cs "wheel" events) and the bindings in
// wheel_bindings.ini (WheelBindings.cs), read by the game at its start (src/host/wheel.cpp). As the PGR4 and FM2
// launchers' Controls tab: Bind a control, then press the button, move the pedal or lever, push the hat or press
// the key wanted for it, on any connected device.

// The controls, as the game names them. GT4 sees a Logitech Driving Force Pro: its buttons are named as GT4's
// controller set-up names them, with what GT4 does with each unless changed there (its default DFP set-up).
const WM_TARGETS = [
  { group: "Driving" },
  { key: "steer", name: "Steering", axisOnly: true, def: "steer" },
  { key: "steerleft", name: "Steer left", role: "A button or key: full lock left" },
  { key: "steerright", name: "Steer right", role: "A button or key: full lock right" },
  { key: "throttle", name: "Accelerator", def: "throttle" },
  { key: "brake", name: "Brake", def: "brake" },
  { key: "handbrake", name: "Handbrake", role: "GT4's handbrake, whatever its set-up has on the buttons" },
  { group: "H-shifter", note: "Puts that gear in with GT4's own shifts (manual transmission). Reverse is held while the lever is in R." },
  { key: "gear1", name: "1st gear" }, { key: "gear2", name: "2nd gear" }, { key: "gear3", name: "3rd gear" },
  { key: "gear4", name: "4th gear" }, { key: "gear5", name: "5th gear" }, { key: "gear6", name: "6th gear" },
  { key: "gear7", name: "7th gear" }, { key: "gearr", name: "Reverse" },
  { group: "Driving Force Pro buttons" },
  { key: "r1", name: "R1 (right paddle)", role: "GT4: shift up", def: 4 },
  { key: "l1", name: "L1 (left paddle)", role: "GT4: shift down", def: 5 },
  { key: "shiftup", name: "Gear stick up", role: "GT4: shift up" },
  { key: "shiftdown", name: "Gear stick down", role: "GT4: shift down" },
  { key: "cross", name: "Cross", role: "Menus: OK", def: 0 },
  { key: "circle", name: "Circle", role: "GT4: handbrake; menus: back", def: 2 },
  { key: "triangle", name: "Triangle", role: "GT4: reverse gear", def: 3 },
  { key: "square", name: "Square", def: 1 },
  { key: "r2", name: "R2", role: "GT4: special", def: 6 },
  { key: "l2", name: "L2", role: "GT4: look back", def: 7 },
  { key: "r3", name: "R3", role: "GT4: best line (licences)", def: 10 },
  { key: "l3", name: "L3", def: 11 },
  { key: "start", name: "Start", role: "Pause", def: 9 },
  { key: "select", name: "Select", role: "GT4: change view", def: 8 },
  { group: "D-pad" },
  { key: "up", name: "Up", role: "GT4: ghost", def: "u" },
  { key: "down", name: "Down", role: "GT4: rear view", def: "d" },
  { key: "left", name: "Left", role: "GT4: look left", def: "l" },
  { key: "right", name: "Right", role: "GT4: look right", def: "r" },
]
const WM_AXES = ["X axis", "Y axis", "Z axis", "X rotation", "Y rotation", "Z rotation", "Slider 1", "Slider 2"]
const WM_AXIS_IDS = ["x", "y", "z", "rx", "ry", "rz", "s0", "s1"]
const WM_DIRS = { u: "up", d: "down", l: "left", r: "right" }

let wmDevices = []          // from --wheel-watch: id, name, wheel, forceFeedback, axes (indices), buttons, hats
let wmLive = new Map()      // id -> { a: [8], r: [8] where each rests (the game's SettleRest), b: "0101...", h: [hundredths of a degree or -1] }
let wmBindings = {}         // control -> ["<device>/<input>", ...]
let wmNames = {}            // device -> its name (kept for devices not plugged in)
let wmShown = null          // the device whose inputs are drawn
let wmListen = null         // { key, axisOnly, add, baseline, until }
let wmLoaded = false

const wmIsKey = (src) => src.startsWith("keyboard/")
function wmKeyName(vk) {
  if ((vk >= 48 && vk <= 57) || (vk >= 65 && vk <= 90)) return String.fromCharCode(vk)
  if (vk >= 112 && vk <= 135) return "F" + (vk - 111)
  if (vk >= 96 && vk <= 105) return "Num " + (vk - 96)
  const names = { 1: "Left mouse button", 2: "Right mouse button", 4: "Middle mouse button", 5: "Mouse button 4", 6: "Mouse button 5",
    8: "Backspace", 9: "Tab", 13: "Enter", 16: "Shift", 17: "Ctrl", 18: "Alt", 20: "Caps Lock", 27: "Esc", 32: "Space",
    33: "Page Up", 34: "Page Down", 35: "End", 36: "Home", 37: "Left arrow", 38: "Up arrow", 39: "Right arrow", 40: "Down arrow",
    45: "Insert", 46: "Delete", 106: "Num *", 107: "Num +", 109: "Num -", 110: "Num .", 111: "Num /", 186: ";", 187: "=", 188: ",",
    189: "-", 190: ".", 191: "/", 192: "`", 219: "[", 220: "\\", 221: "]", 222: "'" }
  return names[vk] || "Key " + vk
}
const WM_MOUSE = { 0: 1, 2: 2, 1: 4, 3: 5, 4: 6 } // event.button to its virtual key

const wmCount = (n, one, many) => `${n} ${n === 1 ? one : many}`
function wmDeviceName(id) {
  if (id === "keyboard") return "Keyboard"
  const d = wmDevices.find((x) => x.id === id)
  return (d && d.name) || wmNames[id] || "Unplugged device"
}
function wmHatDirs(v) {
  if (v < 0) return ""
  const a = (v % 36000) / 100
  return (a >= 292.5 || a <= 67.5 ? "u" : "") + (a >= 22.5 && a <= 157.5 ? "r" : "") + (a >= 112.5 && a <= 247.5 ? "d" : "") + (a >= 202.5 && a <= 337.5 ? "l" : "")
}

// ---- the tab shown or left: the watch runs only while it is

let wmTabOn = false
async function wheelTab(on) {
  if (on === wmTabOn) return
  wmTabOn = on
  // the watch first, so an off sent while the bindings load can't be overtaken by this on
  call("wheel.watch", { on }).catch((e) => { if (on) toast(e.message) })
  if (!on) { wmListen = null; return }
  wmRender()
  try {
    const r = await call("wheel.bindings") // each visit: the file may have been edited, the game started or quit
    if (!wmTabOn || wmListen) return
    wmBindings = r.bindings || {}
    wmNames = r.names || {}
    $("wm-running").hidden = !r.running
    wmLoaded = true
    wmRender(true)
  } catch (e) { toast(e.message) }
}

function wmEvent(m) {
  if (m.devices) return wmOnDevices(m.devices)
  if (m.state) wmOnState(m.state)
}

function wmOnDevices(list) {
  const was = JSON.stringify(wmDevices)
  const first = !wheels // (an empty first list matches the empty start: drawn anyway, or "Looking for wheels" stays)
  wmDevices = list
  wheels = { devices: list }
  for (const d of list) if (d.name) wmNames[d.id] = d.name
  if (!first && JSON.stringify(list) === was) return
  if (!wmShown || !list.some((d) => d.id === wmShown)) {
    const pick = list.find((d) => d.wheel && d.forceFeedback) || list.find((d) => d.wheel) || list[0]
    wmShown = pick ? pick.id : null
  }
  renderWheel()
}

// ---- drawing

// drawn again only when something it shows changed: app.js's render() (every 5 s, and on each setting) calls this,
// and redrawing would swap the buttons under the mouse
let wmDrawn = ""
function wmRender(force) {
  const set = (state && state.settings) || {}
  if (state) $("wm-running").hidden = !state.checks.running
  const key = JSON.stringify([wmDevices, wmShown, set.wheelSteer, set.wheelThrottle, set.wheelBrake])
  if (key === wmDrawn && !force) return
  wmDrawn = key
  wmDrawDevicePicker()
  wmDrawDevice()
  wmDrawRows()
}

function wmDrawDevicePicker() {
  const items = wmDevices.map((d) => ({ value: d.id, name: d.name }))
  if (!items.length) items.push({ value: "", name: "Nothing connected" })
  fill($("wm-device"), items, wmShown || "")
  $("wm-device").disabled = !wmDevices.length
}
$("wm-device").onchange = (e) => { wmShown = e.target.value; wmDrawDevice() }

function wmDrawDevice() {
  const d = wmDevices.find((x) => x.id === wmShown)
  $("wm-axes").innerHTML = $("wm-buttons").innerHTML = $("wm-hats").innerHTML = ""
  if (!d) {
    $("wm-dev-note").textContent = "No wheel, pedals or other controller found. Plug it in: this page picks it up within a couple of seconds."
    return
  }
  const axes = d.axes || []
  $("wm-dev-note").textContent = `${wmCount(axes.length, "axis", "axes")}, ${wmCount(d.buttons || 0, "button", "buttons")}, ${wmCount(d.hats || 0, "hat", "hats")}. Move or press anything on it to see which it is.`
  for (const i of axes) {
    const row = el("div", "wm-axis")
    row.id = "wm-ax" + i
    const bar = el("div", "wm-bar")
    bar.append(el("i"), el("span", "rest"))
    row.append(el("span", "", WM_AXES[i]), bar, el("span", "val", "0"))
    $("wm-axes").append(row)
  }
  for (let i = 0; i < (d.buttons || 0); i++) {
    const b = el("span", "", String(i + 1))
    b.id = "wm-bt" + i
    $("wm-buttons").append(b)
  }
  for (let i = 0; i < (d.hats || 0); i++) {
    const h = el("div", "")
    h.id = "wm-ht" + i
    $("wm-hats").append(h)
  }
}

function wmOnState(states) {
  wmLive = new Map(Object.entries(states))
  const s = wmLive.get(wmShown)
  if (s) {
    const rest = s.r || []
    s.a.forEach((v, i) => {
      const row = $("wm-ax" + i)
      if (!row) return
      // filled from the rest (pedals) or the centre (steering and other centred axes)
      const r = rest[i] || 0
      const from = Math.abs(r) > 30000 ? r : 0
      const a = (Math.min(from, v) + 32768) / 65535 * 100, b = (Math.max(from, v) + 32768) / 65535 * 100
      const fill = row.querySelector("i")
      fill.style.left = a + "%"
      fill.style.width = Math.max(b - a, 0.6) + "%"
      row.querySelector(".rest").style.left = (from + 32768) / 65535 * 100 + "%"
      // an axis resting at an end is a pedal or lever: how far it's pressed, not its raw number (a released one
      // reads 32767 on most wheels, which looks floored)
      row.querySelector(".val").textContent = from ? Math.round(Math.min(Math.abs(v - from) / 65535, 1) * 100) + "%" : v
      row.classList.toggle("hot", Math.abs(v - r) > 3000)
    })
    for (let i = 0; i < s.b.length; i++) { const e = $("wm-bt" + i); if (e) e.classList.toggle("down", s.b[i] === "1") }
    s.h.forEach((v, i) => {
      const e = $("wm-ht" + i)
      if (!e) return
      const dirs = wmHatDirs(v)
      e.innerHTML = `Hat ${i + 1}: <b>${dirs ? [...dirs].map((c) => WM_DIRS[c]).join("-") : "centred"}</b>`
    })
  }
  if (wmListen) wmCheckListen()
}

function wmSourceText(src) {
  const [id, s] = src.split("/")
  const kind = s[0], n = parseInt(s.slice(1))
  let what
  if (kind === "k") what = wmKeyName(n)
  else if (kind === "a") what = WM_AXES[n] || "Axis " + n
  else if (kind === "b") what = "Button " + (n + 1)
  else what = `Hat ${n + 1} ${WM_DIRS[s[s.length - 1]]}`
  return { id, what, reversed: kind === "a" && s.endsWith("-") }
}

// what a control does with nothing bound: the gt4.ini axes and the wheel's own buttons (src/host/wheel.cpp)
function wmDefaultText(t) {
  const set = state && state.settings
  const axis = (v, usual) => {
    const m = /^([+-]?)(.+)$/.exec(v || usual)
    const i = WM_AXIS_IDS.indexOf(m ? m[2] : "")
    return i < 0 ? v : WM_AXES[i] + (m[1] === "-" && t.def === "steer" ? ", reversed" : "")
  }
  if (t.def === "steer") return `Wheel's ${axis(set && set.wheelSteer, "x")}`
  if (t.def === "throttle") return `Wheel's ${axis(set && set.wheelThrottle, "y")}`
  if (t.def === "brake") return `Wheel's ${axis(set && set.wheelBrake, "rz")}`
  if (typeof t.def === "number") return `Wheel's button ${t.def + 1}`
  if (typeof t.def === "string") return `Wheel's hat ${WM_DIRS[t.def]}`
  return null
}

function wmDrawRows() {
  const root = $("wm-rows")
  if (!root) return
  root.innerHTML = ""
  for (const t of WM_TARGETS) {
    if (t.group) {
      root.append(el("div", "wm-group", t.group))
      if (t.note) root.append(el("div", "wm-group-note", t.note))
      continue
    }
    const listening = wmListen && wmListen.key === t.key
    const row = el("div", "wm-row" + (listening ? " listening" : ""))
    const head = el("div", "wm-row-head")
    const label = el("div", "wm-label")
    label.append(el("span", "what", t.name))
    if (t.role) label.append(el("span", "role", t.role))
    const acts = el("div", "wm-acts")
    const bind = el("button", "primary small", listening ? "Cancel" : "Bind")
    bind.dataset.tip = listening ? "Stops listening (Esc does too)." : "Replaces this control's binding: press the button, move the pedal or lever, push the hat or press the key you want."
    bind.onclick = () => listening ? wmStopListen() : wmStartListen(t, false)
    const add = el("button", "ghost small", "+ Add")
    add.dataset.tip = "Adds another input for this control (any of them works), for example a paddle and a button for shifting."
    add.onclick = () => wmStartListen(t, true)
    const list = wmBindings[t.key] || []
    const clear = el("button", "ghost small", "Default")
    clear.dataset.tip = "Back to the default: the wheel's own input for this, if it has one."
    clear.disabled = !list.length
    clear.onclick = () => { wmBindings[t.key] = []; wmSave() }
    acts.append(bind, add, clear)
    head.append(label, acts)
    const chips = el("div", "wm-chips")
    if (listening)
      chips.append(el("span", "wm-listen", t.axisOnly ? "Turn the wheel to the right... Esc cancels" : "Press a button, pedal or key, move the lever, or click a mouse button here... Esc cancels"))
    else if (!list.length) {
      const def = wmDefaultText(t)
      chips.append(el("span", "wm-default", def ? def + " (default)" : "Not bound"))
    }
    for (const src of list) {
      const info = wmSourceText(src)
      const plugged = info.id === "keyboard" || wmDevices.some((d) => d.id === info.id)
      const chip = el("span", "wm-chip" + (plugged ? "" : " missing"))
      chip.append(el("span", "", info.what), el("span", "dev", wmDeviceName(info.id)))
      // pedals and levers are read from where they rest, whichever way they move: only steering turns round
      if (t.key === "steer" && src.split("/")[1][0] === "a") {
        const rev = el("button", "rev" + (info.reversed ? " on" : ""), "invert")
        rev.dataset.tip = "Turns the steering the other way, if left is right."
        rev.onclick = () => { list[list.indexOf(src)] = info.reversed ? src.slice(0, -1) : src + "-"; wmSave() }
        chip.append(rev)
      }
      const x = el("button", "", "×")
      x.dataset.tip = "Removes this one."
      x.onclick = () => { list.splice(list.indexOf(src), 1); wmSave() }
      chip.append(x)
      chips.append(chip)
    }
    row.append(head, chips)
    root.append(row)
  }
}

// ---- binding

function wmStartListen(t, add) {
  if (!wmLoaded) return toast("Still reading the bindings: try again in a moment.")
  if (!wmDevices.length && t.axisOnly) return toast("Plug the wheel in first: steering takes a wheel's axis.")
  const baseline = new Map([...wmLive].map(([id, s]) => [id, JSON.parse(JSON.stringify(s))]))
  wmListen = { key: t.key, axisOnly: !!t.axisOnly, add, baseline, until: Date.now() + 10000 }
  wmDrawRows()
  // with nothing connected no state comes to end the wait: check the time ourselves
  clearTimeout(wmStartListen.timer)
  wmStartListen.timer = setTimeout(() => { if (wmListen && Date.now() > wmListen.until) { wmStopListen(); toast("Nothing was pressed: try Bind again.") } }, 10200)
}
function wmStopListen() { wmListen = null; wmDrawRows() }

function wmPageShown() { return !$("page-wheel").hidden }
document.addEventListener("keydown", (e) => {
  if (!wmListen || !wmPageShown()) return
  if (e.key === "Escape") return wmStopListen()
  if (!e.keyCode) return
  e.preventDefault()
  if (wmListen.axisOnly) return toast("Steering takes a wheel's axis. For keys, bind Steer left and Steer right.")
  wmBind(`keyboard/k${e.keyCode}`)
})
document.addEventListener("mousedown", (e) => {
  // only a press on the listening row itself: a click elsewhere (scrolling, the device list) is no binding
  if (!wmListen || wmListen.axisOnly || !wmPageShown() || !e.target.closest(".wm-row.listening") || e.target.closest("button, select, input") || !WM_MOUSE[e.button]) return
  e.preventDefault()
  wmBind(`keyboard/k${WM_MOUSE[e.button]}`)
})
document.addEventListener("contextmenu", (e) => { if (wmListen) e.preventDefault() })

function wmBind(src) {
  // a key does one thing: off any other control first
  if (wmIsKey(src))
    for (const k of Object.keys(wmBindings)) if (k !== wmListen.key) wmBindings[k] = wmBindings[k].filter((x) => x !== src)
  const list = wmBindings[wmListen.key] = wmListen.add ? wmBindings[wmListen.key] || [] : []
  if (!list.includes(src)) list.push(src)
  const d = wmDevices.find((x) => x.id === src.split("/")[0])
  if (d) wmNames[d.id] = d.name
  wmListen = null
  wmSave()
}

function wmCheckListen() {
  if (Date.now() > wmListen.until) { wmStopListen(); return toast("Nothing was pressed: try Bind again.") }
  for (const [id, s] of wmLive) {
    const base = wmListen.baseline.get(id)
    if (!base) { wmListen.baseline.set(id, JSON.parse(JSON.stringify(s))); continue } // plugged in while listening
    let found = null
    // a wheel not touched yet reads 0 everywhere, then jumps to its real positions: not a press
    if (s.r && base.r) s.r.forEach((r, i) => { if (Math.abs(r - base.r[i]) > 1000) { base.r[i] = r; base.a[i] = s.a[i] } })
    // the axis that moved most, once past a tenth of its range: a direct drive base set to 900 degrees or more
    // moves little for a normal turn, and some pedals don't reach their full range (the PGR4 port's numbers)
    let most = 6500
    s.a.forEach((v, i) => { const d = Math.abs(v - base.a[i]); if (d > most) { most = d; found = "a" + i } })
    // steering: the page asks for a turn to the right; reversed if that read as -
    if (found && wmListen.axisOnly) {
      const i = parseInt(found.slice(1))
      if (s.a[i] < base.a[i]) found += "-"
    }
    if (!wmListen.axisOnly) {
      for (let i = 0; i < s.b.length && !found; i++) if (s.b[i] === "1" && base.b[i] !== "1") found = "b" + i
      s.h.forEach((v, i) => {
        if (found) return
        const now = wmHatDirs(v), was = wmHatDirs(base.h[i] ?? -1)
        const dir = [...now].find((c) => !was.includes(c))
        if (dir) found = `h${i}${dir}`
      })
    }
    if (found) return wmBind(`${id}/${found}`)
  }
}

async function wmSave() {
  wmDrawRows()
  try {
    const r = await call("wheel.saveBindings", { bindings: wmBindings, names: wmNames })
    $("wm-running").hidden = !r.running
  } catch (e) { toast(e.message) }
}

$("wm-reset").onclick = () => {
  for (const k of Object.keys(wmBindings)) wmBindings[k] = []
  wmSave()
  toast("Every control is back to its default.", true)
}
