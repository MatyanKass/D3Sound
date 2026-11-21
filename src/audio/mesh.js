/**
 * Треугольная геометрия для акустики: произвольные уровни вместо коробки.
 *
 * Хранится в плоских типизированных массивах, поэтому сетку можно без копий
 * передавать в Worker. Поиск пересечений — по BVH (дерево ограничивающих
 * объёмов): без него симуляция с сотнями отражений на луч захлебнулась бы
 * на первой же настоящей карте.
 *
 * Каждый треугольник ссылается на поверхность (α, s, R по октавам) — материал
 * берётся из общей базы, так же как у примитивов.
 */

const LEAF_SIZE = 4

/**
 * @param tris    Float32Array, по 9 чисел на треугольник (три вершины)
 * @param matIdx  Int32Array, индекс поверхности для каждого треугольника
 * @param surfaces массив поверхностей (из geometry.surfaceOf)
 */
export function buildMesh(tris, matIdx, surfaces) {
  const count = matIdx.length
  const centroids = new Float32Array(count * 3)
  const bounds = new Float32Array(count * 6)
  const normals = new Float32Array(count * 3)

  for (let i = 0; i < count; i++) {
    const o = i * 9
    const ax = tris[o], ay = tris[o + 1], az = tris[o + 2]
    const bx = tris[o + 3], by = tris[o + 4], bz = tris[o + 5]
    const cx = tris[o + 6], cy = tris[o + 7], cz = tris[o + 8]

    centroids[i * 3] = (ax + bx + cx) / 3
    centroids[i * 3 + 1] = (ay + by + cy) / 3
    centroids[i * 3 + 2] = (az + bz + cz) / 3

    bounds[i * 6] = Math.min(ax, bx, cx)
    bounds[i * 6 + 1] = Math.min(ay, by, cy)
    bounds[i * 6 + 2] = Math.min(az, bz, cz)
    bounds[i * 6 + 3] = Math.max(ax, bx, cx)
    bounds[i * 6 + 4] = Math.max(ay, by, cy)
    bounds[i * 6 + 5] = Math.max(az, bz, cz)

    const e1x = bx - ax, e1y = by - ay, e1z = bz - az
    const e2x = cx - ax, e2y = cy - ay, e2z = cz - az
    let nx = e1y * e2z - e1z * e2y
    let ny = e1z * e2x - e1x * e2z
    let nz = e1x * e2y - e1y * e2x
    const l = Math.hypot(nx, ny, nz) || 1
    normals[i * 3] = nx / l
    normals[i * 3 + 1] = ny / l
    normals[i * 3 + 2] = nz / l
  }

  const order = new Int32Array(count)
  for (let i = 0; i < count; i++) order[i] = i

  // узлы: [minx,miny,minz,maxx,maxy,maxz] и [firstOrLeft, count]
  const maxNodes = Math.max(1, count * 2)
  const nodeBounds = new Float32Array(maxNodes * 6)
  const nodeMeta = new Int32Array(maxNodes * 2)
  let nodeCount = 0

  const build = (from, to) => {
    const node = nodeCount++
    let minx = Infinity, miny = Infinity, minz = Infinity
    let maxx = -Infinity, maxy = -Infinity, maxz = -Infinity
    for (let i = from; i < to; i++) {
      const t = order[i] * 6
      if (bounds[t] < minx) minx = bounds[t]
      if (bounds[t + 1] < miny) miny = bounds[t + 1]
      if (bounds[t + 2] < minz) minz = bounds[t + 2]
      if (bounds[t + 3] > maxx) maxx = bounds[t + 3]
      if (bounds[t + 4] > maxy) maxy = bounds[t + 4]
      if (bounds[t + 5] > maxz) maxz = bounds[t + 5]
    }
    const nb = node * 6
    nodeBounds[nb] = minx; nodeBounds[nb + 1] = miny; nodeBounds[nb + 2] = minz
    nodeBounds[nb + 3] = maxx; nodeBounds[nb + 4] = maxy; nodeBounds[nb + 5] = maxz

    const n = to - from
    if (n <= LEAF_SIZE) {
      nodeMeta[node * 2] = from
      nodeMeta[node * 2 + 1] = n
      return node
    }

    // делим по самой длинной оси, по медиане центроидов
    const ex = maxx - minx, ey = maxy - miny, ez = maxz - minz
    const axis = ex > ey ? (ex > ez ? 0 : 2) : (ey > ez ? 1 : 2)
    const mid = from + (n >> 1)
    partialSort(order, from, to, mid, centroids, axis)

    nodeMeta[node * 2 + 1] = 0
    build(from, mid)
    const right = build(mid, to)
    nodeMeta[node * 2] = right      // левый — сразу следом, правый по индексу
    return node
  }

  build(0, count)

  // раскладываем треугольники в порядке обхода дерева: меньше промахов кеша
  const sortedTris = new Float32Array(count * 9)
  const sortedMat = new Int32Array(count)
  const sortedNorm = new Float32Array(count * 3)
  for (let i = 0; i < count; i++) {
    const src = order[i]
    sortedTris.set(tris.subarray(src * 9, src * 9 + 9), i * 9)
    sortedMat[i] = matIdx[src]
    sortedNorm[i * 3] = normals[src * 3]
    sortedNorm[i * 3 + 1] = normals[src * 3 + 1]
    sortedNorm[i * 3 + 2] = normals[src * 3 + 2]
  }

  return {
    kind: 'mesh',
    tris: sortedTris,
    matIdx: sortedMat,
    normals: sortedNorm,
    nodeBounds: nodeBounds.slice(0, nodeCount * 6),
    nodeMeta: nodeMeta.slice(0, nodeCount * 2),
    surfaces,
    count,
  }
}

