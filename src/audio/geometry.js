/**
 * Акустическая геометрия: комната и расставленные объекты в виде,
 * пригодном для трассировки лучей. Пересечения считаются аналитически,
 * без three.js — модуль запускается и в браузере, и в Node (для тестов).
 *
 * Формы: комната — коробка (луч всегда внутри), объекты — ориентированный
 * параллелепипед (куб, панель, конус), сфера, цилиндр.
 */
import { MATERIALS, BAND_COUNT } from './materials.js'
import { buildMesh, intersectMesh, meshBlocked, meshCrossings } from './mesh.js'
import { buildLevel } from '../scene/level.js'

const EPS = 1e-4
const DEG = Math.PI / 180

/**
 * Собрать сцену для симуляции: комната и объекты с полными акустическими
 * свойствами по октавам. Результат — простые объекты, его можно передать
 * в Worker структурным клонированием.
 */
export function buildAcousticScene(state) {
  const r = state.room
  const objects = []
  for (const o of state.objects || []) {
    if (o.visible === false) continue
    objects.push(prepareObject(o))
  }

  // уровень задан сеткой — коробка комнаты тогда не нужна
  const levelId = state.level && state.level.id
  if (levelId) {
    const lv = buildLevel(levelId)
    if (lv) {
      const mesh = meshCache(lv)
      return { bands: BAND_COUNT, room: null, mesh, portals: lv.portals, objects }
    }
  }

  return {
    bands: BAND_COUNT,
    room: {
      hx: r.width / 2, hz: r.depth / 2, h: r.height,
      width: r.width, depth: r.depth, height: r.height,
      surfaces: {
        walls: surfaceOf(r.walls),
        floor: surfaceOf(r.floor),
        ceiling: surfaceOf(r.ceiling),
      },
    },
    mesh: null,
    portals: [],
    objects,
  }
}

const meshes = new Map()

/** Сетка уровня строится один раз: геометрия не меняется. */
function meshCache(level) {
  if (!meshes.has(level.id)) {
    meshes.set(level.id, buildMesh(level.triangles, level.matIdx, level.materials.map(surfaceOf)))
  }
  return meshes.get(level.id)
}

/** Поглощение, рассеяние и звукоизоляция материала по полосам. */
export function surfaceOf(key) {
  const m = MATERIALS[key] || MATERIALS.drywall
  return {
    key,
    absorption: m.absorption.slice(),
    scattering: m.scattering.slice(),
    transmission: m.transmission.slice(),
  }
}

function prepareObject(o) {
  const surf = surfaceOf(o.material)
  const c = [o.pos.x, o.pos.y, o.pos.z]
  const rot = buildRotation(o.rot.x * DEG, o.rot.y * DEG, o.rot.z * DEG)
  const half = [o.size.x / 2, o.size.y / 2, o.size.z / 2]
  let shape = 'obb'
  if (o.type === 'sphere') shape = 'sphere'
  else if (o.type === 'cylinder') shape = 'cylinder'
  const rotFlat = new Float64Array([
    rot[0][0], rot[0][1], rot[0][2],
    rot[1][0], rot[1][1], rot[1][2],
    rot[2][0], rot[2][1], rot[2][2],
  ])
  const bound = shape === 'sphere' ? o.size.x / 2 : Math.hypot(half[0], half[1], half[2])
  return {
    id: o.id, shape, center: c, half, rot, rotFlat, surf,
    radius: o.size.x / 2,
    height: o.size.y,
    bound,
    // мировой габаритный ящик — дешёвый отсев луча до точного теста
    aabb: worldAabb(c, half, rot, shape, o.size.x / 2, o.size.y),
  }
}

function worldAabb(center, half, rot, shape, radius, height) {
  if (shape === 'sphere') {
    return [center[0] - radius, center[1] - radius, center[2] - radius,
      center[0] + radius, center[1] + radius, center[2] + radius]
  }
  const h = shape === 'cylinder' ? [radius, height / 2, radius] : half
  const ex = Math.abs(rot[0][0]) * h[0] + Math.abs(rot[0][1]) * h[1] + Math.abs(rot[0][2]) * h[2]
  const ey = Math.abs(rot[1][0]) * h[0] + Math.abs(rot[1][1]) * h[1] + Math.abs(rot[1][2]) * h[2]
  const ez = Math.abs(rot[2][0]) * h[0] + Math.abs(rot[2][1]) * h[1] + Math.abs(rot[2][2]) * h[2]
  return [center[0] - ex, center[1] - ey, center[2] - ez, center[0] + ex, center[1] + ey, center[2] + ez]
}

