/**
 * Временный аудио-движок (заглушка).
 *
 * Задача этого модуля сейчас — доказать, что геометрия сцены доезжает до звука:
 * PannerNode + позиция/ориентация слушателя + грубая реверберация из RT60 комнаты.
 * Тестовый сигнал — короткие импульсы в такт визуальным волнам.
 *
 * Полноценная система (HRTF-база, зеркальные источники, окклюзия, доплер,
 * частотно-зависимое поглощение) заменит этот файл целиком.
 */
import { sabineRT60 } from '../state.js'

export function createAudioEngine() {
  let ctx = null
  let master = null
  let panner = null
  let dry = null
  let wet = null
  let convolver = null
  let nextBlip = 0
  let irKey = ''

  function ensure() {
    if (ctx) return ctx
    const AC = window.AudioContext || window.webkitAudioContext
    if (!AC) return null
    ctx = new AC()

    master = ctx.createGain()
    master.gain.value = 0
    master.connect(ctx.destination)

    panner = ctx.createPanner()
    panner.panningModel = 'HRTF'
    panner.distanceModel = 'inverse'
    panner.coneInnerAngle = 360

    dry = ctx.createGain()
    wet = ctx.createGain()
    convolver = ctx.createConvolver()

    panner.connect(dry).connect(master)
    panner.connect(convolver).connect(wet).connect(master)
    return ctx
  }

  /** Импульсная характеристика из RT60: экспоненциально затухающий шум. */
  function buildIR(rt60) {
    const len = Math.max(1, Math.floor(ctx.sampleRate * Math.min(6, Math.max(0.05, rt60))))
    const buf = ctx.createBuffer(2, len, ctx.sampleRate)
    for (let ch = 0; ch < 2; ch++) {
      const data = buf.getChannelData(ch)
      for (let i = 0; i < len; i++) {
        const t = i / ctx.sampleRate
        data[i] = (Math.random() * 2 - 1) * Math.pow(10, -3 * t / rt60)
      }
    }
    convolver.buffer = buf
  }

  function setPos(node, prefix, x, y, z) {
    const t = ctx.currentTime
    if (node[prefix + 'X']) {
      node[prefix + 'X'].setValueAtTime(x, t)
      node[prefix + 'Y'].setValueAtTime(y, t)
      node[prefix + 'Z'].setValueAtTime(z, t)
    } else if (prefix === 'position' && node.setPosition) {
      node.setPosition(x, y, z)
    } else if (prefix === 'orientation' && node.setOrientation) {
      node.setOrientation(x, y, z)
    }
  }

  /** Синхронизировать параметры движка со сценой. */
  function sync(state) {
    const a = state.audio
    if (!a.enabled) {
      if (master) master.gain.value = 0
      return
    }
    if (!ensure()) return
    if (ctx.state === 'suspended') ctx.resume()

    master.gain.value = a.master
    panner.panningModel = a.hrtf ? 'HRTF' : 'equalpower'
    panner.distanceModel = a.model
    panner.refDistance = a.refDistance
    panner.rolloffFactor = a.rolloff
    panner.maxDistance = a.maxDistance
    setPos(panner, 'position', state.source.x, state.source.y, state.source.z)

    const l = state.listener
    const yaw = l.yaw * Math.PI / 180
    const pitch = l.pitch * Math.PI / 180
    setPos(ctx.listener, 'position', l.x, l.y, l.z)
    const fx = -Math.sin(yaw) * Math.cos(pitch)
    const fy = Math.sin(pitch)
    const fz = -Math.cos(yaw) * Math.cos(pitch)
    if (ctx.listener.forwardX) {
      const t = ctx.currentTime
      ctx.listener.forwardX.setValueAtTime(fx, t)
      ctx.listener.forwardY.setValueAtTime(fy, t)
      ctx.listener.forwardZ.setValueAtTime(fz, t)
      ctx.listener.upX.setValueAtTime(0, t)
      ctx.listener.upY.setValueAtTime(1, t)
      ctx.listener.upZ.setValueAtTime(0, t)
    } else if (ctx.listener.setOrientation) {
      ctx.listener.setOrientation(fx, fy, fz, 0, 1, 0)
    }

    const rt60 = sabineRT60(state.room)
    const key = rt60.toFixed(2)
    if (a.reverb && key !== irKey) { buildIR(rt60); irKey = key }
    wet.gain.value = a.reverb ? Math.min(0.6, rt60 * 0.25) : 0
    dry.gain.value = 1
  }

  /** Короткий импульс — в такт визуальным волнам. */
  function blip(state) {
    const t = ctx.currentTime
    const osc = ctx.createOscillator()
    const env = ctx.createGain()
    osc.type = 'triangle'
    osc.frequency.setValueAtTime(880, t)
    osc.frequency.exponentialRampToValueAtTime(440, t + 0.18)
    env.gain.setValueAtTime(0, t)
    env.gain.linearRampToValueAtTime(state.source.gain * 0.5, t + 0.01)
    env.gain.exponentialRampToValueAtTime(0.0001, t + 0.25)
    osc.connect(env).connect(panner)
    osc.start(t)
    osc.stop(t + 0.3)
  }

  function tick(dt, state) {
    sync(state)
    if (!state.audio.enabled || !ctx) return
    const period = 1.6 / Math.max(0.1, state.source.waveSpeed)
    if (ctx.currentTime >= nextBlip) {
      nextBlip = ctx.currentTime + period
      blip(state)
    }
  }

  return { tick, sync, get context() { return ctx } }
}