/** Частичная сортировка (nth_element) — быстрее полной при построении дерева. */
function partialSort(order, from, to, nth, centroids, axis) {
  let left = from, right = to - 1
  while (left < right) {
    const pivot = centroids[order[(left + right) >> 1] * 3 + axis]
    let i = left, j = right
    while (i <= j) {
      while (centroids[order[i] * 3 + axis] < pivot) i++
      while (centroids[order[j] * 3 + axis] > pivot) j--
      if (i <= j) {
        const tmp = order[i]; order[i] = order[j]; order[j] = tmp
        i++; j--
      }
    }
    if (nth <= j) right = j
    else if (nth >= i) left = i
    else break
  }
}

const STACK_HIT = new Int32Array(96)
const STACK_BLOCK = new Int32Array(96)
const STACK_CROSS = new Int32Array(96)

/**
 * Ближайшее пересечение луча с сеткой. Пишет в hit (t, nx, ny, nz, surf).
 * @returns t или -1
 */
export function intersectMesh(mesh, ox, oy, oz, dx, dy, dz, tMax, hit) {
  const { tris, matIdx, normals, nodeBounds, nodeMeta, surfaces } = mesh
  if (!mesh.count) return -1
  const STACK = STACK_HIT
  const idx = 1 / (dx || 1e-12)
  const idy = 1 / (dy || 1e-12)
  const idz = 1 / (dz || 1e-12)

  let best = tMax
  let bestTri = -1
  let sp = 0
  STACK[sp++] = 0

  while (sp > 0) {
    const node = STACK[--sp]
    const nb = node * 6
    if (!slab(nodeBounds, nb, ox, oy, oz, idx, idy, idz, best)) continue

    const first = nodeMeta[node * 2]
    const cnt = nodeMeta[node * 2 + 1]
    if (cnt > 0) {
      for (let i = first; i < first + cnt; i++) {
        const t = triangleHit(tris, i * 9, ox, oy, oz, dx, dy, dz, best)
        if (t > 0) { best = t; bestTri = i }
      }
    } else {
      STACK[sp++] = node + 1     // левый потомок
      STACK[sp++] = first        // правый потомок
    }
  }

  if (bestTri < 0) return -1
  hit.t = best
  hit.nx = normals[bestTri * 3]
  hit.ny = normals[bestTri * 3 + 1]
  hit.nz = normals[bestTri * 3 + 2]
  // нормаль всегда навстречу лучу — мы всегда «внутри» уровня
  if (hit.nx * dx + hit.ny * dy + hit.nz * dz > 0) {
    hit.nx = -hit.nx; hit.ny = -hit.ny; hit.nz = -hit.nz
  }
  hit.surf = surfaces[matIdx[bestTri]]
  hit.kind = 'mesh'
  hit.id = bestTri
  return best
}

/** Есть ли пересечение с сеткой ближе, чем limit. */
export function meshBlocked(mesh, ox, oy, oz, dx, dy, dz, limit) {
  const { tris, nodeBounds, nodeMeta } = mesh
  if (!mesh.count) return false
  const STACK = STACK_BLOCK
  const idx = 1 / (dx || 1e-12)
  const idy = 1 / (dy || 1e-12)
  const idz = 1 / (dz || 1e-12)
  let sp = 0
  STACK[sp++] = 0
  while (sp > 0) {
    const node = STACK[--sp]
    if (!slab(nodeBounds, node * 6, ox, oy, oz, idx, idy, idz, limit)) continue
    const first = nodeMeta[node * 2]
    const cnt = nodeMeta[node * 2 + 1]
    if (cnt > 0) {
      for (let i = first; i < first + cnt; i++) {
        if (triangleHit(tris, i * 9, ox, oy, oz, dx, dy, dz, limit) > 0) return true
      }
    } else {
      STACK[sp++] = node + 1
      STACK[sp++] = first
    }
  }
  return false
}

/**
 * Стены, пересечённые отрезком (для звукоизоляции): по одной записи
 * поверхности на каждое пересечённое тело — две кирпичные стены дают два
 * «кирпича», а две грани одной стены (вход и выход) — один.
 *
 * Тела отделяются по ориентации граней: у замкнутых тел (стены уровня —
 * параллелепипеды с наружными нормалями) входная грань смотрит навстречу
 * лучу. Для каждого материала проходим пересечения по порядку и считаем
 * переходы «снаружи → внутрь»; на общей грани двух примыкающих тел
 * (стена из нескольких кусков) вход обрабатывается раньше выхода, поэтому
 * такая стена считается одной. Двойные попадания в диагональ квада
 * (два треугольника одной грани в одной точке) схлопываются.
 */
