/**
 * Пресеты помещений: габариты, конструкции ограждений и обстановка.
 *
 * Мебель — не украшение: каждый предмет участвует в симуляции своим
 * поглощением, рассеянием и звукоизоляцией. Пустая коробка звучит как ангар,
 * та же комната с диваном, шкафом и ковром — как жилая.
 *
 * Координаты: центр комнаты — (0, ?, 0), пол на y = 0.
 * У объектов задаётся центр, поэтому стоящий на полу предмет высотой h
 * имеет y = h / 2.
 */

let seq = 0

/** Компактное описание предмета обстановки. */
function O(name, type, material, pos, size, color, rotY = 0) {
  return {
    id: 'p' + (++seq),
    type,
    name,
    material,
    pos: { x: pos[0], y: pos[1], z: pos[2] },
    rot: { x: 0, y: rotY, z: 0 },
    size: { x: size[0], y: size[1], z: size[2] },
    color,
    opacity: 1,
    wireframe: false,
    visible: true,
  }
}

/* ------------------------------------------------------------------ */

function gamingRoom() {
  const W = 4.2, D = 5.4
  const hx = W / 2, hz = D / 2
  return [
    // рабочее место у северной стены
    O('Стол', 'box', 'woodSolid', [-0.5, 0.37, -hz + 0.42], [1.7, 0.74, 0.72], '#6b4a2f'),
    O('Монитор', 'box', 'plastic', [-0.7, 1.06, -hz + 0.28], [0.62, 0.38, 0.06], '#14171c'),
    O('Монитор 2', 'box', 'plastic', [0.28, 1.06, -hz + 0.36], [0.55, 0.34, 0.06], '#14171c', -28),
    O('Системный блок', 'box', 'metal', [-1.35, 0.23, -hz + 0.5], [0.24, 0.46, 0.46], '#2a2d33'),
    O('Колонка L', 'box', 'woodSolid', [-1.32, 0.88, -hz + 0.3], [0.18, 0.28, 0.22], '#23262b'),
    O('Колонка R', 'box', 'woodSolid', [0.32, 0.88, -hz + 0.3], [0.18, 0.28, 0.22], '#23262b'),
    O('Кресло', 'box', 'upholstery', [-0.45, 0.58, -hz + 1.5], [0.66, 1.16, 0.66], '#2f3540'),

    // спальная и хозяйственная часть
    O('Кровать', 'box', 'mattress', [hx - 0.85, 0.28, 0.7], [1.45, 0.56, 2.0], '#8d8577'),
    O('Шкаф', 'box', 'woodSolid', [-hx + 0.35, 1.05, 1.6], [0.62, 2.1, 1.2], '#5d4127', 90),
    O('Стеллаж с книгами', 'box', 'bookshelf', [hx - 0.18, 0.95, -1.5], [0.32, 1.9, 0.9], '#7a5236'),
    O('Ковёр', 'box', 'carpetThick', [-0.2, 0.011, -0.4], [2.4, 0.022, 1.8], '#5c4b46'),

    // окно и шторы на южной стене
    O('Окно', 'panel', 'glass', [0.4, 1.45, hz - 0.06], [1.6, 1.3, 0.05], '#9fc7d6'),
    O('Штора L', 'panel', 'curtainHeavy', [-0.7, 1.4, hz - 0.14], [0.7, 2.0, 0.08], '#3f4a5c'),
    O('Штора R', 'panel', 'curtainHeavy', [1.5, 1.4, hz - 0.14], [0.7, 2.0, 0.08], '#3f4a5c'),

    O('Телевизор', 'box', 'plastic', [hx - 0.1, 1.5, -0.2], [0.06, 0.7, 1.2], '#0d1014'),
    O('Растение', 'cylinder', 'plant', [hx - 0.45, 0.55, -hz + 0.6], [0.45, 1.1, 0.45], '#3f7a3a'),
    O('Дверь', 'panel', 'doorWood', [-hx + 0.06, 1.02, -1.4], [0.06, 2.05, 0.9], '#8a5f3a'),
  ]
}

