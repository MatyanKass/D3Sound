/**
 * Перекрытие: что происходит со звуком, когда между источником и слушателем
 * стоит преграда.
 *
 * Реальный звук в такой ситуации приходит двумя путями:
 *   • сквозь конструкцию — с потерей R (звукоизоляция материала, дБ по полосам);
 *   • в обход, огибая кромки — дифракция; её считаем по формуле Маекавы
 *     через число Френеля N = 2δ/λ, где δ — удлинение пути.
 *
 * Низкие частоты огибают преграду легко, высокие — почти нет. Поэтому за стеной
 * остаётся глухой бубнёж, а не тихая копия исходного звука.
 */
import { blockers, occludedExcept, meshBlockers, meshBlocksSegment } from './geometry.js'
import { BANDS, BAND_COUNT } from './materials.js'

const MAX_DIFFRACTION_DB = 25
const MARGIN = 0.12

/** Затухание на кромке по Маекаве, дБ. */
export function maekawa(delta, freq, c) {
  if (delta <= 0) return 0
  const lambda = c / freq
  const N = (2 * delta) / lambda
  const x = Math.sqrt(2 * Math.PI * N)
  const att = 5 + 20 * Math.log10(x / Math.tanh(x))
  return Math.min(MAX_DIFFRACTION_DB, Math.max(0, att))
}

/**
 * Прямой путь с учётом преград.
 * @returns { gain: Float64Array(полосы) — множитель амплитуды,
 *            extraDelay — задержка обходного пути, blocked, paths }
 */
export function directOcclusion(scene, S, L, c) {
  const gain = new Float64Array(BAND_COUNT).fill(1)
  const list = scene.objects.length ? blockers(scene, S, L) : []
  const walls = meshBlockers(scene, S, L)
  if (!list.length && !walls.length) return { gain, extraDelay: 0, blocked: false, detours: 0, attenuationDb: 0 }

  // --- сквозь преграду
  const through = new Float64Array(BAND_COUNT).fill(1)
  for (const obj of list) {
    for (let b = 0; b < BAND_COUNT; b++) {
      through[b] *= Math.pow(10, -obj.surf.transmission[b] / 20)
    }
  }
  for (const surf of walls) {
    for (let b = 0; b < BAND_COUNT; b++) {
      through[b] *= Math.pow(10, -surf.transmission[b] / 20)
    }
  }

  // --- в обход: вокруг предметов и через проёмы уровня
  const direct = dist(S, L)
  const paths = findDetours(scene, S, L, list, direct).map((delta) => ({ delta, objects: null }))
  if (walls.length) paths.push(...portalPaths(scene, S, L, direct))
  paths.sort((x, y) => x.delta - y.delta)
  paths.length = Math.min(paths.length, 6)

  const around = new Float64Array(BAND_COUNT)
  for (const path of paths) {
    for (let b = 0; b < BAND_COUNT; b++) {
      let a = Math.pow(10, -maekawa(path.delta, BANDS[b], c) / 20)
      // путь через проём может быть перекрыт створкой — тогда сквозь неё
      if (path.objects) {
        for (const obj of path.objects) a *= Math.pow(10, -obj.surf.transmission[b] / 20)
      }
      around[b] = Math.sqrt(around[b] * around[b] + a * a)
    }
  }
  const deltas = paths.map((p) => p.delta)

  let sumDb = 0
  for (let b = 0; b < BAND_COUNT; b++) {
    gain[b] = Math.min(1, Math.sqrt(through[b] * through[b] + around[b] * around[b]))
    sumDb += -20 * Math.log10(Math.max(1e-6, gain[b]))
  }

  return {
    gain,
    extraDelay: deltas.length ? deltas[0] / c : 0,
    blocked: true,
    detours: deltas.length,
    attenuationDb: sumDb / BAND_COUNT,
  }
}

/**
 * Ослабление отражённого пути преградами — упрощённо: только звукоизоляция
 * плюс постоянная скидка на дифракцию. Ранние отражения вторичны, а полный
 * поиск обхода для каждого из них слишком дорог.
 */
