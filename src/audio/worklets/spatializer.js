/**
 * D3Sound — бинауральный спатиализатор (AudioWorklet, собственный DSP).
 *
 * Вход моно → два выхода:
 *   выход 0 (стерео) — прямой звук и ранние отражения;
 *   выход 1 (моно)   — сухая копия для свёрточного или FDN-ревербератора.
 *
 * Каждый путь звука — отвод из кольцевого буфера с дробной задержкой
 * (интерполяция Катмулла–Рома), отдельно для левого и правого уха. Отсюда
 * бесплатно берутся настоящая задержка распространения, ITD и доплер.
 *
 * Спектр отвода задаётся тремя полосами (низ / середина / верх, разделение
 * на 500 Гц и 4 кГц): так в звук попадают и тень головы, и поглощение
 * материалов, и потери в воздухе — каждое со своей частотной зависимостью.
 *
 * Пути приходят с устойчивым id: слот держится за путь, а не за индекс
 * в списке; пропавший путь плавно затухает, скачок задержки идёт
 * кроссфейдом, а не протяжкой головки (подробности — у констант ниже).
 *
 * Файл без импортов: грузится как модуль AudioWorklet.
 */

const MAX_TAPS = 64
const MAX_SLOTS = MAX_TAPS * 2      // снятые пути ещё звучат, пока затухают
const TWO_PI = Math.PI * 2
const XOVER_LOW = 500
const XOVER_HIGH = 4000

/*
 * Как меняется задержка пути.
 *
 * Плавное изменение задержки = доплер (головка чтения едет быстрее/медленнее).
 * Скорость головки ограничена: она никогда не идёт назад (звук задом
 * наперёд) и не уезжает в «бурундука». Скачок больше порога не тянется,
 * а отрабатывается кроссфейдом двух головок: старая затухает на прежней
 * задержке, новая нарастает уже на новой.
 *
 * «Доплер выкл»: скорость головки ограничена так, что сдвиг тона ниже
 * порога слышимости (≈5 центов), а всё, что не успевает, — кроссфейдом.
 * Задержка (время прихода, ITD) всё равно доходит до цели.
 */
const RATE_ON = 0.3                // макс. |dD/dn| с доплером (тон 0.7…1.3)
const JUMP_ON_SEC = 0.010          // больше — кроссфейд
const RATE_OFF = 0.003             // ≈5 центов
const JUMP_OFF_SEC = 0.00025
const XFADE_SEC = 0.012

class SpatializerProcessor extends AudioWorkletProcessor {
  constructor() {
    super()
    this.fs = sampleRate
    this.size = Math.ceil(this.fs * 1.5)
    this.buf = new Float32Array(this.size)
    this.w = 0

    // слоты держат пути по их id: путь не «переезжает» на чужую задержку,
    // когда соседний путь пропал или список пересортирован
    this.slots = []
    for (let i = 0; i < MAX_SLOTS; i++) this.slots.push(newSlot())
    this.ids = new Map()
    this.stamp = 0

    this.send = 0
    this.tsend = 0

    this.notch = { f: 8000, db: 0, tf: 8000, tdb: 0 }
    this.biqL = newBiquadState()
    this.biqR = newBiquadState()
    this.biqCoef = { b0: 1, b1: 0, b2: 0, a1: 0, a2: 0 }

    this.aLow = onePole(XOVER_LOW, this.fs)
    this.aHigh = onePole(XOVER_HIGH, this.fs)

    this.kGain = 1 - Math.exp(-1 / (0.006 * this.fs))
    this.kDelayFast = 1 - Math.exp(-1 / (0.0015 * this.fs))
    this.kDelaySlow = 1 - Math.exp(-1 / (0.008 * this.fs))
    this.doppler = true
    this.kBlock = 0.25
    this.xfStep = 1 / Math.max(1, XFADE_SEC * this.fs)

    this.running = true
    this.port.onmessage = (e) => this.onMessage(e.data)
  }

  /** Свободный слот: не занят путём и уже затих; иначе — самый тихий снятый. */
  allocSlot() {
    let quiet = -1, quietGain = Infinity
    for (let k = 0; k < MAX_SLOTS; k++) {
      const s = this.slots[k]
      if (s.assigned) continue
      if (!s.active) return k
      const g = gainSum(s)
      if (g < quietGain) { quietGain = g; quiet = k }
    }
    return quiet
  }

