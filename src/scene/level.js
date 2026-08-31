/**
 * Уровни: произвольная геометрия вместо одной коробки.
 *
 * Стены строятся телами с толщиной — так звукоизоляция работает физически,
 * а не как «плоскость нулевой толщины». Проёмы получаются вырезом в стене,
 * и каждый проём регистрируется как акустический портал: через него ищется
 * обходной путь, когда прямой видимости нет (модель «комнаты и порталы»,
 * та же, что в промышленных движках).
 *
 * Координаты: X — вправо, Y — вверх, Z — на зрителя, пол на y = 0.
 */

const WALL = 0.12          // толщина перегородок, м
const SLAB = 0.15          // толщина пола и потолка, м

class Builder {
  constructor() {
    this.tris = []
    this.matIdx = []
    this.materials = []
    this.matMap = new Map()
    this.portals = []
    this.objects = []
    this.groups = []       // для отрисовки: диапазоны треугольников по материалу
  }

  material(key) {
    if (!this.matMap.has(key)) {
      this.matMap.set(key, this.materials.length)
      this.materials.push(key)
    }
    return this.matMap.get(key)
  }

  tri(a, b, c, mat) {
    this.tris.push(a[0], a[1], a[2], b[0], b[1], b[2], c[0], c[1], c[2])
    this.matIdx.push(mat)
  }

  quad(a, b, c, d, mat) {
    this.tri(a, b, c, mat)
    this.tri(a, c, d, mat)
  }

  /** Прямоугольный параллелепипед по двум углам. */
  box(min, max, key) {
    const mat = this.material(key)
    const [x0, y0, z0] = min
    const [x1, y1, z1] = max
    const p = [
      [x0, y0, z0], [x1, y0, z0], [x1, y1, z0], [x0, y1, z0],
      [x0, y0, z1], [x1, y0, z1], [x1, y1, z1], [x0, y1, z1],
    ]
    this.quad(p[0], p[3], p[2], p[1], mat)   // -Z
    this.quad(p[4], p[5], p[6], p[7], mat)   // +Z
    this.quad(p[0], p[4], p[7], p[3], mat)   // -X
    this.quad(p[1], p[2], p[6], p[5], mat)   // +X
    this.quad(p[0], p[1], p[5], p[4], mat)   // -Y
    this.quad(p[3], p[7], p[6], p[2], mat)   // +Y
  }

  /**
   * Стена с проёмами. axis — вдоль какой оси тянется стена ('x' или 'z').
   * openings: [{ from, to, bottom, top }] в координатах вдоль стены.
   */
  wall(axis, at, from, to, height, key, openings = [], thickness = WALL) {
    const half = thickness / 2
    const segments = []
    let cursor = from
    const sorted = [...openings].sort((a, b) => a.from - b.from)

    for (const op of sorted) {
      if (op.from > cursor) segments.push({ from: cursor, to: op.from, bottom: 0, top: height })
      if (op.bottom > 0) segments.push({ from: op.from, to: op.to, bottom: 0, top: op.bottom })
      if (op.top < height) segments.push({ from: op.from, to: op.to, bottom: op.top, top: height })
      cursor = Math.max(cursor, op.to)

      // портал: середина проёма
      const mid = (op.from + op.to) / 2
      const cy = (op.bottom + op.top) / 2
      this.portals.push({
        center: axis === 'x' ? [mid, cy, at] : [at, cy, mid],
        normal: axis === 'x' ? [0, 0, 1] : [1, 0, 0],
        halfW: (op.to - op.from) / 2,
        halfH: (op.top - op.bottom) / 2,
        along: axis,
      })
    }
    if (cursor < to) segments.push({ from: cursor, to, bottom: 0, top: height })

    for (const s of segments) {
      if (s.to - s.from < 1e-4 || s.top - s.bottom < 1e-4) continue
      if (axis === 'x') this.box([s.from, s.bottom, at - half], [s.to, s.top, at + half], key)
      else this.box([at - half, s.bottom, s.from], [at + half, s.top, s.to], key)
    }
  }

  /** Пол и потолок прямоугольного участка. */
  slab(x0, z0, x1, z1, height, floorKey, ceilingKey) {
    this.box([x0, -SLAB, z0], [x1, 0, z1], floorKey)
    this.box([x0, height, z0], [x1, height + SLAB, z1], ceilingKey)
  }

  object(o) { this.objects.push(o); return o }

  /** Явный акустический портал (проём, поворот коридора, арка). */
  portal(center, along, halfW, halfH) {
    this.portals.push({ center, normal: along === 'x' ? [0, 0, 1] : [1, 0, 0], halfW, halfH, along })
  }

