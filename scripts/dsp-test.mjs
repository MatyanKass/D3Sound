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
import { buildAcousticScene, intersectObject } from '../src/audio/geometry.js'
import { toListenerFrame } from '../src/audio/head.js'
import { simulate } from '../src/audio/simulation.js'
import { buildIR, measureRT60 } from '../src/audio/ir.js'
import { computeDirect, computeImagePaths, binauralTaps } from '../src/audio/physics.js'
import * as physics from '../src/audio/physics.js'
import { intersectMesh, buildMesh, meshCrossings } from '../src/audio/mesh.js'
import { intersectSceneFast, makeHit } from '../src/audio/geometry.js'
import { directOcclusion, maekawa } from '../src/audio/occlusion.js'
import { runSimJob, isStaleSimResult } from '../src/audio/sim-job.js'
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
    // Вудворт по латеральному углу asin(|sin az|) — формула, независимая от кода
    const lat = Math.asin(Math.abs(Math.sin(a)))
    const expected = (state.listener.headSize / air.c) * (lat + Math.sin(lat)) * 1000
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
/*  регрессии аудита 2026-11-21                                        */
/* ------------------------------------------------------------------ */

/** Прямой звук с заданного азимута/высоты (азимут: 0 — перед, + вправо). */
function directTapAt(azDeg, elDeg = 0, tweak) {
  const state = JSON.parse(JSON.stringify(DEFAULT_STATE))
  state.objects = []
  state.room = { ...state.room, width: 14, depth: 14, height: 6 }
  state.listener = { ...state.listener, x: 0, y: 2, z: 0, yaw: 0, pitch: 0 }
  const a = azDeg * Math.PI / 180, e = elDeg * Math.PI / 180
  state.source = {
    ...state.source,
    x: Math.sin(a) * Math.cos(e) * 2, y: 2 + Math.sin(e) * 2, z: -Math.cos(a) * Math.cos(e) * 2,
  }
  if (tweak) tweak(state)
  const air = airOf(state.room)
  const scene = buildAcousticScene(state)
  const direct = computeDirect(state, scene, air)
  return { tap: binauralTaps([direct], state, air)[0], direct, state, air }
}

/**
 * JS-B1: ITD по латеральному углу. Источник сзади зеркален переднему
 * (150° ≡ 30°), строго сзади ITD = 0, знак не скачет у оси.
 */
function testItdRear() {
  const itd = (az, el = 0) => (directTapAt(az, el).tap.dl - directTapAt(az, el).tap.dr) * 1000
  const rows = [0, 30, 90, 150, 170, 180, -150].map((az) => ({ az, itdMs: +itd(az).toFixed(4) }))
  const at = (az) => rows.find((r) => r.az === az).itdMs
  const elev = itd(90, 60)                       // латеральный угол asin(cos60°) = 30°
  // и в синтезе ИХ: бин почти строго сзади должен давать почти нулевой ITD
  const bins = 4
  const energy = new Float64Array(7 * bins)
  for (let b = 0; b < 7; b++) energy[b * bins + 1] = 1e-3
  const dir = [0.05, 0, 1]
  const l = Math.hypot(...dir)
  const sim = {
    energy, bins, binSec: 0.004,
    dirX: Float64Array.from([0, dir[0], 0, 0]), dirY: new Float64Array(bins), dirZ: Float64Array.from([0, dir[2], 0, 0]),
    binEnergy: Float64Array.from([0, l, 0, 0]),
  }
  const ir = buildIR(sim, { sampleRate: FS, headSize: 0.0875, c: 343, yaw: 0, pitch: 0, maxSeconds: 0.05, seed: 1, scale: 4 })
  let bestLag = 0, best = -Infinity
  for (let lag = -40; lag <= 40; lag++) {
    let s = 0
    for (let i = 60; i < ir.left.length - 60; i++) s += ir.left[i] * ir.right[i + lag]
    if (s > best) { best = s; bestLag = lag }
  }
  const ok =
    Math.abs(at(150) - at(30)) < 0.005 &&
    Math.abs(at(180)) < 0.005 &&
    at(170) > 0 && at(170) < at(30) &&
    Math.abs(at(-150) + at(150)) < 0.005 &&
    Math.abs(elev - at(30)) < 0.005 &&
    Math.abs(bestLag) <= 4
  return { test: 'itd:rear', rows, elev60az90Ms: +elev.toFixed(4), irRearLagSamples: bestLag, ok }
}