function livingRoom() {
  const W = 5.6, D = 7.0
  const hx = W / 2, hz = D / 2
  return [
    O('Диван', 'box', 'upholstery', [0, 0.42, hz - 1.3], [2.3, 0.85, 0.95], '#4c5a6b'),
    O('Кресло', 'box', 'upholstery', [-hx + 0.9, 0.42, hz - 2.6], [0.9, 0.85, 0.9], '#44505f', 35),
    O('Журнальный стол', 'box', 'woodSolid', [0, 0.22, hz - 2.5], [1.1, 0.44, 0.6], '#6b4a2f'),
    O('Тумба под ТВ', 'box', 'woodSolid', [0, 0.28, -hz + 0.35], [1.8, 0.56, 0.45], '#4a3a2c'),
    O('Телевизор', 'box', 'plastic', [0, 0.95, -hz + 0.3], [1.4, 0.8, 0.07], '#0d1014'),
    O('Стеллаж', 'box', 'bookshelf', [-hx + 0.2, 1.0, 0.4], [0.36, 2.0, 1.6], '#7a5236'),
    O('Ковёр', 'box', 'carpetThick', [0, 0.011, hz - 2.3], [3.0, 0.022, 2.2], '#5c4b46'),
    O('Окно', 'panel', 'glassThick', [0.6, 1.5, hz - 0.06], [2.0, 1.5, 0.06], '#a9d2e0'),
    O('Штора L', 'panel', 'curtainHeavy', [-0.8, 1.5, hz - 0.16], [0.9, 2.3, 0.1], '#39424f'),
    O('Штора R', 'panel', 'curtainHeavy', [2.0, 1.5, hz - 0.16], [0.9, 2.3, 0.1], '#39424f'),
    O('Растение', 'cylinder', 'plant', [hx - 0.5, 0.7, hz - 0.7], [0.5, 1.4, 0.5], '#3f7a3a'),
    O('Обеденный стол', 'box', 'woodSolid', [hx - 1.3, 0.37, -1.2], [1.4, 0.74, 0.9], '#6b4a2f'),
    O('Стул 1', 'box', 'woodSolid', [hx - 1.3, 0.45, -0.5], [0.45, 0.9, 0.45], '#5d4127'),
    O('Стул 2', 'box', 'woodSolid', [hx - 1.3, 0.45, -1.9], [0.45, 0.9, 0.45], '#5d4127'),
  ]
}

function bedroom() {
  const W = 3.6, D = 4.4
  const hx = W / 2, hz = D / 2
  return [
    O('Кровать', 'box', 'mattress', [0, 0.3, 0.4], [1.8, 0.6, 2.1], '#8d8577'),
    O('Изголовье', 'panel', 'upholstery', [0, 0.9, -0.72], [1.9, 0.9, 0.12], '#4c5a6b'),
    O('Тумба L', 'box', 'woodSolid', [-1.15, 0.28, -0.4], [0.45, 0.56, 0.4], '#6b4a2f'),
    O('Тумба R', 'box', 'woodSolid', [1.15, 0.28, -0.4], [0.45, 0.56, 0.4], '#6b4a2f'),
    O('Шкаф', 'box', 'woodSolid', [-hx + 0.32, 1.1, hz - 1.2], [0.6, 2.2, 1.6], '#5d4127'),
    O('Ковёр', 'box', 'carpetThick', [0, 0.011, 1.6], [2.4, 0.022, 1.4], '#5c4b46'),
    O('Окно', 'panel', 'glassThick', [0, 1.5, -hz + 0.06], [1.4, 1.3, 0.06], '#a9d2e0'),
    O('Штора', 'panel', 'curtainHeavy', [0, 1.5, -hz + 0.16], [2.0, 2.2, 0.12], '#39424f'),
    O('Комод', 'box', 'woodSolid', [hx - 0.3, 0.5, hz - 1.0], [0.5, 1.0, 1.2], '#6b4a2f'),
  ]
}

function studioRoom() {
  const W = 4.6, D = 6.0
  const hx = W / 2, hz = D / 2
  const panels = []
  for (const z of [-1.6, -0.2, 1.2]) {
    panels.push(O('Панель L', 'panel', 'acoustic', [-hx + 0.05, 1.4, z], [0.08, 1.2, 0.6], '#2f3540', 90))
    panels.push(O('Панель R', 'panel', 'acoustic', [hx - 0.05, 1.4, z], [0.08, 1.2, 0.6], '#2f3540', 90))
  }
  return [
    O('Стол', 'box', 'woodSolid', [0, 0.37, -hz + 0.6], [1.9, 0.74, 0.8], '#6b4a2f'),
    O('Монитор L', 'box', 'woodSolid', [-0.6, 1.05, -hz + 0.45], [0.22, 0.34, 0.26], '#22262c'),
    O('Монитор R', 'box', 'woodSolid', [0.6, 1.05, -hz + 0.45], [0.22, 0.34, 0.26], '#22262c'),
    O('Экран', 'box', 'plastic', [0, 1.0, -hz + 0.3], [0.7, 0.42, 0.05], '#10141a'),
    O('Кресло', 'box', 'upholstery', [0, 0.55, -hz + 1.6], [0.7, 1.1, 0.7], '#2f3540'),
    ...panels,
    O('Ловушка 1', 'cylinder', 'bassTrap', [-hx + 0.35, 1.3, -hz + 0.35], [0.6, 2.4, 0.6], '#353b47'),
    O('Ловушка 2', 'cylinder', 'bassTrap', [hx - 0.35, 1.3, -hz + 0.35], [0.6, 2.4, 0.6], '#353b47'),
    O('Ловушка 3', 'cylinder', 'bassTrap', [-hx + 0.35, 1.3, hz - 0.35], [0.6, 2.4, 0.6], '#353b47'),
    O('Ловушка 4', 'cylinder', 'bassTrap', [hx - 0.35, 1.3, hz - 0.35], [0.6, 2.4, 0.6], '#353b47'),
    O('Потолочное облако', 'panel', 'acoustic', [0, 2.6, -hz + 1.2], [1.8, 0.1, 1.2], '#2f3540'),
    O('Диван', 'box', 'upholstery', [0, 0.42, hz - 0.9], [2.0, 0.85, 0.9], '#3c4756'),
    O('Стеллаж', 'box', 'bookshelf', [-hx + 0.2, 0.9, hz - 2.2], [0.35, 1.8, 0.9], '#7a5236'),
  ]
}

