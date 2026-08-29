/**
 * Тестовые сигналы. Для оценки пространственности лучше всего работают
 * широкополосные: розовый шум и щелчки дают уху и ITD, и спектральные подсказки.
 */

export const SIGNALS = {
  pink:   'Розовый шум',
  clicks: 'Щелчки',
  sweep:  'Свип 100 Гц → 8 кГц',
  sine:   'Синус',
  file:   'Файл…',
}

/** Розовый шум (фильтр Пола Келлета) — 4 секунды бесшовной петли. */
export function pinkNoiseBuffer(ctx, seconds = 4) {
  const len = Math.floor(ctx.sampleRate * seconds)
  const buf = ctx.createBuffer(1, len, ctx.sampleRate)
  const d = buf.getChannelData(0)
  let b0 = 0, b1 = 0, b2 = 0, b3 = 0, b4 = 0, b5 = 0, b6 = 0
  for (let i = 0; i < len; i++) {
    const white = Math.random() * 2 - 1
    b0 = 0.99886 * b0 + white * 0.0555179
    b1 = 0.99332 * b1 + white * 0.0750759
    b2 = 0.96900 * b2 + white * 0.1538520
    b3 = 0.86650 * b3 + white * 0.3104856
    b4 = 0.55000 * b4 + white * 0.5329522
    b5 = -0.7616 * b5 - white * 0.0168980
    d[i] = (b0 + b1 + b2 + b3 + b4 + b5 + b6 + white * 0.5362) * 0.11
    b6 = white * 0.115926
  }
  // сглаживание стыка петли
  const fade = Math.min(400, len >> 4)
  for (let i = 0; i < fade; i++) {
    const k = i / fade
    d[i] *= k
    d[len - 1 - i] *= k
  }
  return buf
}

/** Щелчки: короткие импульсы с интервалом period секунд. */
export function clickBuffer(ctx, period = 0.7) {
  const len = Math.floor(ctx.sampleRate * period)
  const buf = ctx.createBuffer(1, len, ctx.sampleRate)
  const d = buf.getChannelData(0)
  const burst = Math.floor(ctx.sampleRate * 0.004)
  for (let i = 0; i < burst; i++) {
    const env = Math.exp(-i / (burst * 0.28))
    d[i] = (Math.random() * 2 - 1) * env * 0.8
  }
  return buf
}

/** Одиночный щелчок для замера времени прихода. */
export function impulseBuffer(ctx) {
  const len = Math.floor(ctx.sampleRate * 0.03)
  const buf = ctx.createBuffer(1, len, ctx.sampleRate)
  const d = buf.getChannelData(0)
  const burst = Math.floor(ctx.sampleRate * 0.003)
  let lp = 0
  for (let i = 0; i < burst; i++) {
    const env = Math.exp(-i / (burst * 0.22))
    lp += 0.5 * ((Math.random() * 2 - 1) - lp)
    d[i] = lp * env
  }
  return buf
}

/** Логарифмический свип — слышно, как комната окрашивает разные частоты. */
export function sweepBuffer(ctx, seconds = 3, f0 = 100, f1 = 8000) {
  const len = Math.floor(ctx.sampleRate * seconds)
  const buf = ctx.createBuffer(1, len, ctx.sampleRate)
  const d = buf.getChannelData(0)
  const k = Math.log(f1 / f0)
  for (let i = 0; i < len; i++) {
    const t = i / ctx.sampleRate
    const phase = (2 * Math.PI * f0 * seconds / k) * (Math.exp((t / seconds) * k) - 1)
    const env = Math.min(1, t * 20) * Math.min(1, (seconds - t) * 4)
    d[i] = Math.sin(phase) * env * 0.35
  }
  return buf
}

/**
 * Источник сигнала как единый узел. Возвращает { node, stop } — node уже запущен.
 */
export function createSignalNode(ctx, type, opts = {}) {
  if (type === 'sine') {
    const osc = ctx.createOscillator()
    osc.type = 'sine'
    osc.frequency.value = opts.freq || 440
    const g = ctx.createGain()
    g.gain.value = 0.3
    osc.connect(g)
    osc.start()
    return { node: g, stop: () => { try { osc.stop() } catch {} osc.disconnect(); g.disconnect() } }
  }

  let buffer = opts.buffer
  if (!buffer) {
    if (type === 'clicks') buffer = clickBuffer(ctx)
    else if (type === 'sweep') buffer = sweepBuffer(ctx)
    else buffer = pinkNoiseBuffer(ctx)
  }

  const src = ctx.createBufferSource()
  src.buffer = buffer
  src.loop = true
  const g = ctx.createGain()
  g.gain.value = type === 'file' ? 0.9 : type === 'clicks' ? 0.9 : 0.5
  src.connect(g)
  src.start()
  return { node: g, stop: () => { try { src.stop() } catch {} src.disconnect(); g.disconnect() } }
}

/** Загрузка звукового файла в AudioBuffer. */
export async function decodeFile(ctx, file) {
  const data = await file.arrayBuffer()
  return await ctx.decodeAudioData(data)
}
