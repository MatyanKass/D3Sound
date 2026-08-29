/**
 * Модель воздуха: от параметров среды зависит и скорость звука, и то,
 * как быстро глохнут высокие частоты по пути.
 *
 * Источники формул:
 *   • скорость звука — из уравнения состояния идеального газа с поправкой
 *     на долю водяного пара (меняются молярная масса и показатель адиабаты);
 *   • затухание в атмосфере — ISO 9613-1 (релаксация кислорода и азота);
 *   • давление по высоте — барометрическая формула ISA.
 *
 * Модуль без зависимостей: используется и в браузере, и в Node-тестах.
 */

const R = 8.314462618        // Дж/(моль·К)
const M_DRY = 0.0289647      // кг/моль
const M_H2O = 0.018016       // кг/моль
const T0 = 273.15            // К
const P_REF = 101.325        // кПа

/** Готовые среды: температура °C, влажность %, давление кПа. */
export const AIR_PRESETS = {
  room: { label: 'Комната', temperature: 20, humidity: 45, pressure: 101.325 },
  studio: { label: 'Студия', temperature: 22, humidity: 50, pressure: 101.325 },
  winter: { label: 'Мороз', temperature: -15, humidity: 75, pressure: 102.5 },
  desert: { label: 'Пустыня', temperature: 45, humidity: 8, pressure: 100.0 },
  tropics: { label: 'Тропики', temperature: 32, humidity: 92, pressure: 101.0 },
  mountain: { label: 'Высокогорье', temperature: 2, humidity: 40, pressure: 70.1 },
  cave: { label: 'Пещера', temperature: 11, humidity: 96, pressure: 101.6 },
  sauna: { label: 'Сауна', temperature: 85, humidity: 30, pressure: 101.3 },
}

/** Давление насыщенного пара, кПа (формула из ISO 9613-1). */
export function saturationPressure(tempC) {
  const T = tempC + T0
  const T01 = 273.16
  return P_REF * Math.pow(10, -6.8346 * Math.pow(T01 / T, 1.261) + 4.6151)
}

/** Мольная доля водяного пара (0…1). */
export function vaporFraction(tempC, humidity, pressure = P_REF) {
  const psat = saturationPressure(tempC)
  const x = (clamp(humidity, 0, 100) / 100) * psat / Math.max(1, pressure)
  return clamp(x, 0, 0.9)
}

/** Скорость звука, м/с. */
export function soundSpeed(tempC, humidity = 50, pressure = P_REF) {
  const T = tempC + T0
  const xw = vaporFraction(tempC, humidity, pressure)
  const M = (1 - xw) * M_DRY + xw * M_H2O       // влажный воздух легче
  const gamma = (1 - xw) * 1.4 + xw * 1.33      // и «мягче» по адиабате
  return Math.sqrt((gamma * R * T) / M)
}

/** Плотность воздуха, кг/м³. */
export function airDensity(tempC, humidity = 50, pressure = P_REF) {
  const T = tempC + T0
  const xw = vaporFraction(tempC, humidity, pressure)
  const M = (1 - xw) * M_DRY + xw * M_H2O
  return (pressure * 1000 * M) / (R * T)
}

/** Удельный акустический импеданс ρ·c, Па·с/м. */
export function impedance(tempC, humidity = 50, pressure = P_REF) {
  return airDensity(tempC, humidity, pressure) * soundSpeed(tempC, humidity, pressure)
}

/**
 * Затухание в атмосфере по ISO 9613-1, дБ/м.
 * f — частота, Гц. Учитывает релаксацию кислорода и азота: именно поэтому
 * в сухом морозном воздухе высокие «съедаются» заметно быстрее.
 */
