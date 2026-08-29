import * as THREE from 'three'

const DEG = Math.PI / 180

function makeLabel(text, color = '#e8ecf3') {
  const pad = 16, font = 44
  const canvas = document.createElement('canvas')
  const ctx = canvas.getContext('2d')
  ctx.font = `600 ${font}px Inter, Segoe UI, sans-serif`
  const w = Math.ceil(ctx.measureText(text).width) + pad * 2
  canvas.width = w
  canvas.height = font + pad * 2
  const c = canvas.getContext('2d')
  c.font = `600 ${font}px Inter, Segoe UI, sans-serif`
  c.fillStyle = 'rgba(13,15,20,0.72)'
  c.beginPath()
  c.roundRect(0, 0, canvas.width, canvas.height, 18)
  c.fill()
  c.fillStyle = color
  c.textBaseline = 'middle'
  c.fillText(text, pad, canvas.height / 2 + 2)

  const tex = new THREE.CanvasTexture(canvas)
  tex.colorSpace = THREE.SRGBColorSpace
  const sprite = new THREE.Sprite(new THREE.SpriteMaterial({ map: tex, depthTest: false, transparent: true }))
  sprite.scale.set(canvas.width / canvas.height * 0.28, 0.28, 1)
  sprite.renderOrder = 10
  return sprite
}

/** Источник звука: ядро, ореол, расходящиеся волны, свет, проекция на пол. */
export class SourceActor {
  constructor(scene) {
    this.group = new THREE.Group()
    this.group.name = 'source'
    this.group.userData.actor = 'source'
    scene.add(this.group)

    this.coreMat = new THREE.MeshBasicMaterial({ color: 0xff6b4a })
    this.core = new THREE.Mesh(new THREE.SphereGeometry(1, 32, 24), this.coreMat)
    this.core.userData.actor = 'source'
    this.group.add(this.core)

    this.haloMat = new THREE.MeshBasicMaterial({
      color: 0xff6b4a, transparent: true, opacity: 0.22,
      side: THREE.BackSide, blending: THREE.AdditiveBlending, depthWrite: false,
    })
    this.halo = new THREE.Mesh(new THREE.SphereGeometry(1, 24, 18), this.haloMat)
    this.group.add(this.halo)

    this.light = new THREE.PointLight(0xff6b4a, 3, 12, 2)
    this.group.add(this.light)

    // волны
    this.waveMat = new THREE.MeshBasicMaterial({
      color: 0xff6b4a, transparent: true, opacity: 0.3, wireframe: true, depthWrite: false,
    })
    this.waves = []
    for (let i = 0; i < 3; i++) {
      const w = new THREE.Mesh(new THREE.SphereGeometry(1, 20, 12), this.waveMat.clone())
      this.waves.push(w)
      this.group.add(w)
    }

    // фронт «хлопка» — идёт с настоящей скоростью звука
    this.shock = new THREE.Mesh(
      new THREE.SphereGeometry(1, 32, 20),
      new THREE.MeshBasicMaterial({ color: 0xffe9c4, transparent: true, opacity: 0, wireframe: true, depthWrite: false })
    )
    this.shock.visible = false
    this.group.add(this.shock)
    this.shockAge = -1
    this.prevR = [0, 0, 0]

    // направление (для будущей диаграммы направленности)
    this.dirArrow = new THREE.ArrowHelper(new THREE.Vector3(0, 0, -1), new THREE.Vector3(), 0.7, 0xff6b4a, 0.16, 0.09)
    this.group.add(this.dirArrow)

    this.label = makeLabel('SOURCE', '#ff9b7a')
    this.group.add(this.label)

    // проекция на пол (в мировых координатах, вне группы)
    this.floorRing = new THREE.Mesh(
      new THREE.RingGeometry(0.16, 0.2, 40),
      new THREE.MeshBasicMaterial({ color: 0xff6b4a, transparent: true, opacity: 0.5, side: THREE.DoubleSide })
    )
    this.floorRing.rotation.x = -Math.PI / 2
    this.dropLine = new THREE.Line(
      new THREE.BufferGeometry().setFromPoints([new THREE.Vector3(), new THREE.Vector3()]),
      new THREE.LineDashedMaterial({ color: 0xff6b4a, transparent: true, opacity: 0.35, dashSize: 0.12, gapSize: 0.1 })
    )
    scene.add(this.floorRing, this.dropLine)
  }