export function pathOcclusion(scene, a, b) {
  const gain = new Float64Array(BAND_COUNT).fill(1)
  if (!scene.objects.length) return gain
  const list = blockers(scene, a, b)
  if (!list.length) return gain
  for (const obj of list) {
    for (let i = 0; i < BAND_COUNT; i++) {
      const through = Math.pow(10, -obj.surf.transmission[i] / 20)
      const bend = Math.pow(10, -(10 + i * 2) / 20)     // грубая дифракционная добавка
      gain[i] *= Math.min(1, Math.sqrt(through * through + bend * bend))
    }
  }
  return gain
}

/**
 * Кандидаты обхода: углы и середины рёбер габаритов преграды.
 * Сам огибаемый предмет из проверки видимости исключаем — иначе точка
 * у его же грани всегда «перекрыта», и дифракция никогда не находится.
 */
function findDetours(scene, S, L, list, direct) {
  const deltas = []
  for (const obj of list) {
    for (const p of bypassPoints(obj)) {
      if (occludedExcept(scene, S, p, obj.id) || occludedExcept(scene, p, L, obj.id)) continue
      const d = dist(S, p) + dist(p, L) - direct
      if (d > 0) deltas.push(d)
    }
  }
  deltas.sort((x, y) => x - y)
  return deltas.slice(0, 4)
}

/**
 * Пути через проёмы уровня: дверь, арка, поворот коридора.
 * Стена такой путь закрывает совсем, а вот створка в проёме — нет: звук идёт
 * через неё с потерей на звукоизоляцию. Поэтому предметы на пути не отбраковывают
 * кандидата, а добавляются к его затуханию.
 */
function portalPaths(scene, S, L, direct) {
  const out = []
  const portals = scene.portals || []
  for (const p of portals) {
    const u = p.along === 'x' ? [1, 0, 0] : [0, 0, 1]
    const inset = 0.9
    for (const [su, sv] of [[0, 0], [-inset, 0], [inset, 0], [0, inset], [0, -inset], [-inset, inset], [inset, inset]]) {
      const q = [
        p.center[0] + u[0] * p.halfW * su,
        p.center[1] + p.halfH * sv,
        p.center[2] + u[2] * p.halfW * su,
      ]
      // сквозь стену пути нет — это уже не проём
      if (meshBlocksSegment(scene, S, q) || meshBlocksSegment(scene, q, L)) continue
      const d = dist(S, q) + dist(q, L) - direct
      if (d <= 0) continue
      const objs = [...blockers(scene, S, q), ...blockers(scene, q, L)]
      out.push({ delta: d, objects: objs.length ? dedupe(objs) : null })
    }
  }
  return out
}

function dedupe(list) {
  const out = []
  for (const o of list) if (!out.includes(o)) out.push(o)
  return out
}

function bypassPoints(obj) {
  const pts = []
  if (obj.shape === 'sphere') {
    const r = obj.radius + MARGIN
    for (const v of [[1, 0, 0], [-1, 0, 0], [0, 1, 0], [0, -1, 0], [0, 0, 1], [0, 0, -1]]) {
      pts.push([obj.center[0] + v[0] * r, obj.center[1] + v[1] * r, obj.center[2] + v[2] * r])
    }
    return pts
  }
  const h = [obj.half[0] + MARGIN, obj.half[1] + MARGIN, obj.half[2] + MARGIN]
  const local = []
  for (const sx of [-1, 1]) for (const sy of [-1, 1]) for (const sz of [-1, 1]) {
    local.push([sx * h[0], sy * h[1], sz * h[2]])
  }
  // середины рёбер по каждой оси — часто именно они дают кратчайший обход
  for (const sy of [-1, 1]) for (const sz of [-1, 1]) local.push([0, sy * h[1], sz * h[2]])
  for (const sx of [-1, 1]) for (const sz of [-1, 1]) local.push([sx * h[0], 0, sz * h[2]])
  for (const sx of [-1, 1]) for (const sy of [-1, 1]) local.push([sx * h[0], sy * h[1], 0])

  for (const l of local) {
    pts.push([
      obj.center[0] + obj.rot[0][0] * l[0] + obj.rot[0][1] * l[1] + obj.rot[0][2] * l[2],
      obj.center[1] + obj.rot[1][0] * l[0] + obj.rot[1][1] * l[1] + obj.rot[1][2] * l[2],
      obj.center[2] + obj.rot[2][0] * l[0] + obj.rot[2][1] * l[1] + obj.rot[2][2] * l[2],
    ])
  }
  return pts
}

function dist(a, b) { return Math.hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]) }
