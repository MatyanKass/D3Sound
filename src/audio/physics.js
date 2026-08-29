/**
 * Акустическая геометрия сцены: пути звука и их превращение в бинауральные
 * параметры. Считается на главном потоке, результат уходит и в DSP-воркл,
 * и в визуализацию лучей.
 *
 * Система координат: X — вправо, Y — вверх, Z — на зрителя.
 * Слушатель смотрит в -Z при yaw = 0.
 */
import { MATERIALS, speedOfSound } from '../state.js'
import { occlusion } from './geometry.js'

const DEG = Math.PI / 180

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

/**
 * Зеркальные источники: точные ранние отражения от стен комнаты.
 * Каждый путь проверяется на перекрытие объектами (оба плеча).
 * Прямой путь считается отдельно в raytracer.directPath.
 */
export function computeImagePaths(state, scene, order = 1) {
  const room = state.room
  const c = speedOfSound(room.temperature)
  const S = [state.source.x, state.source.y, state.source.z]
  const L = [state.listener.x, state.listener.y, state.listener.z]
  const planes = roomPlanes(room)
  const minD = Math.max(0.05, state.audio.minDistance ?? 0.3)
  const paths = []

  const add = (pos, reflections) => {
    const dx = pos[0] - L[0], dy = pos[1] - L[1], dz = pos[2] - L[2]
    const dist = Math.hypot(dx, dy, dz) || 1e-6
    let refl = 1
    let alpha = 0
    for (const p of reflections) {
      const a = (MATERIALS[p.material] || MATERIALS.drywall).alpha
      refl *= Math.sqrt(Math.max(0.02, 1 - a))
      alpha = Math.max(alpha, a)
    }
    const hit = hitPoint(pos, L, reflections[reflections.length - 1])
    if (!hit) return
    // перекрытие объектами: источник → точка отражения → слушатель
    let block = 0
    if (scene && scene.objects.length) {
      block = Math.max(occlusion(scene, S, hit), occlusion(scene, hit, L))
    }
    if (block >= 0.999) return
    paths.push({
      order: reflections.length,
      wall: reflections[reflections.length - 1].id,
      dist,
      delay: dist / c,
      gain: refl * (1 - block) / Math.max(minD, dist),
      alpha,
      hit,
      dir: [dx / dist, dy / dist, dz / dist],
    })
  }

  if (order >= 1) {
    for (const p of planes) add(mirror(S, p), [p])
  }
  if (order >= 2) {
    for (const p of planes) {
      const img1 = mirror(S, p)
      for (const q of planes) {
        if (q.id === p.id || q.axis === p.axis) continue
        add(mirror(img1, q), [p, q])
      }
    }
  }
  return { c, paths }
}

function mirror(p, plane) {
  const out = [p[0], p[1], p[2]]
  const i = plane.axis === 'x' ? 0 : plane.axis === 'y' ? 1 : 2
  out[i] = 2 * plane.value - p[i]
  return out
}

