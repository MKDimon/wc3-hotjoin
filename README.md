# WC3 HotJoin (Warcraft III 1.26a)

**HotJoin** — DLL/MIX-модуль для **Warcraft III: The Frozen Throne 1.26a**, позволяющий новым игрокам подключаться к уже идущей мультиплеерной игре в реальном времени без перезапуска лобби и без многоминутной прокрутки реплея с 0-й секунды.

## Как это работает

1. **Чекпоинт `.w3z` по запросу:** при подключении нового игрока хост на чистой границе тика `T_save` тихо сохраняет состояние игры (`Save\Multiplayer\hotjoin_host.w3z`) через внутренний `SaveGameCore` (`Game.dll+0x3AF8D0`) и снимает **368 байт состояния PRNG** (45-слотовый симуляционный пул + JASS `GetRandomInt`).
2. **Быстрая передача по TCP `6120`:** чекпоинт (сжатый zlib'ом `.w3z`, ~9 МБ даже для тяжёлых 20-мегабайтных ORPG-карт) и 368 байт PRNG передаются заходящему по порту `6120`.
3. **Автозагрузка и короткий хвост реплея:** заходящий перехватывает загрузку карты (`LoadNewMap`), загружает `Save\Multiplayer\hotjoin_join.w3z`, восстанавливает PRNG и догоняет только короткий хвост тиков от `T_save` до текущего живого тика.
4. **Синхронное событие входа:** после входа хост отправляет нативный `SyncStoredInteger` (`0x6B`) с реальным ником и слотом игрока; на обоих клиентах синхронно активируется слот (`USER / PLAYING`, реальный ник, отображение в F11 «Союзники») и срабатывает JASS-событие `HotJoin_PopJoinedSlot()`.
5. **Фиксы движка WC3 1.26a для `.w3z`:**
   - Увеличен жёсткий буфер чтения строк (`sub_6F309A00`, `sub_6F4C2E10`) с 2 КБ до **64 КБ** — исправляет ошибку загрузки сейвов на картах с длинными русскими текстами в F9-квестах.
   - Исправлена ошибка на единицу в `sub_6F45C170` (`Game.dll+0x45C1D6`: `0x1FFF` → `0x2000`) — исправляет тихий вылет при загрузке JASS-массивов размером 8192.

---

## Установка (хост и заходящие)

Положи в корень папки `Warcraft III\` (рядом с `war3.exe`):

1. **`hotjoin.mix`** (собирается в `build/hotjoin.mix`)
2. **`hotjoin.ini`**:
   ```ini
   [hotjoin]
   mode=active_sync
   enable_replay_catchup=1
   enable_wait_barrier=1
   enable_world_sync_apply=0
   enable_credit_clamp=1
   credit_clamp_ms=0
   ```

> **Сеть / порты:** для HotJoin используется **TCP 6120** (помимо стандартного 6112). По LAN / Radmin / Hamachi работает сразу; при хосте в интернет нужно пробросить TCP `6120`.

---

## Интеграция в карту (JASS)

### 1. Объявление нативов
Добавь в `war3map.j` **строго после `endglobals`** (иначе WC3 1.26a не откроет карту):

```jass
native HotJoin_Enable takes integer maxPlayers returns boolean
native HotJoin_Disable takes nothing returns nothing
native HotJoin_OpenAllEmptySlots takes nothing returns integer
native HotJoin_GetPendingCount takes nothing returns integer
native HotJoin_GetPendingPlayerId takes integer index returns integer
native HotJoin_AcceptPlayer takes integer playerId returns boolean
native HotJoin_StartReadyPlayers takes nothing returns integer
native HotJoin_PopJoinedSlot takes nothing returns integer
```

Полный список нативов см. в [`jass/hotjoin_api.j`](jass/hotjoin_api.j).

### 2. Обработчик входа и инициализация
Вызови `HotJoin_Setup()` один раз в `main` после `InitBlizzard()`:

```jass
function HotJoin_OnPlayerJoined takes integer slot returns nothing
    local player p = Player(slot)
    // 1. Заспавнить героя / стартового юнита для p
    // 2. Включить сейв/лоад, альянсы, камеру, стартовые ресурсы
    // 3. Обновить мультиборд (после загрузки .w3z движок сбрасывает
    //    ширину/стили колонок — перепримени MultiboardSetItemStyle
    //    и MultiboardSetItemWidth для строк)
endfunction

function HotJoin_OnPoll takes nothing returns nothing
    local integer cnt = HotJoin_GetPendingCount()
    local integer i = 0
    local integer pid
    local integer joinedSlot

    loop
        exitwhen i >= cnt
        set pid = HotJoin_GetPendingPlayerId(i)
        if pid >= 0 then
            call HotJoin_AcceptPlayer(pid)
        endif
        set i = i + 1
    endloop
    call HotJoin_StartReadyPlayers()

    // Синхронное событие входа (выполняется на одном тике у хоста и у клиента)
    loop
        set joinedSlot = HotJoin_PopJoinedSlot()
        exitwhen joinedSlot < 0
        call HotJoin_OnPlayerJoined(joinedSlot)
    endloop
endfunction

function HotJoin_Setup takes nothing returns nothing
    local timer t = CreateTimer()
    call HotJoin_Enable(12)
    call HotJoin_OpenAllEmptySlots()
    call TimerStart(t, 0.50, true, function HotJoin_OnPoll)
endfunction
```

---

## Быстрый тест (2 окна на одном ПК или LAN)

1. **Окно 1 (Хост):** Локальная сеть → Создать игру → выбрать адаптированную карту → **Начать игру**. Поиграть 20–60 секунд.
2. **Окно 2 (Клиент):** Локальная сеть → в списке игр появится **`(HJ) <название игры>`** → войти.
3. Хост сохранит чекпоинт (`hotjoin_host.w3z`), отдаст его клиенту (`hotjoin_join.w3z`), клиент загрузится прямо в текущий момент игры и догонит короткий хвост тиков.
4. У обоих синхронно сработает `HotJoin_OnPlayerJoined(slot)`.

Логи и трейсы пишутся в `hotjoin.log` и `hotjoin_trace\` в корне папки WC3.

---

## Сборка из исходников

Требуется 32-битный MinGW (лежит в `toolchain/mingw32/`):

```bat
build.bat
```

Результат: `build/hotjoin.dll` и `build/hotjoin.mix`.
