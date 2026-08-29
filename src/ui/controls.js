import { get, set } from '../state.js'

/** Все созданные контролы — для массового обновления после смены состояния. */
const registry = []
let currentGroup = null

/** Контролы, созданные дальше, помечаются этой группой (для пересборки секций). */
export function group(name) { currentGroup = name }

/** Забыть контролы группы — вызывается перед пересборкой её DOM. */
export function disposeGroup(name) {
  for (let i = registry.length - 1; i >= 0; i--) {
    if (registry[i].group === name) registry.splice(i, 1)
  }
}

export function refreshAll() {
  for (const entry of registry) entry.fn()
}

function remember(fn) { registry.push({ fn, group: currentGroup }) }

function el(tag, cls, parent) {
  const node = document.createElement(tag)
  if (cls) node.className = cls
  if (parent) parent.appendChild(node)
  return node
}

function row(parent, label, wide = false) {
  const r = el('div', 'row' + (wide ? ' row--wide' : ''), parent)
  if (label) {
    const l = el('label', null, r)
    l.textContent = label
  }
  const ctl = el('div', 'row__ctl', r)
  return ctl
}

/** Сворачиваемая секция. */
export function folder(parent, title, icon = '', open = true) {
  const f = el('div', 'folder' + (open ? '' : ' closed'), parent)
  const head = el('button', 'folder__head', f)
  head.innerHTML = `<span class="folder__ico">${icon}</span><span>${title}</span><span class="folder__chev">▾</span>`
  const body = el('div', 'folder__body', f)
  head.onclick = () => f.classList.toggle('closed')
  return body
}

/** Ползунок + числовое поле. */
export function slider(parent, opts) {
  const ctl = row(parent, opts.label)
  const range = el('input', null, ctl)
  range.type = 'range'
  const num = el('input', null, ctl)
  num.type = 'number'

  const bounds = () => (opts.bounds ? opts.bounds() : [opts.min, opts.max])
  const sync = (v) => {
    const [min, max] = bounds()
    range.min = num.min = min
    range.max = num.max = max
    range.step = num.step = opts.step ?? 0.01
    range.value = num.value = v
  }
  const apply = (raw) => {
    const [min, max] = bounds()
    const v = clampRound(raw, min, max, opts.step ?? 0.01)
    set(opts.path, v)
    opts.onChange?.(v)
    sync(v)
  }

  range.oninput = () => apply(parseFloat(range.value))
  num.onchange = () => apply(parseFloat(num.value))

  const refresh = () => {
    if (document.activeElement === range || document.activeElement === num) return
    sync(get(opts.path))
  }
  refresh()
  remember(refresh)
  return { range, num, refresh }
}

function clampRound(v, min, max, step) {
  if (!Number.isFinite(v)) v = min
  v = Math.min(max, Math.max(min, v))
  const decimals = (String(step).split('.')[1] || '').length
  return parseFloat(v.toFixed(decimals))
}

/** Выпадающий список. options — объект {value: label} или массив пар. */
export function select(parent, opts) {
  const ctl = row(parent, opts.label)
  const sel = el('select', null, ctl)
  const entries = Array.isArray(opts.options) ? opts.options : Object.entries(opts.options)
  for (const [value, label] of entries) {
    const o = el('option', null, sel)
    o.value = value
    o.textContent = typeof label === 'string' ? label : label.label
  }
  sel.onchange = () => {
    if (opts.path) set(opts.path, sel.value)
    opts.onChange?.(sel.value)
  }
  const refresh = () => { if (opts.path) sel.value = get(opts.path) }
  refresh()
  remember(refresh)
  return { sel, refresh }
}

/** Переключатель. */
export function toggle(parent, opts) {
  const ctl = row(parent, opts.label)
  const wrap = el('label', 'switch', ctl)
  const input = el('input', null, wrap)
  input.type = 'checkbox'
  el('span', null, wrap)
  input.onchange = () => {
    if (opts.path) set(opts.path, input.checked)
    opts.onChange?.(input.checked)
  }
  const refresh = () => { if (opts.path) input.checked = !!get(opts.path) }
  refresh()
  remember(refresh)
  return { input, refresh }
}

/** Текстовое поле. */
export function text(parent, opts) {
  const ctl = row(parent, opts.label)
  const input = el('input', null, ctl)
  input.type = 'text'
  input.onchange = () => {
    if (opts.path) set(opts.path, input.value)
    opts.onChange?.(input.value)
  }
  const refresh = () => { if (opts.path) input.value = get(opts.path) ?? '' }
  refresh()
  remember(refresh)
  return { input, refresh }
}

/** Выбор цвета. */
export function color(parent, opts) {
  const ctl = row(parent, opts.label)
  const input = el('input', null, ctl)
  input.type = 'color'
  input.oninput = () => {
    set(opts.path, input.value)
    opts.onChange?.(input.value)
  }
  const refresh = () => { input.value = get(opts.path) }
  refresh()
  remember(refresh)
  return { input, refresh }
}

/** Ряд кнопок. */
export function buttons(parent, list) {
  const g = el('div', 'btn-group', parent)
  for (const b of list) {
    const btn = el('button', 'btn' + (b.accent ? ' btn--accent' : ''), g)
    btn.textContent = b.label
    if (b.title) btn.title = b.title
    btn.onclick = b.onClick
  }
  return g
}

/** Пояснительный текст. */
export function note(parent, html) {
  const p = el('p', 'note', parent)
  p.innerHTML = html
  return p
}

export { el }
