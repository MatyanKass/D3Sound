import * as THREE from 'three'

const MAX_MIRROR = 128     // сегментов для зеркальных отражений
const MAX_TRACE = 2048     // сегментов для трассируемых лучей

/**
 * Визуализация звукового поля:
 *   • зеркальные отражения — ломаная «источник → стена → слушатель», яркость по энергии;
 *   • трассировка — выборка лучей, цвет тускнеет с каждым отскоком.
 */
export class Rays {
  constructor(scene) {
    this.mirror = makeLines(MAX_MIRROR, 0.85)
    this.trace = makeLines(MAX_TRACE, 0.22)
    this.hits = new THREE.Points(
      new THREE.BufferGeometry().setAttribute('position', new THREE.BufferAttribute(new Float32Array(MAX_MIRROR * 3), 3)),
      new THREE.PointsMaterial({ size: 0.09, color: 0xf7b32b, transparent: true, opacity: 0.9, depthWrite: false })
    )
    this.hits.frustumCulled = false
    scene.add(this.mirror.mesh, this.trace.mesh, this.hits)
  }

  /** Зеркальные пути (из physics.computeImagePaths). */
  updateMirror(paths, state, visible) {
    this.mirror.mesh.visible = !!visible
    this.hits.visible = !!visible
    if (!visible || !paths || !paths.length) {
      this.mirror.geo.setDrawRange(0, 0)
      this.hits.geometry.setDrawRange(0, 0)
      return
    }

    const pos = this.mirror.geo.attributes.position.array
    const col = this.mirror.geo.attributes.color.array
    const hitPos = this.hits.geometry.attributes.position.array
    const S = [state.source.x, state.source.y, state.source.z]
    const L = [state.listener.x, state.listener.y, state.listener.z]

    let maxGain = 1e-6
    for (const p of paths) if (p.order > 0) maxGain = Math.max(maxGain, p.gain)

    let v = 0
    let h = 0
    for (const p of paths) {
      if (p.order === 0 || !p.hit || v + 4 > MAX_MIRROR * 2) continue
      const e = Math.min(1, Math.pow(p.gain / maxGain, 0.6))
      const r = 0.35 + 0.65 * e
      const g = 0.55 * e + 0.1
      const b = 0.15 + 0.25 * (1 - e)
      writeSegment(pos, col, v, S, p.hit, r, g, b, e); v += 2
      writeSegment(pos, col, v, p.hit, L, r, g, b, e); v += 2
      hitPos[h * 3] = p.hit[0]
      hitPos[h * 3 + 1] = p.hit[1]
      hitPos[h * 3 + 2] = p.hit[2]
      h++
    }

    this.mirror.geo.setDrawRange(0, v)
    this.mirror.geo.attributes.position.needsUpdate = true
    this.mirror.geo.attributes.color.needsUpdate = true
    this.hits.geometry.setDrawRange(0, h)
    this.hits.geometry.attributes.position.needsUpdate = true
  }

  /** Трассируемые лучи (выборка полилиний из raytracer). */
  updateTrace(samples, visible) {
    this.trace.mesh.visible = !!visible
    if (!visible || !samples || !samples.length) {
      this.trace.geo.setDrawRange(0, 0)
      return
    }
    const pos = this.trace.geo.attributes.position.array
    const col = this.trace.geo.attributes.color.array
    let v = 0
    for (const poly of samples) {
      for (let i = 0; i + 1 < poly.length; i++) {
        if (v + 2 > MAX_TRACE * 2) break
        const fade = Math.pow(0.62, i)
        writeSegment(pos, col, v, poly[i], poly[i + 1], 0.18 * fade, 0.55 * fade, 0.95 * fade, fade)
        v += 2
      }
    }
    this.trace.geo.setDrawRange(0, v)
    this.trace.geo.attributes.position.needsUpdate = true
    this.trace.geo.attributes.color.needsUpdate = true
  }
}

function makeLines(maxSegments, opacity) {
  const geo = new THREE.BufferGeometry()
  geo.setAttribute('position', new THREE.BufferAttribute(new Float32Array(maxSegments * 2 * 3), 3))
  geo.setAttribute('color', new THREE.BufferAttribute(new Float32Array(maxSegments * 2 * 3), 3))
  geo.setDrawRange(0, 0)
  const mesh = new THREE.LineSegments(
    geo,
    new THREE.LineBasicMaterial({ vertexColors: true, transparent: true, opacity, depthWrite: false, blending: THREE.AdditiveBlending })
  )
  mesh.frustumCulled = false
  return { geo, mesh }
}

function writeSegment(pos, col, v, a, b, r, g, bl, e) {
  const i = v * 3
  pos[i] = a[0]; pos[i + 1] = a[1]; pos[i + 2] = a[2]
  pos[i + 3] = b[0]; pos[i + 4] = b[1]; pos[i + 5] = b[2]
  const dim = 0.25 + 0.75 * e
  col[i] = r * dim; col[i + 1] = g * dim; col[i + 2] = bl * dim
  col[i + 3] = r * dim; col[i + 4] = g * dim; col[i + 5] = bl * dim
}
