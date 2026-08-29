/**
 * D3Sound Engine v2 — собственный движок объёмного звука с трассировкой лучей.
 *
 * Граф:
 *   сигнал → [d3-spatializer] ─ выход 0 (стерео: прямой + отражения) → сухая шина
 *                             └ выход 1 (моно посыл) → [d3-reverb] → мокрая шина
 *   шины → мастер → лимитер → выход
 *
 * Поле отражений собирается из трёх источников:
 *   1) прямой путь — каждый кадр, с проверкой перекрытия объектами;
 *   2) зеркальные источники 1–2 порядка — каждый кадр, точные задержки (доплер);
 *   3) трассировка 128–512 лучей — фоново, даёт диффузное поле, влияние объектов
 *      и честный RT60 из кривой затухания энергии.
 */
import spatializerSrc from './worklets/spatializer.js?raw'
import reverbSrc from './worklets/reverb.js?raw'
import { computeImagePaths, binauralTaps, reverbSend } from './physics.js'
import { buildAcousticScene } from './geometry.js'
import { traceScene, directPath } from './raytracer.js'
import { sabineRT60, airOf } from '../state.js'
import { createSignalNode, decodeFile, impulseBuffer } from './signals.js'
import { trackUrl } from './tracks.js'

const LINE_RATIOS = [1.0, 1.21, 1.47, 1.73, 2.03, 2.29, 2.61, 2.93]
const MAX_TAPS = 64

