/**
 * База акустических материалов.
 *
 * Для каждого материала заданы:
 *   absorption  — коэффициент поглощения α по октавам 125…8000 Гц (доля энергии);
 *   scattering  — коэффициент рассеяния s: доля энергии, уходящая не зеркально,
 *                 а по закону Ламберта (шероховатость, мебель, книги);
 *   transmission— звукоизоляция R по октавам, дБ: сколько теряет звук,
 *                 прошедший сквозь конструкцию;
 *   density, thickness — плотность (кг/м³) и толщина (м) конструкции;
 *   construction — из чего собрано и что за ним;
 *   color/rough/metal — как выглядит в сцене.
 *
 * Значения — типовые справочные (Vorländer, Cox & D'Antonio, каталоги
 * строительной акустики). Это не паспорт конкретного изделия, но порядок величин
 * и форма частотной зависимости соответствуют реальным измерениям.
 */

export const BANDS = [125, 250, 500, 1000, 2000, 4000, 8000]
export const BAND_COUNT = BANDS.length

const M = (o) => ({
  scattering: [0.1, 0.1, 0.12, 0.14, 0.16, 0.18, 0.2],
  transmission: [20, 24, 28, 32, 36, 38, 38],
  density: 800,
  thickness: 0.05,
  rough: 0.9,
  metal: 0,
  ...o,
})

