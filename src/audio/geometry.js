/**
 * Акустическая геометрия: комната и расставленные объекты в виде,
 * пригодном для трассировки лучей. Пересечения считаются аналитически,
 * без three.js — модуль запускается и в браузере, и в Node (для тестов).
 *
 * Формы: комната — коробка (луч всегда внутри), объекты — ориентированный
 * параллелепипед (куб, панель, конус), сфера, цилиндр.
 */
import { MATERIALS } from '../state.js'

const EPS = 1e-4
const DEG = Math.PI / 180

/** Собрать сцену для трассировки из состояния приложения. */
export function buildAcousticScene(state) {
  const r = state.room
  const objects = []
  for (const o of state.objects || []) {
    if (o.visible === false) continue
    objects.push(prepareObject(o))
  }
  return {
    room: {
      hx: r.width / 2, hz: r.depth / 2, h: r.height,
      alphaWalls: alphaOf(r.walls),
      alphaFloor: alphaOf(r.floor),
      alphaCeiling: alphaOf(r.ceiling),
    },
    objects,
  }
}

function alphaOf(key) { return (MATERIALS[key] || MATERIALS.drywall).alpha }

function prepareObject(o) {
  const alpha = alphaOf(o.material)
  const c = [o.pos.x, o.pos.y, o.pos.z]
  const rot = buildRotation(o.rot.x * DEG, o.rot.y * DEG, o.rot.z * DEG)
  const half = [o.size.x / 2, o.size.y / 2, o.size.z / 2]
  let shape = 'obb'
  if (o.type === 'sphere') shape = 'sphere'
  else if (o.type === 'cylinder') shape = 'cylinder'
  return {
    id: o.id, shape, center: c, half, rot, alpha,
    radius: o.size.x / 2,
    height: o.size.y,
    // радиус описывающей сферы — для быстрой отбраковки
    bound: Math.hypot(half[0], half[1], half[2]),
  }
}

/** Матрица поворота YXZ (как в three.js) в виде трёх строк. */
function buildRotation(rx, ry, rz) {
  const cx = Math.cos(rx), sx = Math.sin(rx)
  const cy = Math.cos(ry), sy = Math.sin(ry)
  const cz = Math.cos(rz), sz = Math.sin(rz)
  // R = Ry * Rx * Rz
  return [
    [cy * cz + sy * sx * sz, -cy * sz + sy * sx * cz, sy * cx],
    [cx * sz, cx * cz, -sx],
    [-sy * cz + cy * sx * sz, sy * sz + cy * sx * cz, cy * cx],
  ]
}

function toLocal(rot, v) {
  // локальные координаты = R^T * v
  return [
    rot[0][0] * v[0] + rot[1][0] * v[1] + rot[2][0] * v[2],
    rot[0][1] * v[0] + rot[1][1] * v[1] + rot[2][1] * v[2],
    rot[0][2] * v[0] + rot[1][2] * v[1] + rot[2][2] * v[2],
  ]
}

function toWorld(rot, v) {
  return [
    rot[0][0] * v[0] + rot[0][1] * v[1] + rot[0][2] * v[2],
    rot[1][0] * v[0] + rot[1][1] * v[1] + rot[1][2] * v[2],
    rot[2][0] * v[0] + rot[2][1] * v[1] + rot[2][2] * v[2],
  ]
}

/* ------------------------------------------------------------------ */
/*  пересечения                                                        */
/* ------------------------------------------------------------------ */

/** Выход луча из комнаты (луч всегда внутри). Возвращает t, нормаль внутрь, поглощение. */
export function intersectRoom(room, o, d) {
  let best = Infinity
  let axis = -1
  let sign = 1
  const bounds = [
    [-room.hx, room.hx],
    [0, room.h],
    [-room.hz, room.hz],
  ]
  for (let i = 0; i < 3; i++) {
    const di = d[i]
    if (Math.abs(di) < 1e-9) continue
    const bound = di > 0 ? bounds[i][1] : bounds[i][0]
    const t = (bound - o[i]) / di
    if (t > EPS && t < best) { best = t; axis = i; sign = di > 0 ? -1 : 1 }
  }
  if (axis < 0) return null
  const normal = [0, 0, 0]
  normal[axis] = sign
  const alpha = axis === 1 ? (sign < 0 ? room.alphaCeiling : room.alphaFloor) : room.alphaWalls
  const surface = axis === 0 ? (sign < 0 ? 'east' : 'west')
    : axis === 1 ? (sign < 0 ? 'ceiling' : 'floor')
      : (sign < 0 ? 'south' : 'north')
  return { t: best, normal, alpha, kind: 'room', surface }
}

