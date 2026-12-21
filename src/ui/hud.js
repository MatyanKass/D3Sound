import { airOf, sabineRT60, sabineBands, roomModes } from '../state.js'
import { woodworthItd, toListenerFrame } from '../audio/head.js'

/**
 * Информационная панель: геометрия «источник ↔ слушатель» и простая
 * акустика комнаты. Всё считается из состояния — это первые кирпичи физики.
 */
export function createHUD(root) {
  root.innerHTML = `
    <h2>Телеметрия</h2>
    <div class="hud__row"><span>Дистанция</span><b data-k="dist">—</b></div>
    <div class="hud__row"><span>Азимут</span><b data-k="az">—</b></div>
    <div class="hud__row"><span>Возвышение</span><b data-k="el">—</b></div>
    <div class="hud__row"><span>Задержка</span><b data-k="delay">—</b></div>
    <div class="hud__row"><span>ITD (Вудворт)</span><b data-k="itd">—</b></div>
    <div class="hud__row"><span>Уровень 1/r</span><b data-k="spl">—</b></div>
    <hr>
    <h2>Комната</h2>
    <div class="hud__row"><span>Объём</span><b data-k="vol">—</b></div>
    <div class="hud__row"><span>RT60 500 Гц</span><b data-k="rt60">—</b></div>
    <div class="hud__row"><span>RT60 по полосам</span><b data-k="rt60b">—</b></div>
    <div class="hud__row"><span>Моды</span><b data-k="modes">—</b></div>
    <hr>
    <h2>Воздух</h2>
    <div class="hud__row"><span>Скорость звука</span><b data-k="c">—</b></div>
    <div class="hud__row"><span>Плотность</span><b data-k="rho">—</b></div>
    <div class="hud__row"><span>Импеданс ρc</span><b data-k="z">—</b></div>
    <div class="hud__row"><span>α 1/4/8 кГц</span><b data-k="alpha">—</b></div>
    <div class="hud__row"><span>Потеря в пути</span><b data-k="airloss">—</b></div>
    <hr>
    <h2>Движок</h2>
    <div class="hud__row"><span>Состояние</span><b data-k="eng">—</b></div>
    <div class="hud__row"><span>Путей звука</span><b data-k="paths">—</b></div>
    <div class="hud__row"><span>Хвост</span><b data-k="mode">—</b></div>
    <div class="hud__row"><span>Частиц / мс</span><b data-k="rays">—</b></div>
    <div class="hud__row"><span>Отражений на луч</span><b data-k="bounces">—</b></div>
    <div class="hud__row"><span>Длина ИХ</span><b data-k="ir">—</b></div>
    <div class="hud__row"><span>Прямой / поле</span><b data-k="drr">—</b></div>
    <div class="hud__row"><span>Перекрытие</span><b data-k="occ">—</b></div>
    <div class="hud__row"><span>Доплер</span><b data-k="dop">—</b></div>
    <div class="hud__row"><span>Латентность</span><b data-k="lat">—</b></div>
    <div class="hud__row"><span>Уровень</span><b data-k="lvl">—</b></div>
    <hr>
    <div class="hud__row"><span>FPS</span><b data-k="fps">—</b></div>
  `
  const out = {}
  for (const node of root.querySelectorAll('[data-k]')) out[node.dataset.k] = node

  let frames = 0, acc = 0, fps = 0

  function update(state, dt, metrics) {
    frames++; acc += dt
    if (acc >= 0.5) { fps = Math.round(frames / acc); frames = 0; acc = 0 }

    const s = state.source, l = state.listener, r = state.room
    const dx = s.x - l.x, dy = s.y - l.y, dz = s.z - l.z
    const dist = Math.hypot(dx, dy, dz)

    // в систему координат слушателя (перед = -Z при yaw = 0). Азимут — в плане,
    // без наклона головы; боковая проекция, а с ней и ITD, от наклона не зависят
    const [lx, , lz] = toListenerFrame([dx, dy, dz], { yaw: l.yaw, pitch: 0 })
    const az = Math.atan2(lx, -lz) * 180 / Math.PI
    const elev = dist > 1e-6 ? Math.asin(dy / dist) * 180 / Math.PI : 0

    const air = airOf(r)
    const c = air.c
    // та же модель, что в звуке: Вудворт по латеральному углу (вправо > 0)
    const itd = Math.abs(woodworthItd(dist > 1e-6 ? lx / dist : 0, l.headSize, c)) * 1000
    const spl = dist > 0.01 ? -20 * Math.log10(dist) : 0

    out.dist.textContent = dist.toFixed(2) + ' м'
    out.az.textContent = az.toFixed(0) + '° ' + (Math.abs(az) < 1 ? '' : az > 0 ? '➔ право' : 'лево ⬅')
    out.el.textContent = elev.toFixed(0) + '°'
    out.delay.textContent = (dist / c * 1000).toFixed(1) + ' мс'
    out.itd.textContent = itd.toFixed(3) + ' мс'
    out.spl.textContent = (spl >= 0 ? '+' : '') + spl.toFixed(1) + ' дБ'

    const vol = r.width * r.depth * r.height
    out.vol.textContent = vol.toFixed(1) + ' м³'
    out.rt60.textContent = sabineRT60(r).toFixed(2) + ' с'
    if (metrics && metrics.rt60) out.rt60.textContent += ' → ' + metrics.rt60.toFixed(2)
    out.rt60b.textContent = metrics && metrics.rt60Bands
      ? [0, 2, 4, 6].map((i) => metrics.rt60Bands[i].toFixed(1)).join(' / ')
      : sabineBands(r).filter((_, i) => [0, 2, 4, 6].includes(i)).map((v) => v.toFixed(1)).join(' / ')
    out.c.textContent = c.toFixed(1) + ' м/с'
    out.rho.textContent = air.rho.toFixed(3) + ' кг/м³'
    out.z.textContent = air.z.toFixed(0) + ' Па·с/м'
    out.alpha.textContent = air.alpha1k.toFixed(1) + '/' + air.alpha4k.toFixed(0) + '/' + air.alpha8k.toFixed(0) + ' дБ/км'
    out.airloss.textContent = (air.alphaAt(4000) * dist).toFixed(2) + ' дБ @4к'
    out.modes.textContent = roomModes(r, 3).map((m) => m.f.toFixed(0)).join(' / ') + ' Гц'
    if (metrics) {
      out.eng.textContent = metrics.state
      out.paths.textContent = metrics.paths ? String(metrics.paths) : '—'
      out.rays.textContent = metrics.rays ? metrics.rays + ' / ' + metrics.simMs + ' мс' : '—'
      out.bounces.textContent = metrics.avgBounces ? String(metrics.avgBounces) : '—'
      out.ir.textContent = metrics.irSeconds ? metrics.irSeconds.toFixed(2) + ' с' : '—'
      out.mode.textContent = metrics.mode || '—'
      out.occ.textContent = metrics.occlusionDb > 0.3 ? '−' + metrics.occlusionDb.toFixed(1) + ' дБ' : 'нет'
      out.drr.textContent = Number.isFinite(metrics.drrDb)
        ? (metrics.drrDb > 0 ? '+' : '') + metrics.drrDb.toFixed(1) + ' дБ' : '—'
      out.dop.textContent = Math.abs(metrics.doppler) < 0.5 ? '0 ц' : metrics.doppler.toFixed(0) + ' ц'
      out.lat.textContent = metrics.latency ? metrics.latency.toFixed(1) + ' мс' : '—'
      out.lvl.textContent = metrics.level > -119 ? metrics.level.toFixed(1) + ' дБ' : '—'
    }
    out.fps.textContent = String(fps)
  }

  return { update }
}