export const MATERIALS = {
  /* ---------------- несущие конструкции ---------------- */
  concrete: M({
    label: 'Бетон окрашенный',
    group: 'Конструкции',
    construction: 'Монолит 200 мм, окрашен. За стеной — соседнее помещение.',
    absorption: [0.01, 0.01, 0.02, 0.02, 0.02, 0.03, 0.03],
    scattering: [0.04, 0.05, 0.05, 0.06, 0.07, 0.08, 0.1],
    transmission: [45, 50, 55, 60, 65, 70, 70],
    density: 2300, thickness: 0.2,
    color: 0x8e9199, rough: 0.95,
  }),
  concreteRaw: M({
    label: 'Бетон необработанный',
    group: 'Конструкции',
    construction: 'Монолит 200 мм без отделки, пористая поверхность.',
    absorption: [0.01, 0.02, 0.04, 0.06, 0.08, 0.10, 0.10],
    scattering: [0.08, 0.10, 0.12, 0.14, 0.16, 0.20, 0.22],
    transmission: [44, 49, 54, 59, 64, 68, 68],
    density: 2300, thickness: 0.2,
    color: 0x9a9d9f, rough: 1.0,
  }),
  brick: M({
    label: 'Кирпич',
    group: 'Конструкции',
    construction: 'Кладка 250 мм с расшивкой. За стеной — улица или соседи.',
    absorption: [0.03, 0.03, 0.03, 0.04, 0.05, 0.07, 0.08],
    scattering: [0.12, 0.14, 0.16, 0.20, 0.24, 0.28, 0.3],
    transmission: [38, 42, 45, 50, 55, 58, 58],
    density: 1800, thickness: 0.25,
    color: 0x9c6a56, rough: 0.92,
  }),
  plaster: M({
    label: 'Штукатурка по кладке',
    group: 'Конструкции',
    construction: 'Известковая штукатурка 20 мм по кирпичу 250 мм.',
    absorption: [0.013, 0.015, 0.02, 0.03, 0.04, 0.05, 0.05],
    scattering: [0.05, 0.06, 0.07, 0.08, 0.1, 0.12, 0.14],
    transmission: [40, 44, 47, 52, 56, 59, 59],
    density: 1600, thickness: 0.27,
    color: 0xd9d2c6, rough: 0.85,
  }),
  drywall: M({
    label: 'Гипсокартон на каркасе',
    group: 'Конструкции',
    construction: 'ГКЛ 2×12.5 мм по стойкам, воздушный зазор 75 мм с минватой. '
      + 'Резонанс каркаса даёт заметное поглощение баса.',
    absorption: [0.29, 0.10, 0.05, 0.04, 0.07, 0.09, 0.09],
    scattering: [0.04, 0.05, 0.06, 0.08, 0.1, 0.12, 0.14],
    transmission: [22, 28, 34, 40, 45, 42, 42],
    density: 700, thickness: 0.1,
    color: 0xd8d4cc, rough: 0.9,
  }),
  glass: M({
    label: 'Стекло 4 мм',
    group: 'Конструкции',
    construction: 'Одинарное остекление 4 мм в раме. За ним — улица.',
    absorption: [0.35, 0.25, 0.18, 0.12, 0.07, 0.04, 0.04],
    scattering: [0.02, 0.02, 0.03, 0.03, 0.04, 0.05, 0.05],
    transmission: [20, 22, 26, 29, 31, 25, 28],
    density: 2500, thickness: 0.004,
    color: 0x9fc7d6, rough: 0.08,
  }),
  glassThick: M({
    label: 'Стеклопакет',
    group: 'Конструкции',
    construction: 'Двухкамерный стеклопакет 4-16-4-16-4. За ним — улица.',
    absorption: [0.10, 0.06, 0.04, 0.03, 0.02, 0.02, 0.02],
    scattering: [0.02, 0.02, 0.02, 0.03, 0.03, 0.04, 0.04],
    transmission: [28, 32, 36, 40, 44, 40, 42],
    density: 2500, thickness: 0.04,
    color: 0xa9d2e0, rough: 0.05,
  }),
  tile: M({
    label: 'Керамическая плитка',
    group: 'Конструкции',
    construction: 'Плитка 8 мм на клею по кирпичу или стяжке. Санузлы, кухни.',
    absorption: [0.01, 0.01, 0.01, 0.02, 0.02, 0.02, 0.02],
    scattering: [0.03, 0.04, 0.05, 0.06, 0.07, 0.08, 0.1],
    transmission: [36, 40, 44, 48, 52, 55, 55],
    density: 2000, thickness: 0.26,
    color: 0xdfe6ea, rough: 0.2,
  }),
  metal: M({
    label: 'Металл',
    group: 'Конструкции',
    construction: 'Стальной лист 2 мм по каркасу (гараж, ангар).',
    absorption: [0.05, 0.04, 0.04, 0.04, 0.05, 0.05, 0.05],
    scattering: [0.03, 0.04, 0.05, 0.06, 0.07, 0.08, 0.1],
    transmission: [18, 22, 25, 28, 30, 26, 28],
    density: 7800, thickness: 0.002,
    color: 0xb8bcc4, rough: 0.28, metal: 0.85,
  }),
  doorWood: M({
    label: 'Дверь деревянная',
    group: 'Конструкции',
    construction: 'Полотно 40 мм, щелевое уплотнение. За ней — коридор.',
    absorption: [0.14, 0.10, 0.06, 0.08, 0.10, 0.10, 0.10],
    scattering: [0.06, 0.08, 0.1, 0.12, 0.14, 0.16, 0.18],
    transmission: [15, 18, 20, 22, 24, 26, 26],
    density: 600, thickness: 0.04,
    color: 0x8a5f3a, rough: 0.7,
  }),

  /* ---------------- полы ---------------- */
  woodFloor: M({
    label: 'Деревянный пол по лагам',
    group: 'Полы',
    construction: 'Доска 30 мм по лагам, под ней воздушная полость.',
    absorption: [0.15, 0.11, 0.10, 0.07, 0.06, 0.07, 0.07],
    scattering: [0.05, 0.06, 0.07, 0.08, 0.1, 0.12, 0.14],
    transmission: [20, 24, 27, 30, 33, 35, 35],
    density: 600, thickness: 0.03,
    color: 0xa8763f, rough: 0.7,
  }),
  parquet: M({
    label: 'Паркет по стяжке',
    group: 'Полы',
    construction: 'Паркет 15 мм, клеевой монтаж на бетонную стяжку.',
    absorption: [0.04, 0.04, 0.07, 0.06, 0.06, 0.07, 0.07],
    scattering: [0.04, 0.05, 0.05, 0.06, 0.08, 0.1, 0.12],
    transmission: [40, 45, 50, 55, 60, 64, 64],
    density: 700, thickness: 0.2,
    color: 0xb07c46, rough: 0.45,
  }),
  laminate: M({
    label: 'Ламинат с подложкой',
    group: 'Полы',
    construction: 'Ламинат 8 мм по подложке 3 мм на стяжке.',
    absorption: [0.02, 0.03, 0.04, 0.05, 0.05, 0.06, 0.06],
    scattering: [0.03, 0.04, 0.05, 0.06, 0.07, 0.08, 0.1],
    transmission: [38, 43, 48, 53, 58, 62, 62],
    density: 800, thickness: 0.2,
    color: 0xc09566, rough: 0.35,
  }),
  carpet: M({
    label: 'Ковролин тонкий',
    group: 'Полы',
    construction: 'Ковролин 6 мм, уложен прямо на бетон.',
    absorption: [0.02, 0.06, 0.14, 0.37, 0.60, 0.65, 0.65],
    scattering: [0.08, 0.1, 0.12, 0.15, 0.2, 0.25, 0.3],
    transmission: [40, 45, 50, 55, 60, 64, 64],
    density: 200, thickness: 0.006,
    color: 0x6b5b73, rough: 1.0,
  }),
  carpetThick: M({
    label: 'Ковёр с подложкой',
    group: 'Полы',
    construction: 'Ворс 10 мм по войлочной подложке 10 мм.',
    absorption: [0.08, 0.24, 0.57, 0.69, 0.71, 0.73, 0.73],
    scattering: [0.1, 0.12, 0.15, 0.2, 0.25, 0.3, 0.35],
    transmission: [40, 45, 50, 55, 60, 64, 64],
    density: 250, thickness: 0.02,
    color: 0x6a4f4a, rough: 1.0,
  }),

  /* ---------------- потолки и акустика ---------------- */
  ceilingTile: M({
    label: 'Подвесной акуст. потолок',
    group: 'Акустика',
    construction: 'Минеральная плита 20 мм на подвесах, зазор 200 мм.',
    absorption: [0.30, 0.45, 0.65, 0.75, 0.80, 0.80, 0.78],
    scattering: [0.1, 0.12, 0.15, 0.18, 0.2, 0.22, 0.25],
    transmission: [12, 16, 20, 24, 26, 28, 28],
    density: 300, thickness: 0.02,
    color: 0xd7d7cf, rough: 1.0,
  }),
  acoustic: M({
    label: 'Акуст. панель 50 мм',
    group: 'Акустика',
    construction: 'Минеральная вата 50 мм в ткани, вплотную к стене.',
    absorption: [0.20, 0.55, 0.90, 0.97, 0.98, 0.95, 0.92],
    scattering: [0.15, 0.2, 0.25, 0.3, 0.35, 0.4, 0.45],
    transmission: [4, 6, 8, 10, 12, 14, 14],
    density: 60, thickness: 0.05,
    color: 0x2f3540, rough: 1.0,
  }),
  acousticFoam: M({
    label: 'Поролон акустический',
    group: 'Акустика',
    construction: 'Клиновидный поролон 50 мм.',
    absorption: [0.10, 0.30, 0.65, 0.85, 0.90, 0.90, 0.88],
    scattering: [0.3, 0.35, 0.4, 0.45, 0.5, 0.55, 0.6],
    transmission: [3, 5, 7, 9, 11, 12, 12],
    density: 30, thickness: 0.05,
    color: 0x3a3a42, rough: 1.0,
  }),
  bassTrap: M({
    label: 'Басовая ловушка',
    group: 'Акустика',
    construction: 'Угловая ловушка 300 мм, минвата плотностью 40 кг/м³.',
    absorption: [0.55, 0.80, 0.85, 0.80, 0.75, 0.70, 0.65],
    scattering: [0.2, 0.25, 0.3, 0.35, 0.4, 0.45, 0.5],
    transmission: [6, 9, 12, 14, 16, 18, 18],
    density: 40, thickness: 0.3,
    color: 0x353b47, rough: 1.0,
  }),
  curtainHeavy: M({
    label: 'Портьеры тяжёлые',
    group: 'Акустика',
    construction: 'Плотная ткань 500 г/м², сборка 50 %, отступ от стены 100 мм.',
    absorption: [0.14, 0.35, 0.55, 0.72, 0.70, 0.65, 0.65],
    scattering: [0.3, 0.35, 0.4, 0.45, 0.5, 0.55, 0.6],
    transmission: [2, 3, 4, 5, 6, 7, 7],
    density: 500, thickness: 0.02,
    color: 0x4a5a6e, rough: 1.0,
  }),
  curtainLight: M({
    label: 'Штора лёгкая',
    group: 'Акустика',
    construction: 'Тюль / лёгкая ткань 150 г/м², сборка 100 %.',
    absorption: [0.05, 0.06, 0.39, 0.63, 0.70, 0.73, 0.73],
    scattering: [0.3, 0.35, 0.4, 0.45, 0.5, 0.55, 0.6],
    transmission: [1, 2, 3, 4, 5, 6, 6],
    density: 150, thickness: 0.01,
    color: 0x93a3b5, rough: 1.0,
  }),

  /* ---------------- мебель и наполнение ---------------- */
  woodPanel: M({
    label: 'Деревянная обшивка',
    group: 'Мебель',
    construction: 'Фанера 10 мм по обрешётке с зазором 50 мм — резонансный поглотитель.',
    absorption: [0.28, 0.22, 0.17, 0.09, 0.10, 0.11, 0.11],
    scattering: [0.1, 0.12, 0.15, 0.18, 0.2, 0.25, 0.3],
    transmission: [14, 17, 20, 23, 25, 27, 27],
    density: 600, thickness: 0.01,
    color: 0x8a6440, rough: 0.6,
  }),
  woodSolid: M({
    label: 'Массив дерева',
    group: 'Мебель',
    construction: 'Столешница, корпус мебели, массив 30 мм.',
    absorption: [0.10, 0.08, 0.06, 0.06, 0.06, 0.06, 0.06],
    scattering: [0.15, 0.18, 0.2, 0.25, 0.3, 0.35, 0.4],
    transmission: [16, 19, 22, 25, 27, 29, 29],
    density: 700, thickness: 0.03,
    color: 0x6b4a2f, rough: 0.55,
  }),
  upholstery: M({
    label: 'Мягкая мебель',
    group: 'Мебель',
    construction: 'Диван / кресло с поролоном и тканью.',
    absorption: [0.30, 0.45, 0.60, 0.70, 0.72, 0.70, 0.68],
    scattering: [0.4, 0.45, 0.5, 0.55, 0.6, 0.65, 0.7],
    transmission: [4, 6, 9, 11, 13, 15, 15],
    density: 60, thickness: 0.2,
    color: 0x4c5a6b, rough: 1.0,
  }),
  mattress: M({
    label: 'Матрас / кровать',
    group: 'Мебель',
    construction: 'Пружинный матрас с наполнителем 200 мм.',
    absorption: [0.20, 0.35, 0.55, 0.65, 0.70, 0.72, 0.70],
    scattering: [0.35, 0.4, 0.45, 0.5, 0.55, 0.6, 0.65],
    transmission: [4, 6, 8, 10, 12, 14, 14],
    density: 70, thickness: 0.2,
    color: 0x8d8577, rough: 1.0,
  }),
  bookshelf: M({
    label: 'Стеллаж с книгами',
    group: 'Мебель',
    construction: 'Полки, заполненные книгами: сильный рассеиватель.',
    absorption: [0.30, 0.40, 0.45, 0.50, 0.55, 0.60, 0.60],
    scattering: [0.5, 0.6, 0.7, 0.75, 0.8, 0.8, 0.8],
    transmission: [10, 14, 18, 20, 22, 24, 24],
    density: 400, thickness: 0.3,
    color: 0x7a5236, rough: 0.8,
  }),
  plastic: M({
    label: 'Пластик / техника',
    group: 'Мебель',
    construction: 'Корпус монитора, телевизора, бытовой техники.',
    absorption: [0.05, 0.05, 0.06, 0.07, 0.09, 0.10, 0.10],
    scattering: [0.1, 0.12, 0.15, 0.18, 0.2, 0.25, 0.3],
    transmission: [12, 15, 18, 20, 22, 24, 24],
    density: 1200, thickness: 0.01,
    color: 0x22262e, rough: 0.4,
  }),
  plant: M({
    label: 'Растение',
    group: 'Мебель',
    construction: 'Крупное комнатное растение с листвой.',
    absorption: [0.15, 0.20, 0.25, 0.30, 0.35, 0.40, 0.40],
    scattering: [0.6, 0.65, 0.7, 0.75, 0.8, 0.85, 0.85],
    transmission: [2, 3, 4, 5, 6, 7, 7],
    density: 100, thickness: 0.3,
    color: 0x3f7a3a, rough: 1.0,
  }),
  person: M({
    label: 'Человек',
    group: 'Мебель',
    construction: 'Сидящий человек в одежде.',
    absorption: [0.25, 0.35, 0.42, 0.46, 0.50, 0.50, 0.50],
    scattering: [0.6, 0.65, 0.7, 0.75, 0.8, 0.85, 0.85],
    transmission: [5, 7, 9, 11, 13, 15, 15],
    density: 1000, thickness: 0.3,
    color: 0xb08968, rough: 1.0,
  }),
}

/** Ключи по группам — для выпадающих списков. */
export function materialGroups() {
  const groups = {}
  for (const [key, m] of Object.entries(MATERIALS)) {
    ;(groups[m.group] ||= []).push([key, m.label])
  }
  return groups
}

export function material(key) { return MATERIALS[key] || MATERIALS.drywall || MATERIALS.concrete }

/** α на средних частотах (500 Гц) — короткая характеристика для интерфейса. */
export function alphaMid(key) { return material(key).absorption[2] }

/** Средняя звукоизоляция, дБ (для подписи). */
export function tlMid(key) { return material(key).transmission[2] }

/** Коэффициент отражения энергии по полосам: 1 − α. */
export function reflectionBands(key) {
  return material(key).absorption.map((a) => Math.max(0.005, 1 - a))
}

/** Доля прошедшей сквозь конструкцию энергии по полосам. */
export function transmissionBands(key) {
  return material(key).transmission.map((db) => Math.pow(10, -db / 10))
}
