/**
 * Встроенные треки. Пусто: чужую музыку в открытый репозиторий класть нельзя.
 * Свой трек: положить mp3 в public/music/<id>.mp3 и добавить запись
 * { id, icon, name, album } — кнопка появится в панели «Аудио-движок».
 * Любой файл также грузится кнопкой «Загрузить файл…».
 */
export const TRACKS = []

export function trackUrl(id) { return './music/' + id + '.mp3' }

export function trackById(id) { return TRACKS.find((t) => t.id === id) || null }
