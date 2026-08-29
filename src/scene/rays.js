import * as THREE from 'three'

const MAX_SEGMENTS = 128

/**
 * Визуализация путей звука: ломаная «источник → точка отражения → слушатель».
 * Яркость сегмента — энергия пути, так сразу видно, какие стены дают
 * сильные ранние отражения.
 */
export class Rays {
  constructor(scene) {
    const positions = new Float32Array(MAX_SEGMENTS * 2 * 3)
    const colors = new Float32Array(MAX_SEGMENTS * 2 * 3)
    const geo = new THREE.BufferGeometry()
    geo.setAttribute('position', new THREE.BufferAttribute(positions, 3))
    geo.setAttribute('color', new THREE.BufferAttribute(colors, 3))
    geo.setDrawRange(0, 0)

    this.geo = geo
    this.mesh = new THREE.LineSegments(
      geo,
      new THREE.LineBasicMaterial({ vertexColors: true, transparent: true, opacity: 0.85, depthWrite: false })
    )
    this.mesh.frustumCulled = false
    scene.add(this.mesh)

    this.hits = new THREE.Points(
      new THREE.BufferGeometry().setAttribute('position', new THREE.BufferAttribute(new Float32Array(MAX_SEGMENTS * 3), 3)),
      new THREE.PointsMaterial({ size: 0.09, color: 0xf7b32b, transparent: true, opacity: 0.9, depthWrite: false })
    )
    this.hits.frustumCulled = false
    scene.add(this.hits)
  }

  /** paths — из physics.computePaths; отрисовываем только отражения. */
  update(paths, state, visible) {
    this.mesh.visible = !!visible
    this.hits.visible = !!visible
    if (!visible || !paths || !paths.length) {
      this.geo.setDrawRange(0, 0)
      this.hits.geometry.setDrawRange(0, 0)
      return
    }

    const pos = this.geo.attributes.position.array
    const col = this.geo.attributes.color.array
    const hitPos = this.hits.geometry.attributes.position.array
    const S = [state.source.x, state.source.y, state.source.z]
    const L = [state.listener.x, state.listener.y, state.listener.z]

    // нормируем яркость по самому сильному отражению
    let maxGain = 1e-6
    for (const p of paths) if (p.order > 0) maxGain = Math.max(maxGain, p.gain)

    let v = 0
    let h = 0
    for (const p of paths) {
      if (p.order === 0 || !p.hit || v + 2 > MAX_SEGMENTS * 2) continue
      const e = Math.min(1, Math.pow(p.gain / maxGain, 0.6))
      const r = 0.35 + 0.65 * e
      const g = 0.55 * e + 0.1
      const b = 0.15 + 0.25 * (1 - e)

      writeSegment(pos, col, v, S, p.hit, r, g, b, e)
      v += 2
      writeSegment(pos, col, v, p.hit, L, r, g, b, e)
      v += 2

      hitPos[h * 3] = p.hit[0]
      hitPos[h * 3 + 1] = p.hit[1]
      hitPos[h * 3 + 2] = p.hit[2]
      h++
    }

    this.geo.setDrawRange(0, v)
    this.geo.attributes.position.needsUpdate = true
    this.geo.attributes.color.needsUpdate = true
    this.hits.geometry.setDrawRange(0, h)
    this.hits.geometry.attributes.position.needsUpdate = true
  }
}

function writeSegment(pos, col, v, a, b, r, g, bl, e) {
  const i = v * 3
  pos[i] = a[0]; pos[i + 1] = a[1]; pos[i + 2] = a[2]
  pos[i + 3] = b[0]; pos[i + 4] = b[1]; pos[i + 5] = b[2]
  const dim = 0.25 + 0.75 * e
  col[i] = r * dim; col[i + 1] = g * dim; col[i + 2] = bl * dim
  col[i + 3] = r * dim; col[i + 4] = g * dim; col[i + 5] = bl * dim
}
