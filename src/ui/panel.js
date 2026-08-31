import {
  MATERIALS, BANDS, ROOM_PRESETS, LIGHT_PRESETS, OBJECT_DEFAULTS, AIR_PRESETS,
  pressureFromAltitude, altitudeFromPressure, applyRoomPreset, materialGroups,
  getState, get, set, patch, addObject, removeObject, duplicateObject, clearObjects, objectIndex,
  saveLocal, loadLocal, resetState, exportJSON, importJSON, sabineRT60,
  LEVELS, buildLevel, applyLevel, setDoorOpen,
} from '../state.js'
import { folder, slider, select, toggle, color, text, buttons, note, el, refreshAll, group, disposeGroup } from './controls.js'
import { SIGNALS } from '../audio/signals.js'
import { TRACKS } from '../audio/tracks.js'

const materialOptions = (() => {
  const out = {}
  for (const list of Object.values(materialGroups())) {
    for (const [key, label] of list) out[key] = label + ' · a500 ' + MATERIALS[key].absorption[2]
  }
  return out
})()

/** Полная карточка материала: поглощение по октавам, изоляция, конструкция. */
function describeMaterial(key) {
  const m = MATERIALS[key]
  if (!m) return ''
  const fmt = (arr, digits) => arr.map((v) => v.toFixed(digits)).join(' ')
  return '<b>' + m.label + '</b><br>' + m.construction + '<br>'
    + '<span class="mono">&alpha; ' + fmt(m.absorption, 2) + '</span><br>'
    + '<span class="mono">s ' + fmt(m.scattering, 2) + '</span><br>'
    + '<span class="mono">R ' + m.transmission.map((v) => Math.round(v)).join(' ') + ' дБ</span><br>'
    + '<span class="dim">полосы 125 250 500 1к 2к 4к 8к Гц · '
    + m.density + ' кг/м³ · ' + Math.round(m.thickness * 1000) + ' мм</span>'
}

const TYPE_LABELS = {
  box: 'Куб / ящик',
  panel: 'Панель',
  sphere: 'Сфера',
  cylinder: 'Цилиндр',
  cone: 'Конус',
}

const TYPE_ICONS = { box: '⬛', panel: '▭', sphere: '⚪', cylinder: '⬮', cone: '🔺' }

/**
 * Панель настроек. api — колбэки в приложение:
 * setView, fitScene, randomizeSource, faceSource, selectObject, getSelectedId, dropToFloor, toast.
 */