  update(state) {
    const s = state.source
    const color = new THREE.Color(s.color)
    this.group.position.set(s.x, s.y, s.z)
    this.group.rotation.y = s.yaw * DEG

    this.core.scale.setScalar(s.size)
    this.halo.scale.setScalar(s.size * 2.6)
    this.coreMat.color.copy(color)
    this.haloMat.color.copy(color)
    this.light.color.copy(color)
    this.light.intensity = state.visual.glow ? 2 + s.gain * 4 : 0
    this.light.distance = Math.max(4, Math.max(state.room.width, state.room.depth))
    this.halo.visible = state.visual.glow

    for (const w of this.waves) { w.material.color.copy(color); w.visible = s.waves }
    this.dirArrow.setColor(color)
    this.dirArrow.visible = s.directivity !== 'omni'
    this.dirArrow.setLength(0.8, 0.18, 0.1)

    this.label.visible = state.visual.labels
    this.label.position.set(0, s.size * 2.6 + 0.22, 0)

    // пол
    this.floorRing.position.set(s.x, 0.006, s.z)
    this.floorRing.material.color.copy(color)
    const pts = [new THREE.Vector3(s.x, 0.01, s.z), new THREE.Vector3(s.x, s.y, s.z)]
    this.dropLine.geometry.setFromPoints(pts)
    this.dropLine.computeLineDistances()
    this.dropLine.material.color.copy(color)
    this.floorRing.visible = this.dropLine.visible = state.visual.link
  }

  /** Запустить фронт от одиночного хлопка. */
  fireShock() { this.shockAge = 0 }

  /**
   * ctx = { c, dist } — скорость звука и расстояние до слушателя.
   * Возвращает true в тот кадр, когда фронт дошёл до слушателя.
   */
  animate(dt, t, state, ctx) {
    const s = state.source
    const v = state.visual
    const c = (ctx && ctx.c) || 343
    const dist = (ctx && ctx.dist) || 0
    let reached = false

    const pulse = 1 + Math.sin(t * 4) * 0.05 * s.gain
    this.core.scale.setScalar(s.size * pulse)

    // --- периодические фронты
    const room = state.room
    const maxR = v.wavefront
      ? Math.max(1.5, Math.hypot(room.width, room.height, room.depth) * 0.6)
      : Math.max(0.8, Math.min(room.width, room.depth) * 0.28)
    // в физическом режиме фронт идёт со скоростью звука, только замедленной для глаза
    const speed = v.wavefront
      ? c / Math.max(1, v.wavefrontSlow)
      : maxR / (1.6 / Math.max(0.1, s.waveSpeed))
    const period = maxR / Math.max(0.01, speed)

    if (s.waves) {
      this.waves.forEach((w, i) => {
        const phase = ((t / period) + i / this.waves.length) % 1
        const r = 0.1 + phase * maxR
        if (v.wavefront && dist > 0 && this.prevR[i] < dist && r >= dist) reached = true
        this.prevR[i] = r
        w.visible = true
        w.scale.setScalar(r)
        w.material.opacity = 0.26 * (1 - phase) * (0.4 + s.gain * 0.6)
      })
    } else {
      for (const w of this.waves) w.visible = false
    }

    // --- одиночный фронт «хлопка»: реальная скорость, без замедления
    if (this.shockAge >= 0) {
      this.shockAge += dt
      const r = c * this.shockAge
      const limit = Math.hypot(room.width, room.height, room.depth) * 1.1
      if (r > limit) {
        this.shockAge = -1
        this.shock.visible = false
      } else {
        this.shock.visible = true
        this.shock.scale.setScalar(Math.max(0.05, r))
        this.shock.material.opacity = 0.5 * (1 - r / limit)
        if (dist > 0 && r >= dist && r - c * dt < dist) reached = true
      }
    }

    return reached
  }
}

/** Слушатель: голова с ушами, нос-указатель направления, конус обзора. */
export class ListenerActor {
  constructor(scene) {
    this.group = new THREE.Group()
    this.group.name = 'listener'
    this.group.userData.actor = 'listener'
    scene.add(this.group)

    const skin = new THREE.MeshStandardMaterial({ color: 0x4cc9f0, roughness: 0.45, metalness: 0.1, emissive: 0x0d3c4d, emissiveIntensity: 0.6 })
    this.skin = skin

    this.head = new THREE.Mesh(new THREE.SphereGeometry(1, 28, 20), skin)
    this.head.scale.set(0.92, 1, 0.86)
    this.head.castShadow = true
    this.head.userData.actor = 'listener'
    this.group.add(this.head)

    this.ears = [-1, 1].map((sx) => {
      const ear = new THREE.Mesh(new THREE.SphereGeometry(1, 14, 10), skin)
      ear.userData.actor = 'listener'
      ear.userData.side = sx < 0 ? 'L' : 'R'
      this.group.add(ear)
      return ear
    })

    this.nose = new THREE.Mesh(
      new THREE.ConeGeometry(1, 2, 14),
      new THREE.MeshStandardMaterial({ color: 0x9be8ff, roughness: 0.4 })
    )
    this.nose.rotation.x = -Math.PI / 2
    this.group.add(this.nose)

    this.cone = new THREE.Mesh(
      new THREE.ConeGeometry(1, 1, 24, 1, true),
      new THREE.MeshBasicMaterial({ color: 0x4cc9f0, transparent: true, opacity: 0.09, side: THREE.DoubleSide, depthWrite: false })
    )
    this.group.add(this.cone)

    this.arrow = new THREE.ArrowHelper(new THREE.Vector3(0, 0, -1), new THREE.Vector3(), 1, 0x4cc9f0, 0.18, 0.1)
    this.group.add(this.arrow)

    this.label = makeLabel('LISTENER', '#9be8ff')
    this.group.add(this.label)

    this.floorRing = new THREE.Mesh(
      new THREE.RingGeometry(0.18, 0.22, 40),
      new THREE.MeshBasicMaterial({ color: 0x4cc9f0, transparent: true, opacity: 0.5, side: THREE.DoubleSide })
    )
    this.floorRing.rotation.x = -Math.PI / 2
    scene.add(this.floorRing)
    this.flashT = 0
  }

