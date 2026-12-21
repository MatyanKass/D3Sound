/**
 * Проверочный запуск: открывает собранное приложение в скрытом окне Electron,
 * собирает ошибки консоли, снимает скриншот и выходит.
 * Запуск: npx electron scripts/smoke.cjs [путь-для-скриншота]
 */
const { app, BrowserWindow } = require('electron')
const path = require('node:path')
const { registerScheme, serve, indexUrl } = require('../electron/serve.cjs')

registerScheme()

// только явный .png: с флагами Chromium (--mute-audio) argv[2] — сам этот скрипт,
// и скриншот затирал бы smoke.cjs
const shot = process.argv.slice(2).find((a) => /\.png$/i.test(a)) || path.join(__dirname, '..', 'smoke.png')
const errors = []

app.disableHardwareAcceleration()

app.whenReady().then(async () => {
  const win = new BrowserWindow({
    width: 1500, height: 940, show: false,
    webPreferences: { contextIsolation: true, nodeIntegration: false, offscreen: true },
  })

  win.webContents.on('console-message', (_e, level, message) => {
    if (level >= 2) errors.push('console: ' + message)
  })
  win.webContents.on('render-process-gone', (_e, d) => errors.push('render-process-gone: ' + JSON.stringify(d)))

  serve(path.join(__dirname, '..', 'dist'))
  await win.loadURL(indexUrl)
  await new Promise((r) => setTimeout(r, 3500))

  let info = {}
  try {
    info = await win.webContents.executeJavaScript(`(() => {
      const q = (s) => document.querySelector(s)
      if (window.D3) {
        window.D3.addObject('box')
        window.D3.addObject('sphere')
        const c = window.D3.addObject('cylinder')
        window.D3.select(c.id)
        window.D3.set('audio.enabled', true)
        setTimeout(() => window.D3.mute(), 300)   // тесты не должны звучать в колонки
      }
      return {
        hasD3: !!window.D3,
        objects: window.D3 ? window.D3.state().objects.length : -1,
        dist: q('[data-k="dist"]')?.textContent,
        rt60: q('[data-k="rt60"]')?.textContent,
        fps: q('[data-k="fps"]')?.textContent,
        folders: document.querySelectorAll('.folder').length,
        rows: document.querySelectorAll('.row').length,
      }
    })()`)
  } catch (e) {
    errors.push('eval: ' + e.message)
  }

  await new Promise((r) => setTimeout(r, 3000))
  try {
    const audio = await win.webContents.executeJavaScript(`(() => {
      const m = window.D3.audio.metrics
      const ctx = window.D3.audio.context
      return { state: m.state, paths: m.paths, level: m.level, rt60: m.rt60, sampleRate: m.sampleRate, ctxState: ctx && ctx.state }
    })()`)
    console.log('AUDIO', JSON.stringify(audio))
    const track = await win.webContents.executeJavaScript(`(async () => {
      await window.D3.playTrack('acceleration')
      await new Promise(r => setTimeout(r, 1200))
      const m = window.D3.audio.metrics
      return { file: m.fileName, rays: m.rays, traceMs: m.traceMs, paths: m.paths, rt60: +m.rt60.toFixed(2), level: +m.level.toFixed(1) }
    })()`)
    console.log('TRACK', JSON.stringify(track))
    const t1 = await win.webContents.executeJavaScript('window.D3.audio.context.currentTime')
    await new Promise((r) => setTimeout(r, 1000))
    const t2 = await win.webContents.executeJavaScript('window.D3.audio.context.currentTime')
    console.log('CLOCK', JSON.stringify({ t1, t2, advanced: +(t2 - t1).toFixed(3) }))
    const dsp = await win.webContents.executeJavaScript('window.D3.selfTest()')
    console.log('DSP', JSON.stringify(dsp))
  } catch (e) { errors.push('audio eval: ' + e.message) }

  try {
    const image = await win.webContents.capturePage()
    require('node:fs').writeFileSync(shot, image.toPNG())
  } catch (e) {
    errors.push('capture: ' + e.message)
  }

  console.log(JSON.stringify({ info, errors }, null, 2))
  app.exit(errors.length ? 1 : 0)
})