export function meshCrossings(mesh, ox, oy, oz, dx, dy, dz, limit, out) {
  const { tris, matIdx, normals, nodeBounds, nodeMeta, surfaces } = mesh
  if (!mesh.count) return out
  const STACK = STACK_CROSS
  const idx = 1 / (dx || 1e-12)
  const idy = 1 / (dy || 1e-12)
  const idz = 1 / (dz || 1e-12)
  const hits = []
  let sp = 0
  STACK[sp++] = 0
  while (sp > 0) {
    const node = STACK[--sp]
    if (!slab(nodeBounds, node * 6, ox, oy, oz, idx, idy, idz, limit)) continue
    const first = nodeMeta[node * 2]
    const cnt = nodeMeta[node * 2 + 1]
    if (cnt > 0) {
      for (let i = first; i < first + cnt; i++) {
        const t = triangleHit(tris, i * 9, ox, oy, oz, dx, dy, dz, limit)
        if (t > 0) {
          const dot = normals[i * 3] * dx + normals[i * 3 + 1] * dy + normals[i * 3 + 2] * dz
          hits.push({ t, mat: matIdx[i], enter: dot < 0 })
        }
      }
    } else {
      STACK[sp++] = node + 1
      STACK[sp++] = first
    }
  }
  if (!hits.length) return out

  const EPS_T = 1e-4
  // по материалу, по t; при равном t входы раньше выходов
  hits.sort((a, b) => a.mat - b.mat || (Math.abs(a.t - b.t) < EPS_T ? (b.enter - a.enter) : a.t - b.t))
  let i = 0
  while (i < hits.length) {
    const mat = hits[i].mat
    let depth = 0
    let walls = 0
    let lastT = -1, lastEnter = null
    for (; i < hits.length && hits[i].mat === mat; i++) {
      const h = hits[i]
      if (lastEnter === h.enter && Math.abs(h.t - lastT) < EPS_T) continue   // диагональ квада
      lastT = h.t; lastEnter = h.enter
      if (h.enter) {
        if (depth === 0) walls++
        depth++
      } else if (depth > 0) {
        depth--
      } else {
        walls++                 // отрезок начался внутри стены
      }
    }
    for (let k = 0; k < walls; k++) out.push(surfaces[mat])
  }
  return out
}

function slab(b, o, ox, oy, oz, idx, idy, idz, tMax) {
  let t0 = 0, t1 = tMax
  let lo = (b[o] - ox) * idx, hi = (b[o + 3] - ox) * idx
  if (lo > hi) { const t = lo; lo = hi; hi = t }
  if (lo > t0) t0 = lo
  if (hi < t1) t1 = hi
  if (t0 > t1) return false
  lo = (b[o + 1] - oy) * idy; hi = (b[o + 4] - oy) * idy
  if (lo > hi) { const t = lo; lo = hi; hi = t }
  if (lo > t0) t0 = lo
  if (hi < t1) t1 = hi
  if (t0 > t1) return false
  lo = (b[o + 2] - oz) * idz; hi = (b[o + 5] - oz) * idz
  if (lo > hi) { const t = lo; lo = hi; hi = t }
  if (lo > t0) t0 = lo
  if (hi < t1) t1 = hi
  return t0 <= t1
}

/** Мёллер–Трумбор, обе стороны треугольника. */
function triangleHit(tris, o, ox, oy, oz, dx, dy, dz, tMax) {
  const ax = tris[o], ay = tris[o + 1], az = tris[o + 2]
  const e1x = tris[o + 3] - ax, e1y = tris[o + 4] - ay, e1z = tris[o + 5] - az
  const e2x = tris[o + 6] - ax, e2y = tris[o + 7] - ay, e2z = tris[o + 8] - az

  const px = dy * e2z - dz * e2y
  const py = dz * e2x - dx * e2z
  const pz = dx * e2y - dy * e2x
  const det = e1x * px + e1y * py + e1z * pz
  if (det > -1e-9 && det < 1e-9) return -1
  const inv = 1 / det

  const tx = ox - ax, ty = oy - ay, tz = oz - az
  const u = (tx * px + ty * py + tz * pz) * inv
  if (u < -1e-6 || u > 1 + 1e-6) return -1

  const qx = ty * e1z - tz * e1y
  const qy = tz * e1x - tx * e1z
  const qz = tx * e1y - ty * e1x
  const v = (dx * qx + dy * qy + dz * qz) * inv
  if (v < -1e-6 || u + v > 1 + 1e-6) return -1

  const t = (e2x * qx + e2y * qy + e2z * qz) * inv
  return t > 1e-4 && t < tMax ? t : -1
}

/** Габариты сетки — для камеры и клэмпа. */
export function meshBounds(mesh) {
  const b = mesh.nodeBounds
  return { min: [b[0], b[1], b[2]], max: [b[3], b[4], b[5]] }
}
