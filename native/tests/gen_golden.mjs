/**
 * Эталон для C-порта: прогоняет JS-движок и пишет числа в golden.h.
 * Запускать после осознанной смены физики: node native/tests/gen_golden.mjs
 */
import { readFileSync, writeFileSync } from 'node:fs'
import {
  DEFAULT_STATE, ROOM_PRESETS, AIR_PRESETS, applyRoomPreset, applyLevel, setDoorOpen, getState, airOf, buildLevel,
} from '../../src/state.js'
import { BANDS, MATERIALS } from '../../src/audio/materials.js'
import { buildAcousticScene, intersectSceneFast, makeHit } from '../../src/audio/geometry.js'
import { computeDirect, computeImagePaths, binauralTaps, toListenerFrame } from '../../src/audio/physics.js'
import { simulate } from '../../src/audio/simulation.js'
import { buildIR } from '../../src/audio/ir.js'

const FS = 48000
const BLOCK = 128
const SEEDS = 8
const clone = (o) => JSON.parse(JSON.stringify(o))
const out = ['/* Сгенерировано tests/gen_golden.mjs из JS-движка. Не править руками. */']
const num = (v) => (Number.isInteger(v) ? v + '.0' : String(+v.toPrecision(10)))
const arr = (a) => '{' + Array.from(a, num).join(',') + '}'
const matKeys = Object.keys(MATERIALS)
const mat = (k) => matKeys.indexOf(k)

function mulberry32(seed) {
  let a = seed >>> 0
  return () => {
    a |= 0; a = (a + 0x6d2b79f5) | 0
    let t = Math.imul(a ^ (a >>> 15), 1 | a)
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296
  }
}

/* ---------------- воздух ---------------- */
{
  const rows = Object.values(AIR_PRESETS).map((p) => {
    const air = airOf(p)
    return `{${arr([p.temperature, p.humidity, p.pressure])},${num(air.c)},${num(air.rho)},${arr(BANDS.map((f) => air.alphaAt(f)))}}`
  })
  out.push(`static const struct { double in[3], c, rho, alpha[7]; } g_air[] = {\n${rows.join(',\n')}\n};`)
}

/* ---------------- уровни ---------------- */
const levels = ['twoRooms', 'corner']
for (const id of levels) {
  const lv = buildLevel(id)
  out.push(`static const float g_tris_${id}[] = ${arr(lv.triangles)};`)
  out.push(`static const int g_mats_${id}[] = {${Array.from(lv.matIdx, (i) => mat(lv.materials[i])).join(',')}};`)
  out.push(`static const double g_portals_${id}[][5] = {${lv.portals.map((p) =>
    arr([...p.center, p.along === 'x' ? p.halfW : -p.halfW, p.halfH])).join(',')}};`)
}
out.push(`static const struct { const float *tris; const int *mats; int count; const double (*portals)[5]; int portal_count; } g_levels[] = {`
  + levels.map((id) => `{g_tris_${id}, g_mats_${id}, ${buildLevel(id).matIdx.length}, g_portals_${id}, ${buildLevel(id).portals.length}}`).join(', ') + '};')

/* ---------------- сцены ---------------- */
const shapes = { sphere: 1, cylinder: 2 }
const objects = []
const images = []
const tapsOut = []
const scenes = []

