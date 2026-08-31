import * as THREE from 'three'
import { MATERIALS } from '../audio/materials.js'
import { buildLevel } from './level.js'

/**
 * Отрисовка уровня. Геометрия та же, что уходит в акустику, — то есть видно
 * ровно то, что слышно. Материалы берут цвет и шероховатость из общей базы.
 *
 * Грани рисуются изнанкой (BackSide): снаружи ближние стены не загораживают
 * вид, как в разрезанном макете, а изнутри всё выглядит нормально.
 */
export class LevelView {
  constructor(scene) {
    this.root = new THREE.Group()
    this.root.name = 'level'
    scene.add(this.root)
    this.currentId = null
    this.portalMarks = new THREE.Group()
    this.root.add(this.portalMarks)
  }

  update(state) {
    const id = state.level && state.level.id
    if (id !== this.currentId) {
      this.dispose()
      this.currentId = id || null
      if (id) this.build(id)
    }
    this.root.visible = !!id
    if (!id) return

    const v = state.visual
    for (const mesh of this.meshes || []) {
      for (const m of mesh.material) {
        m.transparent = v.walls ? state.room.wallOpacity < 1 : true
        m.opacity = v.walls ? state.room.wallOpacity : 0.06
        m.depthWrite = m.opacity > 0.95
      }
      mesh.castShadow = v.shadows
      mesh.receiveShadow = v.shadows
    }
    this.portalMarks.visible = !!v.rays
  }

  build(id) {
    const lv = buildLevel(id)
    if (!lv) return

    // группируем треугольники по материалу — один меш, несколько материалов
    const order = [...lv.matIdx.keys()].sort((a, b) => lv.matIdx[a] - lv.matIdx[b])
    const positions = new Float32Array(order.length * 9)
    const groups = []
    let start = 0
    let current = -1
    order.forEach((tri, i) => {
      positions.set(lv.triangles.subarray(tri * 9, tri * 9 + 9), i * 9)
      const m = lv.matIdx[tri]
      if (m !== current) {
        if (current >= 0) groups.push({ start, count: i * 3 - start, material: current })
        current = m
        start = i * 3
      }
    })
    groups.push({ start, count: order.length * 3 - start, material: current })

    const geo = new THREE.BufferGeometry()
    geo.setAttribute('position', new THREE.BufferAttribute(positions, 3))
    geo.computeVertexNormals()
    for (const g of groups) geo.addGroup(g.start, g.count, g.material)

    const materials = lv.materials.map((key) => {
      const def = MATERIALS[key] || MATERIALS.drywall
      return new THREE.MeshStandardMaterial({
        color: def.color,
        roughness: def.rough,
        metalness: def.metal,
        side: THREE.BackSide,
        transparent: true,
        opacity: 0.55,
      })
    })

    const mesh = new THREE.Mesh(geo, materials)
    mesh.name = 'level:' + id
    this.root.add(mesh)
    this.meshes = [mesh]

    // рёбра — чтобы читалась планировка
    const edges = new THREE.LineSegments(
      new THREE.EdgesGeometry(geo, 25),
      new THREE.LineBasicMaterial({ color: 0x4cc9f0, transparent: true, opacity: 0.25 })
    )
    this.root.add(edges)
    this.edges = edges

    // проёмы: рамка вокруг каждого портала
    for (const p of lv.portals) {
      const g = new THREE.PlaneGeometry(p.halfW * 2, p.halfH * 2)
      const frame = new THREE.LineSegments(
        new THREE.EdgesGeometry(g),
        new THREE.LineBasicMaterial({ color: 0xf7b32b, transparent: true, opacity: 0.55 })
      )
      frame.position.set(p.center[0], p.center[1], p.center[2])
      if (p.along === 'z') frame.rotation.y = Math.PI / 2
      this.portalMarks.add(frame)
      g.dispose()
    }
  }

  dispose() {
    for (const child of [...this.root.children]) {
      if (child === this.portalMarks) continue
      this.root.remove(child)
      child.geometry?.dispose()
      if (Array.isArray(child.material)) child.material.forEach((m) => m.dispose())
      else child.material?.dispose()
    }
    for (const child of [...this.portalMarks.children]) {
      this.portalMarks.remove(child)
      child.geometry?.dispose()
      child.material?.dispose()
    }
    this.meshes = []
  }
}
