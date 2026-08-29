/**
 * D3Sound — бинауральный спатиализатор (AudioWorklet, собственный DSP).
 *
 * Один моно-вход → два выхода:
 *   выход 0 (стерео) — прямой звук и ранние отражения, каждое ухо считается
 *                      отдельной линией задержки с собственной АЧХ;
 *   выход 1 (моно)   — посыл в поздний ревербератор.
 *
 * Каждый путь звука (прямой или отражение) — это отдельный отвод из кольцевого
 * буфера с дробной задержкой (интерполяция Катмулла–Рома). Отсюда бесплатно
 * получаются ITD и доплер: задержка плавно едет — высота тона едет вместе с ней.
 *
 * Файл не имеет импортов: он грузится как модуль AudioWorklet.
 */

const MAX_TAPS = 64
const TWO_PI = Math.PI * 2

class SpatializerProcessor extends AudioWorkletProcessor {
  constructor() {
    super()
    this.fs = sampleRate
    this.size = Math.ceil(this.fs * 1.5)
    this.buf = new Float32Array(this.size)
    this.w = 0

    this.taps = []
    for (let i = 0; i < MAX_TAPS; i++) {
      this.taps.push({
        active: false,
        dl: 64, dr: 64, tdl: 64, tdr: 64,      // задержки в семплах
        gl: 0, gr: 0, tgl: 0, tgr: 0,          // усиления
        fl: 20000, fr: 20000, tfl: 20000, tfr: 20000, // срез одного полюса, Гц
        al: 1, ar: 1,                          // коэффициенты фильтров
        zl: 0, zr: 0,                          // состояния фильтров
      })
    }
    this.count = 0

    // посыл в реверберацию
    this.send = 0
    this.tsend = 0

    // «ушная раковина»: подвижный вырез АЧХ прямого пути
    this.notch = { f: 8000, db: 0, tf: 8000, tdb: 0 }
    this.biqL = newBiquadState()
    this.biqR = newBiquadState()
    this.biqCoef = { b0: 1, b1: 0, b2: 0, a1: 0, a2: 0 }

    // сглаживание (постоянные времени)
    this.kGain = 1 - Math.exp(-1 / (0.006 * this.fs))
    this.kDelayFast = 1 - Math.exp(-1 / (0.0015 * this.fs))
    this.kDelaySlow = 1 - Math.exp(-1 / (0.008 * this.fs))
    this.kDelay = this.kDelaySlow
    this.kBlock = 0.25

    this.running = true
    this.port.onmessage = (e) => this.onMessage(e.data)
  }

  onMessage(msg) {
    if (!msg) return
    if (msg.type === 'taps') {
      const list = msg.taps
      this.count = Math.min(MAX_TAPS, list.length)
      for (let i = 0; i < this.count; i++) {
        const src = list[i]
        const t = this.taps[i]
        t.tdl = clamp(src.dl * this.fs, 2, this.size - 8)
        t.tdr = clamp(src.dr * this.fs, 2, this.size - 8)
        t.tgl = src.gl
        t.tgr = src.gr
        t.tfl = clamp(src.fl, 60, this.fs * 0.48)
        t.tfr = clamp(src.fr, 60, this.fs * 0.48)
        if (!t.active) {
          // новый отвод — стартуем на месте, чтобы не было щелчка
          t.dl = t.tdl; t.dr = t.tdr
          t.gl = 0; t.gr = 0
          t.fl = t.tfl; t.fr = t.tfr
          t.active = true
        }
        if (i === 0 && src.notch) {
          this.notch.tf = src.notch
          this.notch.tdb = src.notchDb
        } else if (i === 0) {
          this.notch.tdb = 0
        }
      }
      for (let i = this.count; i < MAX_TAPS; i++) {
        this.taps[i].tgl = 0
        this.taps[i].tgr = 0
      }
      this.tsend = msg.send || 0
      this.kDelay = msg.doppler === false ? this.kDelayFast : this.kDelaySlow
      return
    }
    if (msg.type === 'reset') {
      this.buf.fill(0)
      for (const t of this.taps) { t.zl = 0; t.zr = 0; t.gl = 0; t.gr = 0; t.active = false }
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
    const taps = this.taps
    const count = Math.max(1, this.count)

    // --- коэффициенты фильтров считаем раз в блок
    for (let i = 0; i < count; i++) {
      const t = taps[i]
      t.fl += (t.tfl - t.fl) * this.kBlock
      t.fr += (t.tfr - t.fr) * this.kBlock
      t.al = onePole(t.fl, this.fs)
      t.ar = onePole(t.fr, this.fs)
    }
    this.notch.f += (this.notch.tf - this.notch.f) * this.kBlock
    this.notch.db += (this.notch.tdb - this.notch.db) * this.kBlock
    peakingCoefs(this.biqCoef, this.notch.f, this.notch.db, 1.6, this.fs)

    const kG = this.kGain
    const kD = this.kDelay

    for (let s = 0; s < n; s++) {
      // моно-вход (стерео усредняем)
      let x = 0
      if (inA) x = inB ? (inA[s] + inB[s]) * 0.5 : inA[s]

      buf[this.w] = x

      let dirL = 0, dirR = 0
      let accL = 0, accR = 0

      for (let i = 0; i < count; i++) {
        const t = taps[i]

        t.gl += (t.tgl - t.gl) * kG
        t.gr += (t.tgr - t.gr) * kG
        if (t.gl < 1e-7 && t.gr < 1e-7 && t.tgl < 1e-7 && t.tgr < 1e-7) continue

        t.dl += (t.tdl - t.dl) * kD
        t.dr += (t.tdr - t.dr) * kD

        const sl = readTap(buf, size, this.w, t.dl)
        const sr = readTap(buf, size, this.w, t.dr)

        t.zl += t.al * (sl - t.zl)
        t.zr += t.ar * (sr - t.zr)

        if (i === 0) {
          dirL += t.zl * t.gl
          dirR += t.zr * t.gr
        } else {
          accL += t.zl * t.gl
          accR += t.zr * t.gr
        }
      }

      // вырез ушной раковины — только на прямом пути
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
  const c0 = y1
  const c1 = 0.5 * (y2 - y0)
  const c2 = y0 - 2.5 * y1 + 2 * y2 - 0.5 * y3
  const c3 = 0.5 * (y3 - y0) + 1.5 * (y1 - y2)
  return ((c3 * frac + c2) * frac + c1) * frac + c0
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