/** Точка пересечения отрезка «зеркальный источник → слушатель» с плоскостью. */
function hitPoint(img, L, plane) {
  const i = plane.axis === 'x' ? 0 : plane.axis === 'y' ? 1 : 2
  const denom = L[i] - img[i]
  if (Math.abs(denom) < 1e-9) return null
  const t = (plane.value - img[i]) / denom
  if (t < 0 || t > 1) return null
  return [
    img[0] + (L[0] - img[0]) * t,
    img[1] + (L[1] - img[1]) * t,
    img[2] + (L[2] - img[2]) * t,
  ]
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
 * Воздушное поглощение: чем дальше, тем меньше высоких.
 * Грубая, но правдоподобная модель — частота среза одного полюса.
 */
export function airCutoff(dist, humidity = 50, temp = 20) {
  const dry = 1 + (60 - Math.min(90, humidity)) / 100
  const k = 0.055 * dry * (1 + Math.max(0, 25 - temp) * 0.004)
  return clamp(20000 / (1 + k * dist * dist * 0.35 + k * dist), 900, 20000)
}

/**
 * Бинауральные параметры путей: раздельные задержки и АЧХ для ушей.
 * Модель: сферическая голова (ITD по Вудворту), теневой фильтр по углу к уху,
 * ушная раковина как подвижный вырез для высоты, воздух и материал стены.
 *
 * paths — массив { delay, gain, dir, alpha, order, dist? }.
 */
export function binauralTaps(paths, state, c) {
  const a = Math.max(0.06, state.listener.headSize)
  const au = state.audio
  const baseDelay = a / c
  const taps = []

  for (const path of paths) {
    if (path.gain < 1e-5) continue
    const dist = path.dist ?? path.delay * c
    const d = toListenerFrame(path.dir, state.listener)
    const az = Math.atan2(d[0], -d[2])
    const el = Math.asin(clamp(d[1], -1, 1))
    const behind = d[2] > 0

    const thetaAbs = Math.min(Math.PI / 2, Math.abs(az))
    let itd = (a / c) * (thetaAbs + Math.sin(thetaAbs)) * Math.cos(el)
    if (az < 0) itd = -itd
    if (!au.itd) itd = 0

    const delayL = path.delay + baseDelay + itd / 2
    const delayR = path.delay + baseDelay - itd / 2

    const shadowR = clamp((1 + d[0]) / 2, 0, 1)
    const shadowL = clamp((1 - d[0]) / 2, 0, 1)

    let gainL = path.gain
    let gainR = path.gain
    let cutL = 20000
    let cutR = 20000

    if (au.shadow) {
      gainL *= 0.62 + 0.38 * shadowL
      gainR *= 0.62 + 0.38 * shadowR
      cutL = Math.min(cutL, 1400 + 17000 * Math.pow(shadowL, 1.6))
      cutR = Math.min(cutR, 1400 + 17000 * Math.pow(shadowR, 1.6))
    }

    if (behind && au.pinna) {
      const back = Math.min(1, d[2])
      cutL = Math.min(cutL, 20000 - 11000 * back)
      cutR = Math.min(cutR, 20000 - 11000 * back)
    }

    if (au.air) {
      const fAir = airCutoff(dist, state.room.humidity, state.room.temperature)
      cutL = harmonic(cutL, fAir)
      cutR = harmonic(cutR, fAir)
    }

    if (path.order > 0) {
      const fMat = 18000 - 15000 * (path.alpha || 0)
      cutL = harmonic(cutL, fMat)
      cutR = harmonic(cutR, fMat)
      const g = au.reflectionGain
      gainL *= g
      gainR *= g
    }

    const isDirect = path.order === 0
    taps.push({
      dl: delayL, dr: delayR,
      gl: gainL, gr: gainR,
      fl: cutL, fr: cutR,
      notch: isDirect && au.pinna ? clamp(7600 + 3600 * Math.sin(el), 4500, 12000) : 0,
      notchDb: isDirect && au.pinna ? -9 - 4 * Math.cos(el) : 0,
      order: path.order,
      path,
    })
  }
  return taps
}

/**
 * Уровень посыла в реверберацию. В диффузном поле уровень почти не зависит
 * от расстояния — поэтому посыл берём от мощности источника, а не от 1/r:
 * дальний источник сам собой становится «мокрее».
 */
export function reverbSend(state) {
  const r = state.room
  const V = r.width * r.depth * r.height
  const S = 2 * (r.width * r.depth + r.width * r.height + r.depth * r.height)
  const aMean = (
    (MATERIALS[r.walls]?.alpha ?? 0.1) * 2 * (r.width * r.height + r.depth * r.height) +
    (MATERIALS[r.floor]?.alpha ?? 0.1) * r.width * r.depth +
    (MATERIALS[r.ceiling]?.alpha ?? 0.1) * r.width * r.depth
  ) / S
  const A = Math.max(1e-3, S * aMean)
  const R = A / Math.max(0.02, 1 - aMean)
  const level = Math.sqrt(4 / R)
  return { level: clamp(level * 1.6, 0.02, 1.2), V, S, meanFreePath: (4 * V) / S }
}

export function clamp(v, lo, hi) { return v < lo ? lo : v > hi ? hi : v }

function harmonic(f1, f2) { return 1 / (1 / f1 + 1 / f2) }