/** Пересечение с объектом. Возвращает ближайшее t > EPS или null. */
export function intersectObject(obj, o, d) {
  // быстрая отбраковка по описывающей сфере
  const ox = o[0] - obj.center[0], oy = o[1] - obj.center[1], oz = o[2] - obj.center[2]
  const proj = ox * d[0] + oy * d[1] + oz * d[2]
  const distSq = ox * ox + oy * oy + oz * oz - proj * proj
  const bound = obj.shape === 'sphere' ? obj.radius : obj.bound
  if (distSq > bound * bound && proj > 0) return null

  if (obj.shape === 'sphere') return intersectSphere(obj, o, d)
  if (obj.shape === 'cylinder') return intersectCylinder(obj, o, d)
  return intersectOBB(obj, o, d)
}

function intersectSphere(obj, o, d) {
  const ox = o[0] - obj.center[0], oy = o[1] - obj.center[1], oz = o[2] - obj.center[2]
  const b = ox * d[0] + oy * d[1] + oz * d[2]
  const c = ox * ox + oy * oy + oz * oz - obj.radius * obj.radius
  const disc = b * b - c
  if (disc < 0) return null
  const sq = Math.sqrt(disc)
  let t = -b - sq
  if (t < EPS) t = -b + sq
  if (t < EPS) return null
  const p = [o[0] + d[0] * t, o[1] + d[1] * t, o[2] + d[2] * t]
  const inv = 1 / obj.radius
  return {
    t,
    normal: [(p[0] - obj.center[0]) * inv, (p[1] - obj.center[1]) * inv, (p[2] - obj.center[2]) * inv],
    alpha: obj.alpha, kind: 'object', id: obj.id,
  }
}

function intersectOBB(obj, o, d) {
  const lo = toLocal(obj.rot, [o[0] - obj.center[0], o[1] - obj.center[1], o[2] - obj.center[2]])
  const ld = toLocal(obj.rot, d)
  let tmin = -Infinity, tmax = Infinity
  let hitAxis = 0, hitSign = 1
  for (let i = 0; i < 3; i++) {
    const h = obj.half[i]
    if (Math.abs(ld[i]) < 1e-9) {
      if (lo[i] < -h || lo[i] > h) return null
      continue
    }
    const inv = 1 / ld[i]
    let t1 = (-h - lo[i]) * inv
    let t2 = (h - lo[i]) * inv
    let s = -1
    if (t1 > t2) { const tmp = t1; t1 = t2; t2 = tmp; s = 1 }
    if (t1 > tmin) { tmin = t1; hitAxis = i; hitSign = s }
    if (t2 < tmax) tmax = t2
    if (tmin > tmax) return null
  }
  const t = tmin > EPS ? tmin : tmax
  if (t < EPS) return null
  const ln = [0, 0, 0]
  ln[hitAxis] = tmin > EPS ? hitSign : -hitSign
  return { t, normal: toWorld(obj.rot, ln), alpha: obj.alpha, kind: 'object', id: obj.id }
}

