/**
 * Центральное состояние сцены.
 * Всё, что видно на экране, выводится отсюда; модули подписываются на изменения.
 * Пути указываются точками: set('room.width', 8).
 */

import { createAirModel, AIR_PRESETS, pressureFromAltitude, altitudeFromPressure } from './audio/air.js'

export { AIR_PRESETS, pressureFromAltitude, altitudeFromPressure }

/** Акустические материалы. alpha — коэффициент поглощения (~500 Гц), пригодится физике. */
export const MATERIALS = {
  concrete: { label: 'Бетон',         alpha: 0.02, color: 0x8e9199, rough: 0.95, metal: 0.0 },
  brick:    { label: 'Кирпич',        alpha: 0.03, color: 0x9c6a56, rough: 0.92, metal: 0.0 },
  drywall:  { label: 'Гипсокартон',   alpha: 0.10, color: 0xd8d4cc, rough: 0.90, metal: 0.0 },
  wood:     { label: 'Дерево',        alpha: 0.15, color: 0xa8763f, rough: 0.70, metal: 0.0 },
  glass:    { label: 'Стекло',        alpha: 0.04, color: 0x9fc7d6, rough: 0.08, metal: 0.0 },
  carpet:   { label: 'Ковролин',      alpha: 0.45, color: 0x6b5b73, rough: 1.00, metal: 0.0 },
  curtain:  { label: 'Ткань / штора', alpha: 0.55, color: 0x4a5a6e, rough: 1.00, metal: 0.0 },
  acoustic: { label: 'Акуст. панель', alpha: 0.85, color: 0x2f3540, rough: 1.00, metal: 0.0 },
  metal:    { label: 'Металл',        alpha: 0.01, color: 0xb8bcc4, rough: 0.28, metal: 0.85 },
}

export const ROOM_PRESETS = {
  studio:    { label: 'Студия',         width: 5,   depth: 6,   height: 3.0, walls: 'acoustic', floor: 'wood',     ceiling: 'acoustic' },
  living:    { label: 'Гостиная',       width: 6,   depth: 8,   height: 2.9, walls: 'drywall',  floor: 'carpet',   ceiling: 'drywall' },
  hall:      { label: 'Концертный зал', width: 18,  depth: 26,  height: 12,  walls: 'wood',     floor: 'wood',     ceiling: 'drywall' },
  garage:    { label: 'Гараж',          width: 6,   depth: 7,   height: 3.2, walls: 'concrete', floor: 'concrete', ceiling: 'concrete' },
  cathedral: { label: 'Собор',          width: 22,  depth: 40,  height: 24,  walls: 'brick',    floor: 'concrete', ceiling: 'brick' },
  booth:     { label: 'Кабина',         width: 2.2, depth: 2.2, height: 2.4, walls: 'acoustic', floor: 'carpet',   ceiling: 'acoustic' },
}


export const LIGHT_PRESETS = {
  studio:  'Студийный',
  warm:    'Тёплый',
  neutral: 'Нейтральный',
  night:   'Ночь',
  club:    'Клуб',
}

