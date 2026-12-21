/**
 * D3Sound Engine v3 — гибридный движок пространственного звука.
 *
 *   сигнал ─┬─→ [d3-spatializer] → прямой звук и ранние отражения (бинаурально)
 *           ├─→ [свёртка A/B]    → диффузное поле из симуляции (переключение с кроссфейдом)
 *           └─→ [d3-reverb FDN]  → запасной синтетический хвост (режим «эконом»)
 *                                  всё → мастер → лимитер → выход
 *
 * Каждый кадр считаются: прямой путь (с преградами и дифракцией) и зеркальные
 * отражения 1–2 порядка — по октавным полосам, с точными задержками, поэтому
 * работают локализация и доплер.
 *
 * Раз в несколько секунд (или после движения) в Worker уходит энергетическая
 * симуляция: сотни отражений на луч, пока звук не рассеется. Из её гистограммы
 * строится бинауральная импульсная характеристика, которая подменяется в
 * свёрточном ревербераторе с плавным переходом.
 */
import spatializerSrc from './worklets/spatializer.js?raw'
import reverbSrc from './worklets/reverb.js?raw'
import { computeDirect, computeImagePaths, binauralTaps, reverbSend, createDopplerShaper } from './physics.js'
import { buildAcousticScene } from './geometry.js'
import { runSimJob, isStaleSimResult } from './sim-job.js'
import { BANDS } from './materials.js'
import { airOf } from '../state.js'
import { createSignalNode, decodeFile, impulseBuffer } from './signals.js'
import { trackUrl } from './tracks.js'

const LINE_RATIOS = [1.0, 1.21, 1.47, 1.73, 2.03, 2.29, 2.61, 2.93]
const MAX_TAPS = 64

