const { app, BrowserWindow, shell, session } = require('electron')
const path = require('node:path')
const { registerScheme, serve, indexUrl } = require('./serve.cjs')

registerScheme()

// В деве грузим Vite-сервер, в собранном приложении — статические файлы из dist.
// D3_DEV_URL (и DevTools вместе с ним) — только в несобранном запуске: в установленной
// сборке переменная окружения не должна уводить окно на чужой адрес.
const DEV_URL = !app.isPackaged ? (process.env.D3_DEV_URL || null) : null

// Свой origin: всё, что не он, в окно приложения не пускаем.
const APP_ORIGIN = new URL(DEV_URL || indexUrl).origin

// Единственное разрешение, которое нужно странице: захват курсора в режимах
// ходьбы/полёта (canvas.requestPointerLock). Web Audio выводит звук на устройство
// по умолчанию и разрешений не требует; микрофон, камера, уведомления, геолокация,
// выбор аудиовыхода и прочее — запрещены.
const ALLOWED_PERMISSIONS = new Set(['pointerLock'])

function sameOrigin(url) {
  try { return new URL(url).origin === APP_ORIGIN } catch { return false }
}

/** Наружу — только веб-ссылки, никаких file:, ms-*, javascript: и т. п. */
function openExternalSafe(url) {
  try {
    const { protocol } = new URL(url)
    if (protocol === 'https:' || protocol === 'http:') shell.openExternal(url)
  } catch { /* не URL */ }
}

function hardenSession(ses) {
  ses.setPermissionRequestHandler((wc, permission, callback, details) => {
    const origin = details?.requestingUrl || wc?.getURL() || ''
    callback(ALLOWED_PERMISSIONS.has(permission) && sameOrigin(origin))
  })
  ses.setPermissionCheckHandler((_wc, permission, requestingOrigin) =>
    ALLOWED_PERMISSIONS.has(permission) && sameOrigin(requestingOrigin))
}

/** @type {BrowserWindow|null} */
let win = null

function createWindow() {
  win = new BrowserWindow({
    width: 1500,
    height: 940,
    minWidth: 900,
    minHeight: 600,
    backgroundColor: '#0d0f14',
    autoHideMenuBar: true,
    show: false,
    title: 'D3Sound',
    webPreferences: {
      contextIsolation: true,
      nodeIntegration: false,
      sandbox: true,
      webviewTag: false,
      backgroundThrottling: false,
    },
  })

  win.once('ready-to-show', () => win.show())

  // Новые окна не открываем никогда; веб-ссылки — в системный браузер.
  win.webContents.setWindowOpenHandler(({ url }) => {
    openExternalSafe(url)
    return { action: 'deny' }
  })

  // Навигация и редиректы — только внутри своего origin. Перетащенный в окно файл
  // или ссылка иначе открылись бы прямо в окне приложения.
  const guard = (event, url) => {
    if (sameOrigin(url)) return
    event.preventDefault()
    openExternalSafe(url)
  }
  win.webContents.on('will-navigate', (e, url) => guard(e, e.url ?? url))
  win.webContents.on('will-redirect', (e, url) => guard(e, e.url ?? url))
  win.webContents.on('will-attach-webview', (e) => e.preventDefault())

  if (DEV_URL) {
    win.loadURL(DEV_URL)
    win.webContents.openDevTools({ mode: 'detach' })
  } else {
    win.loadURL(indexUrl)
  }

  win.on('closed', () => { win = null })
}

// Один экземпляр приложения.
if (!app.requestSingleInstanceLock()) {
  app.quit()
} else {
  app.on('second-instance', () => {
    if (win) { if (win.isMinimized()) win.restore(); win.focus() }
  })

  app.whenReady().then(() => {
    hardenSession(session.defaultSession)
    serve(path.join(__dirname, '..', 'dist'))
    createWindow()
    app.on('activate', () => {
      if (BrowserWindow.getAllWindows().length === 0) createWindow()
    })
  })

  app.on('window-all-closed', () => {
    if (process.platform !== 'darwin') app.quit()
  })
}
