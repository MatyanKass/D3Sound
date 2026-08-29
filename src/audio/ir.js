/**
 * Синтез бинауральной импульсной характеристики из энергетической гистограммы.
 *
 * Гистограмма даёт, сколько энергии приходит в каждый момент времени в каждой
 * полосе и с какого направления. Из этого собирается настоящая импульсная
 * характеристика: белый шум фильтруется по октавам, огибающая каждой полосы
 * задаётся энергией, направление разводится по ушам (ITD и частотно-зависимая
 * тень головы), а взаимная корреляция каналов падает со временем — как в
 * реальном диффузном поле.
 *
 * Результат сворачивается с сигналом — отсюда плотный, «настоящий» хвост
 * вместо синтетического ревербератора.
 */
import { BANDS, BAND_COUNT } from './materials.js'

/** Затухание из-за тени головы на полосу, дБ (максимум для дальнего уха). */
const SHADOW_DB = [1.5, 3, 6, 9, 13, 17, 19]

export function buildIR(sim, opts = {}) {
  const fs = opts.sampleRate || 48000
  const headSize = opts.headSize || 0.11
  const c = opts.c || 343
  const scale = opts.scale || 4          // перевод энергии в амплитуду (2 / радиус приёмника)
  const yaw = (opts.yaw || 0) * Math.PI / 180
  const pitch = (opts.pitch || 0) * Math.PI / 180
  const seed = opts.seed || 12345

  const { energy, dirX, dirY, dirZ, binEnergy, bins, binSec } = sim
  const B = BAND_COUNT

  // --- где обрывается хвост: −60 дБ от пика суммарной энергии
  const binTotal = new Float64Array(bins)
  let peak = 0
  for (let i = 0; i < bins; i++) {
    let sum = 0
    for (let b = 0; b < B; b++) sum += energy[b * bins + i]
    binTotal[i] = sum
    if (sum > peak) peak = sum
  }
  let lastBin = 0
  const floor = peak * 1e-6
  for (let i = bins - 1; i >= 0; i--) {
    if (binTotal[i] > floor) { lastBin = i; break }
  }
  const seconds = Math.min(opts.maxSeconds || 3, (lastBin + 2) * binSec)
  const len = Math.max(Math.round(0.05 * fs), Math.round(seconds * fs))

  const L = new Float32Array(len)
  const R = new Float32Array(len)
  if (peak <= 0) return { left: L, right: R, seconds: len / fs, peak: 0, empty: true }

  // --- два независимых шума: из них получаем нужную взаимную корреляцию
  // белый шум с единичной дисперсией: после октавной фильтрации в полосе
  // останется ровно её доля мощности — это и есть нужный уровень
  const rnd = mulberry32(seed)
  const noiseA = new Float32Array(len)
  const noiseB = new Float32Array(len)
  const k = Math.sqrt(3)
  for (let i = 0; i < len; i++) {
    noiseA[i] = (rnd() * 2 - 1) * k
    noiseB[i] = (rnd() * 2 - 1) * k
  }

  const bandA = new Float32Array(len)
  const bandB = new Float32Array(len)
  const samplesPerBin = binSec * fs
  const maxItd = Math.round((headSize / c) * fs) + 2

  // направление каждого бина в системе слушателя и степень его выраженности
  const dirs = new Float32Array(bins * 3)
  const focus = new Float32Array(bins)
  for (let i = 0; i < bins; i++) {
    let x = dirX[i], y = dirY[i], z = dirZ[i]
    const l = Math.hypot(x, y, z)
    // если энергия пришла со всех сторон, векторы гасят друг друга — поле диффузное
    focus[i] = binEnergy && binEnergy[i] > 0 ? Math.min(1, l / binEnergy[i]) : 0
    if (l < 1e-12) { dirs[i * 3] = 0; dirs[i * 3 + 1] = 0; dirs[i * 3 + 2] = -1; continue }
    x /= l; y /= l; z /= l
    // мир → голова (сначала yaw, потом pitch)
    const cy = Math.cos(-yaw), sy = Math.sin(-yaw)
    const x1 = x * cy - z * sy
    const z1 = x * sy + z * cy
    const cp = Math.cos(-pitch), sp = Math.sin(-pitch)
    const y2 = y * cp - z1 * sp
    const z2 = y * sp + z1 * cp
    dirs[i * 3] = x1
    dirs[i * 3 + 1] = y2
    dirs[i * 3 + 2] = z2
  }

  for (let b = 0; b < B; b++) {
    filterBand(noiseA, bandA, BANDS[b], b, fs)
    filterBand(noiseB, bandB, BANDS[b], b, fs)
    const shadowDb = SHADOW_DB[b]

    for (let i = 0; i < len; i++) {
      const tSec = i / fs
      const binF = tSec / binSec
      const bin = binF | 0
      if (bin >= bins) break

      // энергия бина → плотность амплитуды (линейная интерполяция между бинами)
      const e0 = energy[b * bins + bin]
      const e1 = bin + 1 < bins ? energy[b * bins + bin + 1] : 0
      const frac = binF - bin
      const dens = (e0 + (e1 - e0) * frac) / samplesPerBin
      if (dens <= 0) continue
      const amp = Math.sqrt(dens) * scale

      // направление и уши: чем выраженнее приход, тем сильнее межушные признаки
      const f = focus[bin]
      const dx = dirs[bin * 3] * f
      const dy = dirs[bin * 3 + 1] * f
      const dz = dirs[bin * 3 + 2]
      const shadowL = Math.pow(10, -(shadowDb * (1 + dx) / 2) / 20)
      const shadowR = Math.pow(10, -(shadowDb * (1 - dx) / 2) / 20)
      const az = Math.atan2(dx, -dz)
      const thetaAbs = Math.min(Math.PI / 2, Math.abs(az))
      const itd = (headSize / c) * (thetaAbs + Math.sin(thetaAbs)) * Math.sqrt(Math.max(0, 1 - dy * dy))
      const itdS = Math.round(itd * fs * (az < 0 ? -1 : 1) * 0.5)

      // взаимная корреляция ушей: направленный приход — когерентен,
      // рассеянное поле — нет; вдобавок когерентность падает со временем
      const rho = Math.min(1, Math.max(f, Math.exp(-tSec / 0.09) * 0.7))
      const beta = Math.sqrt(Math.max(0, 1 - rho * rho))

      const iL = i + maxItd + itdS
      const iR = i + maxItd - itdS
      if (iL >= 0 && iL < len) L[iL] += amp * shadowL * bandA[i]
      if (iR >= 0 && iR < len) R[iR] += amp * shadowR * (rho * bandA[i] + beta * bandB[i])
    }
  }

  let irPeak = 0
  let irEnergy = 0
  for (let i = 0; i < len; i++) {
    const a = Math.abs(L[i]); if (a > irPeak) irPeak = a
    const d = Math.abs(R[i]); if (d > irPeak) irPeak = d
    irEnergy += L[i] * L[i] + R[i] * R[i]
  }

  return { left: L, right: R, seconds: len / fs, peak: irPeak, energy: irEnergy, empty: irPeak < 1e-9 }
}

