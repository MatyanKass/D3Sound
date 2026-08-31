/**
 * Центральное состояние сцены.
 * Всё, что видно и слышно, выводится отсюда; модули подписываются на изменения.
 * Пути указываются точками: set('room.width', 8).
 */
import { MATERIALS, BANDS, BAND_COUNT, materialGroups } from './audio/materials.js'
import { createAirModel, AIR_PRESETS, pressureFromAltitude, altitudeFromPressure } from './audio/air.js'
import { ROOM_PRESETS, presetObjects } from './scene/presets.js'
import { LEVELS, buildLevel, levelObjects, levelBounds } from './scene/level.js'

export { MATERIALS, BANDS, BAND_COUNT, materialGroups }
export { AIR_PRESETS, pressureFromAltitude, altitudeFromPressure }
export { ROOM_PRESETS, presetObjects }
export { LEVELS, buildLevel, levelObjects, levelBounds }

export const LIGHT_PRESETS = {
  studio: 'Студийный',
  warm: 'Тёплый',
  neutral: 'Нейтральный',
  night: 'Ночь',
  club: 'Клуб',
}

export const DEFAULT_STATE = {
  room: {
    preset: 'gaming',
    width: 4.2, depth: 5.4, height: 2.65,
    walls: 'drywall', floor: 'laminate', ceiling: 'drywall',
    ceilingVisible: false,
    wallOpacity: 0.5,
    airPreset: 'room',
    temperature: 20,      // °C
    humidity: 45,         // %
    pressure: 101.325,    // кПа
    altitude: 0,          // м над уровнем моря
  },
  source: {
    x: 1.1, y: 1.0, z: -2.1,
    color: '#ff6b4a',
    size: 0.16,
    waves: true,
    waveSpeed: 1.0,
    directivity: 'omni',
    yaw: 0,
    gain: 0.8,
  },
  listener: {
    x: -0.4, y: 1.2, z: -1.1,
    yaw: 0,
    pitch: 0,
    headSize: 0.0875,
    showCone: true,
  },
  objects: presetObjects('gaming'),
  level: {
    id: null,          // null — обычная комната-коробка, иначе уровень из level.js
    doorOpen: true,
  },
  visual: {
    grid: true,
    rays: true,
    rayPaths: true,
    wavefront: true,
    wavefrontSlow: 60,
    axes: false,
    walls: true,
    link: true,
    labels: true,
    light: 'studio',
    shadows: true,
    fog: true,
    glow: true,
    quality: 1.0,
    background: '#0d0f14',
  },
  camera: {
    autoRotate: false,
    autoRotateSpeed: 0.6,
    fov: 60,
  },
  movement: {
    mode: 'orbit',
    walkSpeed: 1.6,
    runSpeed: 3.6,
    droneSpeed: 2.2,
    sensitivity: 0.14,
    eyeHeight: 1.65,
    headBob: true,
    collide: true,
  },
  audio: {
    enabled: false,
    master: 0.7,
    signal: 'pink',
    freq: 440,
    track: null,

    // физика восприятия
    itd: true,
    shadow: true,
    pinna: true,
    air: true,
    doppler: true,
    dopplerAmount: 1.0,
    occlusion: true,

    // баланс слоёв (1.0 — физический уровень)
    directGain: 1.0,

    // ранние отражения
    reflections: true,
    order: 2,
    reflectionGain: 1.0,

    // диффузное поле
    reverb: true,
    reverbMode: 'convolution',   // convolution | fdn
    reverbMix: 1.0,
    damping: 0.5,                // только для FDN
    rayCount: 1024,
    irSeconds: 2.5,
    binMs: 4,
    receiver: 0.5,
    simInterval: 3,              // с, как часто пересчитывать поле
    simMoveThreshold: 0.6,       // м, после какого смещения пересчитать

    minDistance: 0.3,
  },
}

const listeners = new Set()
let state = clone(DEFAULT_STATE)

function clone(o) { return JSON.parse(JSON.stringify(o)) }

export function getState() { return state }

export function get(path) {
  return path.split('.').reduce((o, k) => (o == null ? o : o[k]), state)
}

/** Установить значение по пути и оповестить подписчиков. */
export function set(path, value, silent = false) {
  const keys = path.split('.')
  const last = keys.pop()
  const target = keys.reduce((o, k) => o[k], state)
  if (target[last] === value) return value
  target[last] = value
  if (!silent) notify(path, value)
  return value
}

/** Слить объект изменений: { 'room.width': 8, ... }. */
export function patch(obj) {
  for (const [path, value] of Object.entries(obj)) set(path, value)
}

/** Заменить всё состояние (пресет, загрузка файла). */
export function replaceState(next) {
  state = mergeDeep(clone(DEFAULT_STATE), next)
  if (next && Array.isArray(next.objects)) state.objects = clone(next.objects)
  notify('*', state)
}

export function resetState() { replaceState(clone(DEFAULT_STATE)) }