/**
 * JS-B4: зеркальные источники коробки. Порядок 2 = 18 уникальных образов
 * (12 «угловых» + 6 осевых), без дублей; все точки отражения — на стенах.
 */
function testImageSources() {
  const state = JSON.parse(JSON.stringify(DEFAULT_STATE))
  state.objects = []
  const air = airOf(state.room)
  const scene = buildAcousticScene(state)
  const L = [state.listener.x, state.listener.y, state.listener.z]
  const S = [state.source.x, state.source.y, state.source.z]
  const p1 = computeImagePaths(state, scene, air, 1)
  const all = computeImagePaths(state, scene, air, 2)
  const p2 = all.filter((p) => p.order === 2)
  const key = (p) => p.dir.map((v, i) => (L[i] + v * p.dist).toFixed(5)).join(',')
  const unique = new Set(p2.map(key)).size
  const hw = state.room.width / 2
  const westEast = [2 * hw - (-2 * hw - S[0]), S[1], S[2]]
  const dWE = Math.hypot(westEast[0] - L[0], westEast[1] - L[1], westEast[2] - L[2])
  const axial = p2.some((p) => Math.abs(p.dist - dWE) < 1e-6)
  const r = state.room, tol = 1e-6
  const inside = (h) => h && Math.abs(h[0]) <= r.width / 2 + tol && Math.abs(h[2]) <= r.depth / 2 + tol &&
    h[1] >= -tol && h[1] <= r.height + tol
  const pointsOk = all.every((p) => inside(p.hit) && (!p.points || p.points.every(inside)))
  return {
    test: 'early:images', order1: p1.length, order2: p2.length, unique, axialWestEast: axial, pointsOk,
    ok: p1.length === 6 && p2.length === 18 && unique === 18 && axial && pointsOk,
  }
}

/** Коробка-стена из треугольников (наружные нормали, как в level.js). */
function boxTris(out, x0, y0, z0, x1, y1, z1) {
  const p = [[x0, y0, z0], [x1, y0, z0], [x1, y1, z0], [x0, y1, z0], [x0, y0, z1], [x1, y0, z1], [x1, y1, z1], [x0, y1, z1]]
  const q = (a, b, c, d) => out.push(...p[a], ...p[b], ...p[c], ...p[a], ...p[c], ...p[d])
  q(0, 3, 2, 1); q(4, 5, 6, 7); q(0, 4, 7, 3); q(1, 2, 6, 5); q(0, 1, 5, 4); q(3, 7, 6, 2)
}

/**
 * JS-B6: две разные стены одного материала глушат дважды; одна стена,
 * собранная из двух примыкающих тел, — один раз.
 */
function testMeshTwoWalls() {
  const brick = { key: 'brick', transmission: [40, 40, 40, 40, 40, 40, 40] }
  const two = []
  boxTris(two, -5, 0, 1, 5, 3, 1.12)
  boxTris(two, -5, 0, 3, 5, 3, 3.12)
  const m2 = buildMesh(new Float32Array(two), new Int32Array(two.length / 9).fill(0), [brick])
  const crossedTwo = meshCrossings(m2, 0, 1.5, 0, 0, 0, 1, 5, []).length

  const seam = []
  boxTris(seam, -5, 0, 1, 0, 3, 1.12)
  boxTris(seam, 0, 0, 1, 5, 3, 1.12)
  const ms = buildMesh(new Float32Array(seam), new Int32Array(seam.length / 9).fill(0), [brick])
  const o = [-0.05, 1.5, 0], e = [0.05, 1.5, 2.12]
  const d = e.map((v, i) => v - o[i]); const len = Math.hypot(...d)
  const crossedSeam = meshCrossings(ms, ...o, ...d.map((v) => v / len), len, []).length
  return { test: 'mesh:walls', twoWalls: crossedTwo, seamWall: crossedSeam, ok: crossedTwo === 2 && crossedSeam === 1 }
}

/** JS-B5: на уровне луч в окно попадает в стекло (объект), а не «улетает». */
function testLevelWindow() {
  applyLevel('twoRooms')
  const scene = buildAcousticScene(getState())
  applyLevel(null)
  const hit = makeHit()
  const glass = intersectSceneFast(scene, 0, 1.55, 2, 0, 0, 1, hit)
  const kind = glass ? hit.kind : null
  const below = intersectSceneFast(scene, 0, 0.5, 2, 0, 0, 1, makeHit())
  return { test: 'level:окно', windowHit: glass, kind, belowHit: below, ok: glass && kind === 'object' && below }
}