/**
 * Октавная фильтрация шума. Нижняя полоса — ФНЧ, верхняя — ФВЧ,
 * остальные — полосовые: в сумме полосы покрывают весь диапазон.
 */
function filterBand(src, dst, freq, index, fs) {
  const last = BAND_COUNT - 1
  if (index === 0) biquad(src, dst, lowpass(freq * 1.41, fs))
  else if (index === last) biquad(src, dst, highpass(freq / 1.41, fs))
  else biquad(src, dst, bandpass(freq, 1.41, fs))
}

function biquad(src, dst, c) {
  let x1 = 0, x2 = 0, y1 = 0, y2 = 0
  for (let i = 0; i < src.length; i++) {
    const x = src[i]
    const y = c.b0 * x + c.b1 * x1 + c.b2 * x2 - c.a1 * y1 - c.a2 * y2
    x2 = x1; x1 = x
    y2 = y1; y1 = y
    dst[i] = y
  }
}

function bandpass(f0, Q, fs) {
  const w = 2 * Math.PI * Math.min(f0, fs * 0.45) / fs
  const alpha = Math.sin(w) / (2 * Q)
  const cw = Math.cos(w)
  const a0 = 1 + alpha
  return { b0: alpha / a0, b1: 0, b2: -alpha / a0, a1: -2 * cw / a0, a2: (1 - alpha) / a0 }
}

function lowpass(f0, fs) {
  const w = 2 * Math.PI * Math.min(f0, fs * 0.45) / fs
  const alpha = Math.sin(w) / Math.SQRT2
  const cw = Math.cos(w)
  const a0 = 1 + alpha
  return { b0: (1 - cw) / 2 / a0, b1: (1 - cw) / a0, b2: (1 - cw) / 2 / a0, a1: -2 * cw / a0, a2: (1 - alpha) / a0 }
}

function highpass(f0, fs) {
  const w = 2 * Math.PI * Math.min(f0, fs * 0.45) / fs
  const alpha = Math.sin(w) / Math.SQRT2
  const cw = Math.cos(w)
  const a0 = 1 + alpha
  return { b0: (1 + cw) / 2 / a0, b1: -(1 + cw) / a0, b2: (1 + cw) / 2 / a0, a1: -2 * cw / a0, a2: (1 - alpha) / a0 }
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

/** RT60 из готовой ИХ (обратное интегрирование Шрёдера) — для проверки. */
export function measureRT60(ir, fs) {
  let sum = 0
  const edc = new Float64Array(ir.length)
  for (let i = ir.length - 1; i >= 0; i--) { sum += ir[i] * ir[i]; edc[i] = sum }
  if (edc[0] <= 0) return null
  const ref = edc[0]
  const db = (i) => 10 * Math.log10(Math.max(1e-30, edc[i] / ref))
  let i5 = -1, i25 = -1
  for (let i = 0; i < edc.length; i++) {
    if (i5 < 0 && db(i) <= -5) i5 = i
    if (i25 < 0 && db(i) <= -25) { i25 = i; break }
  }
  if (i5 < 0 || i25 < 0 || i25 <= i5) return null
  return ((i25 - i5) / fs) * 3
}