export function createEngine() {
  let ctx = null
  let spat = null
  let reverb = null
  let master = null
  let dry = null
  let wet = null
  let limiter = null
  let analyser = null
  let levelBuf = null
  let signal = null
  let fileBuffer = null
  let fileName = null
  let ready = false
  let starting = false

  // геометрия и трассировка
  let scene = null
  let sceneDirty = true
  let trace = null
  let traceAcc = 0
  let traceSeed = 1
  let lastTracePos = null

  // доплер
  const baselines = new Map()
  let doppler = 0
  let lastDirectDelay = null

  const trackCache = new Map()
  let impulse = null
  let metrics = {
    paths: 0, doppler: 0, rt60: 0, latency: 0, level: -120,
    state: 'выкл', sampleRate: 0, fileName: null, rays: 0, traceMs: 0, occlusion: 0,
  }
  let lastImagePaths = []
  let lastSamples = []

  async function ensure(state) {
    if (ready || starting) return ready
    starting = true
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
      reverb = new AudioWorkletNode(ctx, 'd3-reverb', {
        numberOfInputs: 1,
        numberOfOutputs: 1,
        outputChannelCount: [2],
        channelCount: 1,
        channelCountMode: 'explicit',
      })

      dry = ctx.createGain()
      wet = ctx.createGain()
      master = ctx.createGain()
      master.gain.value = 0

      limiter = ctx.createDynamicsCompressor()
      limiter.threshold.value = -3
      limiter.knee.value = 6
      limiter.ratio.value = 12
      limiter.attack.value = 0.003
      limiter.release.value = 0.15

      analyser = ctx.createAnalyser()
      analyser.fftSize = 1024
      levelBuf = new Float32Array(analyser.fftSize)

      spat.connect(dry, 0).connect(master)
      spat.connect(reverb, 1).connect(wet).connect(master)
      master.connect(limiter).connect(ctx.destination)
      limiter.connect(analyser)

      setSignal(state.audio.signal || 'pink', state)
      ready = true
    } catch (e) {
      console.error('[d3sound] не удалось запустить движок:', e)
      metrics.state = 'ошибка: ' + e.message
    } finally {
      starting = false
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
    signal.node.connect(spat)
  }

  async function loadFile(file, state) {
    await ensure(state)
    if (!ctx) return null
    fileBuffer = await decodeFile(ctx, file)
    fileName = file.name
    setSignal('file', state)
    return { name: fileName, duration: fileBuffer.duration }
  }

  /** Встроенный трек: качаем, декодируем, ставим как сигнал. */
  async function loadTrack(track, state) {
    await ensure(state)
    if (!ctx) return null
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

  /** Комната или объекты изменились — пересобрать геометрию для трассировки. */
  function invalidateGeometry() { sceneDirty = true }

  function ensureScene(state) {
    if (sceneDirty || !scene) {
      scene = buildAcousticScene(state)
      sceneDirty = false
      trace = null
    }
    return scene
  }

  /** Кадровое обновление: геометрия → параметры DSP. */
  function tick(dt, state) {
    const au = state.audio
    ensureScene(state)

    if (!au.enabled) {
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

    /* --- 1. прямой путь --- */
    const direct = directPath(scene, S, L, c, au.minDistance)
    const paths = [{
      order: 0, delay: direct.delay, dist: direct.dist,
      gain: direct.gain, dir: direct.dir, alpha: 0,
    }]

    /* --- 2. зеркальные источники --- */
    if (au.reflections) {
      const img = computeImagePaths(state, scene, au.order || 1)
      lastImagePaths = img.paths
      for (const p of img.paths) paths.push(p)
    } else {
      lastImagePaths = []
    }

    /* --- 3. трассировка лучей (фоново, по таймеру) --- */
    if (au.rays) {
      traceAcc += dt
      const period = 1 / Math.max(1, au.traceHz || 12)
      const moved = !lastTracePos || dist2(lastTracePos.L, L) > 0.0025 || dist2(lastTracePos.S, S) > 0.0025
      if (!trace || (traceAcc >= period && moved)) {
        traceAcc = 0
        lastTracePos = { L: [...L], S: [...S] }
        trace = traceScene(scene, S, L, c, {
          rays: au.rayCount,
          order: au.rayOrder,
          scatter: au.scatter,
          receiver: au.receiver,
          minOrder: au.reflections ? 2 : 1,
          seed: traceSeed++,
        })
        lastSamples = trace.samples
      }
      if (trace) {
        for (const t of trace.taps) {
          paths.push({ order: 2, delay: t.delay, gain: t.gain * (au.reflectionGain || 1), dir: t.dir, alpha: t.alpha })
        }
      }
    } else {
      trace = null
      lastSamples = []
    }

    /* --- 4. бинауральные отводы --- */
    let taps = binauralTaps(paths, state, air)
    applyDoppler(taps, au, dt)
    if (taps.length > MAX_TAPS) {
      const head = taps[0]
      const rest = taps.slice(1).sort((a, b) => (b.gl + b.gr) - (a.gl + a.gr)).slice(0, MAX_TAPS - 1)
      taps = [head, ...rest]
    }

    spat.port.postMessage({
      type: 'taps',
      taps: taps.map((t) => ({ dl: t.dl, dr: t.dr, gl: t.gl, gr: t.gr, fl: t.fl, fr: t.fr, notch: t.notch, notchDb: t.notchDb })),
      send: au.reverb ? reverbSend(state).level * au.reverbMix : 0,
      doppler: !!au.doppler,
    })

    /* --- 5. поздняя реверберация --- */
    const rt60Sabine = Math.max(0.08, sabineRT60(state.room))
    const rt60Rays = (trace && trace.late.rt60) || null
    const rt60 = clamp(rt60Rays || rt60Sabine, 0.06, 12)
    const send = reverbSend(state)
    const base = Math.max(0.004, send.meanFreePath / c) * ctx.sampleRate
    const delays = LINE_RATIOS.map((r, i) => Math.round(base * r) + i * 7 + 11)
    reverb.port.postMessage({
      type: 'params',
      delays,
      rt60,
      damp: 0.06 + 0.9 * (1 - au.damping),
      predelay: Math.max(1, Math.round((send.meanFreePath / c) * 0.5 * ctx.sampleRate)),
      wet: 1,
    })

    dry.gain.setTargetAtTime(1, ctx.currentTime, 0.02)
    wet.gain.setTargetAtTime(au.reverb ? 1 : 0, ctx.currentTime, 0.05)
    master.gain.setTargetAtTime(au.master * state.source.gain, ctx.currentTime, 0.03)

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
      rt60,
      rt60Rays,
      latency: (ctx.baseLatency || 0) * 1000,
      level,
      state: 'работает',
      sampleRate: ctx.sampleRate,
      fileName,
      c,
      airDensity: air.rho,
      impedance: air.z,
      alpha1k: air.alpha1k,
      alpha4k: air.alpha4k,
      alpha8k: air.alpha8k,
      arrivalMs: direct.delay * 1000,
      rays: trace ? trace.stats.rays : 0,
      traceMs: trace ? trace.stats.ms : 0,
      traceTaps: trace ? trace.taps.length : 0,
      occlusion: direct.occlusion,
    }
    return metrics
  }

  /**
   * Усиление доплера. Медленная «база» следует за задержкой, отклонение от неё
   * (быстрое движение) умножается на коэффициент — при 1.0 физика честная.
   */
  function applyDoppler(taps, au, dt) {
    if (!au.doppler) { baselines.clear(); return }
    const amount = au.dopplerAmount ?? 1
    if (amount === 1) return
    const k = Math.min(1, dt / 0.35)
    for (let i = 0; i < taps.length; i++) {
      const t = taps[i]
      if (t.order > 1) continue      // диффузные отводы не двигаем
      const mid = (t.dl + t.dr) / 2
      let base = baselines.get(i)
      if (base === undefined || Math.abs(base - mid) > 0.25) base = mid
      base += (mid - base) * k
      baselines.set(i, base)
      const shift = (mid - base) * (amount - 1)
      t.dl = Math.max(0.00005, t.dl + shift)
      t.dr = Math.max(0.00005, t.dr + shift)
    }
  }

  /** Одиночный хлопок: слышно, что звук доходит не мгновенно. */
  function fireImpulse(state) {
    if (!ready || !ctx) { ensure(state); return false }
    if (ctx.state === 'suspended') ctx.resume()
    if (!impulse) impulse = impulseBuffer(ctx)
    const src = ctx.createBufferSource()
    src.buffer = impulse
    const g = ctx.createGain()
    g.gain.value = 1.6
    src.connect(g).connect(spat)
    src.onended = () => { try { src.disconnect(); g.disconnect() } catch {} }
    src.start(ctx.currentTime)
    return true
  }

  function stop() {
    if (master && ctx) master.gain.setTargetAtTime(0, ctx.currentTime, 0.05)
  }

  return {
    tick,
    stop,
    fireImpulse,
    loadFile,
    loadTrack,
    invalidateGeometry,
    setSignal: (type, state) => { if (ready) setSignal(type, state) },
    get imagePaths() { return lastImagePaths },
    get raySamples() { return lastSamples },
    get metrics() { return metrics },
    get context() { return ctx },
    get nodes() { return { spat, reverb, dry, wet, master, limiter, signal } },
  }
}

function dist2(a, b) {
  const dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2]
  return dx * dx + dy * dy + dz * dz
}