export function absorptionDbPerMeter(f, tempC, humidity = 50, pressure = P_REF) {
  const T = tempC + T0
  const pa = pressure / P_REF
  const Tr = T / 293.15
  // молярная концентрация водяного пара, %
  const h = 100 * vaporFraction(tempC, humidity, pressure)

  const frO = pa * (24 + 4.04e4 * h * (0.02 + h) / (0.391 + h))
  const frN = pa * Math.pow(Tr, -0.5) * (9 + 280 * h * Math.exp(-4.170 * (Math.pow(Tr, -1 / 3) - 1)))

  const f2 = f * f
  const classic = 1.84e-11 / pa * Math.sqrt(Tr)
  const oxygen = 0.01275 * Math.exp(-2239.1 / T) / (frO + f2 / frO)
  const nitrogen = 0.1068 * Math.exp(-3352.0 / T) / (frN + f2 / frN)
  return 8.686 * f2 * (classic + Math.pow(Tr, -2.5) * (oxygen + nitrogen))
}

/** Давление по высоте над уровнем моря (ISA), кПа. */
export function pressureFromAltitude(meters) {
  const h = clamp(meters, -500, 12000)
  return P_REF * Math.pow(1 - 2.25577e-5 * h, 5.25588)
}

/** Высота, соответствующая давлению (обратная ISA), м. */
export function altitudeFromPressure(kPa) {
  const p = clamp(kPa, 20, 110)
  return (1 - Math.pow(p / P_REF, 1 / 5.25588)) / 2.25577e-5
}

const TABLE_FREQS = [
  63, 100, 125, 160, 200, 250, 315, 400, 500, 630, 800,
  1000, 1250, 1600, 2000, 2500, 3150, 4000, 5000, 6300,
  8000, 10000, 12500, 16000, 20000,
]

/**
 * Модель среды для движка: считает таблицу поглощения один раз на изменение
 * параметров, дальше отдаёт частоту среза для конкретной дистанции.
 */
export function createAirModel(tempC, humidity, pressure) {
  const c = soundSpeed(tempC, humidity, pressure)
  const rho = airDensity(tempC, humidity, pressure)
  const z = rho * c
  const alpha = TABLE_FREQS.map((f) => absorptionDbPerMeter(f, tempC, humidity, pressure))

  /** Поглощение на произвольной частоте, дБ/м (лог-интерполяция таблицы). */
  function alphaAt(f) {
    if (f <= TABLE_FREQS[0]) return alpha[0]
    const last = TABLE_FREQS.length - 1
    if (f >= TABLE_FREQS[last]) return alpha[last]
    for (let i = 1; i <= last; i++) {
      if (f <= TABLE_FREQS[i]) {
        const t = Math.log(f / TABLE_FREQS[i - 1]) / Math.log(TABLE_FREQS[i] / TABLE_FREQS[i - 1])
        return alpha[i - 1] + (alpha[i] - alpha[i - 1]) * t
      }
    }
    return alpha[last]
  }

  /**
   * Частота, на которой путь длиной dist теряет dB децибел, —
   * это и есть срез однополюсного фильтра воздуха.
   */
  function cutoffForDistance(dist, dB = 3) {
    if (dist <= 0.01) return 20000
    const target = dB / dist          // нужное поглощение, дБ/м
    if (alpha[0] >= target) return TABLE_FREQS[0]
    const last = TABLE_FREQS.length - 1
    if (alpha[last] <= target) return 20000
    for (let i = 1; i <= last; i++) {
      if (alpha[i] >= target) {
        const a0 = Math.log(Math.max(1e-12, alpha[i - 1]))
        const a1 = Math.log(Math.max(1e-12, alpha[i]))
        const t = (Math.log(target) - a0) / Math.max(1e-9, a1 - a0)
        return TABLE_FREQS[i - 1] * Math.pow(TABLE_FREQS[i] / TABLE_FREQS[i - 1], clamp(t, 0, 1))
      }
    }
    return 20000
  }

  /** Широкополосная потеря на дистанции (по 1 кГц), в разах. */
  function gainForDistance(dist) {
    const db = alphaAt(1000) * dist
    return Math.pow(10, -db / 20)
  }

  return {
    c, rho, z,
    alphaAt, cutoffForDistance, gainForDistance,
    // для телеметрии
    alpha1k: alphaAt(1000) * 1000,   // дБ/км
    alpha4k: alphaAt(4000) * 1000,
    alpha8k: alphaAt(8000) * 1000,
  }
}

function clamp(v, lo, hi) { return v < lo ? lo : v > hi ? hi : v }
