/**
 * Фоновый расчёт звукового поля: симуляция частиц по полосам и сборка
 * импульсной характеристики. Вынесен в Worker, чтобы кадры не проседали —
 * прогон с сотнями отражений занимает десятки миллисекунд.
 */
import { simulate } from './simulation.js'
import { buildIR } from './ir.js'

self.onmessage = (e) => {
  const m = e.data
  if (!m || m.type !== 'run') return
  try {
    const sim = simulate(m.scene, m.S, m.L, m.c, m.airDb, m.sim)
    const ir = buildIR(sim, { ...m.ir, scale: 2 / (m.sim.receiver || 0.5) })
    self.postMessage({
      type: 'ir',
      id: m.id,
      left: ir.left,
      right: ir.right,
      seconds: ir.seconds,
      peak: ir.peak,
      energy: ir.energy,
      empty: ir.empty,
      rt60: Array.from(sim.rt60),
      stats: sim.stats,
      samples: m.wantSamples ? sim.samples : [],
    }, [ir.left.buffer, ir.right.buffer])
  } catch (err) {
    self.postMessage({ type: 'error', id: m.id, message: String((err && err.message) || err) })
  }
}