/** Пересекает ли луч габаритный ящик объекта в пределах [0, tMax]. */
function hitsAabb(a, ox, oy, oz, idx, idy, idz, tMax) {
  let t0 = 0, t1 = tMax
  let lo = (a[0] - ox) * idx, hi = (a[3] - ox) * idx
  if (lo > hi) { const t = lo; lo = hi; hi = t }
  if (lo > t0) t0 = lo
  if (hi < t1) t1 = hi
  if (t0 > t1) return false
  lo = (a[1] - oy) * idy; hi = (a[4] - oy) * idy
  if (lo > hi) { const t = lo; lo = hi; hi = t }
  if (lo > t0) t0 = lo
  if (hi < t1) t1 = hi
  if (t0 > t1) return false
  lo = (a[2] - oz) * idz; hi = (a[5] - oz) * idz
  if (lo > hi) { const t = lo; lo = hi; hi = t }
  if (lo > t0) t0 = lo
  if (hi < t1) t1 = hi
  return t0 <= t1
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
  const surf = axis === 1 ? (sign < 0 ? room.surfaces.ceiling : room.surfaces.floor) : room.surfaces.walls
  const surface = axis === 0 ? (sign < 0 ? 'east' : 'west')
    : axis === 1 ? (sign < 0 ? 'ceiling' : 'floor')
      : (sign < 0 ? 'south' : 'north')
  return { t: best, normal, surf, kind: 'room', surface }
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
    normal: facing([(p[0] - obj.center[0]) * inv, (p[1] - obj.center[1]) * inv, (p[2] - obj.center[2]) * inv], d),
    surf: obj.surf, kind: 'object', id: obj.id,
  }
}

/** Нормаль навстречу лучу: луч, вышедший изнутри предмета, отражается внутрь. */
function facing(n, d) {
  return n[0] * d[0] + n[1] * d[1] + n[2] * d[2] > 0 ? [-n[0], -n[1], -n[2]] : n
}