/* --- спатиализатор: идентичность путей, скачки задержки, снятие отводов --- */

function spatRig() {
  const Proc = loadProcessor('spatializer.js')
  const p = new Proc()
  const send = (taps, doppler = true) => p.port.onmessage({ data: { type: 'taps', taps, send: 0, doppler } })
  return { p, send }
}

const tap = (id, delay, g, extra = {}) => ({ id, dl: delay, dr: delay, gl: [g, g, g], gr: [g, g, g], notch: 0, notchDb: 0, ...extra })

/**
 * Прогон по одному отсчёту: возвращает максимальный сдвиг головки чтения
 * за отсчёт (|Δзадержки|) по всем слышимым слотам. 1.0 = головка стоит,
 * > 1 — звук идёт задом наперёд. Мгновенная перестановка головки
 * в начале кроссфейда (новая головка стартует с нулевым весом) не считается.
 */
function traceHeads(p, samples, input = () => Math.random() * 2 - 1, onSample) {
  const io = { inputs: [[new Float32Array(1)]], outputs: [[new Float32Array(1), new Float32Array(1)], [new Float32Array(1)]] }
  const slots = () => p.slots || p.taps
  const gainOf = (s) => s.gl0 + s.gl1 + s.gl2 + s.gr0 + s.gr1 + s.gr2
  let prev = slots().map((s) => ({ dl: s.dl, dr: s.dr, xf: !!s.xfOn, g: gainOf(s) }))
  let maxStep = 0
  for (let n = 0; n < samples; n++) {
    io.inputs[0][0][0] = input(n)
    p.process(io.inputs, io.outputs, {})
    if (onSample) onSample(n, io.outputs[0][0][0], io.outputs[0][1][0])
    const cur = slots().map((s) => ({ dl: s.dl, dr: s.dr, xf: !!s.xfOn, g: gainOf(s) }))
    for (let k = 0; k < cur.length; k++) {
      const a = prev[k], b = cur[k]
      if (!a || a.g < 1e-6) continue
      if (b.xf && !a.xf) continue
      maxStep = Math.max(maxStep, Math.abs(b.dl - a.dl), Math.abs(b.dr - a.dr))
    }
    prev = cur
  }
  return maxStep
}

/**
 * JS-B2: (а) скачок задержки 5 → 25 мс не даёт реверса; (б) снятый отвод
 * затухает, а не обрывается; (в) путь держит свой слот, когда соседний пропал.
 */
function testSpatializerPaths() {
  // (в) + (а)
  const { p, send } = spatRig()
  send([tap('direct', 0.005, 0.5, { direct: true }), tap('x', 0.010, 0.3), tap('y', 0.030, 0.3)])
  traceHeads(p, FS * 0.1)
  send([tap('direct', 0.005, 0.5, { direct: true }), tap('y', 0.030, 0.3)])
  const stepReassign = traceHeads(p, FS * 0.1)
  send([tap('direct', 0.025, 0.5, { direct: true }), tap('y', 0.010, 0.3)])
  const stepJump = traceHeads(p, FS * 0.3)
  const slots = p.slots || p.taps
  const settled = slots.filter((s) => s.active && (s.tgl0 > 0 || s.tgr0 > 0)).map((s) => +(s.dl / FS * 1000).toFixed(3)).sort((a, b) => a - b)

  // (б) снятие отвода: [a (тихий), b] → [a]
  const r2 = spatRig()
  r2.send([tap('a', 0.005, 0), tap('b', 0.010, 1)])
  traceHeads(r2.p, FS * 0.2)
  r2.send([tap('a', 0.005, 0)])
  let eFirst = 0, eTail = 0
  traceHeads(r2.p, FS * 0.15, undefined, (n, l) => {
    if (n < 64) eFirst += l * l
    if (n > FS * 0.1) eTail += l * l
  })
  const ok =
    stepReassign < 0.5 && stepJump < 0.5 &&
    settled.length === 2 && Math.abs(settled[0] - 10) < 0.05 && Math.abs(settled[1] - 25) < 0.05 &&
    eFirst > 64 * 0.2 * (1 / 3) && eTail < 1e-6
  return {
    test: 'spatializer:paths',
    maxHeadStepReassign: +stepReassign.toFixed(3), maxHeadStepJump: +stepJump.toFixed(3),
    settledMs: settled, removedTapFirst64Energy: +eFirst.toFixed(3), removedTapTailEnergy: eTail,
    ok,
  }
}

