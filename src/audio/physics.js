/**
 * Прямой звук и ранние зеркальные отражения — по октавным полосам.
 *
 * Эта часть считается каждый кадр: она отвечает за локализацию, доплер и
 * точные задержки. Плотное диффузное поле собирает симуляция (simulation.js),
 * из неё строится импульсная характеристика для свёртки.
 *
 * Каждый путь несёт вектор амплитуд по полосам 125…8000 Гц: там уже учтены
 * расстояние, поглощение материалов, затухание в воздухе и преграды.
 * Перед отправкой в DSP полосы сворачиваются в три (низ / середина / верх) —
 * столько фильтров спатиализатор успевает считать на каждый отвод.
 *
 * Система координат: X — вправо, Y — вверх, Z — на зрителя.
 * Слушатель смотрит в -Z при yaw = 0.
 */
import { MATERIALS, BANDS, BAND_COUNT } from './materials.js'
import { directOcclusion, pathOcclusion } from './occlusion.js'
import { woodworthItd } from './head.js'

const DEG = Math.PI / 180

/** Тень головы для дальнего уха, дБ по полосам. */
const SHADOW_DB = [1.5, 3, 6, 9, 13, 17, 19]
/** Ослабление источника, находящегося строго сзади, дБ по полосам. */
const REAR_DB = [0, 0.5, 1.5, 3, 5, 7, 8]
/**
 * Насколько выражена направленность источника по полосам: на низах любой
 * реальный излучатель почти всенаправлен, на верхах — узкий.
 */
const DIRECTIVITY_WEIGHT = [0.15, 0.3, 0.5, 0.7, 0.85, 0.95, 1]
const DIRECTIVITY_FLOOR = 0.03       // −30 дБ: «задняя» сторона не идеально глухая
const MIN_DELAY = 0.0005

/** Стены комнаты как плоскости с материалом. */
export function roomPlanes(room) {
  const hw = room.width / 2, hd = room.depth / 2
  return [
    { id: 'west', axis: 'x', value: -hw, material: room.walls },
    { id: 'east', axis: 'x', value: hw, material: room.walls },
    { id: 'north', axis: 'z', value: -hd, material: room.walls },
    { id: 'south', axis: 'z', value: hd, material: room.walls },
    { id: 'floor', axis: 'y', value: 0, material: room.floor },
    { id: 'ceiling', axis: 'y', value: room.height, material: room.ceiling },
  ]
}

/** Затухание воздуха по полосам на дистанции (амплитуда). enabled = false — без потерь. */
export function airBands(air, dist, enabled = true) {
  const out = new Float64Array(BAND_COUNT)
  for (let b = 0; b < BAND_COUNT; b++) {
    out[b] = enabled ? Math.pow(10, -(air.alphaAt(BANDS[b]) * dist) / 20) : 1
  }
  return out
}

/**
 * Направленность источника: усиление по полосам для луча, уходящего из
 * источника в направлении emit (единичный вектор). Источник смотрит в −Z
 * при yaw = 0 и поворачивается вокруг Y (как стрелка в сцене).
 * Для «omni» возвращает null — множитель 1.
 */
export function directivityBands(source, emit) {
  const kind = source && source.directivity
  if (!kind || kind === 'omni') return null
  const yaw = (source.yaw || 0) * DEG
  const cos = -Math.sin(yaw) * emit[0] - Math.cos(yaw) * emit[2]
  const card = 0.5 * (1 + clamp(cos, -1, 1))
  const pattern = Math.max(DIRECTIVITY_FLOOR, kind === 'shotgun' ? card ** 4 : card)
  const out = new Float64Array(BAND_COUNT)
  for (let b = 0; b < BAND_COUNT; b++) {
    const w = DIRECTIVITY_WEIGHT[b]
    out[b] = (1 - w) + w * pattern
  }
  return out
}

