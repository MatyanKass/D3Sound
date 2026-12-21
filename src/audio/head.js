const DEG = Math.PI / 180

/**
 * Перевод мирового направления в систему слушателя: x — вправо, y — вверх,
 * z — назад. Это обратный поворот к тому, что задаёт камеру и голову в сцене
 * (rotation.set(pitch, yaw, 0, 'YXZ')): взгляд = (−sin yaw, 0, −cos yaw).
 */
export function toListenerFrame(dir, listener) {
  const yaw = listener.yaw * DEG
  const pitch = listener.pitch * DEG
  const cy = Math.cos(yaw), sy = Math.sin(yaw)
  const x1 = dir[0] * cy - dir[2] * sy
  const z1 = dir[0] * sy + dir[2] * cy
  const cp = Math.cos(pitch), sp = Math.sin(pitch)
  const y2 = dir[1] * cp + z1 * sp
  const z2 = -dir[1] * sp + z1 * cp
  return [x1, y2, z2]
}

/**
 * Модель головы: межушная задержка (ITD) по Вудворту для сферы радиуса a.
 *
 * Берётся латеральный угол — угол между направлением на источник и
 * срединной плоскостью головы: θ = asin(x), где x — проекция единичного
 * направления на межушную ось (+ вправо). Он уже учитывает высоту
 * (x = sin(az)·cos(el)) и симметричен по перед/зад: источник на 150°
 * даёт тот же ITD, что на 30°, а строго сзади — ноль, без скачка знака.
 *
 * @param x  проекция направления на ось «лево → право», от −1 до 1
 * @returns ITD в секундах, > 0 — правое ухо слышит раньше
 */
export function woodworthItd(x, a, c) {
  const s = x < -1 ? -1 : x > 1 ? 1 : x
  const theta = Math.asin(Math.abs(s))
  const itd = (a / c) * (theta + Math.sin(theta))
  return s < 0 ? -itd : itd
}
