/**
 * Стенд для DSP: гоняет воркл-процессоры в чистом Node с заглушками
 * AudioWorklet-окружения. Быстро ловит расходимость, NaN и тишину.
 *
 * Запуск: node scripts/dsp-test.mjs
 */
import { readFileSync } from 'node:fs'
import { DEFAULT_STATE, sabineRT60, airOf } from '../src/state.js'
import { soundSpeed, airDensity, absorptionDbPerMeter, pressureFromAltitude } from '../src/audio/air.js'
import { binauralTaps } from '../src/audio/physics.js'
import { buildAcousticScene } from '../src/audio/geometry.js'
import { traceScene, directPath } from '../src/audio/raytracer.js'
import { fileURLToPath } from 'node:url'
import path from 'node:path'

const DIR = path.dirname(fileURLToPath(import.meta.url))
const FS = 48000
const BLOCK = 128

/** Загружает файл воркла в песочнице и возвращает класс процессора. */
function loadProcessor(file) {
  const src = readFileSync(path.join(DIR, '..', 'src', 'audio', 'worklets', file), 'utf8')
  let Registered = null
  const scope = {
    sampleRate: FS,
    currentTime: 0,
    registerProcessor: (_name, cls) => { Registered = cls },
    AudioWorkletProcessor: class {
      constructor() { this.port = { onmessage: null, postMessage: () => {} } }
    },
    Math, Float32Array, console,
  }
  const fn = new Function(...Object.keys(scope), src + '\n;return null')
  fn(...Object.values(scope))
  if (!Registered) throw new Error('registerProcessor не вызван в ' + file)
  return Registered
}

function makeIO(inCh, outSpec) {
  const inputs = [[...Array(inCh)].map(() => new Float32Array(BLOCK))]
  const outputs = outSpec.map((ch) => [...Array(ch)].map(() => new Float32Array(BLOCK)))
  return { inputs, outputs }
}

function peakOf(a) {
  let m = 0
  for (let i = 0; i < a.length; i++) { const v = Math.abs(a[i]); if (v > m) m = v }
  return m
}

function analyze(name, frames) {
  let peak = 0, nan = 0, inf = 0, energy = 0, count = 0
  for (const f of frames) {
    for (const v of f) {
      if (Number.isNaN(v)) nan++
      else if (!Number.isFinite(v)) inf++
      else { peak = Math.max(peak, Math.abs(v)); energy += v * v; count++ }
    }
  }
  return { name, peak: +peak.toFixed(4), rms: +Math.sqrt(energy / Math.max(1, count)).toFixed(5), nan, inf }
}

/* ------------------------------------------------------------------ */

function testReverb(seconds = 8) {
  const Proc = loadProcessor('reverb.js')
  const p = new Proc()
  const io = makeIO(1, [2])
  p.port.onmessage({
    data: {
      type: 'params',
      delays: [520, 630, 764, 899, 1055, 1190, 1356, 1522],
      rt60: 1.31,
      damp: 0.51,
      predelay: 260,
      wet: 1,
    },
  })

  const blocks = Math.floor((seconds * FS) / BLOCK)
  const peaks = []
  let firstBad = -1
  for (let b = 0; b < blocks; b++) {
    const inp = io.inputs[0][0]
    for (let i = 0; i < BLOCK; i++) inp[i] = b < FS / BLOCK ? (Math.random() * 2 - 1) * 0.05 : 0
    p.process(io.inputs, io.outputs, {})
    let peak = 0
    let bad = false
    for (const ch of io.outputs[0]) {
      for (const v of ch) {
        if (!Number.isFinite(v)) bad = true
        else peak = Math.max(peak, Math.abs(v))
      }
    }
    if (bad && firstBad < 0) firstBad = b
    if (b % Math.floor(blocks / 8) === 0) peaks.push(+peak.toFixed(4))
  }
  return { test: 'reverb', peaksOverTime: peaks, firstBadBlock: firstBad, badAtSec: firstBad < 0 ? null : +(firstBad * BLOCK / FS).toFixed(2) }
}

function testSpatializer(seconds = 3) {
  const Proc = loadProcessor('spatializer.js')
  const p = new Proc()
  const io = makeIO(1, [2, 1])
  p.port.onmessage({
    data: {
      type: 'taps',
      taps: [
        { dl: 0.0161, dr: 0.0159, gl: 0.137, gr: 0.163, fl: 2900, fr: 5200, notch: 7466, notchDb: -13 },
        { dl: 0.0326, dr: 0.0324, gl: 0.075, gr: 0.081, fl: 2950, fr: 5000, notch: 0, notchDb: 0 },
      ],
      send: 0.3,
      doppler: true,
    },
  })

  const blocks = Math.floor((seconds * FS) / BLOCK)
  const outL = [], outR = [], send = []
  for (let b = 0; b < blocks; b++) {
    const inp = io.inputs[0][0]
    for (let i = 0; i < BLOCK; i++) inp[i] = Math.random() * 2 - 1
    p.process(io.inputs, io.outputs, {})
    outL.push(Float32Array.from(io.outputs[0][0]))
    outR.push(Float32Array.from(io.outputs[0][1]))
    send.push(Float32Array.from(io.outputs[1][0]))
  }
  return {
    test: 'spatializer',
    L: analyze('L', outL.slice(-100)),
    R: analyze('R', outR.slice(-100)),
    send: analyze('send', send.slice(-100)),
  }
}