  onMessage(msg) {
    if (!msg) return
    if (msg.type === 'taps') {
      const list = msg.taps || []
      const n = Math.min(MAX_TAPS, list.length)
      const stamp = ++this.stamp
      let hasDirect = false
      for (let i = 0; i < n; i++) {
        const src = list[i]
        const id = src.id !== undefined ? src.id : '#' + i
        let k = this.ids.get(id)
        let fresh = false
        if (k === undefined) {
          k = this.allocSlot()
          if (k < 0) continue
          this.ids.set(id, k)
          fresh = true
        }
        const t = this.slots[k]
        t.seen = stamp
        t.tdl = clamp(src.dl * this.fs, 2, this.size - 8)
        t.tdr = clamp(src.dr * this.fs, 2, this.size - 8)
        t.tgl0 = src.gl[0]; t.tgl1 = src.gl[1]; t.tgl2 = src.gl[2]
        t.tgr0 = src.gr[0]; t.tgr1 = src.gr[1]; t.tgr2 = src.gr[2]
        t.direct = src.direct !== undefined ? !!src.direct : (src.id === undefined && i === 0)
        if (fresh) {
          t.id = id
          t.assigned = true
          t.active = true
          t.dl = t.tdl; t.dr = t.tdr
          t.xfOn = false; t.xf = 0
          t.gl0 = t.gl1 = t.gl2 = 0
          t.gr0 = t.gr1 = t.gr2 = 0
          t.loL = t.miL = t.loR = t.miR = 0
        }
        if (t.direct && !hasDirect) {
          hasDirect = true
          if (src.notch) { this.notch.tf = src.notch; this.notch.tdb = src.notchDb }
          else this.notch.tdb = 0
        }
      }
      if (!hasDirect) this.notch.tdb = 0
      // пропавшие пути не обрываются: уводим в ноль и дозвучиваем
      for (const t of this.slots) {
        if (!t.assigned || t.seen === stamp) continue
        this.ids.delete(t.id)
        t.assigned = false
        t.tgl0 = t.tgl1 = t.tgl2 = 0
        t.tgr0 = t.tgr1 = t.tgr2 = 0
      }
      this.tsend = msg.send || 0
      this.doppler = msg.doppler !== false
      return
    }
    if (msg.type === 'reset') {
      this.buf.fill(0)
      this.ids.clear()
      for (const t of this.slots) Object.assign(t, newSlot())
      return
    }
    if (msg.type === 'stop') this.running = false
  }

  process(inputs, outputs) {
    const out = outputs[0]
    const outL = out[0]
    const outR = out[1]
    const send = outputs[1] && outputs[1][0]
    const n = outL.length

    const input = inputs[0]
    const inA = input && input[0] ? input[0] : null
    const inB = input && input[1] ? input[1] : null

    const buf = this.buf
    const size = this.size
    const slots = this.slots

    this.notch.f += (this.notch.tf - this.notch.f) * this.kBlock
    this.notch.db += (this.notch.tdb - this.notch.db) * this.kBlock
    peakingCoefs(this.biqCoef, this.notch.f, this.notch.db, 1.6, this.fs)

    const kG = this.kGain
    const kD = this.doppler ? this.kDelaySlow : this.kDelayFast
    const maxRate = this.doppler ? RATE_ON : RATE_OFF
    const jump = (this.doppler ? JUMP_ON_SEC : JUMP_OFF_SEC) * this.fs
    const xfStep = this.xfStep
    const aLow = this.aLow
    const aHigh = this.aHigh

    // скачки задержки — кроссфейдом (проверка раз в блок)
    for (let i = 0; i < MAX_SLOTS; i++) {
      const t = slots[i]
      if (!t.active || t.xfOn) continue
      if (Math.abs(t.tdl - t.dl) <= jump && Math.abs(t.tdr - t.dr) <= jump) continue
      if (gainSum(t) < 1e-6) { t.dl = t.tdl; t.dr = t.tdr; continue }   // неслышно — просто переставить
      t.odl = t.dl; t.odr = t.dr
      t.dl = t.tdl; t.dr = t.tdr
      t.xf = 0
      t.xfOn = true
    }

    for (let s = 0; s < n; s++) {
      let x = 0
      if (inA) x = inB ? (inA[s] + inB[s]) * 0.5 : inA[s]
      buf[this.w] = x

      let dirL = 0, dirR = 0
      let accL = 0, accR = 0

      for (let i = 0; i < MAX_SLOTS; i++) {
        const t = slots[i]
        if (!t.active) continue

        t.gl0 += (t.tgl0 - t.gl0) * kG
        t.gl1 += (t.tgl1 - t.gl1) * kG
        t.gl2 += (t.tgl2 - t.gl2) * kG
        t.gr0 += (t.tgr0 - t.gr0) * kG
        t.gr1 += (t.tgr1 - t.gr1) * kG
        t.gr2 += (t.tgr2 - t.gr2) * kG

        const sumG = t.gl0 + t.gl1 + t.gl2 + t.gr0 + t.gr1 + t.gr2
        const sumT = t.tgl0 + t.tgl1 + t.tgl2 + t.tgr0 + t.tgr1 + t.tgr2
        if (sumG < 1e-7 && sumT < 1e-7) {
          if (!t.assigned) { t.active = false; t.xfOn = false }   // снятый путь затих
          continue
        }

        // головка чтения: сглаживание с ограничением скорости (никогда назад)
        let st = (t.tdl - t.dl) * kD
        t.dl += st > maxRate ? maxRate : st < -maxRate ? -maxRate : st
        st = (t.tdr - t.dr) * kD
        t.dr += st > maxRate ? maxRate : st < -maxRate ? -maxRate : st

        let sl = readTap(buf, size, this.w, t.dl)
        let sr = readTap(buf, size, this.w, t.dr)
        if (t.xfOn) {
          const a = t.xf
          sl = sl * a + readTap(buf, size, this.w, t.odl) * (1 - a)
          sr = sr * a + readTap(buf, size, this.w, t.odr) * (1 - a)
          t.xf += xfStep
          if (t.xf >= 1) { t.xf = 1; t.xfOn = false }
        }

        // левое ухо: три полосы двумя однополюсниками
        t.loL += aLow * (sl - t.loL)
        const restL = sl - t.loL
        t.miL += aHigh * (restL - t.miL)
        const hiL = restL - t.miL
        const vL = t.gl0 * t.loL + t.gl1 * t.miL + t.gl2 * hiL

        // правое ухо
        t.loR += aLow * (sr - t.loR)
        const restR = sr - t.loR
        t.miR += aHigh * (restR - t.miR)
        const hiR = restR - t.miR
        const vR = t.gr0 * t.loR + t.gr1 * t.miR + t.gr2 * hiR

        if (t.direct) { dirL += vL; dirR += vR }
        else { accL += vL; accR += vR }
      }

      if (this.notch.db < -0.2) {
        dirL = biquad(this.biqL, this.biqCoef, dirL)
        dirR = biquad(this.biqR, this.biqCoef, dirR)
      }

      outL[s] = dirL + accL
      outR[s] = dirR + accR

      this.send += (this.tsend - this.send) * kG
      if (send) send[s] = x * this.send

      this.w++
      if (this.w >= size) this.w = 0
    }

    return this.running
  }
}