function intersectCylinder(obj, o, d) {
  const lo = toLocal(obj.rot, [o[0] - obj.center[0], o[1] - obj.center[1], o[2] - obj.center[2]])
  const ld = toLocal(obj.rot, d)
  const r = obj.radius
  const hy = obj.height / 2

  const a = ld[0] * ld[0] + ld[2] * ld[2]
  let best = Infinity
  let ln = null

  if (a > 1e-9) {
    const b = lo[0] * ld[0] + lo[2] * ld[2]
    const c = lo[0] * lo[0] + lo[2] * lo[2] - r * r
    const disc = b * b - a * c
    if (disc >= 0) {
      const sq = Math.sqrt(disc)
      for (const t of [(-b - sq) / a, (-b + sq) / a]) {
        if (t > EPS && t < best) {
          const y = lo[1] + ld[1] * t
          if (y >= -hy && y <= hy) {
            best = t
            const inv = 1 / r
            ln = [(lo[0] + ld[0] * t) * inv, 0, (lo[2] + ld[2] * t) * inv]
          }
        }
      }
    }
  }
  // крышки
  if (Math.abs(ld[1]) > 1e-9) {
    for (const sign of [-1, 1]) {
      const t = (sign * hy - lo[1]) / ld[1]
      if (t > EPS && t < best) {
        const x = lo[0] + ld[0] * t
        const z = lo[2] + ld[2] * t
        if (x * x + z * z <= r * r) { best = t; ln = [0, sign, 0] }
      }
    }
  }
  if (!ln) return null
  return { t: best, normal: toWorld(obj.rot, ln), alpha: obj.alpha, kind: 'object', id: obj.id }
}

/** Ближайшее пересечение луча со сценой (комната + объекты). */
export function intersectScene(scene, o, d) {
  let best = intersectRoom(scene.room, o, d)
  for (const obj of scene.objects) {
    const hit = intersectObject(obj, o, d)
    if (hit && (!best || hit.t < best.t)) best = hit
  }
  return best
}

/**
 * Что мешает пройти отрезку a → b: возвращает суммарное поглощение
 * встреченных объектов (0 — путь свободен, 1 — полностью перекрыт).
 */
export function occlusion(scene, a, b) {
  const dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2]
  const dist = Math.hypot(dx, dy, dz)
  if (dist < 1e-6 || !scene.objects.length) return 0
  const d = [dx / dist, dy / dist, dz / dist]
  let blocked = 0
  for (const obj of scene.objects) {
    const hit = intersectObject(obj, a, d)
    if (hit && hit.t > EPS && hit.t < dist - EPS) {
      // непрозрачное тело: чем больше поглощение, тем меньше проходит
      blocked = Math.max(blocked, 0.65 + 0.35 * obj.alpha)
    }
  }
  return blocked
}

/** Отражение направления: зеркальное с примесью рассеяния (Ламберт). */
export function reflect(dir, normal, scatter, rnd) {
  const dot = dir[0] * normal[0] + dir[1] * normal[1] + dir[2] * normal[2]
  const spec = [
    dir[0] - 2 * dot * normal[0],
    dir[1] - 2 * dot * normal[1],
    dir[2] - 2 * dot * normal[2],
  ]
  if (scatter <= 0) return spec
  const diff = cosineHemisphere(normal, rnd)
  const k = scatter * rnd()
  const out = [
    spec[0] * (1 - k) + diff[0] * k,
    spec[1] * (1 - k) + diff[1] * k,
    spec[2] * (1 - k) + diff[2] * k,
  ]
  return normalize(out)
}

/** Случайное направление в полусфере, распределение ~cos. */
export function cosineHemisphere(normal, rnd) {
  const u = rnd(), v = rnd()
  const r = Math.sqrt(u)
  const phi = 2 * Math.PI * v
  const x = r * Math.cos(phi)
  const z = r * Math.sin(phi)
  const y = Math.sqrt(Math.max(0, 1 - u))
  // базис вокруг нормали
  const up = Math.abs(normal[1]) < 0.9 ? [0, 1, 0] : [1, 0, 0]
  const tx = normalize(cross(up, normal))
  const tz = cross(normal, tx)
  return normalize([
    tx[0] * x + normal[0] * y + tz[0] * z,
    tx[1] * x + normal[1] * y + tz[1] * z,
    tx[2] * x + normal[2] * y + tz[2] * z,
  ])
}

export function cross(a, b) {
  return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]
}

export function normalize(v) {
  const l = Math.hypot(v[0], v[1], v[2]) || 1
  return [v[0] / l, v[1] / l, v[2] / l]
}