export function subscribe(fn) {
  listeners.add(fn)
  return () => listeners.delete(fn)
}

function notify(path, value) {
  for (const fn of listeners) fn(path, value, state)
}

function mergeDeep(base, extra) {
  if (!extra || typeof extra !== 'object') return base
  for (const [k, v] of Object.entries(extra)) {
    if (v && typeof v === 'object' && !Array.isArray(v) && base[k] && typeof base[k] === 'object') {
      mergeDeep(base[k], v)
    } else if (v !== undefined) {
      base[k] = v
    }
  }
  return base
}

/* ---------------- пресеты помещений ---------------- */

/** Применить пресет: габариты, конструкции, среда и обстановка. */
export function applyRoomPreset(key, { withFurniture = true } = {}) {
  const p = ROOM_PRESETS[key]
  if (!p) return false
  state.room.preset = key
  state.room.width = p.width
  state.room.depth = p.depth
  state.room.height = p.height
  state.room.walls = p.walls
  state.room.floor = p.floor
  state.room.ceiling = p.ceiling
  if (p.air && AIR_PRESETS[p.air]) {
    const a = AIR_PRESETS[p.air]
    state.room.airPreset = p.air
    state.room.temperature = a.temperature
    state.room.humidity = a.humidity
    state.room.pressure = a.pressure
    state.room.altitude = Math.round(altitudeFromPressure(a.pressure))
  }
  state.objects = withFurniture ? presetObjects(key) : []
  // источник и слушатель — внутрь комнаты
  const hx = p.width / 2 - 0.4, hz = p.depth / 2 - 0.4
  state.source.x = clamp(state.source.x, -hx, hx)
  state.source.z = clamp(state.source.z, -hz, hz)
  state.source.y = Math.min(state.source.y, p.height - 0.3)
  state.listener.x = clamp(state.listener.x, -hx, hx)
  state.listener.z = clamp(state.listener.z, -hz, hz)
  state.listener.y = Math.min(state.listener.y, p.height - 0.3)
  notify('*', state)
  return true
}

/** Загрузить уровень (или вернуться к комнате-коробке при id = null). */
export function applyLevel(id) {
  if (id && !LEVELS[id]) return false
  state.level.id = id || null
  if (!id) {
    notify('*', state)
    return true
  }
  const lv = buildLevel(id)
  state.objects = levelObjects(id, { doorOpen: state.level.doorOpen })
  if (lv.spawn) {
    Object.assign(state.listener, lv.spawn.listener)
    Object.assign(state.source, lv.spawn.source)
  }
  state.room.height = lv.height || state.room.height
  notify('*', state)
  return true
}

/** Открыть или закрыть дверь уровня. */
export function setDoorOpen(open) {
  state.level.doorOpen = !!open
  if (state.level.id) {
    state.objects = levelObjects(state.level.id, { doorOpen: state.level.doorOpen })
    notify('objects', state.objects)
  }
}

/* ---------------- сохранение ---------------- */

const LS_KEY = 'd3sound.scene.v2'

export function saveLocal() { localStorage.setItem(LS_KEY, JSON.stringify(state)) }

export function loadLocal() {
  const raw = localStorage.getItem(LS_KEY)
  if (!raw) return false
  try { replaceState(JSON.parse(raw)); return true } catch { return false }
}

export function hasLocal() { return !!localStorage.getItem(LS_KEY) }

export function exportJSON() {
  const blob = new Blob([JSON.stringify(state, null, 2)], { type: 'application/json' })
  const a = document.createElement('a')
  a.href = URL.createObjectURL(blob)
  a.download = 'd3sound-scene-' + Date.now() + '.json'
  a.click()
  setTimeout(() => URL.revokeObjectURL(a.href), 1000)
}

export function importJSON() {
  const input = document.createElement('input')
  input.type = 'file'
  input.accept = 'application/json'
  input.onchange = () => {
    const file = input.files && input.files[0]
    if (!file) return
    const reader = new FileReader()
    reader.onload = () => {
      try { replaceState(JSON.parse(String(reader.result))) }
      catch (e) { alert('Не удалось прочитать файл сцены: ' + e.message) }
    }
    reader.readAsText(file)
  }
  input.click()
}

/* ---------------- воздух и акустика помещения ---------------- */

let airCache = { key: '', model: null }

/** Модель воздуха: скорость звука, плотность, импеданс, поглощение по полосам. */
export function airOf(room) {
  const r = room || state.room
  const t = r.temperature ?? 20
  const h = r.humidity ?? 45
  const p = r.pressure ?? 101.325
  const key = t + '|' + h + '|' + p
  if (airCache.key !== key) airCache = { key, model: createAirModel(t, h, p) }
  return airCache.model
}

/** Скорость звука, м/с. */
export function speedOfSound(room) {
  if (typeof room === 'number') return airOf({ ...state.room, temperature: room }).c
  return airOf(room).c
}

