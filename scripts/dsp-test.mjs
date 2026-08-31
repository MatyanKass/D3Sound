/**
 * Стенд физики и DSP: гоняет воркл-процессоры и симуляцию в чистом Node.
 * Ловит NaN и расходимость, проверяет время прихода звука, модель воздуха,
 * поглощение помещения, работу преград и время реверберации.
 *
 * Запуск: node scripts/dsp-test.mjs
 */
import { readFileSync } from 'node:fs'
import { fileURLToPath } from 'node:url'
import path from 'node:path'

import {
  DEFAULT_STATE, sabineRT60, airOf, applyRoomPreset, getState,
  applyLevel, setDoorOpen, LEVELS,
} from '../src/state.js'
import { MATERIALS } from '../src/audio/materials.js'
import { soundSpeed, airDensity, absorptionDbPerMeter, pressureFromAltitude } from '../src/audio/air.js'
import { BANDS } from '../src/audio/materials.js'
import { buildAcousticScene } from '../src/audio/geometry.js'
import { simulate } from '../src/audio/simulation.js'
import { buildIR, measureRT60 } from '../src/audio/ir.js'
import { computeDirect, computeImagePaths, binauralTaps } from '../src/audio/physics.js'
import { intersectMesh } from '../src/audio/mesh.js'
import { directOcclusion, maekawa } from '../src/audio/occlusion.js'
import { roomSurfaces } from '../src/state.js'

const DIR = path.dirname(fileURLToPath(import.meta.url))
const FS = 48000
const BLOCK = 128

/* ------------------------------------------------------------------ */
/*  загрузка воркл-процессоров                                         */
/* ------------------------------------------------------------------ */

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
    Math, Float32Array, Float64Array, console,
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

function stats(frames) {
  let peak = 0, nan = 0, inf = 0, energy = 0, count = 0
  for (const f of frames) {
    for (const v of f) {
      if (Number.isNaN(v)) nan++
      else if (!Number.isFinite(v)) inf++
      else { peak = Math.max(peak, Math.abs(v)); energy += v * v; count++ }
    }
  }
  return { peak: +peak.toFixed(4), rms: +Math.sqrt(energy / Math.max(1, count)).toFixed(5), nan, inf }
}

/* ------------------------------------------------------------------ */
/*  сцены                                                              */
/* ------------------------------------------------------------------ */

function sceneState(preset, withFurniture = true) {
  applyRoomPreset(preset, { withFurniture })
  return JSON.parse(JSON.stringify(getState()))
}

function runSim(state, rays = 1024, seconds = 3) {
  const scene = buildAcousticScene(state)
  const air = airOf(state.room)
  const airDb = BANDS.map((f) => air.alphaAt(f))
  const S = [state.source.x, state.source.y, state.source.z]
  const L = [state.listener.x, state.listener.y, state.listener.z]
  return {
    scene, air,
    sim: simulate(scene, S, L, air.c, airDb, { rays, irSeconds: seconds, seed: 7, sampleRays: 0 }),
  }
}

/* ------------------------------------------------------------------ */
/*  тесты                                                              */
/* ------------------------------------------------------------------ */

/** Спатиализатор: три полосы на ухо, отсутствие NaN. */
function testSpatializer() {
  const Proc = loadProcessor('spatializer.js')
  const p = new Proc()
  const io = makeIO(1, [2, 1])
  p.port.onmessage({
    data: {
      type: 'taps',
      taps: [
        { dl: 0.0161, dr: 0.0159, gl: [0.14, 0.10, 0.04], gr: [0.16, 0.15, 0.13], notch: 7466, notchDb: -13 },
        { dl: 0.0326, dr: 0.0324, gl: [0.07, 0.05, 0.02], gr: [0.08, 0.06, 0.03], notch: 0, notchDb: 0 },
      ],
      send: 0.3,
      doppler: true,
    },
  })
  const blocks = Math.floor((2 * FS) / BLOCK)
  const outL = [], outR = []
  for (let b = 0; b < blocks; b++) {
    const inp = io.inputs[0][0]
    for (let i = 0; i < BLOCK; i++) inp[i] = Math.random() * 2 - 1
    p.process(io.inputs, io.outputs, {})
    outL.push(Float32Array.from(io.outputs[0][0]))
    outR.push(Float32Array.from(io.outputs[0][1]))
  }
  const L = stats(outL.slice(-100))
  const R = stats(outR.slice(-100))
  return { test: 'spatializer', L, R, ok: L.nan === 0 && R.nan === 0 && R.rms > L.rms && L.rms > 0 }
}

