/**
 * Собственная схема app:// вместо file://.
 *
 * У file:// в Chromium непрозрачный origin: fetch() к своим же файлам запрещён,
 * а движку нужно грузить встроенные треки. app:// объявлен стандартным и
 * безопасным, поэтому страница ведёт себя как обычный сайт.
 */
const { protocol, net } = require('electron')
const path = require('node:path')
const { pathToFileURL } = require('node:url')

const SCHEME = 'app'
const HOST = 'd3sound'

/** Вызывать до app.whenReady(). */
function registerScheme() {
  protocol.registerSchemesAsPrivileged([{
    scheme: SCHEME,
    privileges: { standard: true, secure: true, supportFetchAPI: true, stream: true, corsEnabled: true },
  }])
}

/** Вызывать после app.whenReady(). root — папка со сборкой (dist). */
function serve(root) {
  const base = path.resolve(root)
  protocol.handle(SCHEME, async (request) => {
    const url = new URL(request.url)
    let pathname = decodeURIComponent(url.pathname)
    if (!pathname || pathname === '/') pathname = '/index.html'
    const file = path.join(base, pathname)
    // ровно папка сборки: соседняя «dist2» с тем же префиксом не проходит
    if (file !== base && !file.startsWith(base + path.sep)) return new Response('Forbidden', { status: 403 })
    try {
      return await net.fetch(pathToFileURL(file).toString())
    } catch {
      return new Response('Not found: ' + pathname, { status: 404 })
    }
  })
}

const indexUrl = `${SCHEME}://${HOST}/index.html`

module.exports = { registerScheme, serve, indexUrl, SCHEME, HOST }
