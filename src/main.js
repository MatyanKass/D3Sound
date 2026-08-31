import * as THREE from 'three'
import { createViewport } from './scene/viewport.js'
import { Room } from './scene/room.js'
import { Objects } from './scene/objects.js'
import { SourceActor, ListenerActor, LinkLine, SelectionRing } from './scene/actors.js'
import { Rays } from './scene/rays.js'
import { createController } from './scene/controller.js'
import { LevelView } from './scene/levelView.js'
import { buildPanel } from './ui/panel.js'
import { refreshAll } from './ui/controls.js'
import { createHUD } from './ui/hud.js'
import { createEngine, selfTest } from './audio/engine.js'
import { computeImagePaths, binauralTaps, computeDirect } from './audio/physics.js'
import { TRACKS, trackById } from './audio/tracks.js'
import { buildAcousticScene } from './audio/geometry.js'
import { simulate } from './audio/simulation.js'
import { BANDS } from './audio/materials.js'
import { getState, set, patch, subscribe, hasLocal, loadLocal, addObject, removeObject, objectIndex, airOf, levelBounds } from './state.js'

const canvas = document.getElementById('viewport')
const view = createViewport(canvas)
const state = () => getState()

const room = new Room(view.scene)
const levelView = new LevelView(view.scene)
const objects = new Objects(view.scene)
const source = new SourceActor(view.scene)
const listener = new ListenerActor(view.scene)
const link = new LinkLine(view.scene)
const ring = new SelectionRing(view.scene)
const rays = new Rays(view.scene)
const hud = createHUD(document.getElementById('hud'))
const controller = createController(view, {
  getState,
  patch,
  onModeChange: (mode) => {
    listener.group.visible = mode === 'orbit'
    if (mode !== 'orbit') { selectTarget(null); toast(mode === 'walk' ? 'Ходьба: WASD, мышь — обзор, Shift — бег, Esc — выйти' : 'Дрон: WASD, Space/C — вверх-вниз, мышь — обзор, Esc — выйти') }
    if (panel) { panel.refreshMovement(); refreshAll() }
  },
  onLockChange: (locked) => { if (!locked) hint.textContent = HINT_DEFAULT },
})
const audio = createEngine()

/* ------------------------------------------------------------------ */
/*  применение состояния к сцене                                       */
/* ------------------------------------------------------------------ */

function applyRoom() {
  const lvl = !!state().level.id
  levelView.update(state())
  room.group.visible = !lvl
  room.update(state())
  view.applyLights(state().visual.light, state().room, state().visual.shadows)
  view.applyFog(state().visual.fog, new THREE.Color(state().visual.background), state().room)
}

function applyVisual() {
  const v = state().visual
  view.scene.background = new THREE.Color(v.background)
  view.setQuality(v.quality)
  view.renderer.shadowMap.enabled = v.shadows
  applyRoom()
}

function applyActors() {
  clampActors()
  source.update(state())
  listener.update(state())
  link.update(state())
}

function applyCamera() {
  const c = state().camera
  view.camera.fov = c.fov
  view.camera.updateProjectionMatrix()
  view.controls.autoRotate = c.autoRotate
  view.controls.autoRotateSpeed = c.autoRotateSpeed
}

function applyAll() {
  applyRoom()
  objects.sync(state())
  applyVisual()
  applyActors()
  applyCamera()
  syncSelection()
}

function clampActors() {
  const p = new THREE.Vector3()
  for (const key of ['source', 'listener']) {
    const a = state()[key]
    p.set(a.x, a.y, a.z)
    room.clamp(state(), p, 0.05)
    if (p.x !== a.x || p.y !== a.y || p.z !== a.z) {
      patch({ [key + '.x']: round(p.x), [key + '.y']: round(p.y), [key + '.z']: round(p.z) })
    }
  }
}

const round = (v) => Math.round(v * 1000) / 1000