/** FDN не должен расходиться. */
function testReverbStability(seconds = 8) {
  const Proc = loadProcessor('reverb.js')
  const p = new Proc()
  const io = makeIO(1, [2])
  p.port.onmessage({
    data: { type: 'params', delays: [520, 630, 764, 899, 1055, 1190, 1356, 1522], rt60: 1.31, damp: 0.51, predelay: 260, wet: 1 },
  })
  const blocks = Math.floor((seconds * FS) / BLOCK)
  let firstBad = -1
  for (let b = 0; b < blocks; b++) {
    const inp = io.inputs[0][0]
    for (let i = 0; i < BLOCK; i++) inp[i] = b < FS / BLOCK ? (Math.random() * 2 - 1) * 0.05 : 0
    p.process(io.inputs, io.outputs, {})
    for (const ch of io.outputs[0]) for (const v of ch) if (!Number.isFinite(v) && firstBad < 0) firstBad = b
  }
  return { test: 'fdn', firstBadBlock: firstBad, ok: firstBad < 0 }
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
  const ok =
    Math.abs(dry20.c - 343.2) < 0.5 &&
    Math.abs(dry20.rho - 1.204) < 0.005 &&
    wet20.c > dry20.c && cold.c < dry20.c &&
    mountain.rho < dry20.rho * 0.8 &&
    wet20.a1k < wet20.a4k && wet20.a4k < wet20.a8k &&
    Math.abs(wet20.a1k - 5.0) < 1.5 && Math.abs(wet20.a4k - 29) < 6
  return { test: 'air', dry20, wet20, cold, mountain, ok }
}

/** Реальное время прихода звука через настоящий спатиализатор. */
function testPropagation(distance = 36, temp = 20) {
  const Proc = loadProcessor('spatializer.js')
  const p = new Proc()
  const io = makeIO(1, [2, 1])

  const state = JSON.parse(JSON.stringify(DEFAULT_STATE))
  state.objects = []
  state.room = { ...state.room, width: 40, depth: 60, height: 14, temperature: temp }
  state.source = { ...state.source, x: 0, y: 1.6, z: -distance / 2 }
  state.listener = { ...state.listener, x: 0, y: 1.6, z: distance / 2, yaw: 0 }
  const air = airOf(state.room)
  const scene = buildAcousticScene(state)
  const direct = computeDirect(state, scene, air)
  const taps = binauralTaps([direct], state, air)

  p.port.onmessage({
    data: {
      type: 'taps',
      taps: taps.map((t) => ({ dl: t.dl, dr: t.dr, gl: t.gl, gr: t.gr, notch: 0, notchDb: 0 })),
      send: 0, doppler: true,
    },
  })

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
  const thr = (1 / distance) * 0.01
  for (let i = 0; i < out.length; i++) if (Math.abs(out[i]) > thr) { onset = i; break }

  const expectedMs = (direct.delay + state.listener.headSize / air.c) * 1000
  const measuredMs = onset < 0 ? null : (onset / FS) * 1000
  return {
    test: 'propagation', distance, temp,
    c: +air.c.toFixed(1),
    expectedMs: +expectedMs.toFixed(2),
    measuredMs: measuredMs === null ? null : +measuredMs.toFixed(2),
    ok: measuredMs !== null && Math.abs(measuredMs - expectedMs) < 1.0,
  }
}