/** Прямой путь: расстояние, воздух, преграды (проход сквозь + дифракция). */
export function computeDirect(state, scene, air) {
  const c = air.c
  const S = [state.source.x, state.source.y, state.source.z]
  const L = [state.listener.x, state.listener.y, state.listener.z]
  const dx = S[0] - L[0], dy = S[1] - L[1], dz = S[2] - L[2]
  const dist = Math.hypot(dx, dy, dz) || 1e-6
  const minD = Math.max(0.05, state.audio.minDistance ?? 0.3)

  const occ = state.audio.occlusion === false
    ? { gain: new Float64Array(BAND_COUNT).fill(1), extraDelay: 0, blocked: false, attenuationDb: 0 }
    : directOcclusion(scene, S, L, c)

  const spread = (state.audio.directGain ?? 1) / Math.max(minD, dist)
  const airG = airBands(air, dist, state.audio.air !== false)
  const dirG = directivityBands(state.source, [-dx / dist, -dy / dist, -dz / dist])
  const bands = new Float64Array(BAND_COUNT)
  for (let b = 0; b < BAND_COUNT; b++) bands[b] = spread * airG[b] * occ.gain[b] * (dirG ? dirG[b] : 1)

  return {
    id: 'direct',
    order: 0,
    dist,
    delay: dist / c + occ.extraDelay,
    bands,
    dir: [dx / dist, dy / dist, dz / dist],
    occlusion: occ,
  }
}

/**
 * Зеркальные источники: точные ранние отражения от поверхностей комнаты.
 * Порядок 1 — 6 путей, порядок 2 — ещё 18 (12 через две соседние стены
 * и 6 «осевых» между параллельными: запад → восток и т. п.).
 *
 * Каждая цепочка проверяется целиком: точки отражения ищутся от слушателя
 * назад и обязаны лежать на своей стене. Из пары порядков (p, q) / (q, p)
 * для соседних стен геометрически годен только один — второй отсеивается,
 * поэтому дублей нет (на рёбрах их дополнительно ловит проверка образа).
 */
export function computeImagePaths(state, scene, air, order = 1) {
  const room = state.room
  const c = air.c
  const S = [state.source.x, state.source.y, state.source.z]
  const L = [state.listener.x, state.listener.y, state.listener.z]
  const planes = roomPlanes(room)
  const minD = Math.max(0.05, state.audio.minDistance ?? 0.3)
  const reflGain = state.audio.reflectionGain ?? 1
  const airOn = state.audio.air !== false
  const paths = []
  const images = new Set()

  const add = (reflections) => {
    const chain = imageChain(S, L, reflections, room)
    if (!chain) return
    const { image: pos, points } = chain
    const key = pos.map((v) => v.toFixed(6)).join(',')
    if (images.has(key)) return
    images.add(key)

    const dx = pos[0] - L[0], dy = pos[1] - L[1], dz = pos[2] - L[2]
    const dist = Math.hypot(dx, dy, dz) || 1e-6
    const hit = points[points.length - 1]

    const bands = new Float64Array(BAND_COUNT)
    const airG = airBands(air, dist, airOn)
    const p0 = points[0]
    const e = [p0[0] - S[0], p0[1] - S[1], p0[2] - S[2]]
    const el = Math.hypot(e[0], e[1], e[2]) || 1e-9
    const dirG = directivityBands(state.source, [e[0] / el, e[1] / el, e[2] / el])
    const spread = reflGain / Math.max(minD, dist)
    for (let b = 0; b < BAND_COUNT; b++) {
      let refl = 1
      for (const p of reflections) {
        const m = MATERIALS[p.material] || MATERIALS.drywall
        // зеркально уходит только незарассеянная доля: (1 − α)(1 − s).
        // Рассеянная часть не теряется — её подхватывает симуляция поля.
        const spec = (1 - m.absorption[b]) * (1 - m.scattering[b])
        refl *= Math.sqrt(Math.max(0.002, spec))
      }
      bands[b] = spread * airG[b] * refl * (dirG ? dirG[b] : 1)
    }

    if (scene && scene.objects.length && state.audio.occlusion !== false) {
      const legs = [S, ...points, L]
      for (let k = 0; k + 1 < legs.length; k++) {
        const g = pathOcclusion(scene, legs[k], legs[k + 1])
        for (let b = 0; b < BAND_COUNT; b++) bands[b] *= g[b]
      }
      let sum = 0
      for (let b = 0; b < BAND_COUNT; b++) sum += bands[b]
      if (sum < 1e-7) return
    }

    paths.push({
      id: 'r:' + reflections.map((p) => p.id).join('>'),
      order: reflections.length,
      wall: reflections[reflections.length - 1].id,
      dist,
      delay: dist / c,
      bands,
      hit,
      points,
      dir: [dx / dist, dy / dist, dz / dist],
    })
  }

  if (order >= 1) for (const p of planes) add([p])
  if (order >= 2) {
    for (const p of planes) {
      for (const q of planes) {
        if (q.id !== p.id) add([p, q])
      }
    }
  }
  return paths
}