function intersectOBB(obj, o, d) {
  const lo = toLocal(obj.rot, [o[0] - obj.center[0], o[1] - obj.center[1], o[2] - obj.center[2]])
  const ld = toLocal(obj.rot, d)
  let tmin = -Infinity, tmax = Infinity
  let axisIn = 0, axisOut = 0
  for (let i = 0; i < 3; i++) {
    const h = obj.half[i]
    if (Math.abs(ld[i]) < 1e-9) {
      if (lo[i] < -h || lo[i] > h) return null
      continue
    }
    const inv = 1 / ld[i]
    let t1 = (-h - lo[i]) * inv
    let t2 = (h - lo[i]) * inv
    if (t1 > t2) { const tmp = t1; t1 = t2; t2 = tmp }
    if (t1 > tmin) { tmin = t1; axisIn = i }
    if (t2 < tmax) { tmax = t2; axisOut = i }
    if (tmin > tmax) return null
  }
  // снаружи луч входит через ближнюю грань, изнутри — выходит через дальнюю
  const outside = tmin > EPS
  const t = outside ? tmin : tmax
  if (t < EPS) return null
  const axis = outside ? axisIn : axisOut
  const ln = [0, 0, 0]
  ln[axis] = ld[axis] > 0 ? -1 : 1
  return { t, normal: toWorld(obj.rot, ln), surf: obj.surf, kind: 'object', id: obj.id }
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
  return { t: best, normal: facing(toWorld(obj.rot, ln), d), surf: obj.surf, kind: 'object', id: obj.id }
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

/** Переиспользуемая запись о попадании — чтобы не мусорить в горячем цикле. */
export function makeHit() {
  return { t: 0, nx: 0, ny: 0, nz: 0, surf: null, kind: '', id: null, surface: '' }
}

/**
 * Быстрое пересечение со сценой: скаляры вместо массивов, результат пишется
 * в переданный объект. Используется симуляцией — там миллионы вызовов.
 */
export function intersectSceneFast(scene, ox, oy, oz, dx, dy, dz, hit) {
  const room = scene.room

  // уровень: ближайший треугольник сетки
  if (!room) {
    // промах по сетке ещё не значит «улетел»: за проёмом может стоять объект
    // (стекло окна, мебель на открытой площадке) — объекты проверяем всегда
    let any = intersectMesh(scene.mesh, ox, oy, oz, dx, dy, dz, 1e9, hit) >= 0
    if (!any) hit.t = 1e9
    const objects = scene.objects
    if (objects.length) {
      const idx0 = 1 / (dx || 1e-12), idy0 = 1 / (dy || 1e-12), idz0 = 1 / (dz || 1e-12)
      for (let i = 0; i < objects.length; i++) {
        const obj = objects[i]
        if (!hitsAabb(obj.aabb, ox, oy, oz, idx0, idy0, idz0, hit.t)) continue
        const t = objectHitFast(obj, ox, oy, oz, dx, dy, dz, hit.t, hit)
        if (t > 0) { hit.t = t; hit.kind = 'object'; hit.id = obj.id; hit.surf = obj.surf; any = true }
      }
    }
    return any
  }

  let best = Infinity
  let axis = -1
  let sign = 1

  if (Math.abs(dx) > 1e-9) {
    const bound = dx > 0 ? room.hx : -room.hx
    const t = (bound - ox) / dx
    if (t > 1e-4 && t < best) { best = t; axis = 0; sign = dx > 0 ? -1 : 1 }
  }
  if (Math.abs(dy) > 1e-9) {
    const bound = dy > 0 ? room.h : 0
    const t = (bound - oy) / dy
    if (t > 1e-4 && t < best) { best = t; axis = 1; sign = dy > 0 ? -1 : 1 }
  }
  if (Math.abs(dz) > 1e-9) {
    const bound = dz > 0 ? room.hz : -room.hz
    const t = (bound - oz) / dz
    if (t > 1e-4 && t < best) { best = t; axis = 2; sign = dz > 0 ? -1 : 1 }
  }
  if (axis < 0) return false

  hit.t = best
  hit.nx = axis === 0 ? sign : 0
  hit.ny = axis === 1 ? sign : 0
  hit.nz = axis === 2 ? sign : 0
  hit.kind = 'room'
  hit.id = null
  hit.surf = axis === 1 ? (sign < 0 ? room.surfaces.ceiling : room.surfaces.floor) : room.surfaces.walls

  const objects = scene.objects
  if (!objects.length) return true

  const idx = 1 / (dx || 1e-12)
  const idy = 1 / (dy || 1e-12)
  const idz = 1 / (dz || 1e-12)

  for (let i = 0; i < objects.length; i++) {
    const obj = objects[i]
    if (!hitsAabb(obj.aabb, ox, oy, oz, idx, idy, idz, hit.t)) continue
    const t = objectHitFast(obj, ox, oy, oz, dx, dy, dz, hit.t, hit)
    if (t > 0) {
      hit.t = t
      hit.kind = 'object'
      hit.id = obj.id
      hit.surf = obj.surf
    }
  }
  return true
}

/**
 * Точное пересечение с объектом. Возвращает t (или -1) и, если попал,
 * пишет в hit.nx/ny/nz нормаль, повёрнутую навстречу лучу.
 */
function objectHitFast(obj, ox, oy, oz, dx, dy, dz, tMax, hit) {
  const cx = ox - obj.center[0], cy = oy - obj.center[1], cz = oz - obj.center[2]

  if (obj.shape === 'sphere') {
    const b = cx * dx + cy * dy + cz * dz
    const c = cx * cx + cy * cy + cz * cz - obj.radius * obj.radius
    const disc = b * b - c
    if (disc < 0) return -1
    const sq = Math.sqrt(disc)
    let t = -b - sq
    let inv = 1 / obj.radius
    if (t < 1e-4) { t = -b + sq; inv = -inv }      // выход изнутри: нормаль внутрь
    if (t < 1e-4 || t >= tMax) return -1
    hit.nx = (cx + dx * t) * inv
    hit.ny = (cy + dy * t) * inv
    hit.nz = (cz + dz * t) * inv
    return t
  }

  const r = obj.rotFlat
  // локальные координаты: R^T * v
  const lox = r[0] * cx + r[3] * cy + r[6] * cz
  const loy = r[1] * cx + r[4] * cy + r[7] * cz
  const loz = r[2] * cx + r[5] * cy + r[8] * cz
  const ldx = r[0] * dx + r[3] * dy + r[6] * dz
  const ldy = r[1] * dx + r[4] * dy + r[7] * dz
  const ldz = r[2] * dx + r[5] * dy + r[8] * dz

  if (obj.shape === 'cylinder') {
    const rad = obj.radius
    const hy = obj.height / 2
    let best = -1
    let lnx = 0, lny = 0, lnz = 0
    const a = ldx * ldx + ldz * ldz
    if (a > 1e-9) {
      const b = lox * ldx + loz * ldz
      const c = lox * lox + loz * loz - rad * rad
      const disc = b * b - a * c
      if (disc >= 0) {
        const sq = Math.sqrt(disc)
        for (let k = 0; k < 2; k++) {
          const t = (k === 0 ? -b - sq : -b + sq) / a
          if (t > 1e-4 && t < tMax && (best < 0 || t < best)) {
            const y = loy + ldy * t
            if (y >= -hy && y <= hy) {
              best = t
              const inv = 1 / rad
              lnx = (lox + ldx * t) * inv; lny = 0; lnz = (loz + ldz * t) * inv
            }
          }
        }
      }
    }
    if (Math.abs(ldy) > 1e-9) {
      for (let k = 0; k < 2; k++) {
        const sgn = k === 0 ? -1 : 1
        const t = (sgn * hy - loy) / ldy
        if (t > 1e-4 && t < tMax && (best < 0 || t < best)) {
          const x = lox + ldx * t
          const z = loz + ldz * t
          if (x * x + z * z <= rad * rad) { best = t; lnx = 0; lny = sgn; lnz = 0 }
        }
      }
    }
    if (best < 0) return -1
    if (lnx * ldx + lny * ldy + lnz * ldz > 0) { lnx = -lnx; lny = -lny; lnz = -lnz }
    hit.nx = r[0] * lnx + r[1] * lny + r[2] * lnz
    hit.ny = r[3] * lnx + r[4] * lny + r[5] * lnz
    hit.nz = r[6] * lnx + r[7] * lny + r[8] * lnz
    return best
  }

  // ориентированный ящик
  let tmin = -Infinity, tmax = Infinity
  let axisIn = 0, axisOut = 0
  const lo = [lox, loy, loz]
  const ld = [ldx, ldy, ldz]
  for (let i = 0; i < 3; i++) {
    const h = obj.half[i]
    if (Math.abs(ld[i]) < 1e-9) {
      if (lo[i] < -h || lo[i] > h) return -1
      continue
    }
    const inv = 1 / ld[i]
    let t1 = (-h - lo[i]) * inv
    let t2 = (h - lo[i]) * inv
    if (t1 > t2) { const tmp = t1; t1 = t2; t2 = tmp }
    if (t1 > tmin) { tmin = t1; axisIn = i }
    if (t2 < tmax) { tmax = t2; axisOut = i }
    if (tmin > tmax) return -1
  }
  // снаружи луч входит через ближнюю грань, изнутри — выходит через дальнюю
  const outside = tmin > 1e-4
  const t = outside ? tmin : tmax
  if (t < 1e-4 || t >= tMax) return -1
  const axis = outside ? axisIn : axisOut
  const sign = ld[axis] > 0 ? -1 : 1
  const lnx = axis === 0 ? sign : 0
  const lny = axis === 1 ? sign : 0
  const lnz = axis === 2 ? sign : 0
  hit.nx = r[0] * lnx + r[1] * lny + r[2] * lnz
  hit.ny = r[3] * lnx + r[4] * lny + r[5] * lnz
  hit.nz = r[6] * lnx + r[7] * lny + r[8] * lnz
  return t
}

/** Видимость между точками, игнорируя один объект (его мы как раз огибаем). */
export function occludedExcept(scene, a, b, exceptId) {
  const objects = scene.objects
  const dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2]
  const dist = Math.sqrt(dx * dx + dy * dy + dz * dz)
  if (dist < 1e-6) return false
  const inv = 1 / dist
  const ndx = dx * inv, ndy = dy * inv, ndz = dz * inv
  if (scene.mesh && meshBlocked(scene.mesh, a[0], a[1], a[2], ndx, ndy, ndz, dist - 1e-3)) return true
  if (!objects.length) return false
  const idx = 1 / (ndx || 1e-12), idy = 1 / (ndy || 1e-12), idz = 1 / (ndz || 1e-12)
  const limit = dist - 1e-3
  for (let i = 0; i < objects.length; i++) {
    const obj = objects[i]
    if (obj.id === exceptId) continue
    if (!hitsAabb(obj.aabb, a[0], a[1], a[2], idx, idy, idz, limit)) continue
    if (objectHitFast(obj, a[0], a[1], a[2], ndx, ndy, ndz, limit, sharedHit) > 0) return true
  }
  return false
}