function bathroom() {
  const W = 2.2, D = 2.6
  const hx = W / 2, hz = D / 2
  return [
    O('Ванна', 'box', 'tile', [-hx + 0.4, 0.28, 0], [0.75, 0.56, 1.7], '#dfe6ea'),
    O('Раковина', 'box', 'tile', [hx - 0.28, 0.85, -hz + 0.5], [0.5, 0.2, 0.42], '#e8eef2'),
    O('Зеркало', 'panel', 'glass', [hx - 0.06, 1.55, -hz + 0.5], [0.06, 0.7, 0.6], '#bcd6e2'),
    O('Унитаз', 'box', 'tile', [hx - 0.32, 0.2, hz - 0.45], [0.4, 0.4, 0.6], '#e8eef2'),
    O('Полотенце', 'panel', 'curtainLight', [hx - 0.08, 1.1, 0.2], [0.06, 0.7, 0.4], '#93a3b5'),
  ]
}

function classroom() {
  const W = 7.0, D = 9.0
  const rows = []
  for (let r = 0; r < 4; r++) {
    for (let c = 0; c < 3; c++) {
      const x = (c - 1) * 1.8
      const z = -1.5 + r * 1.4
      rows.push(O(`Парта ${r + 1}-${c + 1}`, 'box', 'woodSolid', [x, 0.37, z], [1.2, 0.74, 0.5], '#6b4a2f'))
      rows.push(O(`Стул ${r + 1}-${c + 1}`, 'box', 'plastic', [x, 0.42, z + 0.6], [1.0, 0.85, 0.4], '#39424f'))
    }
  }
  return [
    O('Доска', 'panel', 'plastic', [0, 1.4, -D / 2 + 0.06], [4.0, 1.2, 0.06], '#1e2a24'),
    O('Стол преподавателя', 'box', 'woodSolid', [-1.6, 0.37, -D / 2 + 1.2], [1.4, 0.74, 0.7], '#5d4127'),
    ...rows,
    O('Шторы', 'panel', 'curtainLight', [W / 2 - 0.1, 1.6, 0], [0.08, 2.4, 5.0], '#93a3b5'),
  ]
}

function garageRoom() {
  return [
    O('Верстак', 'box', 'woodSolid', [-2.2, 0.45, -2.6], [2.2, 0.9, 0.7], '#5d4127'),
    O('Стеллаж', 'box', 'metal', [2.5, 1.0, -2.4], [0.5, 2.0, 1.6], '#4a4f57'),
    O('Ящики', 'box', 'woodSolid', [2.3, 0.35, 1.6], [0.8, 0.7, 1.2], '#6b4a2f'),
  ]
}

function hallRoom() {
  const seats = []
  for (let r = 0; r < 8; r++) {
    for (let c = 0; c < 8; c++) {
      seats.push(O(`Кресло ${r + 1}-${c + 1}`, 'box', 'upholstery',
        [(c - 3.5) * 1.1, 0.45, -4 + r * 1.2], [0.9, 0.9, 0.7], '#5a2230'))
    }
  }
  return [
    O('Сцена', 'box', 'woodSolid', [0, 0.45, -11], [14, 0.9, 6], '#4a3524'),
    ...seats,
  ]
}

/* ------------------------------------------------------------------ */