  finish(meta) {
    return {
      ...meta,
      triangles: new Float32Array(this.tris),
      matIdx: new Int32Array(this.matIdx),
      materials: this.materials,
      portals: this.portals,
      objects: this.objects,
    }
  }
}

let seq = 0
function obj(name, type, material, pos, size, color, rotY = 0) {
  return {
    id: 'lv' + (++seq),
    type, name, material,
    pos: { x: pos[0], y: pos[1], z: pos[2] },
    rot: { x: 0, y: rotY, z: 0 },
    size: { x: size[0], y: size[1], z: size[2] },
    color, opacity: 1, wireframe: false, visible: true,
  }
}

/* ------------------------------------------------------------------ */
/*  уровень 1: две комнаты и дверь                                     */
/* ------------------------------------------------------------------ */

function twoRooms() {
  const b = new Builder()
  const H = 2.7
  // комната A: спальня-кабинет, z от -5 до -1
  // комната B: гостиная, z от -1 до 4
  const A = { x0: -2.5, x1: 2.5, z0: -5, z1: -1 }
  const B = { x0: -3.2, x1: 3.2, z0: -1, z1: 4 }

  b.slab(A.x0, A.z0, A.x1, A.z1, H, 'laminate', 'drywall')
  b.slab(B.x0, B.z0, B.x1, B.z1, H, 'parquet', 'drywall')

  // внешние стены комнаты A
  b.wall('x', A.z0, A.x0, A.x1, H, 'brick')
  b.wall('z', A.x0, A.z0, A.z1, H, 'drywall')
  b.wall('z', A.x1, A.z0, A.z1, H, 'drywall')

  // внешние стены комнаты B (в дальней стене окно из стеклопакета)
  b.wall('x', B.z1, B.x0, B.x1, H, 'brick', [{ from: -1.2, to: 1.2, bottom: 0.9, top: 2.2 }])
  b.wall('z', B.x0, B.z0, B.z1, H, 'plaster')
  b.wall('z', B.x1, B.z0, B.z1, H, 'plaster')

  // перегородка между комнатами с дверным проёмом
  b.wall('x', -1, B.x0, B.x1, H, 'drywall', [{ from: -0.45, to: 0.45, bottom: 0, top: 2.05 }])

  // окно закрываем стеклом (отдельным объектом — его слышно и видно)
  b.object(obj('Окно', 'panel', 'glassThick', [0, 1.55, B.z1 - 0.06], [2.4, 1.3, 0.06], '#a9d2e0'))
  b.object(obj('Дверь', 'panel', 'doorWood', [0, 1.02, -1], [0.9, 2.05, 0.06], '#8a5f3a'))

  // обстановка
  b.object(obj('Стол', 'box', 'woodSolid', [-1.3, 0.37, -4.2], [1.6, 0.74, 0.7], '#6b4a2f'))
  b.object(obj('Кресло', 'box', 'upholstery', [-1.3, 0.58, -3.4], [0.66, 1.16, 0.66], '#2f3540'))
  b.object(obj('Шкаф', 'box', 'woodSolid', [1.9, 1.05, -3.6], [1.0, 2.1, 0.6], '#5d4127'))
  b.object(obj('Ковёр A', 'box', 'carpetThick', [0, 0.011, -3], [2.6, 0.022, 2.2], '#5c4b46'))

  b.object(obj('Диван', 'box', 'upholstery', [0, 0.42, 3.1], [2.3, 0.85, 0.95], '#4c5a6b'))
  b.object(obj('Тумба', 'box', 'woodSolid', [0, 0.28, 0.4], [1.8, 0.56, 0.45], '#4a3a2c'))
  b.object(obj('Телевизор', 'box', 'plastic', [0, 0.95, 0.35], [1.4, 0.8, 0.07], '#0d1014'))
  b.object(obj('Стеллаж', 'box', 'bookshelf', [-2.9, 1.0, 1.6], [0.36, 2.0, 1.6], '#7a5236'))
  b.object(obj('Ковёр B', 'box', 'carpetThick', [0, 0.011, 2.2], [3.0, 0.022, 2.4], '#5c4b46'))
  b.object(obj('Растение', 'cylinder', 'plant', [2.7, 0.7, 3.3], [0.5, 1.4, 0.5], '#3f7a3a'))

  return b.finish({
    id: 'twoRooms',
    label: 'Две комнаты и дверь',
    description: 'Кабинет и гостиная через дверной проём. Кирпичные наружные стены, '
      + 'перегородка из ГКЛ, стеклопакет в дальней стене. Дверь можно закрыть — '
      + 'слышно, как остаётся только низ.',
    height: H,
    spawn: { listener: { x: 0, y: 1.65, z: 1.6, yaw: 180 }, source: { x: -1.3, y: 1.1, z: -4.0 } },
    doorId: 'Дверь',
  })
}