/** Быстрая проверка прямой видимости между точками (только объекты). */
export function occludedFast(scene, ax, ay, az, bx, by, bz, hit) {
  const objects = scene.objects
  const dx = bx - ax, dy = by - ay, dz = bz - az
  const dist = Math.sqrt(dx * dx + dy * dy + dz * dz)
  if (dist < 1e-6) return false
  const inv = 1 / dist
  const ndx = dx * inv, ndy = dy * inv, ndz = dz * inv
  if (scene.mesh && meshBlocked(scene.mesh, ax, ay, az, ndx, ndy, ndz, dist - 1e-3)) return true
  if (!objects.length) return false
  const idx = 1 / (ndx || 1e-12)
  const idy = 1 / (ndy || 1e-12)
  const idz = 1 / (ndz || 1e-12)
  const limit = dist - 1e-3
  for (let i = 0; i < objects.length; i++) {
    const obj = objects[i]
    if (!hitsAabb(obj.aabb, ax, ay, az, idx, idy, idz, limit)) continue
    const t = objectHitFast(obj, ax, ay, az, ndx, ndy, ndz, limit, hit)
    if (t > 0) return true
  }
  return false
}

const sharedHit = { t: 0, nx: 0, ny: 0, nz: 0, surf: null, kind: '', id: null, surface: '' }

