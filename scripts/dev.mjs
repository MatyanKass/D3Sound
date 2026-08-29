/**
 * Дев-режим десктопа: поднимает Vite и запускает Electron поверх него.
 * Запуск: npm run app
 */
import { createServer } from 'vite'
import { spawn } from 'node:child_process'
import electron from 'electron'

const server = await createServer({ server: { open: false } })
await server.listen()
const url = server.resolvedUrls?.local?.[0] ?? `http://localhost:${server.config.server.port}/`
console.log('[d3sound] vite:', url)

const child = spawn(electron, ['.'], {
  stdio: 'inherit',
  env: { ...process.env, D3_DEV_URL: url },
})

const stop = async (code = 0) => {
  await server.close().catch(() => {})
  process.exit(code)
}
child.on('close', (code) => stop(code ?? 0))
process.on('SIGINT', () => { child.kill(); stop(0) })