function addScene(name, state, level, { yaw = 0, pitch = 0 } = {}) {
  state = clone(state)
  state.listener.yaw = yaw
  state.listener.pitch = pitch
  // JS не проверяет предметы, если луч прошёл мимо сетки: окно-стекло для него — дыра.
  // В C это исправлено, поэтому в сверке окна нет ни там, ни там.
  if (level >= 0) state.objects = state.objects.filter((o) => o.name !== 'Окно')
  const r = state.room
  const air = airOf(r)
  const scene = buildAcousticScene(state)
  const first = objects.length
  for (const o of state.objects) {
    objects.push(`{${shapes[o.type] || 0},${mat(o.material)},${arr([o.pos.x, o.pos.y, o.pos.z, o.rot.x, o.rot.y, o.rot.z, o.size.x, o.size.y, o.size.z])}}`)
  }
  const S = [state.source.x, state.source.y, state.source.z]
  const L = [state.listener.x, state.listener.y, state.listener.z]
  const direct = computeDirect(state, scene, air)
  const paths = level < 0 ? computeImagePaths(state, scene, air, 2) : []
  const firstImage = images.length
  for (const p of paths) images.push(`{${num(p.delay)},${arr(p.bands)}}`)
  const taps = binauralTaps([direct, ...paths], state, air)
  const firstTap = tapsOut.length
  for (const t of taps) {
    // сзади JS-движок считает ITD с ошибкой (угол обрезан до 90°), там сверяем только уровни
    const front = toListenerFrame(t.path.dir, state.listener)[2] <= 0
    tapsOut.push(`{${front ? 1 : 0},${arr([t.dl, t.dr, ...t.gl, ...t.gr, t.notch, t.notchDb])}}`)
  }
  // траектории хаотичны, поэтому поле сверяется по среднему и разбросу за SEEDS прогонов
  const runs = []
  for (let seed = 1; seed <= SEEDS; seed++) {
    const sim = simulate(scene, S, L, air.c, BANDS.map((f) => air.alphaAt(f)),
      { rays: 512, irSeconds: 3, seed, sampleRays: 0, minOrder: level < 0 ? 2 : 1 })
    const sums = BANDS.map((_, b) => { let s = 0; for (let i = 0; i < sim.bins; i++) s += sim.energy[b * sim.bins + i]; return s })
    runs.push([sim.stats.bounces, sim.stats.deposits, ...sums, ...sim.rt60])
  }
  const mean = runs[0].map((_, k) => runs.reduce((a, r) => a + r[k], 0) / SEEDS)
  const dev = mean.map((m, k) => Math.sqrt(runs.reduce((a, r) => a + (r[k] - m) ** 2, 0) / (SEEDS - 1)))
  scenes.push(`{"${name}",${level},${arr([r.width, r.depth, r.height])},{${mat(r.walls)},${mat(r.floor)},${mat(r.ceiling)}},`
    + `${arr([r.temperature, r.humidity, r.pressure])},${arr(S)},${arr(L)},${num(yaw)},${num(pitch)},`
    + `${first},${state.objects.length},${num(direct.delay)},${arr(direct.bands)},${num(direct.occlusion.attenuationDb)},`
    + `${firstImage},${paths.length},${firstTap},${taps.length},`
    + `${arr(mean)},${arr(dev)}}`)
}

let turn = 0
for (const key of Object.keys(ROOM_PRESETS)) {
  applyRoomPreset(key)
  addScene(key, getState(), -1, { yaw: (turn += 37), pitch: (turn % 40) - 20 })
}
{
  const state = clone(DEFAULT_STATE)
  Object.assign(state.room, { width: 10, depth: 10, height: 4 })
  Object.assign(state.source, { x: 0, y: 1.6, z: -3 })
  Object.assign(state.listener, { x: 0, y: 1.6, z: 3 })
  const wall = (type, size, rot = 0) => [{ id: 'w', type, material: 'concrete', pos: { x: 0, y: 2, z: 0 }, rot: { x: rot, y: rot, z: 0 }, size }]
  state.objects = wall('box', { x: 8, y: 4, z: 0.2 })
  addScene('wall', state, -1)
  state.objects = wall('sphere', { x: 1.5, y: 1.5, z: 1.5 })
  addScene('sphere', state, -1)
  state.objects = wall('cylinder', { x: 1.2, y: 3, z: 1.2 }, 25)
  addScene('cylinder', state, -1)
}
applyLevel('twoRooms'); setDoorOpen(true); addScene('twoRooms open', getState(), 0)
setDoorOpen(false); addScene('twoRooms closed', getState(), 0)
setDoorOpen(true); applyLevel('corner'); addScene('corner', getState(), 1)
applyLevel(null)

out.push(`static const struct { int shape, mat; double v[9]; } g_objects[] = {\n${objects.join(',\n')}\n};`)
out.push(`static const struct { double delay, bands[7]; } g_images[] = {\n${images.join(',\n')}\n};`)
out.push(`static const struct { int front; double v[10]; } g_taps[] = {\n${tapsOut.join(',\n')}\n};`)
out.push(`static const struct { const char *name; int level; double room[3]; int mats[3]; double air[3], S[3], L[3], yaw, pitch;
  int first_object, objects; double delay, bands[7], loss_db; int first_image, images, first_tap, taps;
  double mean[16], dev[16]; /* отскоки, вклады, энергия, RT60 */ } g_scenes[] = {\n${scenes.join(',\n')}\n};`)