/** Симуляция помещения: RT60 по полосам против формулы Сэбина. */
function testRoomAcoustics(preset, furnished = true, rays = 1024) {
  const state = sceneState(preset, furnished)
  const { sim } = runSim(state, rays, 3)
  const bands = [0, 2, 4, 6]
  const simRt = bands.map((i) => +sim.rt60[i].toFixed(2))
  const sabine = bands.map((i) => +sabineRT60(state.room, i, state.objects).toFixed(2))
  const ratio = simRt[1] / Math.max(0.01, sabine[1])
  return {
    test: 'room', preset, furnished,
    objects: state.objects.length,
    simRt60: simRt, sabineRt60: sabine,
    ratio: +ratio.toFixed(2),
    avgBounces: sim.stats.avgBounces,
    ms: sim.stats.ms,
    deposits: sim.stats.deposits,
    ok: ratio > 0.4 && ratio < 2.5 && sim.stats.avgBounces > 15,
  }
}

/** Мебель должна укорачивать хвост. */
function testFurnitureEffect() {
  const empty = testRoomAcoustics('gaming', false, 512)
  const full = testRoomAcoustics('gaming', true, 512)
  return {
    test: 'furniture',
    emptyRt60: empty.simRt60, furnishedRt60: full.simRt60,
    objects: full.objects,
    ok: full.simRt60[1] < empty.simRt60[1] * 0.9,
  }
}

/** Преграда: сквозь стену звук почти не идёт, низ обходит её лучше верха. */
function testOcclusion() {
  const state = JSON.parse(JSON.stringify(DEFAULT_STATE))
  state.room = { ...state.room, width: 10, depth: 10, height: 4 }
  state.objects = [{
    id: 'wall', type: 'box', name: 'Стена', visible: true,
    pos: { x: 0, y: 2, z: 0 }, rot: { x: 0, y: 0, z: 0 },
    size: { x: 8, y: 4, z: 0.2 }, color: '#888', material: 'concrete', opacity: 1,
  }]
  const air = airOf(state.room)
  const scene = buildAcousticScene(state)
  const blocked = directOcclusion(scene, [0, 1.6, -3], [0, 1.6, 3], air.c)
  const dbAt = (i) => +(-20 * Math.log10(Math.max(1e-9, blocked.gain[i]))).toFixed(1)

  state.objects[0].size = { x: 0.6, y: 0.6, z: 0.6 }
  const smallScene = buildAcousticScene(state)
  const small = directOcclusion(smallScene, [0, 1.6, -3], [0, 1.6, 3], air.c)
  const smallDb = +(-20 * Math.log10(Math.max(1e-9, small.gain[3]))).toFixed(1)

  const wallDb = { b125: dbAt(0), b500: dbAt(2), b2k: dbAt(4), b8k: dbAt(6) }
  return {
    test: 'occlusion',
    wallDb, smallObjectDb1k: smallDb,
    detours: blocked.detours,
    maekawa1m1k: +maekawa(1, 1000, 343).toFixed(1),
    ok: wallDb.b125 > 3 && wallDb.b8k > wallDb.b125 && wallDb.b8k > 15 && smallDb < wallDb.b2k,
  }
}

/** Импульсная характеристика: длина, отсутствие NaN, RT60 близко к симуляции. */
function testIR(preset = 'gaming') {
  const state = sceneState(preset, true)
  const { sim } = runSim(state, 1024, 3)
  const ir = buildIR(sim, {
    sampleRate: FS, headSize: state.listener.headSize, c: airOf(state.room).c,
    scale: 2 / 0.5, yaw: state.listener.yaw, pitch: 0, maxSeconds: 3, seed: 3,
  })
  let nan = 0
  for (let i = 0; i < ir.left.length; i++) if (!Number.isFinite(ir.left[i]) || !Number.isFinite(ir.right[i])) nan++
  const measured = measureRT60(ir.left, FS)
  const expected = sim.rt60[2]
  return {
    test: 'ir', preset,
    seconds: +ir.seconds.toFixed(2),
    peak: +ir.peak.toFixed(4),
    nan,
    rt60Sim: +expected.toFixed(2),
    rt60Ir: measured ? +measured.toFixed(2) : null,
    ok: nan === 0 && ir.peak > 1e-5 && measured !== null && Math.abs(measured - expected) / expected < 0.5,
  }
}