export function createEngine() {
  let ctx = null
  let spat = null
  let fdn = null
  let master = null
  let dry = null
  let wetFdn = null
  let limiter = null
  let analyser = null
  let levelBuf = null
  let srcBus = null
  let signal = null
  let fileBuffer = null
  let fileName = null
  let impulse = null
  let ready = false
  let starting = null        // промис идущего запуска
  let failed = false         // запуск провалился: не повторять каждый кадр

  // свёртка: два узла с кроссфейдом
  const conv = { a: null, b: null, gainA: null, gainB: null, active: 'a', seconds: 0, peak: 0, energy: 0 }

  // геометрия и симуляция
  let scene = null
  let sceneDirty = true
  let worker = null
  let workerBroken = false
  let simPending = false
  let simId = 0
  let lastSimAt = -1e9
  let lastSimPos = null
  let lastSimYaw = 0
  let simStats = null
  let rayScale = 1
  let rt60Bands = null
  let raySamples = []

  const dopplerShaper = createDopplerShaper()
  let doppler = 0
  let lastDirectDelay = null

  const trackCache = new Map()
  let lastImagePaths = []
  let metrics = {
    paths: 0, doppler: 0, rt60: 0, latency: 0, level: -120,
    state: 'выкл', sampleRate: 0, fileName: null, occlusionDb: 0,
    irSeconds: 0, simMs: 0, rays: 0, avgBounces: 0,
  }

  /* ------------------------------------------------------------------ */
  /*  запуск                                                             */
  /* ------------------------------------------------------------------ */

  /**
   * Запуск движка. Параллельные вызовы ждут один и тот же запуск.
   * После неудачи контекст закрывается, а повтор идёт только по действию
   * пользователя (retry = true: трек, файл, хлопок, повторное включение) —
   * не на каждом кадре.
   */
  function ensure(state, { retry = false } = {}) {
    if (ready) return Promise.resolve(true)
    if (starting) return starting
    if (failed && !retry) return Promise.resolve(false)
    failed = false
    starting = start(state).finally(() => { starting = null })
    return starting
  }

  async function start(state) {
    try {
      ctx = new (window.AudioContext || window.webkitAudioContext)({ latencyHint: 'interactive' })
      await addModuleFromSource(ctx, spatializerSrc)
      await addModuleFromSource(ctx, reverbSrc)

      spat = new AudioWorkletNode(ctx, 'd3-spatializer', {
        numberOfInputs: 1,
        numberOfOutputs: 2,
        outputChannelCount: [2, 1],
        channelCount: 1,
        channelCountMode: 'explicit',
        channelInterpretation: 'speakers',
      })
      fdn = new AudioWorkletNode(ctx, 'd3-reverb', {
        numberOfInputs: 1,
        numberOfOutputs: 1,
        outputChannelCount: [2],
        channelCount: 1,
        channelCountMode: 'explicit',
      })

      srcBus = ctx.createGain()
      dry = ctx.createGain()
      wetFdn = ctx.createGain()
      wetFdn.gain.value = 0
      master = ctx.createGain()
      master.gain.value = 0

      conv.a = ctx.createConvolver(); conv.a.normalize = false
      conv.b = ctx.createConvolver(); conv.b.normalize = false
      conv.gainA = ctx.createGain(); conv.gainA.gain.value = 0
      conv.gainB = ctx.createGain(); conv.gainB.gain.value = 0

      limiter = ctx.createDynamicsCompressor()
      limiter.threshold.value = -3
      limiter.knee.value = 6
      limiter.ratio.value = 12
      limiter.attack.value = 0.003
      limiter.release.value = 0.15

      analyser = ctx.createAnalyser()
      analyser.fftSize = 1024
      levelBuf = new Float32Array(analyser.fftSize)

      srcBus.connect(spat)
      srcBus.connect(conv.a).connect(conv.gainA).connect(master)
      srcBus.connect(conv.b).connect(conv.gainB).connect(master)
      spat.connect(dry, 0).connect(master)
      spat.connect(fdn, 1).connect(wetFdn).connect(master)
      master.connect(limiter).connect(ctx.destination)
      limiter.connect(analyser)

      setSignal(state.audio.signal || 'pink', state)
      ready = true
    } catch (e) {
      console.error('[d3sound] не удалось запустить движок:', e)
      metrics.state = 'ошибка: ' + e.message
      failed = true
      const dead = ctx
      ctx = null
      spat = fdn = srcBus = dry = wetFdn = master = limiter = analyser = null
      conv.a = conv.b = conv.gainA = conv.gainB = null
      signal = null
      if (dead) { try { await dead.close() } catch { /* уже закрыт */ } }
    }
    return ready
  }

  function setSignal(type, state) {
    if (!ctx) return
    if (signal) { signal.stop(); signal = null }
    if (type === 'file' && !fileBuffer) type = 'pink'
    signal = createSignalNode(ctx, type, {
      freq: state?.audio?.freq || 440,
      buffer: type === 'file' ? fileBuffer : null,
    })
    signal.node.connect(srcBus)
  }

  async function loadFile(file, state) {
    if (!(await ensure(state, { retry: true }))) return null
    fileBuffer = await decodeFile(ctx, file)
    fileName = file.name
    setSignal('file', state)
    return { name: fileName, duration: fileBuffer.duration }
  }

  async function loadTrack(track, state) {
    if (!(await ensure(state, { retry: true }))) return null
    let buffer = trackCache.get(track.id)
    if (!buffer) {
      const res = await fetch(trackUrl(track.id))
      if (!res.ok) throw new Error('не найден файл трека: ' + track.id)
      buffer = await ctx.decodeAudioData(await res.arrayBuffer())
      trackCache.set(track.id, buffer)
    }
    fileBuffer = buffer
    fileName = track.name
    setSignal('file', state)
    return { name: track.name, duration: buffer.duration }
  }

  function fireImpulse(state) {
    if (!ready || !ctx) { ensure(state, { retry: true }); return false }
    if (ctx.state === 'suspended') ctx.resume()
    if (!impulse) impulse = impulseBuffer(ctx)
    const src = ctx.createBufferSource()
    src.buffer = impulse
    const g = ctx.createGain()
    g.gain.value = 1.6
    src.connect(g).connect(srcBus)
    src.onended = () => { try { src.disconnect(); g.disconnect() } catch {} }
    src.start(ctx.currentTime)
    return true
  }

  /* ------------------------------------------------------------------ */
  /*  геометрия и фоновая симуляция                                      */
  /* ------------------------------------------------------------------ */

  function invalidateGeometry() { sceneDirty = true }

  function ensureScene(state) {
    if (sceneDirty || !scene) {
      scene = buildAcousticScene(state)
      sceneDirty = false
      lastSimPos = null          // геометрия сменилась — пересчитать поле
      ++simId                    // расчёт по старой геометрии станет устаревшим
    }
    return scene
  }

  function ensureWorker() {
    if (worker || workerBroken) return worker
    try {
      worker = new Worker(new URL('./sim.worker.js', import.meta.url), { type: 'module' })
      worker.onmessage = (e) => onSimResult(e.data)
      worker.onerror = (e) => {
        console.warn('[d3sound] Worker недоступен, симуляция пойдёт в главном потоке:', e.message)
        workerBroken = true
        worker = null
        simPending = false
      }
    } catch (e) {
      workerBroken = true
      worker = null
    }
    return worker
  }

  function simulationParams(state) {
    const au = state.audio
    // на уровне зеркальных источников нет (коробки нет) — симуляция считает всё,
    // включая ранние отражения, поэтому и бины берём мельче
    const onLevel = !!(state.level && state.level.id)
    return {
      rays: Math.max(96, Math.round(au.rayCount * rayScale)),
      irSeconds: au.irSeconds,
      receiver: au.receiver,
      binMs: onLevel ? Math.min(au.binMs || 4, 3) : (au.binMs || 4),
      minOrder: onLevel ? 1 : (au.reflections ? (au.order || 1) + 1 : 1),
      sampleRays: state.visual.rayPaths ? 24 : 0,
      seed: ++simId,
    }
  }

  function requestSimulation(state, S, L, air, force = false) {
    const au = state.audio
    const now = ctx ? ctx.currentTime : 0
    if (simPending) return
    const moved = !lastSimPos
      || dist2(lastSimPos.L, L) > au.simMoveThreshold ** 2
      || dist2(lastSimPos.S, S) > au.simMoveThreshold ** 2
      || Math.abs(angleDiff(lastSimYaw, state.listener.yaw)) > 35
    const due = now - lastSimAt > (au.simInterval || 3)
    if (!force && !moved && !due) return
    if (now - lastSimAt < 0.6) return

    const airDb = BANDS.map((f) => (au.air === false ? 0 : air.alphaAt(f)))
    const params = simulationParams(state)
    const irOpts = {
      sampleRate: ctx.sampleRate,
      headSize: state.listener.headSize,
      c: air.c,
      yaw: state.listener.yaw,
      pitch: state.listener.pitch,
      maxSeconds: au.irSeconds,
      seed: 991 + simId,
    }

    lastSimAt = now
    lastSimPos = { L: [...L], S: [...S] }
    lastSimYaw = state.listener.yaw

    const w = ensureWorker()
    if (w) {
      simPending = true
      w.postMessage({
        type: 'run', id: simId, scene, S, L, c: air.c, airDb,
        sim: params, ir: irOpts, wantSamples: params.sampleRays > 0,
      })
      return
    }

    // запасной путь: считаем на месте (кадр просядет, зато звук будет)
    try {
      onSimResult(runSimJob({
        id: simId, scene, S, L, c: air.c, airDb,
        sim: params, ir: irOpts, wantSamples: params.sampleRays > 0,
      }))
    } catch (e) {
      console.error('[d3sound] симуляция не удалась:', e)
    }
  }

  function onSimResult(msg) {
    simPending = false
    if (!msg || msg.type !== 'ir') {
      if (msg && msg.type === 'error') console.error('[d3sound] симуляция:', msg.message)
      return
    }
    // ИХ посчитана по геометрии, которая уже сменилась: не применяем, сразу пересчёт
    if (isStaleSimResult(msg, simId)) { lastSimPos = null; lastSimAt = -1e9; return }
    rt60Bands = msg.rt60
    simStats = msg.stats
    // держим расчёт в бюджете: если прогон затянулся, следующий будет легче
    const spentMs = msg.stats ? (msg.stats.totalMs || msg.stats.ms) : 0
    if (spentMs > 0) {
      const target = 250
      const desired = clamp(rayScale * (target / spentMs), 0.15, 1)
      rayScale += (desired - rayScale) * 0.5
    }
    if (msg.samples && msg.samples.length) raySamples = msg.samples
    conv.seconds = msg.seconds
    conv.peak = msg.peak
    conv.energy = msg.energy || 0
    if (msg.empty || !ctx) return

    const len = msg.left.length
    const buffer = ctx.createBuffer(2, len, ctx.sampleRate)
    buffer.copyToChannel(msg.left, 0)
    buffer.copyToChannel(msg.right, 1)

    // подменяем незанятый узел и уводим кроссфейд
    const useA = conv.active !== 'a'
    const target = useA ? conv.a : conv.b
    const gTarget = useA ? conv.gainA : conv.gainB
    const gOther = useA ? conv.gainB : conv.gainA
    target.buffer = buffer
    conv.active = useA ? 'a' : 'b'

    const t = ctx.currentTime
    const fade = 0.35
    gTarget.gain.cancelScheduledValues(t)
    gOther.gain.cancelScheduledValues(t)
    gTarget.gain.setValueAtTime(gTarget.gain.value, t)
    gOther.gain.setValueAtTime(gOther.gain.value, t)
    gTarget.gain.linearRampToValueAtTime(currentWetTarget, t + fade)
    gOther.gain.linearRampToValueAtTime(0, t + fade)
  }

  let currentWetTarget = 1

  /* ------------------------------------------------------------------ */
  /*  кадр                                                               */
  /* ------------------------------------------------------------------ */

  function tick(dt, state) {
    const au = state.audio
    ensureScene(state)

    if (!au.enabled) {
      failed = false              // выключили — следующее включение попробует снова
      if (master && ctx) master.gain.setTargetAtTime(0, ctx.currentTime, 0.05)
      metrics.state = ready ? 'выключен' : 'выкл'
      metrics.paths = 0
      lastImagePaths = []
      return metrics
    }
    if (!ready) { ensure(state); return metrics }
    if (ctx.state === 'suspended') ctx.resume()

    const air = airOf(state.room)
    const c = air.c
    const S = [state.source.x, state.source.y, state.source.z]
    const L = [state.listener.x, state.listener.y, state.listener.z]

    /* --- прямой путь и зеркальные отражения --- */
    const direct = computeDirect(state, scene, air)
    const paths = [direct]
    const onLevel = !!(state.level && state.level.id)
    if (au.reflections && !onLevel) {
      lastImagePaths = computeImagePaths(state, scene, air, au.order || 1)
      for (const p of lastImagePaths) paths.push(p)
    } else {
      lastImagePaths = []
    }

    let taps = binauralTaps(paths, state, air)
    dopplerShaper.apply(taps, au, dt)
    if (taps.length > MAX_TAPS) {
      const head = taps[0]
      taps = [head, ...taps.slice(1).sort((a, b) => b.energy - a.energy).slice(0, MAX_TAPS - 1)]
    }

    const useConvolution = au.reverbMode !== 'fdn' && au.reverb
    spat.port.postMessage({
      type: 'taps',
      taps: taps.map((t) => ({ id: t.id, direct: t.direct, dl: t.dl, dr: t.dr, gl: t.gl, gr: t.gr, notch: t.notch, notchDb: t.notchDb })),
      send: !useConvolution && au.reverb ? reverbSend(state).level * au.reverbMix : 0,
      doppler: !!au.doppler,
    })

    /* --- поле: свёртка или запасной FDN --- */
    currentWetTarget = useConvolution ? au.reverbMix : 0
    if (useConvolution) {
      requestSimulation(state, S, L, air)
      const active = conv.active === 'a' ? conv.gainA : conv.gainB
      active.gain.setTargetAtTime(currentWetTarget, ctx.currentTime, 0.2)
      wetFdn.gain.setTargetAtTime(0, ctx.currentTime, 0.1)
    } else {
      conv.gainA.gain.setTargetAtTime(0, ctx.currentTime, 0.1)
      conv.gainB.gain.setTargetAtTime(0, ctx.currentTime, 0.1)
      wetFdn.gain.setTargetAtTime(au.reverb ? 1 : 0, ctx.currentTime, 0.1)
      updateFdn(state, air)
    }

    dry.gain.setTargetAtTime(1, ctx.currentTime, 0.02)
    master.gain.setTargetAtTime(au.master * state.source.gain, ctx.currentTime, 0.03)

    /* --- баланс прямого звука и поля (как меряют акустики) --- */
    let eDirect = 0
    for (let b = 0; b < direct.bands.length; b++) eDirect += direct.bands[b] * direct.bands[b]
    eDirect /= direct.bands.length
    let eEarly = 0
    for (const p of lastImagePaths) {
      let e = 0
      for (let b = 0; b < p.bands.length; b++) e += p.bands[b] * p.bands[b]
      eEarly += e / p.bands.length            // «Уровень отраж.» уже учтён в полосах
    }
    const eField = useConvolution
      ? conv.energy * au.reverbMix * au.reverbMix
      : 0
    const drrDb = 10 * Math.log10(Math.max(1e-12, eDirect) / Math.max(1e-12, eEarly + eField))

    /* --- метрики --- */
    if (dt > 0) {
      const rate = lastDirectDelay === null ? 0 : (direct.delay - lastDirectDelay) / dt
      lastDirectDelay = direct.delay
      const ratio = 1 / (1 + clamp(rate * (au.dopplerAmount ?? 1), -0.9, 0.9))
      doppler += (1200 * Math.log2(ratio) - doppler) * 0.25
    }

    let level = -120
    if (analyser) {
      analyser.getFloatTimeDomainData(levelBuf)
      let sum = 0
      for (let i = 0; i < levelBuf.length; i++) sum += levelBuf[i] * levelBuf[i]
      const rms = Math.sqrt(sum / levelBuf.length)
      level = rms > 1e-6 ? 20 * Math.log10(rms) : -120
    }

    metrics = {
      paths: taps.length,
      doppler: au.doppler ? doppler : 0,
      rt60: rt60Bands ? rt60Bands[2] : 0,
      rt60Bands,
      latency: (ctx.baseLatency || 0) * 1000,
      level,
      state: simPending ? 'считает поле' : 'работает',
      sampleRate: ctx.sampleRate,
      fileName,
      c,
      airDensity: air.rho,
      impedance: air.z,
      alpha1k: air.alpha1k,
      alpha4k: air.alpha4k,
      alpha8k: air.alpha8k,
      arrivalMs: direct.delay * 1000,
      occlusionDb: direct.occlusion ? direct.occlusion.attenuationDb : 0,
      drrDb,
      irSeconds: conv.seconds,
      simMs: simStats ? simStats.ms : 0,
      rays: simStats ? simStats.rays : 0,
      rayScale: +rayScale.toFixed(2),
      avgBounces: simStats ? simStats.avgBounces : 0,
      deposits: simStats ? simStats.deposits : 0,
      mode: useConvolution ? 'свёртка' : 'FDN',
    }
    return metrics
  }

  function updateFdn(state, air) {
    const au = state.audio
    const send = reverbSend(state)
    const rt = rt60Bands ? rt60Bands[2] : 1
    const base = Math.max(0.004, send.meanFreePath / air.c) * ctx.sampleRate
    fdn.port.postMessage({
      type: 'params',
      delays: LINE_RATIOS.map((r, i) => Math.round(base * r) + i * 7 + 11),
      rt60: clamp(rt, 0.06, 12),
      damp: 0.06 + 0.9 * (1 - au.damping),
      predelay: Math.max(1, Math.round((send.meanFreePath / air.c) * 0.5 * ctx.sampleRate)),
      wet: 1,
    })
  }

  function stop() {
    if (master && ctx) master.gain.setTargetAtTime(0, ctx.currentTime, 0.05)
  }

  /**
   * Отключить вывод на звуковую карту, не трогая граф: анализатор и метрики
   * продолжают работать. Нужно для автотестов, чтобы они не орали в колонки.
   */
  function setOutput(on) {
    if (!ctx || !limiter) return false
    try {
      if (on) limiter.connect(ctx.destination)
      else limiter.disconnect(ctx.destination)
    } catch { /* уже в нужном состоянии */ }
    return true
  }

  return {
    tick,
    stop,
    setOutput,
    loadFile,
    loadTrack,
    fireImpulse,
    invalidateGeometry,
    rebuildField: (state) => {
      if (!ready) return
      const air = airOf(state.room)
      requestSimulation(state,
        [state.source.x, state.source.y, state.source.z],
        [state.listener.x, state.listener.y, state.listener.z], air, true)
    },
    setSignal: (type, state) => { if (ready) setSignal(type, state) },
    get imagePaths() { return lastImagePaths },
    get raySamples() { return raySamples },
    get metrics() { return metrics },
    get context() { return ctx },
    get nodes() { return { spat, fdn, dry, wetFdn, master, limiter, signal, srcBus, conv } },
  }
}