/* ---------------- лучи ---------------- */
{
  const rnd = mulberry32(4242)
  const rows = []
  const shoot = (scene, origin, level, count, first, n) => {
    const hit = makeHit()
    for (let i = 0; i < count; i++) {
      const o = origin()
      let d = [rnd() * 2 - 1, rnd() * 2 - 1, rnd() * 2 - 1]
      const l = Math.hypot(...d); d = d.map((v) => v / l)
      const ok = intersectSceneFast(scene, ...o, ...d, hit)
      // изнутри повёрнутого ящика JS берёт нормаль входной грани, а не выходной
      const inside = scene.objects.some((q) => o.every((v, k) => v > q.aabb[k] && v < q.aabb[k + 3]))
      rows.push(`{${level},${first},${n},${inside ? 1 : 0},${arr([...o, ...d, ok ? hit.t : -1, hit.nx, hit.ny, hit.nz])}}`)
    }
  }
  applyLevel('twoRooms')
  const lv = clone(getState()); lv.objects = []
  shoot(buildAcousticScene(lv), () => [(rnd() - 0.5) * 4, 0.3 + rnd() * 2, (rnd() - 0.5) * 6], 0, 300, 0, 0)
  applyLevel(null)
  const st = clone(DEFAULT_STATE)
  Object.assign(st.room, { width: 12, depth: 12, height: 5 })
  st.objects = []
  const types = ['box', 'sphere', 'cylinder']
  const ray = []
  for (let i = 0; i < 24; i++) {
    const o = {
      id: 'r' + i, type: types[i % 3], material: 'brick',
      pos: { x: (rnd() - 0.5) * 10, y: rnd() * 5, z: (rnd() - 0.5) * 10 },
      rot: { x: rnd() * 360, y: rnd() * 360, z: rnd() * 360 },
      size: { x: 0.3 + rnd() * 1.5, y: 0.3 + rnd() * 1.5, z: 0.3 + rnd() * 1.5 },
    }
    if (o.type !== 'box') o.size.z = o.size.x
    st.objects.push(o)
    ray.push(`{${shapes[o.type] || 0},${mat(o.material)},${arr([o.pos.x, o.pos.y, o.pos.z, o.rot.x, o.rot.y, o.rot.z, o.size.x, o.size.y, o.size.z])}}`)
  }
  shoot(buildAcousticScene(st), () => [(rnd() - 0.5) * 11, 0.1 + rnd() * 4.8, (rnd() - 0.5) * 11], -1, 400, 0, 24)
  out.push(`static const struct { int shape, mat; double v[9]; } g_ray_objects[] = {\n${ray.join(',\n')}\n};`)
  out.push(`static const struct { int level, first, objects, inside; double v[10]; } g_rays[] = {\n${rows.join(',\n')}\n};`)
}

/* ---------------- импульсная характеристика ---------------- */
{
  const bins = 150, binSec = 0.004, rnd = mulberry32(99)
  const sim = {
    bins, binSec, energy: new Float64Array(7 * bins), binEnergy: new Float64Array(bins),
    dirX: new Float64Array(bins), dirY: new Float64Array(bins), dirZ: new Float64Array(bins),
  }
  for (let i = 3; i < bins; i++) {
    for (let b = 0; b < 7; b++) {
      const e = 1e-3 * Math.exp(-i * (0.03 + b * 0.01)) * (0.5 + rnd())
      sim.energy[b * bins + i] = e
      sim.binEnergy[i] += e
    }
    const f = sim.binEnergy[i] * rnd(), a = (rnd() - 0.5) * 2.6, el = (rnd() - 0.5)
    sim.dirX[i] = f * Math.sin(a) * Math.cos(el); sim.dirY[i] = f * Math.sin(el); sim.dirZ[i] = -f * Math.cos(a) * Math.cos(el)
  }
  const ir = buildIR(sim, { sampleRate: FS, headSize: 0.0875, c: 343, scale: 4, yaw: 0, pitch: 0, maxSeconds: 3, seed: 17 })
  const pick = []
  for (let i = 0; i < ir.left.length; i += 97) pick.push(ir.left[i], ir.right[i])
  out.push(`static const double g_ir_energy[] = ${arr(sim.energy)};`)
  out.push(`static const double g_ir_total[] = ${arr(sim.binEnergy)};`)
  out.push(`static const double g_ir_dir[3][${bins}] = {${[sim.dirX, sim.dirY, sim.dirZ].map(arr).join(',\n')}};`)
  out.push(`enum { G_SEEDS = ${SEEDS}, G_IR_BINS = ${bins}, G_IR_LENGTH = ${ir.left.length} };`)
  out.push(`static const double g_ir_peak = ${num(ir.peak)};`)
  out.push(`static const double g_ir_samples[] = ${arr(pick)};`)
}