/**
 * Образ источника для цепочки стен и точки отражения на них (по порядку
 * от источника). null — цепочка геометрически невозможна.
 */
function imageChain(S, L, reflections, room) {
  const imgs = [S]
  for (const p of reflections) imgs.push(mirror(imgs[imgs.length - 1], p))
  const points = new Array(reflections.length)
  let target = L
  for (let k = reflections.length - 1; k >= 0; k--) {
    const h = hitPoint(imgs[k + 1], target, reflections[k])
    if (!h || !onRoomSurface(h, room)) return null
    points[k] = h
    target = h
  }
  return { image: imgs[imgs.length - 1], points }
}

/** Точка лежит на границе коробки (с допуском), а не за её пределами. */
function onRoomSurface(h, room) {
  const tol = 1e-7
  return Math.abs(h[0]) <= room.width / 2 + tol &&
    Math.abs(h[2]) <= room.depth / 2 + tol &&
    h[1] >= -tol && h[1] <= room.height + tol
}

function mirror(p, plane) {
  const out = [p[0], p[1], p[2]]
  const i = plane.axis === 'x' ? 0 : plane.axis === 'y' ? 1 : 2
  out[i] = 2 * plane.value - p[i]
  return out
}

/** Пересечение отрезка img → L с плоскостью стены (null, если не на отрезке). */
function hitPoint(img, L, plane) {
  const i = plane.axis === 'x' ? 0 : plane.axis === 'y' ? 1 : 2
  const denom = L[i] - img[i]
  if (Math.abs(denom) < 1e-9) return null
  const t = (plane.value - img[i]) / denom
  if (t < 0 || t > 1) return null
  const out = [
    img[0] + (L[0] - img[0]) * t,
    img[1] + (L[1] - img[1]) * t,
    img[2] + (L[2] - img[2]) * t,
  ]
  out[i] = plane.value
  return out
}

/** Перевод мирового направления в систему слушателя (yaw, затем pitch). */
export function toListenerFrame(dir, listener) {
  const yaw = -listener.yaw * DEG
  const pitch = -listener.pitch * DEG
  const cy = Math.cos(yaw), sy = Math.sin(yaw)
  const x1 = dir[0] * cy - dir[2] * sy
  const z1 = dir[0] * sy + dir[2] * cy
  const cp = Math.cos(pitch), sp = Math.sin(pitch)
  const y2 = dir[1] * cp - z1 * sp
  const z2 = dir[1] * sp + z1 * cp
  return [x1, y2, z2]
}

/**
 * Бинауральные отводы: задержка на каждое ухо и усиление в трёх полосах.
 * Голова моделируется сферой: ITD по Вудворту, тень головы — частотно-зависимая
 * (низ огибает голову, верх экранируется), ушная раковина даёт вырез по высоте.
 */