export const ROOM_PRESETS = {
  gaming: {
    label: 'Игровая комната',
    width: 4.2, depth: 5.4, height: 2.65,
    walls: 'drywall', floor: 'laminate', ceiling: 'drywall',
    air: 'room',
    construction: 'Перегородки ГКЛ 2×12.5 мм по стойкам с минватой, за ними — соседние '
      + 'комнаты квартиры. Пол: ламинат с подложкой по бетонной стяжке (снизу соседи). '
      + 'Потолок: ГКЛ по профилю, за ним плита перекрытия. Окно — одинарное стекло 4 мм, '
      + 'закрыто плотными портьерами.',
    build: gamingRoom,
  },
  living: {
    label: 'Гостиная',
    width: 5.6, depth: 7.0, height: 2.9,
    walls: 'plaster', floor: 'parquet', ceiling: 'drywall',
    air: 'room',
    construction: 'Кирпичные стены 250 мм со штукатуркой, за наружной — улица. '
      + 'Паркет по стяжке, подвесной потолок из ГКЛ. Стеклопакет с портьерами.',
    build: livingRoom,
  },
  bedroom: {
    label: 'Спальня',
    width: 3.6, depth: 4.4, height: 2.6,
    walls: 'drywall', floor: 'carpetThick', ceiling: 'drywall',
    air: 'room',
    construction: 'Каркасные перегородки, ковровое покрытие с подложкой, '
      + 'стеклопакет с плотной шторой. Много мягкого — короткое время реверберации.',
    build: bedroom,
  },
  studio: {
    label: 'Студия звукозаписи',
    width: 4.6, depth: 6.0, height: 3.0,
    walls: 'drywall', floor: 'woodFloor', ceiling: 'ceilingTile',
    air: 'studio',
    construction: 'Комната в комнате: ГКЛ в два слоя по стойкам, на стенах — акустические '
      + 'панели 50 мм (объекты сцены), в углах басовые ловушки, подвесной акустический '
      + 'потолок и облако над рабочим местом. Пол деревянный по лагам.',
    build: studioRoom,
  },
  bathroom: {
    label: 'Санузел',
    width: 2.2, depth: 2.6, height: 2.5,
    walls: 'tile', floor: 'tile', ceiling: 'plaster',
    air: 'cave',
    construction: 'Керамическая плитка по кирпичу, стяжка с плиткой на полу. '
      + 'Почти нечему поглощать — сильное гулкое эхо на средних и высоких.',
    build: bathroom,
  },
  classroom: {
    label: 'Учебный класс',
    width: 7.0, depth: 9.0, height: 3.2,
    walls: 'plaster', floor: 'laminate', ceiling: 'ceilingTile',
    air: 'room',
    construction: 'Оштукатуренные кирпичные стены, подвесной акустический потолок, '
      + 'парты и стулья. Типичная гулкость школьного класса.',
    build: classroom,
  },
  garage: {
    label: 'Гараж',
    width: 6.0, depth: 7.0, height: 3.2,
    walls: 'concreteRaw', floor: 'concrete', ceiling: 'metal',
    air: 'room',
    construction: 'Бетонные блоки без отделки, бетонный пол, металлические ворота '
      + 'и профлист сверху. Почти нет поглощения — длинный звонкий хвост.',
    build: garageRoom,
  },
  hall: {
    label: 'Концертный зал',
    width: 18, depth: 26, height: 12,
    walls: 'woodPanel', floor: 'woodFloor', ceiling: 'plaster',
    air: 'room',
    construction: 'Деревянная обшивка по обрешётке (рассеивает и гасит бас), '
      + 'деревянная сцена, оштукатуренный потолок, кресла с мягкой обивкой.',
    build: hallRoom,
  },
  cathedral: {
    label: 'Собор',
    width: 22, depth: 40, height: 24,
    walls: 'brick', floor: 'concrete', ceiling: 'brick',
    air: 'cave',
    construction: 'Каменная кладка и каменный пол, огромный объём. '
      + 'Поглощать нечему — время реверберации в разы больше жилой комнаты.',
    build: () => [],
  },
  booth: {
    label: 'Дикторская кабина',
    width: 2.2, depth: 2.2, height: 2.4,
    walls: 'acousticFoam', floor: 'carpetThick', ceiling: 'acousticFoam',
    air: 'studio',
    construction: 'Кабина, обшитая поролоном, ковёр на полу. '
      + 'Практически заглушённое помещение.',
    build: () => [],
  },
  corridor: {
    label: 'Коридор',
    width: 1.8, depth: 12, height: 2.7,
    walls: 'plaster', floor: 'laminate', ceiling: 'plaster',
    air: 'room',
    construction: 'Длинный узкий проход с твёрдыми стенами: сильные боковые отражения '
      + 'и характерное «порхающее» эхо.',
    build: () => [],
  },
}

/** Список объектов пресета с уникальными идентификаторами. */
export function presetObjects(key) {
  const p = ROOM_PRESETS[key]
  if (!p || !p.build) return []
  return p.build().map((o, i) => ({ ...o, id: 'p' + key + i }))
}
