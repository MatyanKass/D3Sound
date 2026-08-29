import * as THREE from 'three'
import { MATERIALS } from '../state.js'

/**
 * Комната: пол, потолок, 4 стены (каждая — отдельный меш, чтобы позже
 * считать по ним отражения), рёбра каркаса и сетка.
 * Стены обращены внутрь: снаружи ближняя стена не рисуется — коробка «открыта».
 */
export class Room {
  constructor(scene) {
    this.group = new THREE.Group()
    this.group.name = 'room'
    scene.add(this.group)

    this.surfaces = {}
    for (const name of ['floor', 'ceiling', 'north', 'south', 'west', 'east']) {
      const mat = new THREE.MeshStandardMaterial({ side: THREE.FrontSide })
      const mesh = new THREE.Mesh(new THREE.PlaneGeometry(1, 1), mat)
      mesh.name = 'room:' + name
      mesh.receiveShadow = true
      mesh.userData.surface = name
      this.surfaces[name] = mesh
      this.group.add(mesh)
    }
    this.surfaces.floor.castShadow = false

    this.edges = new THREE.LineSegments(
      new THREE.EdgesGeometry(new THREE.BoxGeometry(1, 1, 1)),
      new THREE.LineBasicMaterial({ color: 0x4cc9f0, transparent: true, opacity: 0.35 })
    )
    this.group.add(this.edges)

    this.grid = new THREE.LineSegments(
      new THREE.BufferGeometry(),
      new THREE.LineBasicMaterial({ color: 0x4cc9f0, transparent: true, opacity: 0.22 })
    )
    this.grid.position.y = 0.004
    this.group.add(this.grid)

    this.axes = new THREE.AxesHelper(1)
    this.axes.position.y = 0.002
    this.group.add(this.axes)
  }

  /** Полное обновление по состоянию. */
  update(state) {
    const r = state.room
    const v = state.visual
    const { width: w, depth: d, height: h } = r

    const place = (name, geoW, geoH, pos, rot) => {
      const m = this.surfaces[name]
      m.geometry.dispose()
      m.geometry = new THREE.PlaneGeometry(geoW, geoH)
      m.position.set(pos[0], pos[1], pos[2])
      m.rotation.set(rot[0], rot[1], rot[2])
    }

    const HALF = Math.PI / 2
    place('floor', w, d, [0, 0, 0], [-HALF, 0, 0])
    place('ceiling', w, d, [0, h, 0], [HALF, 0, 0])
    place('north', w, h, [0, h / 2, -d / 2], [0, 0, 0])
    place('south', w, h, [0, h / 2, d / 2], [0, Math.PI, 0])
    place('west', d, h, [-w / 2, h / 2, 0], [0, HALF, 0])
    place('east', d, h, [w / 2, h / 2, 0], [0, -HALF, 0])

    this._applyMaterial('floor', r.floor, 1)
    this._applyMaterial('ceiling', r.ceiling, r.ceilingVisible ? 1 : 0)
    for (const name of ['north', 'south', 'west', 'east']) {
      this._applyMaterial(name, r.walls, v.walls ? r.wallOpacity : 0)
    }
    this.surfaces.ceiling.visible = r.ceilingVisible
    for (const name of ['north', 'south', 'west', 'east']) {
      this.surfaces[name].visible = v.walls
    }

    // каркас
    this.edges.geometry.dispose()
    this.edges.geometry = new THREE.EdgesGeometry(new THREE.BoxGeometry(w, h, d))
    this.edges.position.set(0, h / 2, 0)

    // сетка по полу — ровно по габаритам комнаты, шаг 1 м
    this.grid.geometry.dispose()
    this.grid.geometry = buildGrid(w, d, 1)
    this.grid.visible = v.grid

    this.axes.scale.setScalar(Math.max(1, Math.min(w, d) * 0.25))
    this.axes.visible = v.axes
  }

  _applyMaterial(surface, materialKey, opacity) {
    const def = MATERIALS[materialKey] || MATERIALS.drywall
    const mat = this.surfaces[surface].material
    mat.color.setHex(def.color)
    mat.roughness = def.rough
    mat.metalness = def.metal
    mat.transparent = opacity < 1
    mat.opacity = opacity
    mat.depthWrite = opacity > 0.95
    mat.needsUpdate = true
  }

  /** Ограничить точку габаритами комнаты (с отступом). */
  clamp(state, p, margin = 0.05) {
    const r = state.room
    p.x = THREE.MathUtils.clamp(p.x, -r.width / 2 + margin, r.width / 2 - margin)
    p.y = THREE.MathUtils.clamp(p.y, margin, r.height - margin)
    p.z = THREE.MathUtils.clamp(p.z, -r.depth / 2 + margin, r.depth / 2 - margin)
    return p
  }
}

/** Сетка ровно по прямоугольнику пола, шаг step метров. */
function buildGrid(width, depth, step = 1) {
  const pts = []
  const hx = width / 2, hz = depth / 2
  for (let x = -Math.floor(hx / step) * step; x <= hx; x += step) {
    pts.push(x, 0, -hz, x, 0, hz)
  }
  for (let z = -Math.floor(hz / step) * step; z <= hz; z += step) {
    pts.push(-hx, 0, z, hx, 0, z)
  }
  const g = new THREE.BufferGeometry()
  g.setAttribute('position', new THREE.Float32BufferAttribute(pts, 3))
  return g
}