/** Есть ли препятствие между точками. */
export function occluded(scene, a, b) {
  return occludedFast(scene, a[0], a[1], a[2], b[0], b[1], b[2], sharedHit)
}

/** Список объектов, пересечённых отрезком a → b (по одному разу). */
export function blockers(scene, a, b) {
  const out = []
  const objects = scene.objects
  if (!objects.length) return out
  const dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2]
  const dist = Math.sqrt(dx * dx + dy * dy + dz * dz)
  if (dist < 1e-6) return out
  const inv = 1 / dist
  const ndx = dx * inv, ndy = dy * inv, ndz = dz * inv
  const idx = 1 / (ndx || 1e-12), idy = 1 / (ndy || 1e-12), idz = 1 / (ndz || 1e-12)
  const limit = dist - 1e-3
  for (let i = 0; i < objects.length; i++) {
    const obj = objects[i]
    if (!hitsAabb(obj.aabb, a[0], a[1], a[2], idx, idy, idz, limit)) continue
    if (objectHitFast(obj, a[0], a[1], a[2], ndx, ndy, ndz, limit, sharedHit) > 0) out.push(obj)
  }
  return out
}

/** Перекрыт ли отрезок геометрией уровня (без учёта предметов). */
export function meshBlocksSegment(scene, a, b) {
  if (!scene.mesh) return false
  const dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2]
  const d = Math.sqrt(dx * dx + dy * dy + dz * dz)
  if (d < 1e-6) return false
  const inv = 1 / d
  return meshBlocked(scene.mesh, a[0], a[1], a[2], dx * inv, dy * inv, dz * inv, d - 1e-3)
}

/** Поверхности сетки, пересечённые отрезком (для звукоизоляции стен). */
export function meshBlockers(scene, a, b) {
  if (!scene.mesh) return []
  const dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2]
  const d = Math.sqrt(dx * dx + dy * dy + dz * dz)
  if (d < 1e-6) return []
  const inv = 1 / d
  return meshCrossings(scene.mesh, a[0], a[1], a[2], dx * inv, dy * inv, dz * inv, d - 1e-3, [])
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