/* ---------------- DSP ---------------- */
function processor(file, random) {
  let cls = null
  const fakeMath = Object.create(Math, { random: { value: random } })
  const scope = {
    sampleRate: FS, registerProcessor: (_n, c) => { cls = c }, Math: fakeMath,
    AudioWorkletProcessor: class { constructor() { this.port = {} } },
  }
  new Function(...Object.keys(scope), readFileSync(new URL('../../src/audio/worklets/' + file, import.meta.url), 'utf8'))(...Object.values(scope))
  return new cls()
}
{
  const p = processor('spatializer.js', () => 0)
  const rnd = mulberry32(5)
  const steps = [0, 60, 90].map((at, i) => ({
    at,
    taps: [
      { dl: 0.0161 + i * 0.0007, dr: 0.0159 + i * 0.0005, gl: [0.14, 0.10, 0.04], gr: [0.16, 0.15, 0.13], notch: 7466, notchDb: -13 },
      { dl: 0.0326 - i * 0.001, dr: 0.0324, gl: [0.07, 0.05, 0.02 + i * 0.01], gr: [0.08, 0.06, 0.03], notch: 0, notchDb: 0 },
      { dl: 0.2011, dr: 0.2014, gl: [0.03 * i, 0.05, 0.02], gr: [0.02, 0.06, 0.03], notch: 0, notchDb: 0 },
    ],
  }))
  const pick = []
  for (let b = 0; b < 150; b++) {
    const s = steps.find((q) => q.at === b)
    if (s) p.port.onmessage({ data: { type: 'taps', taps: s.taps, send: 0, doppler: true } })
    const x = Float32Array.from({ length: BLOCK }, () => rnd() * 2 - 1)
    const o = [[new Float32Array(BLOCK), new Float32Array(BLOCK)], [new Float32Array(BLOCK)]]
    p.process([[x]], o)
    pick.push(o[0][0][b % BLOCK], o[0][1][b % BLOCK], o[0][0][(b * 31 + 64) % BLOCK], o[0][1][(b * 31 + 64) % BLOCK])
  }
  out.push(`static const struct { int at; double taps[3][10]; } g_spat_steps[] = {${steps.map((s) =>
    `{${s.at},{${s.taps.map((t) => arr([t.dl, t.dr, ...t.gl, ...t.gr, t.notch, t.notchDb])).join(',')}}}`).join(',\n')}};`)
  out.push(`static const double g_spat[] = ${arr(pick)};`)
}
{
  let k = 0
  const p = processor('reverb.js', () => (k++ * 0.785) / 6.283)
  const rnd = mulberry32(6)
  const delays = [520, 630, 764, 899, 1055, 1190, 1356, 1522]
  p.port.onmessage({ data: { type: 'params', delays, rt60: 1.31, damp: 0.51, predelay: 260, wet: 1 } })
  const pick = []
  for (let b = 0; b < 400; b++) {
    const x = Float32Array.from({ length: BLOCK }, () => (b < 40 ? rnd() * 2 - 1 : 0))
    const o = [[new Float32Array(BLOCK), new Float32Array(BLOCK)]]
    p.process([[x]], o)
    pick.push(o[0][0][b % BLOCK], o[0][1][b % BLOCK])
  }
  out.push(`static const double g_fdn_delays[8] = ${arr(delays)};`)
  out.push(`static const double g_fdn[] = ${arr(pick)};`)
}

writeFileSync(new URL('./golden.h', import.meta.url), out.join('\n') + '\n')
console.log('golden.h:', scenes.length, 'сцен,', images.length, 'отражений')