function clamp(v, lo, hi) { return v < lo ? lo : v > hi ? hi : v }

/** AudioWorklet грузим из blob: так работает и в dev, и в упакованном приложении. */
async function addModuleFromSource(ctx, source) {
  const url = URL.createObjectURL(new Blob([source], { type: 'text/javascript' }))
  try {
    await ctx.audioWorklet.addModule(url)
  } finally {
    URL.revokeObjectURL(url)
  }
}

/**
 * Самопроверка DSP: рендерит воркл-узлы офлайн и возвращает измерения.
 * Не зависит от наличия звуковой карты — годится и для тестов, и для отладки.
 */
export async function selfTest(custom) {
  const fs = 48000
  const len = fs * 0.5
  const off = new OfflineAudioContext({ numberOfChannels: 2, length: len, sampleRate: fs })
  await addModuleFromSource(off, spatializerSrc)
  await addModuleFromSource(off, reverbSrc)

  const spat = new AudioWorkletNode(off, 'd3-spatializer', {
    numberOfInputs: 1, numberOfOutputs: 2, outputChannelCount: [2, 1],
    channelCount: 1, channelCountMode: 'explicit',
  })
  const rev = new AudioWorkletNode(off, 'd3-reverb', {
    numberOfInputs: 1, numberOfOutputs: 1, outputChannelCount: [2],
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

  const wetGain = off.createGain()
  wetGain.gain.value = 1
  spat.connect(off.destination, 0)
  spat.connect(rev, 1).connect(wetGain).connect(off.destination)

  spat.port.postMessage(custom || {
    type: 'taps',
    taps: [{ dl: 0.0035, dr: 0.0028, gl: 0.35, gr: 1.0, fl: 3000, fr: 18000, notch: 0, notchDb: 0 }],
    send: 0.35,
    doppler: true,
  })
  rev.port.postMessage({ type: 'params', delays: [520, 630, 760, 900, 1050, 1190, 1350, 1520], rt60: 1.2, damp: 0.4, predelay: 240, wet: 1 })

  const out = await off.startRendering()
  const L = out.getChannelData(0)
  const R = out.getChannelData(1)
  const rms = (a, from, to) => {
    let s = 0
    for (let i = from; i < to; i++) s += a[i] * a[i]
    return Math.sqrt(s / (to - from))
  }
  const firstNonZero = (a) => {
    for (let i = 0; i < a.length; i++) if (Math.abs(a[i]) > 1e-4) return i
    return -1
  }
  return {
    rmsL: rms(L, 0, len),
    rmsR: rms(R, 0, len),
    onsetL: firstNonZero(L),
    onsetR: firstNonZero(R),
    itdSamples: firstNonZero(L) - firstNonZero(R),
    tailRms: rms(L, len - 2400, len),
  }
}
