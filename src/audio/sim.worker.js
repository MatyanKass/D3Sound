/**
 * Фоновый расчёт звукового поля: симуляция частиц по полосам и сборка
 * импульсной характеристики. Вынесен в Worker, чтобы кадры не проседали —
 * прогон с сотнями отражений занимает десятки миллисекунд.
 */
import { runSimJob } from './sim-job.js'

self.onmessage = (e) => {
  const m = e.data
  if (!m || m.type !== 'run') return
  try {
    const msg = runSimJob(m)
    self.postMessage(msg, [msg.left.buffer, msg.right.buffer])
  } catch (err) {
    self.postMessage({ type: 'error', id: m.id, message: String((err && err.message) || err) })
  }
}