subscribe((path) => {
  if (path === '*') { applyAll(); panel?.rebuildObjects(); refreshAll(); return }
  if (path === 'objects') { objects.sync(state()); syncSelection(); audio.invalidateGeometry(); controller.invalidate(); panel?.rebuildObjects(); return }
  if (path.startsWith('objects.')) { objects.sync(state()); syncSelection(); audio.invalidateGeometry(); controller.invalidate(); return }
  if (path === 'movement.mode') { controller.setMode(state().movement.mode); return }
  if (path.startsWith('level.')) {
    applyRoom(); objects.sync(state()); applyActors()
    audio.invalidateGeometry(); controller.invalidate()
    if (panel) panel.rebuildObjects()
    api.fitScene()
    return
  }
  if (path.startsWith('room.')) { applyRoom(); applyActors(); audio.invalidateGeometry(); controller.invalidate(); return }
  if (path.startsWith('visual.')) { applyVisual(); applyActors(); objects.sync(state()); return }
  if (path.startsWith('source.') || path.startsWith('listener.')) { applyActors(); return }
  if (path.startsWith('camera.')) { applyCamera(); return }
})

/* ------------------------------------------------------------------ */
/*  выбор объектов и гизмо                                             */
/* ------------------------------------------------------------------ */

/** selected: null | { kind: 'source' | 'listener' | 'object', id? } */
let selected = null
const raycaster = new THREE.Raycaster()
const pointer = new THREE.Vector2()
let downPos = null

function targetObject3D() {
  if (!selected) return null
  if (selected.kind === 'source') return source.group
  if (selected.kind === 'listener') return listener.group
  return objects.get(selected.id) || null
}

function targetRadius() {
  if (!selected) return 0
  if (selected.kind === 'source') return state().source.size * 3.2
  if (selected.kind === 'listener') return state().listener.headSize * 3.2
  return objects.radius(selected.id)
}

function selectTarget(kind, id = null) {
  selected = kind ? { kind, id } : null
  syncSelection()
  panel?.rebuildObjects()
}

/** Привязать гизмо и кольцо к текущему выбору (после пересборки сцены). */
function syncSelection() {
  const obj = targetObject3D()
  if (!obj) {
    view.transform.detach()
    ring.attach(null, 0)
    selected = null
    return
  }
  view.transform.attach(obj)
  ring.attach(obj, targetRadius())
}

canvas.addEventListener('pointerdown', (e) => { downPos = { x: e.clientX, y: e.clientY } })
canvas.addEventListener('pointerup', (e) => {
  if (!downPos) return
  const moved = Math.hypot(e.clientX - downPos.x, e.clientY - downPos.y)
  downPos = null
  if (moved > 4 || view.transform.dragging) return

  const rect = canvas.getBoundingClientRect()
  pointer.set(((e.clientX - rect.left) / rect.width) * 2 - 1, -((e.clientY - rect.top) / rect.height) * 2 + 1)
  raycaster.setFromCamera(pointer, view.camera)
  const hits = raycaster.intersectObjects([source.group, listener.group, ...objects.pickables], true)
  const hit = hits.find((h) => h.object.visible && h.object.userData.actor)
  if (!hit) { selectTarget(null); return }
  const { actor, id } = hit.object.userData
  selectTarget(actor, id)
})

view.transform.addEventListener('objectChange', () => {
  const obj = targetObject3D()
  if (!obj || !selected) return

  if (selected.kind === 'object') {
    const i = objectIndex(selected.id)
    if (i < 0) return
    const P = `objects.${i}.`
    const upd = {
      [P + 'pos.x']: round(obj.position.x),
      [P + 'pos.y']: round(obj.position.y),
      [P + 'pos.z']: round(obj.position.z),
      [P + 'rot.x']: Math.round(THREE.MathUtils.radToDeg(obj.rotation.x)),
      [P + 'rot.y']: Math.round(THREE.MathUtils.radToDeg(obj.rotation.y)),
      [P + 'rot.z']: Math.round(THREE.MathUtils.radToDeg(obj.rotation.z)),
    }
    if (view.transform.mode === 'scale') {
      const o = state().objects[i]
      upd[P + 'size.x'] = round(Math.max(0.02, o.size.x * obj.scale.x))
      upd[P + 'size.y'] = round(Math.max(0.02, o.size.y * obj.scale.y))
      upd[P + 'size.z'] = round(Math.max(0.02, o.size.z * obj.scale.z))
      obj.scale.set(1, 1, 1)
    }
    patch(upd)
    refreshAll()
    return
  }

  const p = room.clamp(state(), obj.position.clone(), 0.05)
  const upd = {
    [selected.kind + '.x']: round(p.x),
    [selected.kind + '.y']: round(p.y),
    [selected.kind + '.z']: round(p.z),
  }
  if (view.transform.mode === 'rotate') {
    const yaw = THREE.MathUtils.radToDeg(obj.rotation.y)
    upd[selected.kind + '.yaw'] = Math.round(((yaw + 180) % 360 + 360) % 360 - 180)
  }
  patch(upd)
  refreshAll()
})

