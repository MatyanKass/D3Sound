import * as THREE from 'three'
import { OrbitControls } from 'three/addons/controls/OrbitControls.js'
import { TransformControls } from 'three/addons/controls/TransformControls.js'
import { LIGHT_PRESETS } from '../state.js'

/** Настройки освещения для пресетов. */
const LIGHT_RIGS = {
  studio:  { hemiSky: 0xdfe9ff, hemiGround: 0x2a2d35, hemi: 0.55, key: 0xffffff, keyInt: 1.9, fill: 0x88aaff, fillInt: 0.35, lamp: 0xfff2dd, lampInt: 0.9, exposure: 1.0 },
  warm:    { hemiSky: 0xffd9a8, hemiGround: 0x2a2018, hemi: 0.45, key: 0xffc98a, keyInt: 1.6, fill: 0xff9d5c, fillInt: 0.3,  lamp: 0xffbe6b, lampInt: 1.3, exposure: 1.05 },
  neutral: { hemiSky: 0xffffff, hemiGround: 0x333333, hemi: 0.7,  key: 0xffffff, keyInt: 1.3, fill: 0xffffff, fillInt: 0.4,  lamp: 0xffffff, lampInt: 0.6, exposure: 1.0 },
  night:   { hemiSky: 0x3a5a8c, hemiGround: 0x0a0c12, hemi: 0.25, key: 0x93b4ff, keyInt: 0.55, fill: 0x2b3a6b, fillInt: 0.25, lamp: 0x9fc6ff, lampInt: 0.5, exposure: 0.95 },
  club:    { hemiSky: 0x5b2bd6, hemiGround: 0x120a20, hemi: 0.35, key: 0xff3fa4, keyInt: 1.1, fill: 0x24d3ff, fillInt: 0.8,  lamp: 0xff4fd0, lampInt: 1.4, exposure: 1.1 },
}

export function createViewport(canvas) {
  const renderer = new THREE.WebGLRenderer({ canvas, antialias: true, powerPreference: 'high-performance' })
  renderer.setPixelRatio(Math.min(devicePixelRatio, 2))
  renderer.shadowMap.enabled = true
  renderer.shadowMap.type = THREE.PCFSoftShadowMap
  renderer.toneMapping = THREE.ACESFilmicToneMapping
  renderer.toneMappingExposure = 1

  const scene = new THREE.Scene()
  scene.background = new THREE.Color(0x0d0f14)

  const camera = new THREE.PerspectiveCamera(55, 1, 0.05, 1000)
  camera.position.set(9, 6.5, 11)

  const controls = new OrbitControls(camera, renderer.domElement)
  controls.enableDamping = true
  controls.dampingFactor = 0.075
  controls.maxPolarAngle = Math.PI * 0.495
  controls.minDistance = 0.6
  controls.maxDistance = 300
  controls.target.set(0, 1.2, 0)

  /* --- гизмо перемещения --- */
  const transform = new TransformControls(camera, renderer.domElement)
  transform.setSize(0.8)
  transform.addEventListener('dragging-changed', (e) => { controls.enabled = !e.value })
  const gizmo = typeof transform.getHelper === 'function' ? transform.getHelper() : transform
  scene.add(gizmo)

  /* --- свет --- */
  const lights = new THREE.Group()
  lights.name = 'lights'
  scene.add(lights)

  const hemi = new THREE.HemisphereLight(0xffffff, 0x333333, 0.6)
  const key = new THREE.DirectionalLight(0xffffff, 1.6)
  key.castShadow = true
  key.shadow.mapSize.set(2048, 2048)
  key.shadow.bias = -0.0006
  key.shadow.normalBias = 0.02
  const fill = new THREE.DirectionalLight(0xffffff, 0.35)
  const lampA = new THREE.PointLight(0xffffff, 1, 30, 2)
  const lampB = new THREE.PointLight(0xffffff, 1, 30, 2)
  lights.add(hemi, key, key.target, fill, lampA, lampB)

  /** Применить пресет освещения с учётом размеров комнаты. */
  function applyLights(preset, room, shadows) {
    const rig = LIGHT_RIGS[preset] || LIGHT_RIGS.studio
    const span = Math.max(room.width, room.depth)

    hemi.color.setHex(rig.hemiSky)
    hemi.groundColor.setHex(rig.hemiGround)
    hemi.intensity = rig.hemi

    key.color.setHex(rig.key)
    key.intensity = rig.keyInt
    key.position.set(span * 0.9, room.height * 2.4, span * 0.75)
    key.target.position.set(0, 0, 0)
    key.castShadow = shadows
    const s = span * 1.2
    key.shadow.camera.left = -s
    key.shadow.camera.right = s
    key.shadow.camera.top = s
    key.shadow.camera.bottom = -s
    key.shadow.camera.far = room.height * 6 + span * 3
    key.shadow.camera.updateProjectionMatrix()

    fill.color.setHex(rig.fill)
    fill.intensity = rig.fillInt
    fill.position.set(-span * 0.8, room.height * 1.2, -span * 0.6)

    for (const [lamp, sign] of [[lampA, -1], [lampB, 1]]) {
      lamp.color.setHex(rig.lamp)
      lamp.intensity = rig.lampInt * Math.max(1, span * 0.35)
      lamp.distance = span * 2.5
      lamp.position.set(0, room.height * 0.88, sign * room.depth * 0.25)
    }

    renderer.toneMappingExposure = rig.exposure
    renderer.shadowMap.enabled = shadows
  }

  /* --- туман --- */
  function applyFog(enabled, colorHex, room) {
    if (!enabled) { scene.fog = null; return }
    const span = Math.max(room.width, room.depth, room.height)
    scene.fog = new THREE.Fog(colorHex, span * 1.2, span * 5)
  }

  /* --- ресайз --- */
  let quality = 1
  function resize() {
    const w = canvas.clientWidth || innerWidth
    const h = canvas.clientHeight || innerHeight
    camera.aspect = w / h
    camera.updateProjectionMatrix()
    renderer.setPixelRatio(Math.min(devicePixelRatio, 2) * quality)
    renderer.setSize(w, h, false)
  }
  function setQuality(q) { quality = q; resize() }
  addEventListener('resize', resize)
  resize()

  /* --- цикл рендера --- */
  const frameCbs = new Set()
  const clock = new THREE.Clock()
  function onFrame(cb) { frameCbs.add(cb); return () => frameCbs.delete(cb) }

  renderer.setAnimationLoop(() => {
    const dt = Math.min(clock.getDelta(), 0.1)
    const t = clock.elapsedTime
    controls.update()
    for (const cb of frameCbs) cb(dt, t)
    renderer.render(scene, camera)
  })

  /* --- пресеты камеры --- */
  function frameRoom(room, view = 'iso') {
    const { width: w, depth: d, height: h } = room
    const span = Math.max(w, d)
    controls.target.set(0, Math.min(h * 0.45, 1.6), 0)
    const positions = {
      iso:   [span * 0.95, Math.max(h * 1.4, span * 0.65), span * 1.05],
      front: [0, h * 0.55, d * 1.35 + 2],
      side:  [w * 1.35 + 2, h * 0.55, 0],
      top:   [0.001, Math.max(w, d) * 1.5, 0.001],
    }
    const p = positions[view] || positions.iso
    camera.position.set(p[0], p[1], p[2])
    camera.updateProjectionMatrix()
    controls.update()
  }

  return {
    THREE, renderer, scene, camera, controls, transform, gizmo,
    onFrame, resize, setQuality, applyLights, applyFog, frameRoom,
    lightPresets: LIGHT_PRESETS,
  }
}