  /** Отметить приход волны. */
  flash() { this.flashT = 0.45 }

  update(state) {
    const l = state.listener
    const r = l.headSize
    this.group.position.set(l.x, l.y, l.z)
    this.group.rotation.set(l.pitch * DEG, l.yaw * DEG, 0, 'YXZ')

    this.head.scale.set(r * 0.92, r, r * 0.86)
    this.ears.forEach((ear, i) => {
      const sx = i === 0 ? -1 : 1
      ear.scale.set(r * 0.18, r * 0.42, r * 0.3)
      ear.position.set(sx * r * 0.95, 0, 0)
    })
    this.nose.scale.set(r * 0.3, r * 0.45, r * 0.3)
    this.nose.position.set(0, -r * 0.05, -r * 1.0)

    const len = r * 9
    this.cone.scale.set(len * 0.55, len, len * 0.55)
    this.cone.rotation.x = Math.PI / 2
    this.cone.position.set(0, 0, -len / 2)
    this.cone.visible = l.showCone

    this.arrow.setLength(r * 8, r * 1.8, r * 1.0)

    this.label.visible = state.visual.labels
    this.label.position.set(0, r * 2.2, 0)

    this.floorRing.position.set(l.x, 0.006, l.z)
    this.floorRing.visible = state.visual.link
  }

  animate(dt, t) {
    const flash = this.flashT > 0 ? this.flashT / 0.45 : 0
    if (this.flashT > 0) this.flashT = Math.max(0, this.flashT - dt)
    this.skin.emissiveIntensity = 0.5 + Math.sin(t * 2) * 0.12 + flash * 2.4
    this.floorRing.material.opacity = 0.5 + flash * 0.5
    this.floorRing.scale.setScalar(1 + flash * 0.8)
  }
}

/** Линия «источник → слушатель» с подписью расстояния. */
export class LinkLine {
  constructor(scene) {
    this.line = new THREE.Line(
      new THREE.BufferGeometry().setFromPoints([new THREE.Vector3(), new THREE.Vector3()]),
      new THREE.LineDashedMaterial({ color: 0xf7b32b, dashSize: 0.22, gapSize: 0.14, transparent: true, opacity: 0.8 })
    )
    this._lastDist = -1
    this.label = makeLabel('0.00 m', '#f7b32b')
    scene.add(this.line, this.label)
  }

  update(state) {
    const a = new THREE.Vector3(state.source.x, state.source.y, state.source.z)
    const b = new THREE.Vector3(state.listener.x, state.listener.y, state.listener.z)
    this.line.geometry.setFromPoints([a, b])
    this.line.computeLineDistances()
    this.line.visible = state.visual.link
    this.label.visible = state.visual.link && state.visual.labels
    this.label.position.copy(a).lerp(b, 0.5).add(new THREE.Vector3(0, 0.18, 0))
    const dist = a.distanceTo(b)
    if (Math.abs(dist - this._lastDist) > 0.01) {
      this._lastDist = dist
      const next = makeLabel(dist.toFixed(2) + ' m', '#f7b32b')
      this.label.material.map.dispose()
      this.label.material.map = next.material.map
      this.label.scale.copy(next.scale)
      this.label.material.needsUpdate = true
    }
    return dist
  }
}

/** Подсветка выбранного объекта. */
export class SelectionRing {
  constructor(scene) {
    this.mesh = new THREE.Mesh(
      new THREE.TorusGeometry(1, 0.015, 8, 48),
      new THREE.MeshBasicMaterial({ color: 0xffffff, transparent: true, opacity: 0.7 })
    )
    this.mesh.visible = false
    scene.add(this.mesh)
  }

  attach(object3d, radius) {
    this.target = object3d
    this.radius = radius
    this.mesh.visible = !!object3d
  }

  animate(dt, t, camera) {
    if (!this.mesh.visible || !this.target) return
    this.mesh.position.copy(this.target.position)
    this.mesh.scale.setScalar(this.radius * (1 + Math.sin(t * 3) * 0.06))
    this.mesh.quaternion.copy(camera.quaternion)
  }
}