/* ------------------------------------------------------------------ */
/*  уровень 2: коридор с поворотом                                     */
/* ------------------------------------------------------------------ */

function corner() {
  const b = new Builder()
  const H = 2.6
  // Г-образный коридор: вдоль Z, потом поворот вдоль X
  const w = 1.8
  b.slab(-w / 2, -8, w / 2, 0, H, 'laminate', 'plaster')
  b.slab(-w / 2, -w, 9, 0, H, 'laminate', 'plaster')

  b.wall('x', -8, -w / 2, w / 2, H, 'plaster')          // торец
  b.wall('z', -w / 2, -8, 0, H, 'plaster')              // левая стена длинного плеча
  b.wall('z', w / 2, -8, -w, H, 'plaster')              // правая, до поворота
  b.wall('x', 0, -w / 2, 9, H, 'plaster')               // дальняя стена поворота
  b.wall('x', -w, w / 2, 9, H, 'plaster')               // ближняя стена поворота
  b.wall('z', 9, -w, 0, H, 'plaster')                   // торец второго плеча

  // поворот коридора — акустический портал: через него звук уходит за угол
  b.portal([w / 2 - 0.05, H / 2, -w / 2], 'z', w / 2, H / 2)

  b.object(obj('Шкафчик', 'box', 'metal', [6.0, 0.9, -0.5], [0.4, 1.8, 1.2], '#4a4f57'))
  b.object(obj('Огнетушитель', 'cylinder', 'metal', [-0.6, 1.0, -4], [0.16, 0.5, 0.16], '#a33'))

  return b.finish({
    id: 'corner',
    label: 'Коридор с поворотом',
    description: 'Длинный жёсткий коридор с прямым углом. Прямой видимости за поворотом нет — '
      + 'звук приходит дифракцией на кромке и отражениями от стен.',
    height: H,
    spawn: { listener: { x: 5.5, y: 1.65, z: -0.9, yaw: 90 }, source: { x: 0, y: 1.5, z: -7 } },
  })
}

/* ------------------------------------------------------------------ */

export const LEVELS = {
  twoRooms: { label: 'Две комнаты и дверь', build: twoRooms },
  corner: { label: 'Коридор с поворотом', build: corner },
}

const cache = new Map()

/** Собрать уровень (с кэшем — геометрия не меняется). */
export function buildLevel(id) {
  if (!LEVELS[id]) return null
  if (!cache.has(id)) cache.set(id, LEVELS[id].build())
  return cache.get(id)
}

/**
 * Объекты уровня как обычные объекты сцены (мебель, двери, окна).
 * Открытая дверь поворачивается на петле и встаёт вдоль стены — она остаётся
 * в симуляции, просто больше не перекрывает проём.
 */
export function levelObjects(id, opts = {}) {
  const lv = buildLevel(id)
  if (!lv) return []
  const doorOpen = opts.doorOpen !== false
  return lv.objects.map((o, i) => {
    const copy = { ...o, id: 'lv' + id + i, pos: { ...o.pos }, rot: { ...o.rot }, size: { ...o.size } }
    if (lv.doorId && o.name === lv.doorId && doorOpen) {
      const angle = 85 * Math.PI / 180
      const hinge = { x: o.pos.x - o.size.x / 2, z: o.pos.z }
      const half = o.size.x / 2
      copy.pos.x = hinge.x + Math.cos(angle) * half
      copy.pos.z = hinge.z - Math.sin(angle) * half
      copy.rot.y = 85
    }
    return copy
  })
}

/** Габариты уровня — для камеры и ограничения перемещения. */
export function levelBounds(id) {
  const lv = buildLevel(id)
  if (!lv) return null
  const t = lv.triangles
  const min = [Infinity, Infinity, Infinity]
  const max = [-Infinity, -Infinity, -Infinity]
  for (let i = 0; i < t.length; i += 3) {
    for (let k = 0; k < 3; k++) {
      if (t[i + k] < min[k]) min[k] = t[i + k]
      if (t[i + k] > max[k]) max[k] = t[i + k]
    }
  }
  return { min, max }
}
