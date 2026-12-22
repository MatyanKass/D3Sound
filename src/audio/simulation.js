/**
 * Энергетическая симуляция звукового поля по октавным полосам.
 *
 * Из источника выпускается N частиц (лучей). Каждая несёт энергию в семи
 * полосах 125…8000 Гц и живёт до тех пор, пока энергия не рассеется ниже порога
 * или пока не кончится окно импульсной характеристики — на практике это сотни
 * отражений, а не «пара отскоков».
 *
 * На каждом отражении:
 *   • энергия теряется по α материала — отдельно в каждой полосе;
 *   • энергия теряется в воздухе по ISO 9613-1 — тоже по полосам;
 *   • направление разыгрывается рулеткой: с вероятностью s (коэффициент
 *     рассеяния) — диффузно по Ламберту, иначе зеркально;
 *   • если слушатель виден из точки отражения, часть энергии «капает» в
 *     приёмник (diffuse rain) с учётом телесного угла и угла падения.
 *
 * Итог — энергетическая гистограмма по времени и полосам плюс направление
 * прихода в каждом бине. Из неё строится импульсная характеристика.
 * Стены и предметы звук не пропускают: сбор энергии идёт только при прямой
 * видимости, а прохождение сквозь преграду считается отдельно (occlusion.js).
 */
import { intersectSceneFast, occludedFast, makeHit } from './geometry.js'
import { BAND_COUNT } from './materials.js'

export const SIM_DEFAULTS = {
  rays: 512,          // частиц на прогон
  binMs: 4,           // разрешение гистограммы
  irSeconds: 2.5,     // окно расчёта
  receiver: 0.5,      // радиус приёмника, м
  minOrder: 2,        // с какого отражения собирать энергию
  energyFloor: 1e-8,  // порог «звук рассеялся»
  maxBounces: 600,    // страховка от вечного цикла
  sampleRays: 24,     // сколько траекторий вернуть для картинки
  seed: 1,
}

function mulberry32(seed) {
  let a = seed >>> 0
  return function () {
    a |= 0; a = (a + 0x6d2b79f5) | 0
    let t = Math.imul(a ^ (a >>> 15), 1 | a)
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296
  }
}

function fibonacciDir(i, n, rotA, rotB) {
  const k = i + 0.5
  const phi = Math.acos(1 - (2 * k) / n)
  const theta = Math.PI * (1 + Math.sqrt(5)) * k + rotA
  const st = Math.sin(phi)
  const x = st * Math.cos(theta)
  const y = Math.cos(phi)
  const z = st * Math.sin(theta)
  const cb = Math.cos(rotB), sb = Math.sin(rotB)
  return [x * cb - z * sb, y, x * sb + z * cb]
}

/**
 * @param scene  из geometry.buildAcousticScene
 * @param S,L    позиции источника и слушателя
 * @param c      скорость звука, м/с
 * @param airDb  затухание воздуха, дБ/м по полосам
 */