/** Импульсная характеристика ревербератора → оценка RT60 по Шрёдеру. */
function testDecay(rt60Target = 1.3, damping = 0.5, seconds = 5) {
  const Proc = loadProcessor('reverb.js')
  const p = new Proc()
  const io = makeIO(1, [2])
  p.port.onmessage({
    data: {
      type: 'params',
      delays: [520, 630, 764, 899, 1055, 1190, 1356, 1522],
      rt60: rt60Target,
      damp: 0.06 + 0.9 * (1 - damping),
      predelay: 260,
      wet: 1,
    },
  })

  const blocks = Math.floor((seconds * FS) / BLOCK)
  const ir = new Float32Array(blocks * BLOCK)
  for (let b = 0; b < blocks; b++) {
    const inp = io.inputs[0][0]
    inp.fill(0)
    if (b === 0) inp[0] = 1
    p.process(io.inputs, io.outputs, {})
    ir.set(io.outputs[0][0], b * BLOCK)
  }

  // обратное интегрирование Шрёдера
  let sum = 0
  const edc = new Float32Array(ir.length)
  for (let i = ir.length - 1; i >= 0; i--) { sum += ir[i] * ir[i]; edc[i] = sum }
  const ref = edc[0] || 1e-30
  const dbAt = (i) => 10 * Math.log10(Math.max(1e-30, edc[i] / ref))
  const findDb = (target) => {
    for (let i = 0; i < edc.length; i++) if (dbAt(i) <= target) return i / FS
    return null
  }
  const t5 = findDb(-5)
  const t25 = findDb(-25)
  const rt60 = t5 !== null && t25 !== null ? (t25 - t5) * 3 : null
  return { test: 'decay', rt60Target, damping, rt60Estimate: rt60 ? +rt60.toFixed(2) : null, peak: +peakOf(ir).toFixed(4) }
}

/** Трассировка: energy > 0, конечные значения, разумный RT60, влияние объектов. */
function testRaytracer(rays = 256) {
  const state = JSON.parse(JSON.stringify(DEFAULT_STATE))
  state.source = { ...state.source, x: 2, y: 1.4, z: -2.5 }
  state.listener = { ...state.listener, x: 0, y: 1.6, z: 2.5 }
  const c = 343.2
  const S = [state.source.x, state.source.y, state.source.z]
  const L = [state.listener.x, state.listener.y, state.listener.z]

  const empty = buildAcousticScene(state)
  const openTrace = traceScene(empty, S, L, c, { rays, seed: 7 })
  const openDirect = directPath(empty, S, L, c, 0.3)

  // большая стена между источником и слушателем
  state.objects = [{
    id: 'wall', type: 'box', name: 'wall', visible: true,
    pos: { x: 1, y: 1.5, z: 0 }, rot: { x: 0, y: 0, z: 0 },
    size: { x: 4, y: 3, z: 0.3 }, color: '#888', material: 'concrete', opacity: 1,
  }]
  const blocked = buildAcousticScene(state)
  const blockedTrace = traceScene(blocked, S, L, c, { rays, seed: 7 })
  const blockedDirect = directPath(blocked, S, L, c, 0.3)

  const bad = openTrace.taps.some((t) => !Number.isFinite(t.gain) || !Number.isFinite(t.delay) || t.gain < 0)
  const energy = (t) => t.taps.reduce((a, x) => a + x.gain * x.gain, 0)

  return {
    test: 'raytracer',
    rays,
    ms: openTrace.stats.ms,
    taps: openTrace.taps.length,
    deposits: openTrace.stats.deposits,
    rt60Rays: openTrace.late.rt60 ? +openTrace.late.rt60.toFixed(2) : null,
    rt60Sabine: +sabineRT60(state.room).toFixed(2),
    directOpen: +openDirect.gain.toFixed(4),
    directBlocked: +blockedDirect.gain.toFixed(4),
    occlusion: +blockedDirect.occlusion.toFixed(2),
    energyOpen: +energy(openTrace).toFixed(5),
    energyBlocked: +energy(blockedTrace).toFixed(5),
    badTaps: bad,
  }
}