export function buildPanel(root, api) {
  root.innerHTML = ''
  group(null)

  /* ------------------------- уровень ------------------------- */
  const lvl = folder(root, 'Помещение', '🗺️', true)
  const lvlNote = note(lvl, '')
  const renderLevelNote = () => {
    const id = get('level.id')
    const lv = id ? buildLevel(id) : null
    lvlNote.innerHTML = lv
      ? '<b>' + lv.label + '</b><br>' + lv.description
      : 'Комната-коробка: габариты и материалы задаются вручную ниже. '
        + 'Уровни — произвольная геометрия со стенами, проёмами и дверями.'
  }
  select(lvl, {
    label: 'Тип', path: 'level.id',
    options: { '': 'Комната (коробка)', ...Object.fromEntries(Object.entries(LEVELS).map(([k, v]) => [k, v.label])) },
    onChange: (id) => {
      api.selectObject(null)
      applyLevel(id || null)
      renderLevelNote()
      api.fitScene()
      refreshAll()
    },
  })
  toggle(lvl, {
    label: 'Дверь открыта', path: 'level.doorOpen',
    onChange: (open) => { setDoorOpen(open); refreshAll() },
  })
  renderLevelNote()

  /* ------------------------- комната ------------------------- */
  const room = folder(root, 'Комната-коробка', '🏠', false)

  const presetNote = note(room, '')
  const renderPresetNote = () => {
    const p = ROOM_PRESETS[get('room.preset')]
    presetNote.innerHTML = p
      ? '<b>' + p.label + '</b> · ' + p.width + '×' + p.depth + '×' + p.height + ' м<br>' + p.construction
      : 'Своя комната: габариты и конструкции заданы вручную.'
  }
  select(room, {
    label: 'Помещение', path: 'room.preset',
    options: { custom: 'Своё', ...Object.fromEntries(Object.entries(ROOM_PRESETS).map(([k, p]) => [k, p.label])) },
    onChange: (key) => {
      if (!ROOM_PRESETS[key]) return
      api.selectObject(null)
      applyRoomPreset(key, { withFurniture: true })
      api.fitScene()
      renderPresetNote()
      refreshAll()
    },
  })
  buttons(room, [
    {
      label: 'Только комната', title: 'Габариты и конструкции без мебели',
      onClick: () => {
        const key = get('room.preset')
        if (!ROOM_PRESETS[key]) return
        api.selectObject(null)
        applyRoomPreset(key, { withFurniture: false })
        api.fitScene(); refreshAll()
      },
    },
    {
      label: 'Обставить', title: 'Вернуть обстановку пресета',
      onClick: () => {
        const key = get('room.preset')
        if (!ROOM_PRESETS[key]) return
        api.selectObject(null)
        applyRoomPreset(key, { withFurniture: true })
        refreshAll()
      },
    },
  ])
  renderPresetNote()

  const markCustom = () => set('room.preset', 'custom')
  slider(room, { label: 'Ширина, м', path: 'room.width', min: 1, max: 60, step: 0.1, onChange: markCustom })
  slider(room, { label: 'Глубина, м', path: 'room.depth', min: 1, max: 60, step: 0.1, onChange: markCustom })
  slider(room, { label: 'Высота, м', path: 'room.height', min: 1.8, max: 30, step: 0.1, onChange: markCustom })

  const wallInfo = note(room, '')
  select(room, {
    label: 'Стены', path: 'room.walls', options: materialOptions,
    onChange: () => { markCustom(); wallInfo.innerHTML = describeMaterial(get('room.walls')) },
  })
  wallInfo.innerHTML = describeMaterial(get('room.walls'))

  const floorInfo = note(room, '')
  select(room, {
    label: 'Пол', path: 'room.floor', options: materialOptions,
    onChange: () => { markCustom(); floorInfo.innerHTML = describeMaterial(get('room.floor')) },
  })
  floorInfo.innerHTML = describeMaterial(get('room.floor'))

  const ceilInfo = note(room, '')
  select(room, {
    label: 'Потолок', path: 'room.ceiling', options: materialOptions,
    onChange: () => { markCustom(); ceilInfo.innerHTML = describeMaterial(get('room.ceiling')) },
  })
  ceilInfo.innerHTML = describeMaterial(get('room.ceiling'))
  toggle(room, { label: 'Рисовать потолок', path: 'room.ceilingVisible' })
  slider(room, { label: 'Прозр. стен', path: 'room.wallOpacity', min: 0, max: 1, step: 0.01 })

  select(room, {
    label: 'Среда', path: 'room.airPreset',
    options: { custom: 'Своя', ...Object.fromEntries(Object.entries(AIR_PRESETS).map(([k, p]) => [k, p.label])) },
    onChange: (key) => {
      const a = AIR_PRESETS[key]
      if (!a) return
      patch({
        'room.temperature': a.temperature,
        'room.humidity': a.humidity,
        'room.pressure': a.pressure,
        'room.altitude': Math.round(altitudeFromPressure(a.pressure)),
      })
      refreshAll()
    },
  })
  const markAir = () => set('room.airPreset', 'custom')
  slider(room, { label: 'Температура, °C', path: 'room.temperature', min: -40, max: 90, step: 0.5, onChange: markAir })
  slider(room, { label: 'Влажность, %', path: 'room.humidity', min: 0, max: 100, step: 1, onChange: markAir })
  slider(room, {
    label: 'Давление, кПа', path: 'room.pressure', min: 20, max: 110, step: 0.1,
    onChange: (v) => { markAir(); set('room.altitude', Math.round(altitudeFromPressure(v))); refreshAll() },
  })
  slider(room, {
    label: 'Высота, м', path: 'room.altitude', min: 0, max: 8000, step: 10,
    onChange: (v) => { markAir(); set('room.pressure', Math.round(pressureFromAltitude(v) * 1000) / 1000); refreshAll() },
  })
  note(room, 'Скорость звука, плотность и поглощение ВЧ считаются из этих параметров (ISO 9613-1) и показаны в телеметрии справа.')
  buttons(room, [
    { label: 'Вписать вид', onClick: () => api.fitScene() },
    { label: 'Куб 6×6×3', onClick: () => { patch({ 'room.width': 6, 'room.depth': 6, 'room.height': 3, 'room.preset': 'custom' }); api.fitScene(); refreshAll() } },
  ])

  /* ------------------------- объекты ------------------------- */
  const objRoot = folder(root, 'Объекты', '📦', true)
  const addRow = el('div', 'btn-group btn-group--wrap', objRoot)
  for (const type of Object.keys(OBJECT_DEFAULTS)) {
    const btn = el('button', 'btn btn--icon', addRow)
    btn.innerHTML = `${TYPE_ICONS[type] || '▪'}<span>${TYPE_LABELS[type].split(' ')[0]}</span>`
    btn.title = 'Добавить: ' + TYPE_LABELS[type]
    btn.onclick = () => {
      const obj = addObject(type)
      api.selectObject(obj.id)
    }
  }
  const listBox = el('div', 'objlist', objRoot)
  const editorBox = el('div', null, objRoot)

  /** Пересобрать список объектов и редактор выбранного. */
  function rebuildObjects() {
    const state = getState()
    const selectedId = api.getSelectedId()

    listBox.innerHTML = ''
    if (!state.objects.length) {
      note(listBox, 'Пока пусто. Добавьте примитив кнопками выше — он появится в центре комнаты.')
    }
    for (const o of state.objects) {
      const rowEl = el('div', 'objrow' + (o.id === selectedId ? ' objrow--active' : ''), listBox)
      const name = el('button', 'objrow__name', rowEl)
      name.innerHTML = `<span>${TYPE_ICONS[o.type] || '▪'}</span> ${escapeHtml(o.name)}`
      name.onclick = () => api.selectObject(o.id)

      const eye = el('button', 'objrow__btn', rowEl)
      eye.textContent = o.visible === false ? '◌' : '◉'
      eye.title = 'Показать / скрыть'
      eye.onclick = () => { set(`objects.${objectIndex(o.id)}.visible`, o.visible === false); rebuildObjects() }

      const del = el('button', 'objrow__btn', rowEl)
      del.textContent = '✕'
      del.title = 'Удалить'
      del.onclick = () => { if (o.id === selectedId) api.selectObject(null); removeObject(o.id) }
    }

    if (state.objects.length > 1) {
      buttons(listBox, [{ label: 'Удалить все', onClick: () => { api.selectObject(null); clearObjects() } }])
    }

    disposeGroup('object-editor')
    editorBox.innerHTML = ''
    const obj = state.objects.find((o) => o.id === selectedId)
    if (!obj) {
      note(editorBox, 'Выберите объект в списке или кликните по нему в сцене. <b>G</b> — двигать, <b>R</b> — вращать, <b>T</b> — масштаб.')
      return
    }

    group('object-editor')
    const i = objectIndex(obj.id)
    const P = `objects.${i}.`

    text(editorBox, { label: 'Имя', path: P + 'name', onChange: () => rebuildObjects() })
    select(editorBox, {
      label: 'Тип', path: P + 'type', options: TYPE_LABELS,
      onChange: () => rebuildObjects(),
    })

    slider(editorBox, { label: 'X, м', path: P + 'pos.x', step: 0.05, bounds: () => halfBounds('width') })
    slider(editorBox, { label: 'Y, м', path: P + 'pos.y', step: 0.05, bounds: () => [0, get('room.height')] })
    slider(editorBox, { label: 'Z, м', path: P + 'pos.z', step: 0.05, bounds: () => halfBounds('depth') })
    slider(editorBox, { label: 'Поворот, °', path: P + 'rot.y', min: -180, max: 180, step: 1 })

    const mirror = (v) => { set(P + 'size.z', v) }
    if (obj.type === 'sphere') {
      slider(editorBox, { label: 'Диаметр, м', path: P + 'size.x', min: 0.05, max: 20, step: 0.05, onChange: (v) => { set(P + 'size.y', v); mirror(v) } })
    } else if (obj.type === 'cylinder' || obj.type === 'cone') {
      slider(editorBox, { label: 'Диаметр, м', path: P + 'size.x', min: 0.05, max: 20, step: 0.05, onChange: mirror })
      slider(editorBox, { label: 'Высота, м', path: P + 'size.y', min: 0.05, max: 30, step: 0.05 })
    } else {
      slider(editorBox, { label: 'Ширина, м', path: P + 'size.x', min: 0.02, max: 40, step: 0.05 })
      slider(editorBox, { label: 'Высота, м', path: P + 'size.y', min: 0.02, max: 30, step: 0.05 })
      slider(editorBox, { label: 'Глубина, м', path: P + 'size.z', min: 0.02, max: 40, step: 0.05 })
    }

    color(editorBox, { label: 'Цвет', path: P + 'color' })
    select(editorBox, { label: 'Материал', path: P + 'material', options: materialOptions })
    slider(editorBox, { label: 'Прозрачность', path: P + 'opacity', min: 0.05, max: 1, step: 0.01 })
    toggle(editorBox, { label: 'Каркас', path: P + 'wireframe' })
    toggle(editorBox, { label: 'Виден', path: P + 'visible', onChange: () => rebuildObjects() })

    buttons(editorBox, [
      { label: 'На пол', onClick: () => { api.dropToFloor(obj.id); refreshAll() } },
      { label: 'В центр', onClick: () => { patch({ [P + 'pos.x']: 0, [P + 'pos.z']: 0 }); refreshAll() } },
    ])
    buttons(editorBox, [
      { label: 'Дублировать', onClick: () => { const c = duplicateObject(obj.id); api.selectObject(c.id) } },
      { label: 'Удалить', onClick: () => { api.selectObject(null); removeObject(obj.id) } },
    ])
    group(null)
  }

  /* ------------------------- источник ------------------------- */
  const src = folder(root, 'Источник звука', '🔊', true)
  slider(src, { label: 'X, м', path: 'source.x', step: 0.05, bounds: () => halfBounds('width') })
  slider(src, { label: 'Y (высота)', path: 'source.y', step: 0.05, bounds: () => [0.05, get('room.height') - 0.05] })
  slider(src, { label: 'Z, м', path: 'source.z', step: 0.05, bounds: () => halfBounds('depth') })
  color(src, { label: 'Цвет', path: 'source.color' })
  slider(src, { label: 'Размер', path: 'source.size', min: 0.04, max: 0.6, step: 0.01 })
  slider(src, { label: 'Громкость', path: 'source.gain', min: 0, max: 1, step: 0.01 })
  toggle(src, { label: 'Волны', path: 'source.waves' })
  slider(src, { label: 'Скорость волн', path: 'source.waveSpeed', min: 0.2, max: 3, step: 0.05 })
  select(src, {
    label: 'Направленность', path: 'source.directivity',
    options: { omni: 'Всенаправленный', cardioid: 'Кардиоида', shotgun: 'Узкий луч' },
  })
  slider(src, { label: 'Поворот, °', path: 'source.yaw', min: -180, max: 180, step: 1 })
  buttons(src, [
    { label: 'В центр', onClick: () => { patch({ 'source.x': 0, 'source.z': 0, 'source.y': get('room.height') * 0.5 }); refreshAll() } },
    { label: 'Случайно', onClick: () => { api.randomizeSource(); refreshAll() } },
  ])

  /* ------------------------- слушатель ------------------------- */
  const lis = folder(root, 'Слушатель', '🎧', false)
  slider(lis, { label: 'X, м', path: 'listener.x', step: 0.05, bounds: () => halfBounds('width') })
  slider(lis, { label: 'Y (высота)', path: 'listener.y', step: 0.05, bounds: () => [0.05, get('room.height') - 0.05] })
  slider(lis, { label: 'Z, м', path: 'listener.z', step: 0.05, bounds: () => halfBounds('depth') })
  slider(lis, { label: 'Поворот, °', path: 'listener.yaw', min: -180, max: 180, step: 1 })
  slider(lis, { label: 'Наклон, °', path: 'listener.pitch', min: -60, max: 60, step: 1 })
  slider(lis, { label: 'Размер головы', path: 'listener.headSize', min: 0.06, max: 0.25, step: 0.005 })
  toggle(lis, { label: 'Конус направления', path: 'listener.showCone' })
  buttons(lis, [
    { label: 'Взгляд на источник', onClick: () => { api.faceSource(); refreshAll() } },
    { label: 'В центр', onClick: () => { patch({ 'listener.x': 0, 'listener.z': 0 }); refreshAll() } },
  ])

  /* ------------------------- движение ------------------------- */
  const move = folder(root, 'Движение по комнате', '🚶', true)
  const modeRow = el('div', 'btn-group', move)
  const MODES = [['orbit', 'Орбита', '🛰️'], ['walk', 'Ходьба', '🚶'], ['drone', 'Дрон', '🛸']]
  const modeButtons = {}
  for (const [id, label, icon] of MODES) {
    const btn = el('button', 'btn', modeRow)
    btn.innerHTML = icon + ' ' + label
    btn.onclick = () => { api.setMoveMode(id); refreshMovement(); if (id !== 'orbit') api.requestLock() }
    modeButtons[id] = btn
  }
  const moveNote = note(move, '')
  function refreshMovement() {
    const mode = get('movement.mode')
    for (const [id, btn] of Object.entries(modeButtons)) btn.classList.toggle('btn--accent', id === mode)
    moveNote.innerHTML = mode === 'orbit'
      ? 'Камера вокруг сцены. <b>M</b> — сменить режим.'
      : mode === 'walk'
        ? '<b>WASD</b> — идти, мышь — обзор, <b>Shift</b> — бег, <b>Esc</b> — выйти из захвата. Клик по сцене — снова захватить.'
        : '<b>WASD</b> — лететь туда, куда смотришь, <b>Space</b>/<b>C</b> — вверх и вниз, <b>Shift</b> — быстрее, <b>Esc</b> — выйти.'
  }
  slider(move, { label: 'Шаг, м/с', path: 'movement.walkSpeed', min: 0.5, max: 4, step: 0.1 })
  slider(move, { label: 'Бег, м/с', path: 'movement.runSpeed', min: 1, max: 8, step: 0.1 })
  slider(move, { label: 'Дрон, м/с', path: 'movement.droneSpeed', min: 0.4, max: 6, step: 0.1 })
  slider(move, { label: 'Чувств. мыши', path: 'movement.sensitivity', min: 0.02, max: 0.5, step: 0.01 })
  slider(move, { label: 'Высота глаз, м', path: 'movement.eyeHeight', min: 0.4, max: 2.2, step: 0.05 })
  toggle(move, { label: 'Покачивание', path: 'movement.headBob' })
  toggle(move, { label: 'Не сквозь объекты', path: 'movement.collide' })
  refreshMovement()

  /* ------------------------- визуал ------------------------- */
  const vis = folder(root, 'Визуал', '🎨', false)
  select(vis, { label: 'Освещение', path: 'visual.light', options: LIGHT_PRESETS })
  toggle(vis, { label: 'Стены', path: 'visual.walls' })
  toggle(vis, { label: 'Сетка пола', path: 'visual.grid' })
  toggle(vis, { label: 'Оси координат', path: 'visual.axes' })
  toggle(vis, { label: 'Связь и проекции', path: 'visual.link' })
  toggle(vis, { label: 'Зеркальные лучи', path: 'visual.rays' })
  toggle(vis, { label: 'Лучи трассировки', path: 'visual.rayPaths' })
  toggle(vis, { label: 'Фронт волны (физ.)', path: 'visual.wavefront' })
  slider(vis, { label: 'Замедление ×', path: 'visual.wavefrontSlow', min: 1, max: 400, step: 1 })
  toggle(vis, { label: 'Подписи', path: 'visual.labels' })
  toggle(vis, { label: 'Тени', path: 'visual.shadows' })
  toggle(vis, { label: 'Туман', path: 'visual.fog' })
  toggle(vis, { label: 'Свечение источника', path: 'visual.glow' })
  slider(vis, { label: 'Качество', path: 'visual.quality', min: 0.5, max: 2, step: 0.05 })
  color(vis, { label: 'Фон', path: 'visual.background' })

  /* ------------------------- камера ------------------------- */
  const cam = folder(root, 'Камера', '🎥', false)
  buttons(cam, [
    { label: 'Изо', onClick: () => api.setView('iso') },
    { label: 'Спереди', onClick: () => api.setView('front') },
    { label: 'Сбоку', onClick: () => api.setView('side') },
    { label: 'Сверху', onClick: () => api.setView('top') },
  ])
  slider(cam, { label: 'Угол обзора', path: 'camera.fov', min: 25, max: 95, step: 1 })
  toggle(cam, { label: 'Автоповорот', path: 'camera.autoRotate' })
  slider(cam, { label: 'Скорость', path: 'camera.autoRotateSpeed', min: 0.1, max: 4, step: 0.1 })

  /* ------------------------- аудио-движок ------------------------- */
  const aud = folder(root, 'Аудио-движок', '🎧', true)
  note(aud, 'Свой DSP в AudioWorklet: линии задержки на каждое ухо (ITD и доплер), затенение головой, ушная раковина, воздушное поглощение, зеркальные источники и FDN-реверберация из материалов комнаты. Наушники обязательны.')
  toggle(aud, { label: 'Включить', path: 'audio.enabled' })
  slider(aud, { label: 'Громкость', path: 'audio.master', min: 0, max: 1, step: 0.01 })
  select(aud, { label: 'Сигнал', path: 'audio.signal', options: SIGNALS, onChange: (v) => api.setSignal(v) })
  slider(aud, { label: 'Частота, Гц', path: 'audio.freq', min: 40, max: 4000, step: 1, onChange: () => api.setSignal(get('audio.signal')) })
  buttons(aud, [
    { label: '👏 Хлопок (Q)', accent: true, onClick: () => api.fireImpulse() },
    { label: 'Загрузить файл…', onClick: () => api.pickFile() },
  ])
  note(aud, 'Хлопок — одиночный импульс: слышно и видно, что звук идёт до слушателя реальное время (в соборе это уже больше 100 мс).')

  el('div', null, aud).innerHTML = '<p class="note" style="margin:4px 0 2px">Встроенные треки (Portal / Portal Stories: Mel):</p>'
  const trackGrid = el('div', 'btn-group btn-group--wrap', aud)
  const trackButtons = {}
  for (const t of TRACKS) {
    const btn = el('button', 'btn btn--icon', trackGrid)
    btn.innerHTML = `${t.icon}<span>${t.name}</span>`
    btn.title = t.album + ' — ' + t.name
    btn.onclick = () => { api.playTrack(t.id); refreshTracks() }
    trackButtons[t.id] = btn
  }
  function refreshTracks() {
    const cur = get('audio.track')
    const playing = get('audio.signal') === 'file'
    for (const [id, btn] of Object.entries(trackButtons)) btn.classList.toggle('btn--accent', playing && id === cur)
  }
  refreshTracks()

  const phys = folder(root, 'Физика звука', '🌐', true)
  toggle(phys, { label: 'ITD (задержка)', path: 'audio.itd' })
  toggle(phys, { label: 'Тень головы', path: 'audio.shadow' })
  toggle(phys, { label: 'Ушная раковина', path: 'audio.pinna' })
  toggle(phys, { label: 'Воздух', path: 'audio.air' })
  toggle(phys, { label: 'Доплер', path: 'audio.doppler' })
  toggle(phys, { label: 'Ранние отражения', path: 'audio.reflections' })
  select(phys, { label: 'Порядок', path: 'audio.order', options: { 1: '1-й (6 путей)', 2: '2-й (30 путей)' }, onChange: (v) => set('audio.order', Number(v)) })
  slider(phys, { label: 'Прямой звук ×', path: 'audio.directGain', min: 0.1, max: 3, step: 0.05 })
  slider(phys, { label: 'Уровень отраж.', path: 'audio.reflectionGain', min: 0, max: 2, step: 0.01 })
  slider(phys, { label: 'Доплер ×', path: 'audio.dopplerAmount', min: 0, max: 4, step: 0.05 })
  toggle(phys, { label: 'Преграды', path: 'audio.occlusion' })
  toggle(phys, { label: 'Реверберация', path: 'audio.reverb' })
  select(phys, {
    label: 'Хвост', path: 'audio.reverbMode',
    options: { convolution: 'Свёртка (симуляция)', fdn: 'FDN (эконом)' },
  })
  slider(phys, { label: 'Кол-во реверба', path: 'audio.reverbMix', min: 0, max: 2, step: 0.01 })
  slider(phys, { label: 'Демпфирование (FDN)', path: 'audio.damping', min: 0, max: 1, step: 0.01 })
  slider(phys, { label: 'Мин. дистанция', path: 'audio.minDistance', min: 0.05, max: 2, step: 0.05 })

  const sim = folder(root, 'Симуляция поля', '🌐', false)
  note(sim, 'Частицы летят из источника и отражаются, пока энергия не рассеется — сотни отражений на луч. '
    + 'Из накопленной энергии по октавам собирается импульсная характеристика; она подменяется в свёртке '
    + 'с плавным переходом. Стены и мебель звук не пропускают: энергия попадает в приёмник только при прямой видимости.')
  slider(sim, { label: 'Частиц', path: 'audio.rayCount', min: 128, max: 4096, step: 128 })
  slider(sim, { label: 'Длина ИХ, с', path: 'audio.irSeconds', min: 0.5, max: 5, step: 0.1 })
  slider(sim, { label: 'Шаг ИХ, мс', path: 'audio.binMs', min: 1, max: 10, step: 1 })
  slider(sim, { label: 'Приёмник, м', path: 'audio.receiver', min: 0.2, max: 1.5, step: 0.05 })
  slider(sim, { label: 'Пересчёт, с', path: 'audio.simInterval', min: 0.5, max: 15, step: 0.5 })
  slider(sim, { label: 'Порог смещения, м', path: 'audio.simMoveThreshold', min: 0.1, max: 3, step: 0.1 })
  buttons(sim, [{ label: 'Пересчитать поле', accent: true, onClick: () => api.rebuildField() }])
  note(phys, 'Все три множителя на 1.0 — физический баланс: на расстоянии больше критического '
    + 'радиуса поле по энергии сильнее прямого звука, так в реальной комнате и есть. '
    + 'В наушниках без слежения за головой это иногда мешает — тогда прибавьте прямой звук '
    + 'или убавьте реверб. Текущее соотношение видно в телеметрии («Прямой / поле»).')

  /* ------------------------- сцена ------------------------- */
  const scene = folder(root, 'Сцена', '💾', false)
  buttons(scene, [
    { label: 'Сохранить', accent: true, onClick: () => { saveLocal(); api.toast('Сцена сохранена') } },
    { label: 'Загрузить', onClick: () => { api.toast(loadLocal() ? 'Сцена загружена' : 'Нет сохранений'); refreshAll() } },
  ])
  buttons(scene, [
    { label: 'Экспорт JSON', onClick: () => exportJSON() },
    { label: 'Импорт JSON', onClick: () => importJSON() },
  ])
  buttons(scene, [
    { label: 'Сброс', onClick: () => { api.selectObject(null); resetState(); api.fitScene(); refreshAll() } },
  ])
  note(scene, 'Сцена — обычный JSON: комната, объекты, координаты и параметры аудио.')

  rebuildObjects()
  return { rebuildObjects, refreshMovement, refreshTracks }
}

function halfBounds(dim) {
  const half = get('room.' + dim) / 2
  return [-half, half]
}

function escapeHtml(s) {
  return String(s).replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]))
}

export { refreshAll }