export function simulate(scene, S, L, c, airDb, opts = {}) {
  const o = { ...SIM_DEFAULTS, ...opts }
  const t0 = now()
  const rnd = mulberry32((o.seed || 1) * 2654435761)

  const nRays = Math.max(16, Math.round(o.rays))
  const binSec = o.binMs / 1000
  const nBins = Math.ceil(o.irSeconds / binSec)
  const B = BAND_COUNT

  const energy = new Float64Array(B * nBins)
  const dirX = new Float64Array(nBins)
  const dirY = new Float64Array(nBins)
  const dirZ = new Float64Array(nBins)
  const binEnergy = new Float64Array(nBins)   // скалярная сумма — для оценки фокуса

  // множитель энергии воздуха на метр по полосам
  const airPerMeter = new Float64Array(B)
  for (let b = 0; b < B; b++) airPerMeter[b] = Math.pow(10, -(airDb[b] || 0) / 10)

  // Оценка «диффузного дождя»: после отражения энергия уходит по Ламберту
  // (плотность ~cosθ/π), приёмник виден под телесным углом πr²/d².
  // Отсюда доля, попадающая в приёмник: cosθ · r²/d².
  const receiverR2 = o.receiver * o.receiver
  const e0 = 1 / nRays

  const rotA = rnd() * Math.PI * 2
  const rotB = rnd() * Math.PI * 2

  const e = new Float64Array(B)
  const lossDb = new Float64Array(B)   // суммарные потери по полосам, дБ
  let travelTime = 0                   // суммарное время пробега всех лучей
  let bounces = 0
  let deposits = 0
  let maxBounceSeen = 0
  const samples = []
  const sampleEvery = Math.max(1, Math.floor(nRays / o.sampleRays))

  const hit = makeHit()
  const shadowHit = makeHit()
  const scatter = new Float64Array(3)

  for (let i = 0; i < nRays; i++) {
    const d0 = fibonacciDir(i, nRays, rotA, rotB)
    let dx = d0[0], dy = d0[1], dz = d0[2]
    let px = S[0], py = S[1], pz = S[2]
    let dist = 0
    for (let b = 0; b < B; b++) e[b] = e0

    const poly = (i % sampleEvery === 0 && samples.length < o.sampleRays) ? [[px, py, pz]] : null
    let bounce = 0

    while (bounce < o.maxBounces) {
      if (!intersectSceneFast(scene, px, py, pz, dx, dy, dz, hit)) break
      bounce++
      bounces++

      const seg = hit.t
      dist += seg
      const time = dist / c
      if (time > o.irSeconds) break

      const qx = px + dx * seg, qy = py + dy * seg, qz = pz + dz * seg
      if (poly) poly.push([qx, qy, qz])

      const abs = hit.surf.absorption
      let total = 0
      for (let b = 0; b < B; b++) {
        const air = Math.pow(airPerMeter[b], seg)
        const refl = 1 - abs[b] > 0.002 ? 1 - abs[b] : 0.002
        e[b] *= air * refl
        total += e[b]
        lossDb[b] += (airDb[b] || 0) * seg - 10 * Math.log10(refl)
      }
      travelTime += seg / c

      if (total < o.energyFloor) { if (bounce > maxBounceSeen) maxBounceSeen = bounce; break }

      // --- сбор энергии в приёмник: только при прямой видимости
      if (bounce >= o.minOrder) {
        const vx = L[0] - qx, vy = L[1] - qy, vz = L[2] - qz
        const dLP = Math.sqrt(vx * vx + vy * vy + vz * vz)
        const arrival = (dist + dLP) / c
        // сначала прикидываем вклад: проверка видимости дорогая, а вкладов
        // ниже порога слышимости в хвосте большинство
        const inv0 = dLP > 1e-6 ? 1 / dLP : 0
        const rough = total * receiverR2 * inv0 * inv0
        if (dLP > 0.08 && arrival < o.irSeconds && rough > o.energyFloor * 0.02
            && !occludedFast(scene, qx, qy, qz, L[0], L[1], L[2], shadowHit)) {
          const inv = inv0
          const tx = vx * inv, ty = vy * inv, tz = vz * inv
          // нормаль смотрит навстречу лучу: за стену энергия не уходит
          const cosN = tx * hit.nx + ty * hit.ny + tz * hit.nz
          if (cosN > 0) {
            const det = cosN * receiverR2 / (dLP * dLP)
            const bin = (arrival / binSec) | 0
            let sum = 0
            for (let b = 0; b < B; b++) {
              const dE = e[b] * det * Math.pow(airPerMeter[b], dLP)
              energy[b * nBins + bin] += dE
              sum += dE
            }
            dirX[bin] -= tx * sum
            dirY[bin] -= ty * sum
            dirZ[bin] -= tz * sum
            binEnergy[bin] += sum
            deposits++
          }
        }
      }

      // --- новое направление: рулетка зеркально / диффузно
      const sc = hit.surf.scattering
      let sMean = 0
      for (let b = 0; b < B; b++) sMean += sc[b] * e[b]
      sMean = total > 0 ? sMean / total : 0.2

      if (rnd() < sMean) {
        lambert(hit.nx, hit.ny, hit.nz, rnd, scatter)
        dx = scatter[0]; dy = scatter[1]; dz = scatter[2]
      } else {
        const dot = dx * hit.nx + dy * hit.ny + dz * hit.nz
        dx -= 2 * dot * hit.nx
        dy -= 2 * dot * hit.ny
        dz -= 2 * dot * hit.nz
      }

      px = qx; py = qy; pz = qz
      if (bounce > maxBounceSeen) maxBounceSeen = bounce
    }

    if (poly && poly.length > 1) samples.push(poly)
  }

  // --- RT60 по полосам: скорость потери энергии на единицу времени пробега
  const rt60 = new Float64Array(B)
  for (let b = 0; b < B; b++) {
    const dbPerSecond = travelTime > 0 ? lossDb[b] / travelTime : 0
    rt60[b] = dbPerSecond > 0.5 ? Math.min(20, 60 / dbPerSecond) : 20
  }

  return {
    energy, dirX, dirY, dirZ, binEnergy,
    bins: nBins, binSec, bands: B,
    rt60,
    samples,
    stats: {
      rays: nRays,
      bounces,
      deposits,
      maxBounce: maxBounceSeen,
      avgBounces: +(bounces / nRays).toFixed(1),
      meanFreePath: bounces > 0 ? +((travelTime * c) / bounces).toFixed(2) : 0,
      ms: +(now() - t0).toFixed(1),
    },
  }
}

/** Случайное направление в полусфере вокруг нормали, распределение ~cos. */
function lambert(nx, ny, nz, rnd, out) {
  const u = rnd(), v = rnd()
  const r = Math.sqrt(u)
  const phi = 2 * Math.PI * v
  const x = r * Math.cos(phi)
  const z = r * Math.sin(phi)
  const y = Math.sqrt(1 - u > 0 ? 1 - u : 0)
  // базис вокруг нормали
  let ux = 0, uy = 1, uz = 0
  if (Math.abs(ny) > 0.9) { ux = 1; uy = 0 }
  let tx = uy * nz - uz * ny
  let ty = uz * nx - ux * nz
  let tz = ux * ny - uy * nx
  const tl = Math.hypot(tx, ty, tz) || 1
  tx /= tl; ty /= tl; tz /= tl
  const bx = ny * tz - nz * ty
  const by = nz * tx - nx * tz
  const bz = nx * ty - ny * tx
  out[0] = tx * x + nx * y + bx * z
  out[1] = ty * x + ny * y + by * z
  out[2] = tz * x + nz * y + bz * z
  const l = Math.hypot(out[0], out[1], out[2]) || 1
  out[0] /= l; out[1] /= l; out[2] /= l
}

function now() {
  return typeof performance !== 'undefined' ? performance.now() : Date.now()
}