/** Площади ограждений комнаты, м². */
export function roomSurfaces(room) {
  const r = room || state.room
  return {
    walls: 2 * r.width * r.height + 2 * r.depth * r.height,
    floor: r.width * r.depth,
    ceiling: r.width * r.depth,
    volume: r.width * r.depth * r.height,
  }
}

/**
 * Оценка RT60 по Сэбину для полосы (по умолчанию 500 Гц) с учётом мебели.
 * Быстрая проверка «на пальцах»: точный расчёт даёт симуляция.
 */
export function sabineRT60(room, bandIndex = 2, objects = null) {
  const r = room || state.room
  const s = roomSurfaces(r)
  const abs = (key) => (MATERIALS[key] || MATERIALS.drywall).absorption[bandIndex]
  let A = s.walls * abs(r.walls) + s.floor * abs(r.floor) + s.ceiling * abs(r.ceiling)
  const list = objects || state.objects || []
  for (const o of list) {
    if (o.visible === false) continue
    const area = 2 * (o.size.x * o.size.y + o.size.x * o.size.z + o.size.y * o.size.z)
    A += area * abs(o.material)
  }
  return A > 0 ? 0.161 * s.volume / A : 0
}

/** RT60 по всем полосам. */
export function sabineBands(room) {
  return BANDS.map((_, i) => sabineRT60(room, i))
}

/** Первые собственные (модальные) частоты комнаты. */
export function roomModes(room, count = 5) {
  const r = room || state.room
  const c = speedOfSound(r)
  const dims = [r.width, r.height, r.depth]
  const out = []
  for (let p = 0; p <= 2; p++)
    for (let q = 0; q <= 2; q++)
      for (let n = 0; n <= 2; n++) {
        if (!p && !q && !n) continue
        out.push({ mode: [p, q, n], f: (c / 2) * Math.hypot(p / dims[0], q / dims[1], n / dims[2]) })
      }
  return out.sort((a, b) => a.f - b.f).slice(0, count)
}

/* ---------------- объекты сцены ---------------- */

export const OBJECT_DEFAULTS = {
  box: { size: { x: 1, y: 1, z: 1 }, name: 'Куб', material: 'woodSolid' },
  panel: { size: { x: 1.2, y: 1.2, z: 0.08 }, name: 'Панель', material: 'acoustic' },
  sphere: { size: { x: 0.8, y: 0.8, z: 0.8 }, name: 'Сфера', material: 'plastic' },
  cylinder: { size: { x: 0.6, y: 1.4, z: 0.6 }, name: 'Цилиндр', material: 'woodSolid' },
  cone: { size: { x: 0.8, y: 1.2, z: 0.8 }, name: 'Конус', material: 'plastic' },
}

function nextObjectId() {
  let max = 0
  for (const o of state.objects) {
    const n = parseInt(String(o.id).replace(/\D/g, ''), 10)
    if (Number.isFinite(n)) max = Math.max(max, n)
  }
  return 'obj' + (max + 1)
}

/** Добавить примитив. */
export function addObject(type = 'box', overrides = {}) {
  const def = OBJECT_DEFAULTS[type] || OBJECT_DEFAULTS.box
  const n = state.objects.length
  const angle = n * 2.399
  const radius = Math.min(state.room.width, state.room.depth) * 0.25
  const obj = {
    id: nextObjectId(),
    type,
    name: def.name + ' ' + (n + 1),
    pos: {
      x: round3(Math.cos(angle) * radius),
      y: round3(def.size.y / 2),
      z: round3(Math.sin(angle) * radius),
    },
    rot: { x: 0, y: 0, z: 0 },
    size: { ...def.size },
    color: '#8b93a5',
    material: def.material,
    opacity: 1,
    wireframe: false,
    visible: true,
    ...overrides,
  }
  state.objects.push(obj)
  notify('objects', state.objects)
  return obj
}

export function getObject(id) { return state.objects.find((o) => o.id === id) }

export function objectIndex(id) { return state.objects.findIndex((o) => o.id === id) }

export function removeObject(id) {
  const i = objectIndex(id)
  if (i < 0) return false
  state.objects.splice(i, 1)
  notify('objects', state.objects)
  return true
}

export function duplicateObject(id) {
  const src = getObject(id)
  if (!src) return null
  const copy = JSON.parse(JSON.stringify(src))
  copy.id = nextObjectId()
  copy.name = src.name + ' (копия)'
  copy.pos.x = round3(copy.pos.x + 0.4)
  copy.pos.z = round3(copy.pos.z + 0.4)
  state.objects.push(copy)
  notify('objects', state.objects)
  return copy
}

export function clearObjects() {
  state.objects.length = 0
  notify('objects', state.objects)
}

export function touchObjects() { notify('objects', state.objects) }

function round3(v) { return Math.round(v * 1000) / 1000 }

function clamp(v, lo, hi) { return v < lo ? lo : v > hi ? hi : v }
