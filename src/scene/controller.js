import * as THREE from 'three'
import { buildAcousticScene } from '../audio/geometry.js'
import { meshBlocked } from '../audio/mesh.js'

const DEG = Math.PI / 180

/**
 * Перемещение по комнате от первого лица.
 *
 * Режимы:
 *   orbit — обычная орбитальная камера (слушатель двигается гизмо и слайдерами);
 *   walk  — ходьба: горизонтальное движение, фиксированная высота глаз, покачивание;
 *   drone — полёт: движение в ту сторону, куда смотришь, плюс подъём/спуск.
 *
 * Позиция и поворот пишутся прямо в state.listener — движок звука берёт их оттуда.
 */
export function createController(view, api) {
  const canvas = view.renderer.domElement
  const keys = new Set()
  const velocity = new THREE.Vector3()

  let mode = 'orbit'
  let locked = false
  let bobPhase = 0
  let collision = null

  const state = () => api.getState()

  /* ---------- ввод ---------- */

  addEventListener('keydown', (e) => {
    if (e.target.matches && e.target.matches('input, select, textarea')) return
    keys.add(e.code)
    if (mode !== 'orbit' && ['Space', 'ArrowUp', 'ArrowDown', 'ArrowLeft', 'ArrowRight'].includes(e.code)) e.preventDefault()
  })
  addEventListener('keyup', (e) => keys.delete(e.code))
  addEventListener('blur', () => keys.clear())

  document.addEventListener('pointerlockchange', () => {
    locked = document.pointerLockElement === canvas
    api.onLockChange?.(locked)
    if (!locked) keys.clear()
  })

  canvas.addEventListener('mousemove', (e) => {
    if (!locked || mode === 'orbit') return
    const s = state().movement.sensitivity
    const l = state().listener
    let yaw = l.yaw - e.movementX * s
    let pitch = l.pitch - e.movementY * s
    yaw = ((yaw + 180) % 360 + 360) % 360 - 180
    pitch = clamp(pitch, -85, 85)
    api.patch({ 'listener.yaw': Math.round(yaw * 10) / 10, 'listener.pitch': Math.round(pitch * 10) / 10 })
  })

  canvas.addEventListener('mousedown', () => {
    if (mode !== 'orbit' && !locked) canvas.requestPointerLock()
  })

  /* ---------- столкновения ---------- */

  function invalidate() { collision = null }

  function ensureCollision() {
    if (!collision) collision = buildAcousticScene(state())
    return collision
  }

  /** Не пускаем сквозь стены и объекты: комната — клэмп, объекты — выталкивание. */
  function resolve(pos, radius, from) {
    const scene = ensureCollision()
    if (scene.mesh) {
      // геометрия уровня: движение проверяем по осям, чтобы скользить вдоль стен
      if (from && state().movement.collide) {
        const axes = [[1, 0, 0], [0, 1, 0], [0, 0, 1]]
        const target = [pos.x, pos.y, pos.z]
        const cur = [from.x, from.y, from.z]
        for (let a = 0; a < 3; a++) {
          const delta = target[a] - cur[a]
          if (Math.abs(delta) < 1e-5) continue
          const dir = axes[a].map((v) => v * Math.sign(delta))
          const len = Math.abs(delta) + radius
          if (meshBlocked(scene.mesh, cur[0], cur[1], cur[2], dir[0], dir[1], dir[2], len)) {
            target[a] = cur[a]
          } else {
            cur[a] = target[a]
          }
        }
        pos.set(target[0], target[1], target[2])
      }
    } else {
      const r = state().room
      const margin = radius
      pos.x = clamp(pos.x, -r.width / 2 + margin, r.width / 2 - margin)
      pos.z = clamp(pos.z, -r.depth / 2 + margin, r.depth / 2 - margin)
      pos.y = clamp(pos.y, 0.25, r.height - 0.15)
    }
    if (!state().movement.collide) return pos

    for (const obj of scene.objects) {
      if (obj.shape === 'sphere') {
        const dx = pos.x - obj.center[0], dy = pos.y - obj.center[1], dz = pos.z - obj.center[2]
        const d = Math.hypot(dx, dy, dz)
        const min = obj.radius + radius
        if (d < min && d > 1e-6) {
          const k = (min - d) / d
          pos.x += dx * k; pos.y += dy * k; pos.z += dz * k
        }
        continue
      }
      // коробка / цилиндр — выталкиваем по наименьшему проникновению в локальных осях
      const rel = [pos.x - obj.center[0], pos.y - obj.center[1], pos.z - obj.center[2]]
      const local = [
        obj.rot[0][0] * rel[0] + obj.rot[1][0] * rel[1] + obj.rot[2][0] * rel[2],
        obj.rot[0][1] * rel[0] + obj.rot[1][1] * rel[1] + obj.rot[2][1] * rel[2],
        obj.rot[0][2] * rel[0] + obj.rot[1][2] * rel[1] + obj.rot[2][2] * rel[2],
      ]
      const half = [obj.half[0] + radius, obj.half[1] + radius, obj.half[2] + radius]
      if (Math.abs(local[0]) > half[0] || Math.abs(local[1]) > half[1] || Math.abs(local[2]) > half[2]) continue
      let axis = 0
      let best = Infinity
      for (let i = 0; i < 3; i++) {
        const pen = half[i] - Math.abs(local[i])
        if (pen < best) { best = pen; axis = i }
      }
      local[axis] = Math.sign(local[axis] || 1) * half[axis]
      const world = [
        obj.rot[0][0] * local[0] + obj.rot[0][1] * local[1] + obj.rot[0][2] * local[2],
        obj.rot[1][0] * local[0] + obj.rot[1][1] * local[1] + obj.rot[1][2] * local[2],
        obj.rot[2][0] * local[0] + obj.rot[2][1] * local[1] + obj.rot[2][2] * local[2],
      ]
      pos.set(obj.center[0] + world[0], obj.center[1] + world[1], obj.center[2] + world[2])
    }
    return pos
  }

  /* ---------- режимы ---------- */

  function setMode(next) {
    if (next === mode) return
    mode = next
    velocity.set(0, 0, 0)
    if (mode === 'orbit') {
      if (document.pointerLockElement === canvas) document.exitPointerLock()
      view.controls.enabled = true
      view.transform.enabled = true
      api.onModeChange?.(mode)
      return
    }
    view.controls.enabled = false
    view.transform.enabled = false
    view.transform.detach()
    const m = state().movement
    if (mode === 'walk') api.patch({ 'listener.y': round(m.eyeHeight) })
    api.onModeChange?.(mode)
  }

  /* ---------- кадр ---------- */

  function update(dt) {
    if (mode === 'orbit') return

    const m = state().movement
    const l = state().listener
    const yaw = l.yaw * DEG
    const pitch = l.pitch * DEG

    const run = keys.has('ShiftLeft') || keys.has('ShiftRight')
    const speed = mode === 'walk' ? (run ? m.runSpeed : m.walkSpeed) : m.droneSpeed * (run ? 1.8 : 1)

    let ax = 0, ay = 0, az = 0
    const fwd = keys.has('KeyW') || keys.has('ArrowUp')
    const back = keys.has('KeyS') || keys.has('ArrowDown')
    const left = keys.has('KeyA') || keys.has('ArrowLeft')
    const right = keys.has('KeyD') || keys.has('ArrowRight')
    const up = keys.has('Space')
    const down = keys.has('ControlLeft') || keys.has('KeyC')

    // направление взгляда: в дроне летим и по вертикали
    const cp = mode === 'drone' ? Math.cos(pitch) : 1
    const fx = -Math.sin(yaw) * cp
    const fz = -Math.cos(yaw) * cp
    const fy = mode === 'drone' ? Math.sin(pitch) : 0
    const rx = Math.cos(yaw)
    const rz = -Math.sin(yaw)

    if (fwd) { ax += fx; ay += fy; az += fz }
    if (back) { ax -= fx; ay -= fy; az -= fz }
    if (right) { ax += rx; az += rz }
    if (left) { ax -= rx; az -= rz }
    if (mode === 'drone') {
      if (up) ay += 1
      if (down) ay -= 1
    }

    const len = Math.hypot(ax, ay, az)
    const target = new THREE.Vector3()
    if (len > 1e-6) target.set((ax / len) * speed, (ay / len) * speed, (az / len) * speed)

    // разгон/торможение: в ходьбе резче, в дроне плавнее
    const accel = mode === 'walk' ? 14 : 4.5
    velocity.lerp(target, Math.min(1, accel * dt))
    if (velocity.lengthSq() < 1e-6) velocity.set(0, 0, 0)

    const pos = new THREE.Vector3(l.x, l.y, l.z)
    pos.addScaledVector(velocity, dt)
    if (mode === 'walk') pos.y = m.eyeHeight

    resolve(pos, 0.28, { x: l.x, y: l.y, z: l.z })

    const moved = Math.hypot(pos.x - l.x, pos.y - l.y, pos.z - l.z)
    if (moved > 1e-5) {
      api.patch({
        'listener.x': round(pos.x),
        'listener.y': round(pos.y),
        'listener.z': round(pos.z),
      })
    }

    // покачивание головы при ходьбе — только для камеры, не для физики звука
    let bob = 0
    if (mode === 'walk' && m.headBob) {
      bobPhase += moved * 6.5
      bob = Math.sin(bobPhase) * 0.022 * Math.min(1, velocity.length())
    }

    view.camera.position.set(pos.x, pos.y + bob, pos.z)
    view.camera.rotation.set(pitch, yaw, 0, 'YXZ')
    view.controls.target.set(
      pos.x - Math.sin(yaw) * 2,
      pos.y + Math.sin(pitch) * 2,
      pos.z - Math.cos(yaw) * 2
    )
  }

  return {
    update,
    setMode,
    invalidate,
    requestLock: () => { if (mode !== 'orbit') canvas.requestPointerLock() },
    get mode() { return mode },
    get locked() { return locked },
  }
}

function clamp(v, lo, hi) { return v < lo ? lo : v > hi ? hi : v }
function round(v) { return Math.round(v * 1000) / 1000 }