/**
 * JS-B3 (DSP): «Доплер выкл» — головка не ползёт со скоростью источника
 * (тон не сдвигается), но задержка всё равно догоняет цель.
 * «Доплер вкл» — скорость головки равна скорости изменения задержки.
 */
function testSpatializerDopplerSwitch() {
  const rate = 0.02                     // 6.9 м/с
  const run = (doppler) => {
    const { p, send } = spatRig()
    const frame = Math.round(FS / 60)
    let maxStep = 0
    let t = 0
    let d0 = null, d1 = null
    for (let f = 0; f < 60; f++) {
      const delay = 0.010 + rate * t
      send([tap('direct', delay, 0.5, { direct: true })], doppler)
      maxStep = Math.max(maxStep, f > 5 ? traceHeads(p, frame) : (traceHeads(p, frame), 0))
      t += frame / FS
      const s = (p.slots || p.taps).find((x) => x.active)
      if (f === 20) d0 = s.dl
      if (f === 50) d1 = s.dl
    }
    const s = (p.slots || p.taps).find((x) => x.active)
    const lagMs = ((0.010 + rate * (t - frame / FS)) * FS - s.dl) / FS * 1000
    return { maxStep, avgRate: (d1 - d0) / (30 * frame), lagMs }
  }
  const on = run(true)
  const off = run(false)
  const ok =
    Math.abs(on.avgRate - rate) < rate * 0.1 &&
    off.maxStep < 0.005 && Math.abs(off.lagMs) < 1.5
  return {
    test: 'spatializer:doppler',
    on: { avgRate: +on.avgRate.toFixed(4) },
    off: { maxHeadStep: +off.maxStep.toFixed(4), lagMs: +off.lagMs.toFixed(3) },
    ok,
  }
}

/** JS-B3 (движок): «Доплер ×N» умножает скорость изменения задержки и при постоянной скорости. */
function testDopplerAmount() {
  if (typeof physics.createDopplerShaper !== 'function') {
    return { test: 'doppler:amount', error: 'createDopplerShaper не экспортирован', ok: false }
  }
  const rate = 10 / 343
  const dt = 1 / 60
  const run = (amount, frames = 30, jumpAt = -1) => {
    const shaper = physics.createDopplerShaper()
    const out = []
    let mid = 0.02
    for (let f = 0; f < frames; f++) {
      mid += rate * dt
      if (f === jumpAt) mid += 0.1
      const taps = [{ id: 'direct', dl: mid, dr: mid - 0.0003, order: 0 }]
      shaper.apply(taps, { doppler: true, dopplerAmount: amount }, dt)
      out.push(taps[0])
    }
    return out
  }
  const rateOf = (o, a, b) => ((o[b].dl - o[a].dl) / ((b - a) * dt))
  const x1 = run(1), x3 = run(3), x0 = run(0)
  const r1 = rateOf(x1, 2, 14), r3 = rateOf(x3, 2, 14), r0 = rateOf(x0, 2, 14)
  const itdKept = x3.every((t) => Math.abs((t.dl - t.dr) - 0.0003) < 1e-9)
  const j = run(3, 30, 20)
  const jumpRendered = j[20].dl - j[19].dl
  const ok =
    Math.abs(r1 - rate) < 1e-6 &&
    r3 > rate * 2.5 && r3 < rate * 3.05 &&
    Math.abs(r0) < rate * 0.2 &&
    itdKept &&
    Math.abs(jumpRendered - (0.1 + rate * dt)) < 0.01
  return {
    test: 'doppler:amount', trueRate: +rate.toFixed(4),
    rendered: { x0: +r0.toFixed(4), x1: +r1.toFixed(4), x3: +r3.toFixed(4) },
    teleportJump: +jumpRendered.toFixed(4), itdKept, ok,
  }
}