/* ---------------- вспомогательные функции ---------------- */

function newSlot() {
  return {
    id: null, assigned: false, active: false, direct: false, seen: 0,
    dl: 64, dr: 64, tdl: 64, tdr: 64,
    odl: 64, odr: 64, xf: 0, xfOn: false,
    gl0: 0, gl1: 0, gl2: 0, tgl0: 0, tgl1: 0, tgl2: 0,
    gr0: 0, gr1: 0, gr2: 0, tgr0: 0, tgr1: 0, tgr2: 0,
    loL: 0, miL: 0, loR: 0, miR: 0,
  }
}

function gainSum(t) {
  return t.gl0 + t.gl1 + t.gl2 + t.gr0 + t.gr1 + t.gr2
}

/** Чтение из кольцевого буфера с дробной задержкой (Катмулл–Ром). */
function readTap(buf, size, w, delay) {
  let rp = w - delay
  while (rp < 0) rp += size
  while (rp >= size) rp -= size
  if (!(rp >= 0 && rp < size)) return 0
  const i1 = rp | 0
  const frac = rp - i1
  const i0 = i1 === 0 ? size - 1 : i1 - 1
  const i2 = i1 + 1 >= size ? 0 : i1 + 1
  const i3 = i2 + 1 >= size ? 0 : i2 + 1
  const y0 = buf[i0], y1 = buf[i1], y2 = buf[i2], y3 = buf[i3]
  const c1 = 0.5 * (y2 - y0)
  const c2 = y0 - 2.5 * y1 + 2 * y2 - 0.5 * y3
  const c3 = 0.5 * (y3 - y0) + 1.5 * (y1 - y2)
  return ((c3 * frac + c2) * frac + c1) * frac + y1
}

function onePole(fc, fs) {
  const a = 1 - Math.exp(-TWO_PI * fc / fs)
  return a > 1 ? 1 : a < 0.0001 ? 0.0001 : a
}

function newBiquadState() { return { x1: 0, x2: 0, y1: 0, y2: 0 } }

function biquad(st, c, x) {
  const y = c.b0 * x + c.b1 * st.x1 + c.b2 * st.x2 - c.a1 * st.y1 - c.a2 * st.y2
  st.x2 = st.x1; st.x1 = x
  st.y2 = st.y1; st.y1 = y
  return y
}

/** Peaking EQ (RBJ) — с отрицательным усилением работает как мягкий вырез. */
function peakingCoefs(out, f0, dbGain, Q, fs) {
  const A = Math.pow(10, dbGain / 40)
  const w0 = TWO_PI * Math.min(f0, fs * 0.45) / fs
  const alpha = Math.sin(w0) / (2 * Q)
  const cosw = Math.cos(w0)
  const a0 = 1 + alpha / A
  out.b0 = (1 + alpha * A) / a0
  out.b1 = (-2 * cosw) / a0
  out.b2 = (1 - alpha * A) / a0
  out.a1 = (-2 * cosw) / a0
  out.a2 = (1 - alpha / A) / a0
}

function clamp(v, lo, hi) { return v < lo ? lo : v > hi ? hi : v }

registerProcessor('d3-spatializer', SpatializerProcessor)