/** Модель воздуха против табличных значений ISO 9613-1. */
function testAir() {
  const at = (T, H, P) => ({
    c: +soundSpeed(T, H, P).toFixed(2),
    rho: +airDensity(T, H, P).toFixed(4),
    a1k: +(absorptionDbPerMeter(1000, T, H, P) * 1000).toFixed(1),
    a4k: +(absorptionDbPerMeter(4000, T, H, P) * 1000).toFixed(1),
    a8k: +(absorptionDbPerMeter(8000, T, H, P) * 1000).toFixed(0),
  })
  const dry20 = at(20, 0, 101.325)
  const wet20 = at(20, 50, 101.325)
  const cold = at(0, 50, 101.325)
  const mountain = at(2, 40, +pressureFromAltitude(3000).toFixed(2))
  // ожидания: c(20°C, сухо) = 343.2 м/с, ρ = 1.204, α растёт с частотой
  const ok =
    Math.abs(dry20.c - 343.2) < 0.5 &&
    Math.abs(dry20.rho - 1.204) < 0.005 &&
    wet20.c > dry20.c &&
    cold.c < dry20.c &&
    mountain.rho < dry20.rho * 0.8 &&
    wet20.a1k < wet20.a4k && wet20.a4k < wet20.a8k &&
    Math.abs(wet20.a1k - 5.0) < 1.5 && Math.abs(wet20.a4k - 29) < 6
  return { test: 'air', dry20, wet20, cold, mountain, ok }
}

/**
 * Реальное дохождение: импульс на входе должен выйти ровно через dist/c.
 * Прогоняем спатиализатор с настоящими отводами из физики.
 */
function testPropagation(distance = 36, temp = 20) {
  const Proc = loadProcessor('spatializer.js')
  const p = new Proc()
  const io = makeIO(1, [2, 1])

  const state = JSON.parse(JSON.stringify(DEFAULT_STATE))
  state.room = { ...state.room, width: 40, depth: 60, height: 14, temperature: temp }
  state.source = { ...state.source, x: 0, y: 1.6, z: -distance / 2 }
  state.listener = { ...state.listener, x: 0, y: 1.6, z: distance / 2, yaw: 0 }
  const air = airOf(state.room)
  const c = air.c
  const dist = distance
  const path = { order: 0, delay: dist / c, dist, gain: 1 / dist, dir: [0, 0, -1], alpha: 0 }
  const taps = binauralTaps([path], state, air)

  p.port.onmessage({ data: { type: 'taps', taps: taps.map((t) => ({ dl: t.dl, dr: t.dr, gl: t.gl, gr: t.gr, fl: t.fl, fr: t.fr, notch: 0, notchDb: 0 })), send: 0, doppler: true } })

  const blocks = Math.ceil((0.4 * FS) / BLOCK)
  const out = new Float32Array(blocks * BLOCK)
  for (let b = 0; b < blocks; b++) {
    const inp = io.inputs[0][0]
    inp.fill(0)
    if (b === 0) inp[0] = 1
    p.process(io.inputs, io.outputs, {})
    out.set(io.outputs[0][0], b * BLOCK)
  }
  let onset = -1
  const thr = Math.max(1e-6, (1 / dist) * 0.02)
  for (let i = 0; i < out.length; i++) if (Math.abs(out[i]) > thr) { onset = i; break }

  const expectedMs = (dist / c + state.listener.headSize / c) * 1000
  const measuredMs = onset < 0 ? null : (onset / FS) * 1000
  return {
    test: 'propagation',
    distance, temp,
    c: +c.toFixed(1),
    expectedMs: +expectedMs.toFixed(2),
    measuredMs: measuredMs === null ? null : +measuredMs.toFixed(2),
    errorMs: measuredMs === null ? null : +(measuredMs - expectedMs).toFixed(2),
    ok: measuredMs !== null && Math.abs(measuredMs - expectedMs) < 1.0,
  }
}

const results = [
  testAir(),
  testPropagation(36, 20), testPropagation(36, -20), testPropagation(4, 20),
  testSpatializer(), testReverb(),
  testDecay(1.3, 0.5), testDecay(0.4, 0.2), testDecay(3.0, 0.8),
  testRaytracer(128), testRaytracer(256), testRaytracer(512),
]
console.log(JSON.stringify(results, null, 2))
const failed = JSON.stringify(results).includes('"nan":') && results.some((r) => JSON.stringify(r).match(/"nan":[1-9]/))
const diverged = results.some((r) => r.firstBadBlock >= 0) || results.some((r) => r.badTaps) || results.some((r) => r.ok === false)
if (failed || diverged) {
  console.error('DSP TEST: провал')
  process.exit(1)
}
console.log('DSP TEST: ок')
