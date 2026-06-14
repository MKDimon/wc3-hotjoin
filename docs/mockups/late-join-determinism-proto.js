// Живой прототип механики snapshot -> apply (этап 3 blueprint).
// Функции маппятся 1:1 на будущие C-сущности (см. architecture.html):
//   PrngState        -> чтение/запись *(g_gamedll+0xAB73D8), 2424 байта
//   UnitOrderState   -> CUnit order_id/target_tag (RE оффсеты, фаза 3)
//   SnapshotTaker    -> хост: снять на тике
//   SnapshotApplier  -> джойнер: применить один раз
//   DeterministicRng -> модель WC3 GetRandomInt поверх PrngState
// Это СПЕЦИФИКАЦИЯ, не продакшен. Демонстрирует, ПОЧЕМУ snapshot чинит то, что
// не чинит "тот же стартовый seed".

// --- Модель WC3 PRNG (lagged-Fibonacci-ish, упрощённо но с тем же свойством:
//     результат зависит от ТЕКУЩЕЙ позиции в потоке, не только от seed) ---
function makePrng(seed) {
  // state.table = аналог dword_6F953650[64]; state.idx = rolling *(this+4)
  var table = [];
  var s = (seed >>> 0) || 1;
  for (var i = 0; i < 64; i++) {
    s = (Math.imul(s, 1103515245) + 12345) >>> 0;
    table.push(s);
  }
  return { table: table, idx: 0 };
}

function prngNext(state) {
  // продвиг: смешать два лага и сдвинуть индекс (модель sub_6F011390)
  var i = state.idx;
  var a = state.table[i & 63];
  var b = state.table[(i + 24) & 63];
  var v = (((a << 1) | (a >>> 31)) ^ (((b << 3) | (b >>> 29)))) >>> 0;
  state.table[i & 63] = v;
  state.idx = (i + 1) & 63;
  return v;
}

// WC3 GetRandomInt(lo,hi) = lo + (range * next >> 32)  (см. sub_6F3B3560)
function getRandomInt(state, lo, hi) {
  if (lo === hi) return lo;
  var range = (hi - lo + 1) >>> 0;
  var n = prngNext(state);
  return lo + Math.floor((range * n) / 4294967296);
}

// Глубокая копия состояния PRNG = memcpy 2424 байт в C
function clonePrng(state) {
  return { table: state.table.slice(), idx: state.idx };
}

// --- Юниты: текущий приказ/цель ---
function makeUnit(tag, order, targetTag) {
  return { tag: tag, order: order, targetTag: targetTag };
}

// Auto-acquire: юнит без явной цели выбирает из кандидатов ЧЕРЕЗ PRNG
// (tie-break при равной дистанции). Это модель того, что делает движок локально.
function autoAcquire(state, candidates) {
  if (candidates.length === 0) return -1;
  // равные кандидаты -> выбор зависит от позиции в RNG-потоке
  var pick = getRandomInt(state, 0, candidates.length - 1);
  return candidates[pick];
}

// === СЦЕНАРИИ (вход -> resolve -> выход), переключаемые в UI ===

// Сценарий 1: ТОЛЬКО общий стартовый seed (как сейчас) -> РАСХОЖДЕНИЕ.
// Хост прокрутил N тиков, джойнер засеян тем же seed, но в позиции 0.
function scenarioSeedOnly(ticksHostAdvanced) {
  var log = [];
  var host = makePrng(0x2665B342);
  var joiner = makePrng(0x2665B342); // тот же стартовый seed!
  // хост уже прожил N тиков (каждый тик что-то рандомит)
  for (var t = 0; t < ticksHostAdvanced; t++) prngNext(host);
  log.push('host: прокручен на ' + ticksHostAdvanced + ' тиков (idx=' + host.idx + ')');
  log.push('joiner: тот же seed, но idx=' + joiner.idx + ' (свежий)');
  var cands = [101, 102, 103]; // равноудалённая пачка врагов
  var hPick = autoAcquire(host, cands);
  var jPick = autoAcquire(joiner, cands);
  log.push('host auto-acquire цель = ' + hPick);
  log.push('joiner auto-acquire цель = ' + jPick);
  return { log: log, hostPick: hPick, joinerPick: jPick, synced: hPick === jPick };
}

// Сценарий 2: SNAPSHOT PRNG (предлагаю) -> СИНК.
// Джойнер копирует текущее состояние PRNG хоста одним блоком.
function scenarioSnapshotPrng(ticksHostAdvanced) {
  var log = [];
  var host = makePrng(0x2665B342);
  for (var t = 0; t < ticksHostAdvanced; t++) prngNext(host);
  log.push('host: прокручен на ' + ticksHostAdvanced + ' тиков (idx=' + host.idx + ')');
  // snapshot: copy host PRNG -> joiner (memcpy 2424 байт)
  var joiner = clonePrng(host);
  log.push('SNAPSHOT: joiner.PRNG = clone(host.PRNG) — idx=' + joiner.idx + ' скопирован');
  var cands = [101, 102, 103];
  var hPick = autoAcquire(host, cands);
  var jPick = autoAcquire(joiner, cands);
  log.push('host auto-acquire цель = ' + hPick);
  log.push('joiner auto-acquire цель = ' + jPick);
  return { log: log, hostPick: hPick, joinerPick: jPick, synced: hPick === jPick };
}

// Сценарий 3: SNAPSHOT order/target (Класс B, фаза 3).
// Юнит уже бьёт конкретную цель на момент входа.
function scenarioSnapshotOrders() {
  var log = [];
  // хост: юнит 7 уже атакует цель 102
  var hostUnit = makeUnit(7, 'attack', 102);
  log.push('host: unit#7 order=attack target=102 (уже выбрал)');
  // без переноса order: джойнер видит юнит как свежий -> auto-acquire заново
  var joinerNoSnap = makeUnit(7, 'idle', null);
  var st = makePrng(1); // у джойнера своя фаза -> своя цель
  joinerNoSnap.targetTag = autoAcquire(st, [101, 102, 103]);
  log.push('joiner БЕЗ снапшота order: unit#7 заново auto-acquire -> target=' + joinerNoSnap.targetTag);
  // со снапшотом order/target: копируем напрямую
  var joinerSnap = makeUnit(7, hostUnit.order, hostUnit.targetTag);
  log.push('joiner СО снапшотом order: unit#7 target=' + joinerSnap.targetTag + ' (скопирован)');
  return {
    log: log,
    hostPick: hostUnit.targetTag,
    joinerNoSnap: joinerNoSnap.targetTag,
    joinerSnap: joinerSnap.targetTag,
    syncedNoSnap: hostUnit.targetTag === joinerNoSnap.targetTag,
    syncedSnap: hostUnit.targetTag === joinerSnap.targetTag,
  };
}

if (typeof module !== 'undefined' && module.exports) {
  module.exports = {
    makePrng: makePrng, prngNext: prngNext, getRandomInt: getRandomInt,
    clonePrng: clonePrng, autoAcquire: autoAcquire,
    scenarioSeedOnly: scenarioSeedOnly, scenarioSnapshotPrng: scenarioSnapshotPrng,
    scenarioSnapshotOrders: scenarioSnapshotOrders,
  };
}
