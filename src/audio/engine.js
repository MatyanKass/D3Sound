/**
 * D3Sound Engine v1 — собственный движок объёмного звука.
 *
 * Граф:
 *   сигнал → [d3-spatializer] ─ выход 0 (стерео: прямой + ранние отражения) → сухая шина
 *                             └ выход 1 (моно посыл) → [d3-reverb] → мокрая шина
 *   шины → мастер → лимитер → выход
 *
 * Вся пространственная обработка своя: дробные линии задержки на каждое ухо
 * (ITD и доплер), теневой фильтр головы, вырез ушной раковины по высоте,
 * воздушное поглощение, зеркальные источники по геометрии комнаты,
 * FDN-реверберация с RT60 из материалов комнаты.
 */
import spatializerSrc from './worklets/spatializer.js?raw'
import reverbSrc from './worklets/reverb.js?raw'
import { computePaths, binauralTaps, reverbSend } from './physics.js'
import { sabineRT60, speedOfSound } from '../state.js'
import { createSignalNode, decodeFile } from './signals.js'

const LINE_RATIOS = [1.0, 1.21, 1.47, 1.73, 2.03, 2.29, 2.61, 2.93]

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

  let lastDelay = null
  let doppler = 0
  let metrics = { paths: 0, doppler: 0, rt60: 0, latency: 0, level: -120, state: 'off', sampleRate: 0, fileName: null }
  let lastPaths = []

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

      spat.connect(dry, 0).connect(master)
      spat.connect(reverb, 1).connect(wet).connect(master)
      analyser = ctx.createAnalyser()
      analyser.fftSize = 1024
      levelBuf = new Float32Array(analyser.fftSize)

      master.connect(limiter).connect(ctx.destination)
      limiter.connect(analyser)

      setSignal(state.audio.signal || 'pink', state)
      ready = true
    } catch (e) {
      console.error('[d3sound] не удалось запустить движок:', e)
      metrics.state = 'error: ' + e.message
    } finally {
      starting = false
    }
    return ready
  }

  /** Пересоздать источник сигнала. */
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

  /** Загрузить пользовательский файл и переключиться на него. */
  async function loadFile(file, state) {
    await ensure(state)
    if (!ctx) return null
    fileBuffer = await decodeFile(ctx, file)
    fileName = file.name
    metrics.fileName = fileName
    setSignal('file', state)
    return { name: fileName, duration: fileBuffer.duration }
  }

  /** Кадровое обновление: геометрия → параметры DSP. */
  function tick(dt, state) {
    const au = state.audio

    if (!au.enabled) {
      if (master) master.gain.setTargetAtTime(0, ctx.currentTime, 0.05)
      metrics.state = ready ? 'выключен' : 'off'
      metrics.paths = 0
      lastPaths = []
      return metrics
    }

    if (!ready) { ensure(state); return metrics }
    if (ctx.state === 'suspended') ctx.resume()

    // --- геометрия путей
    const info = computePaths(state, au.reflections ? (au.order || 1) : 0)
    const taps = binauralTaps(info, state)
    lastPaths = info.paths

    spat.port.postMessage({
      type: 'taps',
      taps: taps.map((t) => ({ dl: t.dl, dr: t.dr, gl: t.gl, gr: t.gr, fl: t.fl, fr: t.fr, notch: t.notch, notchDb: t.notchDb })),
      send: au.reverb ? reverbSend(state).level * au.reverbMix : 0,
      doppler: !!au.doppler,
    })

    // --- реверберация из геометрии и материалов
    const rt60 = Math.max(0.08, sabineRT60(state.room))
    const send = reverbSend(state)
    const c = speedOfSound(state.room.temperature)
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

    // --- метрики
    const direct = info.paths[0]
    if (direct && dt > 0) {
      const rate = lastDelay === null ? 0 : (direct.delay - lastDelay) / dt
      lastDelay = direct.delay
      const ratio = 1 / (1 + Math.max(-0.9, Math.min(0.9, rate)))
      const cents = 1200 * Math.log2(ratio)
      doppler += (cents - doppler) * 0.25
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
      level,
      doppler: au.doppler ? doppler : 0,
      rt60,
      latency: (ctx.baseLatency || 0) * 1000,
      state: 'работает',
      sampleRate: ctx.sampleRate,
      fileName,
    }
    return metrics
  }

  function stop() {
    if (master && ctx) master.gain.setTargetAtTime(0, ctx.currentTime, 0.05)
  }

  return {
    tick,
    stop,
    loadFile,
    setSignal: (type, state) => { if (ready) setSignal(type, state) },
    get paths() { return lastPaths },
    get metrics() { return metrics },
    get context() { return ctx },
    get nodes() { return { spat, reverb, dry, wet, master, limiter, signal } },
  }
}

/** AudioWorklet грузим из blob: так работает и в dev, и в упакованном file://. */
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

  // источник: белый шум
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

  // источник справа: правое ухо громче и раньше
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