/** JS-B9: «Воздух», «Направленность/поворот» и «Уровень отраж.» слышны. */
// JS-B10: воркер и запасной путь дают один и тот же ответ (с energy),
// бюджет учитывает и синтез ИХ, устаревший результат отбрасывается
function testSimJob() {
  const state = sceneState('gaming', true)
  const air = airOf(state.room)
  const scene = buildAcousticScene(state)
  const msg = runSimJob({
    id: 5, scene,
    S: [state.source.x, state.source.y, state.source.z],
    L: [state.listener.x, state.listener.y, state.listener.z],
    c: air.c, airDb: BANDS.map((f) => air.alphaAt(f)),
    sim: { rays: 256, irSeconds: 1, seed: 7, sampleRays: 0, receiver: 0.5 },
    ir: { sampleRate: FS, headSize: state.listener.headSize, c: air.c, yaw: 0, pitch: 0, maxSeconds: 1, seed: 3 },
    wantSamples: false,
  })
  const energyOk = msg.type === 'ir' && msg.id === 5 && Number.isFinite(msg.energy) && msg.energy > 0
  const budgetOk = msg.stats.totalMs >= msg.stats.ms && msg.stats.irMs >= 0
  const staleOk = isStaleSimResult({ id: 4 }, 5) && !isStaleSimResult({ id: 5 }, 5)
  return { test: 'sim-job', energy: msg.energy, irMs: msg.stats.irMs, ok: energyOk && budgetOk && staleOk }
}

function testDeadControls() {
  const far = (tweak) => directTapAt(0, 0, (s) => {
    s.room = { ...s.room, width: 80, depth: 80 }
    s.source.z = -30
    s.audio.occlusion = false
    if (tweak) tweak(s)
  }).direct.bands
  const withAir = far()
  const noAir = far((s) => { s.audio.air = false })
  const airOn = withAir[6] / withAir[0]
  const airOff = noAir[6] / noAir[0]

  // источник перед слушателем; кардиоида смотрит на слушателя / от него
  const facing = (yaw, dir = 'cardioid') => directTapAt(0, 0, (s) => {
    s.source.directivity = dir
    s.source.yaw = yaw
  }).direct.bands
  // источник в (0, y, -2), слушатель в начале: к слушателю — это +Z, т. е. yaw = 180
  const toward = facing(180), away = facing(0), omni = facing(0, 'omni')
  const frontBack8k = 20 * Math.log10(toward[6] / away[6])
  const omniEq = Math.abs(omni[6] - facing(180, 'omni')[6]) < 1e-12

  const st = JSON.parse(JSON.stringify(DEFAULT_STATE))
  st.objects = []
  const air = airOf(st.room)
  const sc = buildAcousticScene(st)
  const base = computeImagePaths(st, sc, air, 1)
  st.audio.reflectionGain = 0.5
  const half = computeImagePaths(st, sc, air, 1)
  const reflRatio = half[0].bands[3] / base[0].bands[3]

  const ok =
    airOn < 0.9 && Math.abs(airOff - 1) < 1e-9 &&
    frontBack8k > 10 && Math.abs(toward[6] - omni[6]) < omni[6] * 0.05 && omniEq &&
    Math.abs(reflRatio - 0.5) < 1e-9
  return {
    test: 'controls',
    air8kOver125: { on: +airOn.toFixed(4), off: +airOff.toFixed(4) },
    cardioidFrontBack8kDb: +frontBack8k.toFixed(1),
    reflectionGainRatio: +reflRatio.toFixed(3),
    ok,
  }
}

/**
 * Голова повёрнута так же, как камера сцены (rotation YXZ): источник по
 * направлению взгляда — спереди, источник справа — громче и раньше в правом
 * ухе. И в отводах прямого звука, и в импульсной характеристике.
 */
function testHeadTurn() {
  const DEG = Math.PI / 180
  const rows = []
  let ok = true
  for (const [yaw, pitch] of [[0, 0], [90, 0], [-90, 0], [37, 0], [180, 0], [90, 30], [-140, -25]]) {
    const y = yaw * DEG, p = pitch * DEG
    // столбцы матрицы Ry(yaw)·Rx(pitch): право и взгляд камеры three.js
    const fwd = [-Math.sin(y) * Math.cos(p), Math.sin(p), -Math.cos(y) * Math.cos(p)]
    const right = [Math.cos(y), 0, -Math.sin(y)]
    const at = (dir) => directTapAt(0, 0, (s) => {
      Object.assign(s.listener, { yaw, pitch })
      Object.assign(s.source, { x: dir[0] * 2, y: 2 + dir[1] * 2, z: dir[2] * 2 })
    }).tap
    const front = at(fwd), side = at(right)
    const local = toListenerFrame(fwd, { yaw, pitch })
    // бин поля, пришедший справа: правый канал ИХ громче левого
    const bins = 4, energy = new Float64Array(7 * bins)
    for (let b = 0; b < 7; b++) energy[b * bins + 1] = 1e-3
    const only = (v) => Float64Array.from([0, v, 0, 0])
    const ir = buildIR({ energy, bins, binSec: 0.004, dirX: only(right[0]), dirY: only(right[1]), dirZ: only(right[2]), binEnergy: only(1) },
      { sampleRate: FS, headSize: 0.0875, c: 343, yaw, pitch, maxSeconds: 0.05, seed: 1, scale: 4 })
    const power = (x) => x.reduce((s, v) => s + v * v, 0)
    const row = {
      yaw, pitch, frontZ: +local[2].toFixed(3),
      frontItdUs: +((front.dl - front.dr) * 1e6).toFixed(1), sideItdUs: +((side.dl - side.dr) * 1e6).toFixed(1),
      sideHighDb: +(20 * Math.log10(side.gr[2] / side.gl[2])).toFixed(1), irDb: +(10 * Math.log10(power(ir.right) / power(ir.left))).toFixed(1),
    }
    rows.push(row)
    ok = ok && Math.abs(local[2] + 1) < 1e-9 && Math.abs(row.frontItdUs) < 1 &&
      row.sideItdUs > 500 && row.sideHighDb > 10 && row.irDb > 5
  }
  return { test: 'голова:поворот', rows, ok }
}