/* ------------------------------------------------------------------ */
/*  API для панели                                                     */
/* ------------------------------------------------------------------ */

function viewRoom() {
  const st = state()
  const b = st.level.id ? levelBounds(st.level.id) : null
  if (!b) return st.room
  return {
    width: b.max[0] - b.min[0],
    depth: b.max[2] - b.min[2],
    height: b.max[1] - b.min[1],
  }
}

const api = {
  setView: (v) => view.frameRoom(viewRoom(), v),
  fitScene: () => view.frameRoom(viewRoom(), 'iso'),
  selectObject: (id) => selectTarget(id ? 'object' : null, id),
  getSelectedId: () => (selected && selected.kind === 'object' ? selected.id : null),
  dropToFloor: (id) => {
    const i = objectIndex(id)
    const mesh = objects.get(id)
    if (i < 0 || !mesh) return
    mesh.geometry.computeBoundingBox()
    const lift = -mesh.geometry.boundingBox.min.y
    set(`objects.${i}.pos.y`, round(lift))
  },
  randomizeSource: () => {
    const r = state().room
    patch({
      'source.x': round((Math.random() - 0.5) * (r.width - 0.4)),
      'source.y': round(0.3 + Math.random() * (r.height - 0.6)),
      'source.z': round((Math.random() - 0.5) * (r.depth - 0.4)),
    })
  },
  faceSource: () => {
    const s = state().source, l = state().listener
    const yaw = Math.atan2(-(s.x - l.x), -(s.z - l.z)) * 180 / Math.PI
    const dist = Math.hypot(s.x - l.x, s.y - l.y, s.z - l.z)
    const pitch = dist > 1e-6 ? Math.asin((s.y - l.y) / dist) * 180 / Math.PI : 0
    patch({ 'listener.yaw': Math.round(-yaw), 'listener.pitch': Math.round(pitch) })
  },
  setSignal: (type) => audio.setSignal(type, state()),
  setMoveMode: (mode) => { set('movement.mode', mode); controller.setMode(mode) },
  rebuildField: () => { audio.rebuildField(state()); toast('Пересчитываю звуковое поле…') },
  fireImpulse: () => {
    if (!state().audio.enabled) { set('audio.enabled', true); refreshAll() }
    audio.fireImpulse(state())
    source.fireShock()
    const st = state()
    const d = Math.hypot(st.source.x - st.listener.x, st.source.y - st.listener.y, st.source.z - st.listener.z)
    toast('Хлопок: дойдёт за ' + (d / airOf(st.room).c * 1000).toFixed(1) + ' мс (' + d.toFixed(1) + ' м)')
  },
  requestLock: () => controller.requestLock(),
  playTrack: async (id) => {
    const track = trackById(id)
    if (!track) return
    try {
      set('audio.track', id)
      set('audio.signal', 'file')
      set('audio.enabled', true)
      await audio.loadTrack(track, state())
      refreshAll()
      toast(track.icon + '  ' + track.name)
    } catch (e) {
      toast('Не удалось загрузить трек')
      console.error(e)
    }
  },
  pickFile: () => {
    const input = document.createElement('input')
    input.type = 'file'
    input.accept = 'audio/*'
    input.onchange = async () => {
      const file = input.files && input.files[0]
      if (!file) return
      try {
        const info = await audio.loadFile(file, state())
        set('audio.signal', 'file')
        set('audio.enabled', true)
        refreshAll()
        toast('Загружен файл: ' + info.name)
      } catch (e) {
        toast('Не удалось прочитать файл')
        console.error(e)
      }
    }
    input.click()
  },
  toast,
}