export function binauralTaps(paths, state, air) {
  const a = Math.max(0.06, state.listener.headSize)
  const au = state.audio
  const c = air.c
  const baseDelay = a / c
  const taps = []
  const band = new Float64Array(BAND_COUNT)

  for (let pi = 0; pi < paths.length; pi++) {
    const path = paths[pi]
    const src = path.bands
    let peak = 0
    for (let b = 0; b < BAND_COUNT; b++) if (src[b] > peak) peak = src[b]
    if (peak < 1e-6) continue

    const d = toListenerFrame(path.dir, state.listener)
    const el = Math.asin(clamp(d[1], -1, 1))
    const rear = Math.max(0, d[2])

    // Вудворт по латеральному углу: перед/зад симметричны, сзади ITD → 0
    const itd = au.itd ? woodworthItd(d[0], a, c) : 0

    const delayL = path.delay + baseDelay + itd / 2
    const delayR = path.delay + baseDelay - itd / 2

    // --- полосы для каждого уха
    const gl = [0, 0, 0]
    const gr = [0, 0, 0]
    for (let b = 0; b < BAND_COUNT; b++) {
      let v = src[b]
      if (au.pinna && rear > 0) v *= Math.pow(10, -(REAR_DB[b] * rear) / 20)
      let vl = v
      let vr = v
      if (au.shadow) {
        vl *= Math.pow(10, -(SHADOW_DB[b] * (1 + d[0]) / 2) / 20)
        vr *= Math.pow(10, -(SHADOW_DB[b] * (1 - d[0]) / 2) / 20)
      }
      band[b] = v
      const g = b <= 1 ? 0 : b <= 4 ? 1 : 2
      gl[g] += vl
      gr[g] += vr
    }
    gl[0] /= 2; gr[0] /= 2         // 125, 250
    gl[1] /= 3; gr[1] /= 3         // 500, 1k, 2k
    gl[2] /= 2; gr[2] /= 2         // 4k, 8k

    const isDirect = path.order === 0
    taps.push({
      id: path.id ?? (isDirect ? 'direct' : 'p' + pi),
      direct: isDirect,
      dl: delayL, dr: delayR,
      gl, gr,
      notch: isDirect && au.pinna ? clamp(7600 + 3600 * Math.sin(el), 4500, 12000) : 0,
      notchDb: isDirect && au.pinna ? -9 - 4 * Math.cos(el) : 0,
      order: path.order,
      energy: gl[0] + gl[1] + gl[2] + gr[0] + gr[1] + gr[2],
      path,
    })
  }
  return taps
}

/**
 * Усилитель доплера («Доплер ×»). Физическая задержка уже даёт доплер ×1;
 * для ×N к задержке каждого пути добавляется интеграл (N − 1)·Δзадержки,
 * поэтому скорость изменения задержки (а значит, сдвиг тона) умножается
 * на N и при постоянной скорости источника. Добавка медленно стекает к нулю
 * (τ = leak), чтобы время прихода не уплывало навсегда, и ограничена.
 * Телепорты (скачок задержки > teleport за кадр) не усиливаются — их
 * спатиализатор отрабатывает кроссфейдом. Путь узнаётся по tap.id.
 */
export function createDopplerShaper({ leak = 2, maxExtra = 0.3, teleport = 0.05 } = {}) {
  const tracks = new Map()
  const seen = new Set()
  return {
    reset() { tracks.clear() },
    apply(taps, au, dt) {
      if (!au.doppler) { tracks.clear(); return }
      const amount = au.dopplerAmount ?? 1
      const decay = dt > 0 ? Math.exp(-dt / leak) : 1
      seen.clear()
      for (let i = 0; i < taps.length; i++) {
        const t = taps[i]
        const id = t.id ?? i
        const mid = (t.dl + t.dr) / 2
        let tr = tracks.get(id)
        if (!tr) {
          tr = { mid, extra: 0 }
          tracks.set(id, tr)
        } else {
          const dm = mid - tr.mid
          tr.extra *= decay
          if (Math.abs(dm) < teleport) tr.extra += (amount - 1) * dm
          tr.mid = mid
        }
        tr.extra = clamp(tr.extra, -(Math.min(t.dl, t.dr) - MIN_DELAY), maxExtra)
        t.dl += tr.extra
        t.dr += tr.extra
        seen.add(id)
      }
      for (const id of tracks.keys()) if (!seen.has(id)) tracks.delete(id)
    },
  }
}

/**
 * Уровень посыла в резервный ревербератор (когда свёртка выключена).
 * В диффузном поле уровень почти не зависит от расстояния.
 */
export function reverbSend(state) {
  const r = state.room
  const V = r.width * r.depth * r.height
  const S = 2 * (r.width * r.depth + r.width * r.height + r.depth * r.height)
  const mid = (key) => (MATERIALS[key] || MATERIALS.drywall).absorption[2]
  const aMean = (
    mid(r.walls) * 2 * (r.width * r.height + r.depth * r.height) +
    mid(r.floor) * r.width * r.depth +
    mid(r.ceiling) * r.width * r.depth
  ) / S
  const A = Math.max(1e-3, S * aMean)
  const R = A / Math.max(0.02, 1 - aMean)
  return { level: clamp(Math.sqrt(4 / R) * 1.6, 0.02, 1.2), V, S, meanFreePath: (4 * V) / S }
}

export function clamp(v, lo, hi) { return v < lo ? lo : v > hi ? hi : v }