/** Ранние отражения: порядок 2 даёт больше путей, все значения конечны. */
function testEarlyReflections() {
  const state = sceneState('gaming', true)
  const air = airOf(state.room)
  const scene = buildAcousticScene(state)
  const direct = computeDirect(state, scene, air)
  const p1 = computeImagePaths(state, scene, air, 1)
  const p2 = computeImagePaths(state, scene, air, 2)
  const taps = binauralTaps([direct, ...p2], state, air)
  const finite = taps.every((t) =>
    Number.isFinite(t.dl) && Number.isFinite(t.dr) &&
    t.gl.every(Number.isFinite) && t.gr.every(Number.isFinite))
  return {
    test: 'early',
    order1: p1.length, order2: p2.length, taps: taps.length,
    directBands: Array.from(direct.bands).map((v) => +v.toFixed(3)),
    ok: finite && p2.length > p1.length && taps.length > 5,
  }
}

/**
 * Калибровка диффузного поля: энергия, собранная симуляцией, против классической
 * формулы p²_rev = 16π/A. Это якорь абсолютного уровня реверберации.
 */
function testFieldCalibration(width, depth, height, mat, dist) {
  const state = JSON.parse(JSON.stringify(DEFAULT_STATE))
  state.objects = []
  state.room = { ...state.room, width, depth, height, walls: mat, floor: mat, ceiling: mat }
  state.listener = { ...state.listener, x: 0, y: 1.6, z: 0 }
  state.source = { ...state.source, x: 0, y: 1.6, z: -dist }
  const air = airOf(state.room)
  const scene = buildAcousticScene(state)
  const sim = simulate(scene, [0, 1.6, -dist], [0, 1.6, 0], air.c,
    BANDS.map((f) => air.alphaAt(f)), { rays: 2048, irSeconds: 4, seed: 3, sampleRays: 0, minOrder: 1 })

  const band = 2
  let sumE = 0
  for (let i = 0; i < sim.bins; i++) sumE += sim.energy[band * sim.bins + i]
  const scale = 2 / 0.5
  const simRev = sumE * scale * scale

  const s = roomSurfaces(state.room)
  const alpha = MATERIALS[mat].absorption[band]
  const A = (s.walls + s.floor + s.ceiling) * alpha
  const theory = 16 * Math.PI / A
  const diffDb = 10 * Math.log10(simRev / theory)
  return {
    test: 'field', room: width + 'x' + depth + 'x' + height + ' ' + mat, dist,
    simRev: +simRev.toFixed(2), theory: +theory.toFixed(2),
    diffDb: +diffDb.toFixed(1),
    ok: Math.abs(diffDb) < 3,
  }
}

