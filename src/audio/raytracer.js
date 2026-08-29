/**
 * Трассировка звуковых лучей.
 *
 * Из источника выпускается N лучей (равномерно по сфере, со случайным
 * поворотом каждый прогон). Луч отражается от стен и объектов, теряя энергию
 * по поглощению материала; на каждом отражении проверяется видимость
 * слушателя — если путь свободен, энергия «капает» в приёмник
 * (метод diffuse rain). Приход раскладывается по временным бинам, из которых
 * получаются отводы задержки для спатиализатора.
 *
 * Отсюда же берётся честная кривая затухания энергии (Шрёдер) → RT60,
 * учитывающий и геометрию, и расставленные объекты.
 */
import { intersectScene, occlusion, reflect, normalize } from './geometry.js'

export const RAY_DEFAULTS = {
  rays: 256,        // лучей на прогон
  order: 12,        // максимум отражений на луч
  scatter: 0.3,     // доля диффузного рассеяния при отражении
  receiver: 0.4,    // радиус приёмника, м
  binMs: 8,         // ширина временного бина
  bins: 28,         // сколько бинов идёт в отводы
  minOrder: 2,      // с какого отражения собирать (1-е считается зеркально)
  sampleRays: 24,   // сколько лучей запомнить для картинки
}

/** Быстрый генератор со стабильным сидом. */
function mulberry32(seed) {
  let a = seed >>> 0
  return function () {
    a |= 0; a = (a + 0x6d2b79f5) | 0
    let t = Math.imul(a ^ (a >>> 15), 1 | a)
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296
  }
}

/** Равномерное направление по сфере (решётка Фибоначчи + поворот). */
function fibonacciDir(i, n, rotA, rotB) {
  const k = i + 0.5
  const phi = Math.acos(1 - (2 * k) / n)
  const theta = Math.PI * (1 + Math.sqrt(5)) * k + rotA
  const st = Math.sin(phi)
  const x = st * Math.cos(theta)
  const y = Math.cos(phi)
  const z = st * Math.sin(theta)
  // поворот вокруг Y на rotB, чтобы соседние прогоны не совпадали
  const cb = Math.cos(rotB), sb = Math.sin(rotB)
  return [x * cb - z * sb, y, x * sb + z * cb]
}

/**
 * @param scene из geometry.buildAcousticScene
 * @param S [x,y,z] источник
 * @param L [x,y,z] слушатель
 * @param c скорость звука
 */
export function traceScene(scene, S, L, c, opts = {}) {
  const o = { ...RAY_DEFAULTS, ...opts }
  const t0 = (typeof performance !== 'undefined' ? performance.now() : Date.now())
  const rnd = mulberry32((o.seed ?? 1) * 2654435761)

  const nRays = Math.max(8, Math.round(o.rays))
  const binWidth = o.binMs / 1000
  const nBins = o.bins
  const energy = new Float64Array(nBins)
  const dirX = new Float64Array(nBins)
  const dirY = new Float64Array(nBins)
  const dirZ = new Float64Array(nBins)
  const alphaAcc = new Float64Array(nBins)

  // грубая кривая затухания для RT60 (10 мс до 4 с)
  const edcBin = 0.01
  const edcLen = 400
  const edc = new Float64Array(edcLen)

  const receiverArea = Math.PI * o.receiver * o.receiver
  const invFourPi = 1 / (4 * Math.PI)
  const e0 = 1 / nRays

  const rotA = rnd() * Math.PI * 2
  const rotB = rnd() * Math.PI * 2

  const samples = []
  let lateEnergy = 0
  let hits = 0
  let deposits = 0
  // статистика для RT60 по Эйрингу: средний свободный пробег и потеря на отражение
  let freeTimeSum = 0
  let reflLogSum = 0

  for (let i = 0; i < nRays; i++) {
    let dir = fibonacciDir(i, nRays, rotA, rotB)
    let p = [S[0], S[1], S[2]]
    let dist = 0
    let e = e0
    const keepSample = samples.length < o.sampleRays && (i % Math.max(1, Math.floor(nRays / o.sampleRays)) === 0)
    const poly = keepSample ? [[p[0], p[1], p[2]]] : null

    for (let bounce = 1; bounce <= o.order; bounce++) {
      const hit = intersectScene(scene, p, dir)
      if (!hit) break
      hits++

      const q = [p[0] + dir[0] * hit.t, p[1] + dir[1] * hit.t, p[2] + dir[2] * hit.t]
      dist += hit.t
      freeTimeSum += hit.t / c
      reflLogSum += Math.log10(Math.max(0.02, 1 - hit.alpha))
      e *= Math.max(0.01, 1 - hit.alpha)
      if (poly) poly.push([q[0], q[1], q[2]])
      if (e < 1e-7) break

      // --- сбор энергии в приёмник
      if (bounce >= o.minOrder) {
        const vx = L[0] - q[0], vy = L[1] - q[1], vz = L[2] - q[2]
        const dLP = Math.hypot(vx, vy, vz)
        if (dLP > 0.05 && occlusion(scene, q, L) === 0) {
          const inv = 1 / dLP
          const toL = [vx * inv, vy * inv, vz * inv]
          const cosN = Math.abs(toL[0] * hit.normal[0] + toL[1] * hit.normal[1] + toL[2] * hit.normal[2])
          const dE = e * receiverArea * invFourPi / (dLP * dLP) * (0.35 + 0.65 * cosN)
          const delay = (dist + dLP) / c
          deposits++

          const eb = Math.min(edcLen - 1, Math.floor(delay / edcBin))
          edc[eb] += dE

          const b = Math.floor(delay / binWidth)
          if (b < nBins) {
            energy[b] += dE
            // направление прихода: от слушателя к точке отражения
            dirX[b] -= toL[0] * dE
            dirY[b] -= toL[1] * dE
            dirZ[b] -= toL[2] * dE
            alphaAcc[b] += hit.alpha * dE
          } else {
            lateEnergy += dE
          }
        }
      }

      dir = reflect(dir, hit.normal, o.scatter, rnd)
      p = q
    }

    if (poly && poly.length > 1) samples.push(poly)
  }

  // --- отводы из бинов
  const scale = 2 / o.receiver   // приводим к той же шкале, что и прямой путь (1/r)
  const taps = []
  for (let b = 0; b < nBins; b++) {
    if (energy[b] <= 1e-12) continue
    const amp = Math.sqrt(energy[b]) * scale
    if (amp < 1e-4) continue
    const dir = normalize([dirX[b], dirY[b], dirZ[b]])
    taps.push({
      delay: (b + 0.5) * binWidth,
      gain: amp,
      dir,
      alpha: alphaAcc[b] / energy[b],
      bin: b,
    })
  }

  return {
    taps,
    late: {
      energy: lateEnergy,
      rt60: rt60FromRays(hits, freeTimeSum, reflLogSum),
      rt60Fit: rt60FromEDC(edc, edcBin),
    },
    samples,
    stats: {
      rays: nRays, hits, deposits, taps: taps.length,
      ms: +((typeof performance !== 'undefined' ? performance.now() : Date.now()) - t0).toFixed(2),
    },
  }
}

