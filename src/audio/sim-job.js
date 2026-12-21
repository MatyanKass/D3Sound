/**
 * Один прогон «симуляция → ИХ» в виде сообщения. Общий для воркера и
 * запасного пути без воркера, чтобы ответы совпадали (в т. ч. energy для DRR).
 * stats.totalMs учитывает и синтез ИХ — по нему подстраивается бюджет лучей.
 */
import { simulate } from './simulation.js'
import { buildIR } from './ir.js'

const now = () => (typeof performance !== 'undefined' ? performance.now() : Date.now())

export function runSimJob(m) {
  const t0 = now()
  const sim = simulate(m.scene, m.S, m.L, m.c, m.airDb, m.sim)
  const t1 = now()
  const ir = buildIR(sim, { ...m.ir, scale: 2 / (m.sim.receiver || 0.5) })
  const irMs = now() - t1
  const simMs = sim.stats && sim.stats.ms > 0 ? sim.stats.ms : t1 - t0
  return {
    type: 'ir',
    id: m.id,
    left: ir.left,
    right: ir.right,
    seconds: ir.seconds,
    peak: ir.peak,
    energy: ir.energy,
    empty: ir.empty,
    rt60: Array.from(sim.rt60),
    stats: { ...sim.stats, irMs, totalMs: simMs + irMs },
    samples: m.wantSamples ? sim.samples : [],
  }
}

/** Ответ на устаревший запрос (геометрия могла смениться) — не применять. */
export function isStaleSimResult(msg, latestId) {
  return !!msg && typeof msg.id === 'number' && msg.id !== latestId
}