const panel = buildPanel(document.getElementById('panel-body'), api)

/* ------------------------------------------------------------------ */
/*  клавиатура и мелочи UI                                             */
/* ------------------------------------------------------------------ */

const hint = document.getElementById('hint')
const HINT_DEFAULT = hint.innerHTML
const panelEl = document.getElementById('panel')
document.getElementById('panel-toggle').onclick = () => panelEl.classList.toggle('collapsed')

addEventListener('keydown', (e) => {
  if (e.target.matches('input, select, textarea')) return
  switch (e.key.toLowerCase()) {
    case 'g': view.transform.setMode('translate'); break
    case 'r': view.transform.setMode('rotate'); break
    case 't': view.transform.setMode('scale'); break
    case 'h': panelEl.classList.toggle('collapsed'); break
    case 'escape': selectTarget(null); break
    case 'delete':
    case 'backspace':
      if (selected && selected.kind === 'object') { const id = selected.id; selectTarget(null); removeObject(id) }
      break
    case '1': api.setView('iso'); break
    case '2': api.setView('front'); break
    case '3': api.setView('side'); break
    case '4': api.setView('top'); break
    case 'f': api.fitScene(); break
    case 'q': api.fireImpulse(); break
    case 'm': {
      const order = ['orbit', 'walk', 'drone']
      const next = order[(order.indexOf(state().movement.mode) + 1) % order.length]
      api.setMoveMode(next)
      refreshAll()
      break
    }
  }
})

let toastEl = null, toastTimer = 0
function toast(text) {
  if (!toastEl) {
    toastEl = document.createElement('div')
    toastEl.className = 'hint'
    toastEl.style.bottom = '52px'
    toastEl.style.transition = 'opacity .25s'
    document.getElementById('app').appendChild(toastEl)
  }
  toastEl.textContent = text
  toastEl.style.opacity = '1'
  clearTimeout(toastTimer)
  toastTimer = setTimeout(() => { toastEl.style.opacity = '0' }, 1800)
}

/* ------------------------------------------------------------------ */
/*  старт                                                              */
/* ------------------------------------------------------------------ */

if (hasLocal() && loadLocal()) {
  toast('Загружена сохранённая сцена')
} else {
  applyAll()
}
api.fitScene()

view.onFrame((dt, t) => {
  controller.update(dt)
  const st = state()
  const air = airOf(st.room)
  const distSL = Math.hypot(st.source.x - st.listener.x, st.source.y - st.listener.y, st.source.z - st.listener.z)
  if (source.animate(dt, t, st, { c: air.c, dist: distSL })) listener.flash()
  listener.animate(dt, t)
  ring.animate(dt, t, view.camera)
  const metrics = audio.tick(dt, state())
  const on = state().audio.enabled
  rays.updateMirror(audio.imagePaths, state(), on && state().visual.rays && state().audio.reflections)
  rays.updateTrace(audio.raySamples, on && state().visual.rayPaths)
  hud.update(state(), dt, metrics)
})

// удобно для отладки из консоли
window.D3 = { state: getState, set, patch, addObject, removeObject, select: (id) => api.selectObject(id), view, room, objects, source, listener, audio, controller, mute: () => audio.setOutput(false), unmute: () => audio.setOutput(true), air: () => airOf(getState().room), fireImpulse: () => api.fireImpulse(), playTrack: (id) => api.playTrack(id), setMoveMode: (m) => api.setMoveMode(m), selfTest, computeImagePaths, binauralTaps, computeDirect,
  simulate: (n) => {
    const st = getState()
    const sc = buildAcousticScene(st)
    const air = airOf(st.room)
    return simulate(sc, [st.source.x, st.source.y, st.source.z], [st.listener.x, st.listener.y, st.listener.z],
      air.c, BANDS.map((f) => air.alphaAt(f)), { rays: n || st.audio.rayCount, irSeconds: st.audio.irSeconds })
  },
  rebuildField: () => audio.rebuildField(getState()) }