function dist2(a, b) {
  const dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2]
  return dx * dx + dy * dy + dz * dz
}

function angleDiff(a, b) {
  let d = ((b - a + 180) % 360 + 360) % 360 - 180
  return d
}

function clamp(v, lo, hi) { return v < lo ? lo : v > hi ? hi : v }

async function addModuleFromSource(ctx, source) {
  const url = URL.createObjectURL(new Blob([source], { type: 'text/javascript' }))
  try {
    await ctx.audioWorklet.addModule(url)
  } finally {
    URL.revokeObjectURL(url)
  }
}

/** Самопроверка DSP офлайн — не зависит от звуковой карты. */
export async function selfTest(custom) {
  const fs = 48000
  const len = fs * 0.5
  const off = new OfflineAudioContext({ numberOfChannels: 2, length: len, sampleRate: fs })
  await addModuleFromSource(off, spatializerSrc)

  const spat = new AudioWorkletNode(off, 'd3-spatializer', {
    numberOfInputs: 1, numberOfOutputs: 2, outputChannelCount: [2, 1],
    channelCount: 1, channelCountMode: 'explicit',
  })

  const buf = off.createBuffer(1, fs, fs)
  const d = buf.getChannelData(0)
  for (let i = 0; i < fs; i++) d[i] = Math.random() * 2 - 1
  const src = off.createBufferSource()
  src.buffer = buf
  src.loop = true
  src.connect(spat)
  src.start()
  spat.connect(off.destination, 0)

  spat.port.postMessage(custom || {
    type: 'taps',
    taps: [{ dl: 0.0035, dr: 0.0028, gl: [0.35, 0.3, 0.1], gr: [1, 0.9, 0.8], notch: 0, notchDb: 0 }],
    send: 0,
    doppler: true,
  })

  const out = await off.startRendering()
  const L = out.getChannelData(0)
  const R = out.getChannelData(1)
  const rms = (a) => {
    let s = 0
    for (let i = 0; i < a.length; i++) s += a[i] * a[i]
    return Math.sqrt(s / a.length)
  }
  const firstNonZero = (a) => {
    for (let i = 0; i < a.length; i++) if (Math.abs(a[i]) > 1e-4) return i
    return -1
  }
  return {
    rmsL: rms(L), rmsR: rms(R),
    onsetL: firstNonZero(L), onsetR: firstNonZero(R),
    itdSamples: firstNonZero(L) - firstNonZero(R),
  }
}
