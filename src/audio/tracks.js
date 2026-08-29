/**
 * Встроенные тестовые треки (сведены в моно 80 кбит/с — движок всё равно
 * суммирует вход в моно перед пространственной обработкой).
 * Иконка подобрана по смыслу названия, имя укорочено до узнаваемого.
 */
export const TRACKS = [
  { id: 'menu-initialiser', icon: '🎛️', name: 'Menu Initialiser', album: 'Portal 2' },
  { id: 'potatos-lament', icon: '🥔', name: 'PotatOS Lament', album: 'Portal 2' },
  { id: 'no-cake', icon: '🎂', name: 'No Cake For You', album: 'Portal' },
  { id: 'acceleration', icon: '🚀', name: 'Acceleration', album: 'PS: Mel' },
  { id: 'firestorm', icon: '🔥', name: 'Firestorm', album: 'PS: Mel' },
  { id: 'transitional', icon: '🌀', name: 'Transitional Period', album: 'PS: Mel' },
  { id: 'natural-light', icon: '🌤️', name: 'Natural Light', album: 'PS: Mel' },
  { id: 'skototropism', icon: '🌑', name: 'Skototropism', album: 'PS: Mel' },
  { id: 'best-world', icon: '🏆', name: 'Best The World Had', album: 'PS: Mel' },
  { id: 'waking-science', icon: '🔬', name: 'Waking Up To Science', album: 'PS: Mel' },
]

export function trackUrl(id) { return './music/' + id + '.mp3' }

export function trackById(id) { return TRACKS.find((t) => t.id === id) || null }