/**
 * RT60 по статистике самих лучей (формула Эйринга на измеренной геометрии).
 *
 * Каждое отражение отнимает 10·log10(1−α) дБ, между отражениями проходит
 * средний свободный пробег. Отсюда скорость затухания в дБ/с и время до −60 дБ.
 * Способ не зависит от длины прогона, поэтому устойчив при малом числе отскоков
 * и честно учитывает объекты, по которым били лучи.
 */
export function rt60FromRays(bounces, freeTimeSum, reflLogSum) {
  if (bounces < 8 || freeTimeSum <= 0) return null
  const meanFreeTime = freeTimeSum / bounces
  const dbPerBounce = 10 * (reflLogSum / bounces)
  if (dbPerBounce >= -0.001) return 20
  const dbPerSecond = dbPerBounce / meanFreeTime
  return Math.min(20, Math.max(0.05, -60 / dbPerSecond))
}

/**
 * RT60 из гистограммы прихода энергии (запасной способ, для диагностики).
 *
 * Луч живёт ограниченное число отскоков, поэтому кривая обрывается и обратное
 * интегрирование Шрёдера даёт заниженный результат. Берём наклон затухания:
 * взвешенная регрессия log-энергии по времени, экстраполяция до −60 дБ.
 */
export function rt60FromEDC(hist, binSec) {
  let peak = 0, peakIdx = 0, last = -1
  for (let i = 0; i < hist.length; i++) {
    if (hist[i] > peak) { peak = hist[i]; peakIdx = i }
    if (hist[i] > 0) last = i
  }
  if (peak <= 0 || last - peakIdx < 4) return null

  // взвешенная регрессия по бинам после пика
  let sw = 0, sx = 0, sy = 0, sxx = 0, sxy = 0, n = 0
  for (let i = peakIdx; i <= last; i++) {
    const e = hist[i]
    if (e <= peak * 1e-6) continue
    const w = Math.sqrt(e / peak)
    const x = i * binSec
    const y = 10 * Math.log10(e / peak)
    sw += w; sx += w * x; sy += w * y; sxx += w * x * x; sxy += w * x * y
    n++
  }
  if (n < 5) return null
  const denom = sw * sxx - sx * sx
  if (Math.abs(denom) < 1e-12) return null
  const slope = (sw * sxy - sx * sy) / denom     // дБ/с
  if (slope > -1) return null
  return Math.min(20, -60 / slope)
}

/** Прямой путь с учётом перекрытия объектами. */
export function directPath(scene, S, L, c, minDistance = 0.3) {
  const dx = S[0] - L[0], dy = S[1] - L[1], dz = S[2] - L[2]
  const dist = Math.hypot(dx, dy, dz) || 1e-6
  const block = occlusion(scene, L, S)
  return {
    dist,
    delay: dist / c,
    gain: (1 - block) / Math.max(minDistance, dist),
    occlusion: block,
    dir: [dx / dist, dy / dist, dz / dist],
  }
}