/** Межушные признаки прямого звука против измеренных HRTF. */
function testBinauralCues() {
  const rows = []
  for (const az of [0, 30, 60, 90]) {
    const state = JSON.parse(JSON.stringify(DEFAULT_STATE))
    state.objects = []
    state.room = { ...state.room, width: 14, depth: 14, height: 5 }
    state.listener = { ...state.listener, x: 0, y: 1.6, z: 0, yaw: 0, pitch: 0 }
    const a = az * Math.PI / 180
    state.source = { ...state.source, x: Math.sin(a) * 2, y: 1.6, z: -Math.cos(a) * 2 }
    const air = airOf(state.room)
    const scene = buildAcousticScene(state)
    const t = binauralTaps([computeDirect(state, scene, air)], state, air)[0]
    const itdMs = (t.dl - t.dr) * 1000
    const expected = (state.listener.headSize / air.c) *
      (Math.min(Math.PI / 2, a) + Math.sin(Math.min(Math.PI / 2, a))) * 1000
    const ildLow = 20 * Math.log10(t.gr[0] / t.gl[0])
    const ildMid = 20 * Math.log10(t.gr[1] / t.gl[1])
    const ildHigh = 20 * Math.log10(t.gr[2] / t.gl[2])
    rows.push({
      az,
      itdMs: +itdMs.toFixed(3), expectedMs: +expected.toFixed(3),
      ildLow: +ildLow.toFixed(1), ildMid: +ildMid.toFixed(1), ildHigh: +ildHigh.toFixed(1),
    })
  }
  const at90 = rows[3]
  const ok =
    Math.abs(at90.itdMs - at90.expectedMs) < 0.02 &&
    at90.ildHigh > at90.ildMid && at90.ildMid > at90.ildLow &&
    at90.ildHigh > 12 && at90.ildLow < 4 &&
    rows[0].itdMs === 0
  return { test: 'binaural', rows, ok }
}

/**
 * Уровень: прямой звук через проём и через закрытую дверь.
 * Закрытая дверь должна глушить заметно сильнее, а верх — сильнее низа.
 */
function testLevelDoor() {
  applyLevel('twoRooms')
  const measure = () => {
    const state = getState()
    const air = airOf(state.room)
    const scene = buildAcousticScene(state)
    const direct = computeDirect(state, scene, air)
    const free = 1 / direct.dist
    return [0, 2, 4, 6].map((i) => +(20 * Math.log10(direct.bands[i] / free)).toFixed(1))
  }
  setDoorOpen(true)
  const open = measure()
  setDoorOpen(false)
  const closed = measure()
  setDoorOpen(true)

  const state = getState()
  const air = airOf(state.room)
  const scene = buildAcousticScene(state)
  const sim = simulate(scene,
    [state.source.x, state.source.y, state.source.z],
    [state.listener.x, state.listener.y, state.listener.z],
    air.c, BANDS.map((f) => air.alphaAt(f)),
    { rays: 512, irSeconds: 2, seed: 3, sampleRays: 0, minOrder: 1 })

  const ok =
    open[0] > closed[0] + 5 &&            // закрытая дверь глушит сильнее
    open[3] > closed[3] + 10 &&           // на верху разница ещё больше
    open[0] > open[3] + 8 &&              // через проём низ проходит лучше верха
    closed[0] > closed[3] &&
    sim.stats.avgBounces > 20
  return {
    test: 'level:дверь',
    openDb: open, closedDb: closed,
    avgBounces: sim.stats.avgBounces, ms: sim.stats.ms,
    ok,
  }
}

/** Уровень: за поворотом коридора звук приходит дифракцией, а не сквозь стену. */
function testLevelCorner() {
  applyLevel('corner')
  const state = getState()
  const air = airOf(state.room)
  const scene = buildAcousticScene(state)

  const at = (x, z) => {
    state.listener.x = x
    state.listener.z = z
    const direct = computeDirect(state, scene, air)
    const free = 1 / direct.dist
    return [0, 2, 4, 6].map((i) => +(20 * Math.log10(direct.bands[i] / free)).toFixed(1))
  }
  const behind = at(5.5, -0.9)
  const visible = at(0.3, -3.5)
  applyLevel(null)

  const ok =
    behind[0] > -12 && behind[0] < -2 &&      // низ огибает угол
    behind[3] < behind[0] - 5 &&              // верх теряется сильнее
    visible[0] > -1                            // по прямой — без потерь
  return { test: 'level:поворот', behindDb: behind, visibleDb: visible, ok }
}

