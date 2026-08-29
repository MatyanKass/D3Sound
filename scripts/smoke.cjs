/**
 * Проверочный запуск: открывает собранное приложение в скрытом окне Electron,
 * собирает ошибки консоли, снимает скриншот и выходит.
 * Запуск: npx electron scripts/smoke.cjs [путь-для-скриншота]
 */
const { app, BrowserWindow } = require('electron')
const path = require('node:path')

const shot = process.argv[2] && !process.argv[2].startsWith('-') ? process.argv[2] : path.join(__dirname, '..', 'smoke.png')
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

  await win.loadFile(path.join(__dirname, '..', 'dist', 'index.html'))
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

  await new Promise((r) => setTimeout(r, 1500))

  try {
    const image = await win.webContents.capturePage()
    require('node:fs').writeFileSync(shot, image.toPNG())
  } catch (e) {
    errors.push('capture: ' + e.message)
  }

  console.log(JSON.stringify({ info, errors }, null, 2))
  app.exit(errors.length ? 1 : 0)
})
