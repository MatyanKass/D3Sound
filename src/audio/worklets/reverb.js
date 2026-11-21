/**
 * D3Sound — поздняя реверберация: сеть обратных связей (FDN) из восьми линий
 * с матрицей Адамара, демпфированием ВЧ и входной диффузией на аллпассах.
 *
 * Длины линий задаются из средней длины свободного пробега комнаты (4V/S),
 * затухание — из RT60. Лёгкая модуляция длин убирает металлический призвук.
 *
 * Вход: моно (посыл). Выход: стерео.
 */

const N = 8
const MAX_LINE = 0.6      // секунд на линию
const MAX_PREDELAY = 0.25 // секунд

class ReverbProcessor extends AudioWorkletProcessor {
  constructor() {
    super()
    this.fs = sampleRate

    this.lineSize = Math.ceil(this.fs * MAX_LINE)
    this.lines = []
    for (let i = 0; i < N; i++) {
      this.lines.push({ buf: new Float32Array(this.lineSize), w: 0, len: 1500 + i * 311, tlen: 1500 + i * 311, g: 0.7, lp: 0, phase: Math.random() * 6.283 })
    }

    this.pre = new Float32Array(Math.ceil(this.fs * MAX_PREDELAY) + 8)
    this.preW = 0
    this.preLen = Math.round(0.008 * this.fs)
    this.tPreLen = this.preLen

    // входная диффузия
    const scale = this.fs / 44100
    this.aps = [142, 379, 107, 277].map((d) => ({
      buf: new Float32Array(Math.max(8, Math.round(d * scale) + 4)),
      w: 0,
      len: Math.max(4, Math.round(d * scale)),
      g: 0.58,
    }))

    this.rt60 = 1.0
    this.damp = 0.35
    this.tdamp = 0.35
    this.wet = 1
    this.twet = 1
    this.modDepth = 2.5
    this.modRate = 0.12

    this.running = true
    this.port.onmessage = (e) => this.onMessage(e.data)
  }

  onMessage(msg) {
    if (!msg) return
    if (msg.type === 'params') {
      if (msg.delays) {
        for (let i = 0; i < N; i++) {
          this.lines[i].tlen = clamp(msg.delays[i], 32, this.lineSize - 8)
        }
      }
      if (msg.rt60 !== undefined) this.rt60 = Math.max(0.05, msg.rt60)
      if (msg.damp !== undefined) this.tdamp = clamp(msg.damp, 0.02, 0.98)
      this.recomputeGains()
      if (msg.wet !== undefined) this.twet = msg.wet
      if (msg.predelay !== undefined) this.tPreLen = clamp(msg.predelay, 1, this.pre.length - 8)
      return
    }
    if (msg.type === 'reset') {
      for (const l of this.lines) { l.buf.fill(0); l.lp = 0 }
      this.pre.fill(0)
      for (const ap of this.aps) ap.buf.fill(0)
      return
    }
    if (msg.type === 'stop') this.running = false
  }

  /**
   * Коэффициенты обратной связи из RT60. Демпфирующий фильтр в петле сам по себе
   * съедает энергию, поэтому вводим поправку — иначе хвост короче заданного.
   */
  recomputeGains() {
    const comp = 1 + 0.5 * (1 - this.tdamp)
    for (let i = 0; i < N; i++) {
      const L = this.lines[i].tlen
      this.lines[i].g = Math.pow(10, (-3 * L) / (this.rt60 * comp * this.fs))
    }
  }

  process(inputs, outputs) {
    const out = outputs[0]
    const outL = out[0]
    const outR = out[1]
    const n = outL.length
    const input = inputs[0]
    const inA = input && input[0] ? input[0] : null

    // параметры меняем плавно, раз в блок
    this.damp += (this.tdamp - this.damp) * 0.2
    this.wet += (this.twet - this.wet) * 0.2
    this.preLen += (this.tPreLen - this.preLen) * 0.2
    for (const l of this.lines) l.len += (l.tlen - l.len) * 0.05

    const v = this.v || (this.v = new Float32Array(N))   // без мусора в аудиопотоке
    const lines = this.lines
    const damp = this.damp
    const wet = this.wet
    const twoPi = Math.PI * 2

    for (let s = 0; s < n; s++) {
      const x = inA ? inA[s] : 0

      // предзадержка
      this.pre[this.preW] = x
      let pr = this.preW - this.preLen
      while (pr < 0) pr += this.pre.length
      let sig = readLinear(this.pre, pr)
      this.preW = (this.preW + 1) % this.pre.length

      // диффузия
      for (let i = 0; i < this.aps.length; i++) {
        const ap = this.aps[i]
        const rIdx = (ap.w + ap.buf.length - ap.len) % ap.buf.length
        const delayed = ap.buf[rIdx]
        const inp = sig - ap.g * delayed
        ap.buf[ap.w] = inp
        ap.w = (ap.w + 1) % ap.buf.length
        sig = delayed + ap.g * inp
      }

      // чтение линий с лёгкой модуляцией
      for (let i = 0; i < N; i++) {
        const l = lines[i]
        l.phase += (twoPi * this.modRate * (1 + i * 0.13)) / this.fs
        if (l.phase > twoPi) l.phase -= twoPi
        const len = l.len + Math.sin(l.phase) * this.modDepth
        let rp = l.w - len
        while (rp < 0) rp += this.lineSize
        let y = readLinear(l.buf, rp)
        l.lp += damp * (y - l.lp)
        v[i] = l.lp
      }

      // выход берём до обратной связи
      outL[s] = (v[0] - v[1] + v[2] - v[3]) * 0.35 * wet
      outR[s] = (v[4] - v[5] + v[6] - v[7]) * 0.35 * wet

      // матрица Адамара (быстрое преобразование) + затухание
      hadamard8(v)
      for (let i = 0; i < N; i++) {
        const l = lines[i]
        l.buf[l.w] = sig + v[i] * l.g
        l.w++
        if (l.w >= this.lineSize) l.w = 0
      }
    }

    return this.running
  }
}

function readLinear(buf, rp) {
  const size = buf.length
  // защита от краевого случая: после обёртки rp может оказаться ровно size
  if (rp >= size) rp -= size
  if (rp < 0) rp += size
  if (!(rp >= 0 && rp < size)) return 0
  const i0 = rp | 0
  const frac = rp - i0
  const i1 = i0 + 1 >= size ? 0 : i0 + 1
  return buf[i0] + (buf[i1] - buf[i0]) * frac
}

/** Быстрое преобразование Адамара 8×8, нормированное на 1/sqrt(8). */
function hadamard8(v) {
  for (let step = 1; step < N; step <<= 1) {
    for (let i = 0; i < N; i += step << 1) {
      for (let j = i; j < i + step; j++) {
        const a = v[j], b = v[j + step]
        v[j] = a + b
        v[j + step] = a - b
      }
    }
  }
  const norm = 0.35355339059
  for (let i = 0; i < N; i++) v[i] *= norm
}

function clamp(v, lo, hi) { return v < lo ? lo : v > hi ? hi : v }

registerProcessor('d3-reverb', ReverbProcessor)
