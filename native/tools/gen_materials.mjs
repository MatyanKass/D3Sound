/**
 * Таблица материалов для C из src/audio/materials.js — чтобы данные
 * жили в одном месте. Запуск: node native/tools/gen_materials.mjs
 */
import { writeFileSync } from 'node:fs'
import { MATERIALS } from '../../src/audio/materials.js'

const f = (v) => (Number.isInteger(v) ? v + '.0f' : v + 'f')
const row = (a) => '{' + a.map(f).join(', ') + '}'
let out = '/* Сгенерировано tools/gen_materials.mjs из src/audio/materials.js. Не править руками. */\n'
for (const [key, m] of Object.entries(MATERIALS)) {
  const id = 'D3S_MAT_' + key.replace(/[A-Z]/g, (c) => '_' + c).toUpperCase()
  out += `[${id}] = {"${key}", {${row(m.absorption)},\n    ${row(m.scattering)},\n    ${row(m.transmission)}}},\n`
}
writeFileSync(new URL('../src/materials_table.inc', import.meta.url), out)