export const DEFAULT_STATE = {
  room: {
    preset: 'custom',
    width: 8, depth: 10, height: 3.2,
    walls: 'drywall', floor: 'wood', ceiling: 'drywall',
    ceilingVisible: false,
    wallOpacity: 0.55,
    airPreset: 'room',
    temperature: 20,      // °C
    humidity: 45,         // %
    pressure: 101.325,    // кПа
    altitude: 0,          // м над уровнем моря (задаёт давление)
  },
  source: {
    x: 2, y: 1.4, z: -2.5,
    color: '#ff6b4a',
    size: 0.18,
    waves: true,
    waveSpeed: 1.0,
    directivity: 'omni',
    yaw: 0,
    gain: 0.8,
  },
  listener: {
    x: 0, y: 1.6, z: 2.5,
    yaw: 0,
    pitch: 0,
    headSize: 0.11,
    showCone: true,
  },
  visual: {
    grid: true,
    rays: true,
    rayPaths: true,
    wavefront: true,        // фронт волны идёт с реальной скоростью звука
    wavefrontSlow: 60,      // во сколько раз замедлить показ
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
  objects: [],
  camera: {
    autoRotate: false,
    autoRotateSpeed: 0.6,
    fov: 55,
  },
  audio: {
    enabled: false,
    master: 0.7,
    signal: 'pink',      // pink | clicks | sweep | sine | file
    freq: 440,
    itd: true,           // межушная задержка (модель Вудворта)
    shadow: true,        // затенение головой (ILD + фильтр)
    pinna: true,         // ушная раковина: высота и перед/зад
    air: true,           // воздушное поглощение с расстоянием
    doppler: true,       // сдвиг высоты при движении
    reflections: true,   // ранние отражения (зеркальные источники)
    order: 1,            // порядок отражений: 1 или 2
    reflectionGain: 0.9,
    reverb: true,        // поздняя реверберация (FDN)
    reverbMix: 1.0,
    damping: 0.5,        // демпфирование ВЧ в хвосте
    minDistance: 0.3,    // ближе этого расстояния громкость не растёт
    dopplerAmount: 1.0,  // 1 — честная физика, больше — утрированный эффект
    rays: true,          // трассировка лучей (диффузное поле + влияние объектов)
    rayCount: 256,       // сколько лучей выпускать за прогон
    rayOrder: 12,        // максимум отражений на луч
    scatter: 0.3,        // доля диффузного рассеяния при отражении
    receiver: 0.4,       // радиус приёмника, м
    traceHz: 12,         // как часто пересчитывать трассировку
    track: null,         // id встроенного трека
  },
  movement: {
    mode: 'orbit',       // orbit | walk | drone
    walkSpeed: 1.6,
    runSpeed: 3.6,
    droneSpeed: 2.2,
    sensitivity: 0.14,
    eyeHeight: 1.65,
    headBob: true,
    collide: true,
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

/* ---------- сохранение ---------- */

const LS_KEY = 'd3sound.scene.v1'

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

/* ---------- производные величины (простая физика) ---------- */

let airCache = { key: '', model: null }

/**
 * Модель воздуха для комнаты: скорость звука, плотность, импеданс, поглощение.
 * Пересчитывается только при изменении параметров среды.
 */
export function airOf(room) {
  const r = room || state.room
  const t = r.temperature ?? 20
  const h = r.humidity ?? 45
  const p = r.pressure ?? 101.325
  const key = t + '|' + h + '|' + p
  if (airCache.key !== key) airCache = { key, model: createAirModel(t, h, p) }
  return airCache.model
}

/** Скорость звука в воздухе, м/с (температура, влажность, давление). */
export function speedOfSound(room) {
  if (typeof room === 'number') return airOf({ ...state.room, temperature: room }).c
  return airOf(room).c
}

/** Оценка RT60 по Сэбину — предварительная, без частотной зависимости. */
export function sabineRT60(room) {
  const r = room || state.room
  const V = r.width * r.depth * r.height
  const aWalls = (MATERIALS[r.walls] || {}).alpha ?? 0.1
  const aFloor = (MATERIALS[r.floor] || {}).alpha ?? 0.1
  const aCeil = (MATERIALS[r.ceiling] || {}).alpha ?? 0.1
  const sWalls = 2 * r.width * r.height + 2 * r.depth * r.height
  const sFloor = r.width * r.depth
  const A = sWalls * aWalls + sFloor * aFloor + sFloor * aCeil
  return A > 0 ? 0.161 * V / A : 0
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

/* ---------- объекты сцены ---------- */

export const OBJECT_DEFAULTS = {
  box:      { size: { x: 1, y: 1, z: 1 },       name: 'Куб' },
  panel:    { size: { x: 1.2, y: 1.2, z: 0.08 }, name: 'Панель' },
  sphere:   { size: { x: 0.8, y: 0.8, z: 0.8 },  name: 'Сфера' },
  cylinder: { size: { x: 0.6, y: 1.4, z: 0.6 },  name: 'Цилиндр' },
  cone:     { size: { x: 0.8, y: 1.2, z: 0.8 },  name: 'Конус' },
}

function nextObjectId() {
  let max = 0
  for (const o of state.objects) {
    const n = parseInt(String(o.id).replace(/\D/g, ''), 10)
    if (Number.isFinite(n)) max = Math.max(max, n)
  }
  return 'obj' + (max + 1)
}

/** Добавить примитив. Возвращает созданный объект. */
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
    material: 'drywall',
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

/** Сообщить об изменении объекта (после правки полей напрямую). */
export function touchObjects() { notify('objects', state.objects) }

function round3(v) { return Math.round(v * 1000) / 1000 }
