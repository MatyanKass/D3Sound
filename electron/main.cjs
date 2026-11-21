const { app, BrowserWindow, shell } = require('electron')
const path = require('node:path')
const { registerScheme, serve, indexUrl } = require('./serve.cjs')

registerScheme()

// В деве грузим Vite-сервер, в собранном приложении — статические файлы из dist.
const DEV_URL = process.env.D3_DEV_URL || null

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
      backgroundThrottling: false,
    },
  })

  win.once('ready-to-show', () => win.show())

  // Внешние ссылки — в системный браузер, а не в окно приложения.
  win.webContents.setWindowOpenHandler(({ url }) => {
    // наружу — только веб-ссылки, никаких file:, ms-*, javascript: и т. п.
    try {
      const { protocol } = new URL(url)
      if (protocol === 'https:' || protocol === 'http:') shell.openExternal(url)
    } catch { /* не URL */ }
    return { action: 'deny' }
  })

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