/** Расстояния со знаком до граней предмета в его осях (внутри < 0), ближняя — первой. */
function faceDistances(o, p) {
  const h = [o.size.x / 2, o.size.y / 2, o.size.z / 2]
  const d = o.type === 'sphere' ? [Math.hypot(...p) - h[0]]
    : o.type === 'cylinder' ? [Math.hypot(p[0], p[2]) - h[0], Math.abs(p[1]) - h[1]]
      : p.map((v, i) => Math.abs(v) - h[i])
  return d.sort((a, b) => b - a)
}

/**
 * Луч изнутри предмета: попадание лежит на поверхности, а нормаль смотрит
 * внутрь — шаг вдоль неё уводит от поверхности ровно на длину шага.
 */
function testInsideNormals() {
  let rnd = 777
  const rand = () => ((rnd = (rnd * 1664525 + 1013904223) >>> 0) / 4294967296)
  const unit = () => {
    const v = [rand() * 2 - 1, rand() * 2 - 1, rand() * 2 - 1]
    const l = Math.hypot(...v)
    return v.map((x) => x / l)
  }
  let worst = 0, checked = 0
  for (const type of ['box', 'sphere', 'cylinder']) {
    for (let i = 0; i < 200; i++) {
      const o = {
        id: 'a', type, material: 'brick', pos: { x: 0.3, y: 2, z: -0.4 },
        rot: { x: rand() * 360, y: rand() * 360, z: rand() * 360 }, size: { x: 1.2, y: 0.8, z: type === 'box' ? 2 : 1.2 },
      }
      const scene = buildAcousticScene({ ...DEFAULT_STATE, room: { ...DEFAULT_STATE.room, width: 20, depth: 20, height: 9 }, objects: [o] })
      const q = scene.objects[0]
      const toLocal = (v) => [0, 1, 2].map((k) => q.rot[0][k] * v[0] + q.rot[1][k] * v[1] + q.rot[2][k] * v[2])
      const from = unit().map((v, k) => q.center[k] + v * 0.3)
      const d = unit()
      const slow = intersectObject(q, from, d)
      const fast = makeHit()
      intersectSceneFast(scene, ...from, ...d, fast)
      for (const hit of [slow, { t: fast.t, normal: [fast.nx, fast.ny, fast.nz] }]) {
        const step = 1e-3
        const p = from.map((v, k) => v + d[k] * hit.t - q.center[k])
        const at = faceDistances(o, toLocal(p))
        if (at[1] > -3 * step) continue              // у ребра ближайшая грань не одна
        const inside = faceDistances(o, toLocal(p.map((v, k) => v + hit.normal[k] * step)))
        worst = Math.max(worst, Math.abs(at[0]), Math.abs(inside[0] + step))
        checked++
      }
    }
  }
  return { test: 'предмет:нормаль изнутри', checked, worst: +worst.toExponential(1), ok: worst < 1e-6 && checked > 1000 }
}

/* ------------------------------------------------------------------ */

const results = [
  testHeadTurn(),
  testInsideNormals(),
  testItdRear(),
  testImageSources(),
  testMeshTwoWalls(),
  testLevelWindow(),
  testSpatializerPaths(),
  testSpatializerDopplerSwitch(),
  testDopplerAmount(),
  testDeadControls(),
  testSimJob(),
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
