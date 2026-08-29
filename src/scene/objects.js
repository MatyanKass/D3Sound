import * as THREE from 'three'
import { MATERIALS } from '../state.js'

const DEG = Math.PI / 180

/** Доступные примитивы. size — [x, y, z] в метрах. */
export const PRIMITIVES = {
  box:      { label: 'Куб / ящик', icon: '⬛', size: [1, 1, 1] },
  panel:    { label: 'Панель',     icon: '▭', size: [1.2, 1.2, 0.08] },
  sphere:   { label: 'Сфера',      icon: '⚪', size: [0.8, 0.8, 0.8] },
  cylinder: { label: 'Цилиндр',    icon: '⬤', size: [0.6, 1.4, 0.6] },
  cone:     { label: 'Конус',      icon: '🔺', size: [0.8, 1.2, 0.8] },
}

export function makeGeometry(type, s) {
  switch (type) {
    case 'sphere':   return new THREE.SphereGeometry(Math.max(0.01, s.x / 2), 32, 24)
    case 'cylinder': return new THREE.CylinderGeometry(Math.max(0.01, s.x / 2), Math.max(0.01, s.z / 2), Math.max(0.01, s.y), 32)
    case 'cone':     return new THREE.ConeGeometry(Math.max(0.01, s.x / 2), Math.max(0.01, s.y), 32)
    case 'panel':
    case 'box':
    default:         return new THREE.BoxGeometry(Math.max(0.01, s.x), Math.max(0.01, s.y), Math.max(0.01, s.z))
  }
}

/**
 * Геометрические объекты сцены: простые примитивы, которые пользователь
 * расставляет сам. Каждый меш несёт акустический материал — позже по ним
 * будут считаться отражения и затенение.
 */
export class Objects {
  constructor(scene) {
    this.group = new THREE.Group()
    this.group.name = 'objects'
    scene.add(this.group)
    this.meshes = new Map()
  }

  /** Привести сцену в соответствие со списком объектов в состоянии. */
  sync(state) {
    const list = state.objects || []
    const alive = new Set(list.map((o) => o.id))

    for (const [id, mesh] of this.meshes) {
      if (!alive.has(id)) {
        this.group.remove(mesh)
        mesh.geometry.dispose()
        mesh.material.dispose()
        this.meshes.delete(id)
      }
    }

    for (const o of list) {
      let mesh = this.meshes.get(o.id)
      if (!mesh) {
        mesh = new THREE.Mesh(makeGeometry(o.type, o.size), new THREE.MeshStandardMaterial())
        mesh.name = 'object:' + o.id
        mesh.castShadow = true
        mesh.receiveShadow = true
        this.meshes.set(o.id, mesh)
        this.group.add(mesh)
      }

      const sig = `${o.type}|${o.size.x}|${o.size.y}|${o.size.z}`
      if (mesh.userData.sig !== sig) {
        mesh.geometry.dispose()
        mesh.geometry = makeGeometry(o.type, o.size)
        mesh.userData.sig = sig
      }

      mesh.userData.actor = 'object'
      mesh.userData.id = o.id
      mesh.position.set(o.pos.x, o.pos.y, o.pos.z)
      mesh.rotation.set(o.rot.x * DEG, o.rot.y * DEG, o.rot.z * DEG)
      mesh.visible = o.visible !== false

      const mat = mesh.material
      mat.color.set(o.color)
      const def = MATERIALS[o.material] || MATERIALS.drywall
      mat.roughness = def.rough
      mat.metalness = def.metal
      mat.transparent = o.opacity < 1
      mat.opacity = o.opacity ?? 1
      mat.wireframe = !!o.wireframe
      mat.needsUpdate = true
    }
  }

  get(id) { return this.meshes.get(id) }

  /** Габаритный радиус объекта — для кольца выделения. */
  radius(id) {
    const mesh = this.meshes.get(id)
    if (!mesh) return 0.5
    if (!mesh.geometry.boundingSphere) mesh.geometry.computeBoundingSphere()
    return mesh.geometry.boundingSphere.radius * 1.15
  }

  get pickables() { return [...this.meshes.values()] }
}