/** Сетка уровня: пересечения и BVH согласованы с перебором в лоб. */
function testMeshIntersections() {
  applyLevel('twoRooms')
  const scene = buildAcousticScene(getState())
  applyLevel(null)
  const mesh = scene.mesh
  const hit = { t: 0, nx: 0, ny: 0, nz: 0, surf: null, kind: '', id: 0 }
  let checked = 0
  let mismatches = 0
  let rnd = 12345
  const rand = () => ((rnd = (rnd * 1664525 + 1013904223) >>> 0) / 4294967296)

  for (let i = 0; i < 400; i++) {
    const o = [(rand() - 0.5) * 4, 0.3 + rand() * 2, (rand() - 0.5) * 6]
    let d = [rand() * 2 - 1, rand() * 2 - 1, rand() * 2 - 1]
    const l = Math.hypot(d[0], d[1], d[2]) || 1
    d = d.map((v) => v / l)

    const t = intersectMesh(mesh, o[0], o[1], o[2], d[0], d[1], d[2], 1e9, hit)
    // перебор всех треугольников
    let brute = Infinity
    for (let tri = 0; tri < mesh.count; tri++) {
      const bt = bruteTriangle(mesh.tris, tri * 9, o, d)
      if (bt > 1e-4 && bt < brute) brute = bt
    }
    checked++
    if (Math.abs((t < 0 ? Infinity : t) - brute) > 1e-3) mismatches++
  }
  return { test: 'mesh', checked, mismatches, triangles: mesh.count, ok: mismatches === 0 }
}

function bruteTriangle(tris, o, orig, dir) {
  const ax = tris[o], ay = tris[o + 1], az = tris[o + 2]
  const e1 = [tris[o + 3] - ax, tris[o + 4] - ay, tris[o + 5] - az]
  const e2 = [tris[o + 6] - ax, tris[o + 7] - ay, tris[o + 8] - az]
  const p = [
    dir[1] * e2[2] - dir[2] * e2[1],
    dir[2] * e2[0] - dir[0] * e2[2],
    dir[0] * e2[1] - dir[1] * e2[0],
  ]
  const det = e1[0] * p[0] + e1[1] * p[1] + e1[2] * p[2]
  if (Math.abs(det) < 1e-9) return -1
  const inv = 1 / det
  const tv = [orig[0] - ax, orig[1] - ay, orig[2] - az]
  const u = (tv[0] * p[0] + tv[1] * p[1] + tv[2] * p[2]) * inv
  if (u < -1e-6 || u > 1 + 1e-6) return -1
  const q = [
    tv[1] * e1[2] - tv[2] * e1[1],
    tv[2] * e1[0] - tv[0] * e1[2],
    tv[0] * e1[1] - tv[1] * e1[0],
  ]
  const v = (dir[0] * q[0] + dir[1] * q[1] + dir[2] * q[2]) * inv
  if (v < -1e-6 || u + v > 1 + 1e-6) return -1
  return (e2[0] * q[0] + e2[1] * q[1] + e2[2] * q[2]) * inv
}

/* ------------------------------------------------------------------ */

const results = [
  testBinauralCues(),
  testMeshIntersections(),
  testLevelDoor(),
  testLevelCorner(),
  testFieldCalibration(6, 8, 3, 'plaster', 2),
  testFieldCalibration(6, 8, 3, 'carpet', 2),
  testFieldCalibration(12, 16, 6, 'plaster', 4),
  testAir(),
  testSpatializer(),
  testReverbStability(),
  testPropagation(36, 20),
  testPropagation(36, -20),
  testPropagation(4, 20),
  testEarlyReflections(),
  testOcclusion(),
  testRoomAcoustics('gaming', true),
  testRoomAcoustics('bathroom', true),
  testRoomAcoustics('cathedral', true),
  testFurnitureEffect(),
  testIR('gaming'),
  testIR('bathroom'),
]

console.log(JSON.stringify(results, null, 2))
const failed = results.filter((r) => r.ok === false)
if (failed.length) {
  console.error('ПРОВАЛ: ' + failed.map((r) => r.test + (r.preset ? ':' + r.preset : '')).join(', '))
  process.exit(1)
}
console.log('ФИЗИКА И DSP: ок (' + results.length + ' проверок)')
