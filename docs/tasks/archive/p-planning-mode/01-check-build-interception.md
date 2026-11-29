# P01. Проверить перехват подтверждения строительства

**Зависимости** — можно начинать с 0.1.1.

## Цель

Найти точку обработки штатного подтверждения до расхода ресурсов. Результат — техническое решение или предел реализуемости.

## С чего начать

0.1.1 читает голограмму после выбора игрока и строит проекцию отдельным F7. Для режима планирования нужно остановить штатное подтверждение до появления реальной постройки и списания ресурсов. [Управление планами](../../../../src/ShadowArchitect/Source/ShadowArchitect/Private/ShadowPlan.cpp) · [Захват геометрии](../../../../src/ShadowArchitect/Source/ShadowArchitect/Private/ShadowCapture.cpp) · [Архитектура](../../../architecture.md)

## Работа

1. В SDK целевой версии проследите обработку нажатия и отпускания в состоянии Build Gun и шаги голограммы. Зафиксируйте реальные классы, методы и сторону исполнения.
2. В отдельном прототипе включайте перехват только для тестового игрока. Запишите события ввода, номер шага, попытку строительства, изменение ресурсов и появление реального объекта.
3. Повторите сначала без перехвата, затем с ним для фундамента, Blueprint и ленты. Проверьте отмену после первой точки ленты.

## Независимая проверка

- [x] Для каждой цели предъявите пару трасс одного полного клика. Укажите событие, на котором принято окончательное решение. При остановке финального шага дельты ресурсов и реальных объектов равны нулю.
- [x] Если штатное подтверждение всё равно проходит или момент зависит от типа объекта, опишите минимальный воспроизводимый случай и границы доступной поддержки. Укажите, может ли P02 безопасно блокировать остальные типы.

## Что передать проверяющему

Сдайте техническое решение с таблицей трёх типов и выводом о допуске P02. Отсутствие опыта в Shipping означает «не проверено»; отрицательный вывод требует наблюдаемого отказа.

## Точка перехвата

В SDK SML `v3.12.1` реализации FactoryGame представлены заглушками. Цепочка ниже сверена с экспортами и машинным кодом Steam Shipping CL `520140`, а порядок видимых событий проверяется сценарием [SaveCheck](../../../../tests/compatibility/SaveCheck/Source/SaveCheck/Private/BuildInterceptionCheck.cpp).

1. `AFGBuildGun::OnPrimaryFirePressed` и `OnPrimaryFireReleased` передают ввод в текущее состояние. В состоянии Build это `UFGBuildGunStateBuild::PrimaryFire_Implementation` и `PrimaryFireRelease_Implementation`. `InternalExecuteDuBuildStepInput(bool isInputFromARelease)` получает `false` на нажатии мыши. Обработка отпущенной кнопки может вызвать его с `true` в зависимости от настройки `FG.UsingOnReleaseBuilding` и принятия шага голограммой.
2. `InternalExecuteDuBuildStepInput` проверяет размещение, стоимость и `CanTakeNextBuildStep`, затем вызывает виртуальный `AFGHologram::DoMultiStepPlacement`. При `true` Build Gun сообщает о финальном шаге, может создать временную голограмму ожидания и отправляет `Server_ConstructHologram` сразу или с задержкой. При `false` штатный ввод остаётся на этапе размещения.
3. `Server_ConstructHologram_Implementation` на стороне authority повторно проверяет размещение и стоимость. `InternalConstructHologram` вызывает виртуальный `Construct` и списывает материалы через `UFGInventoryLibrary::GrabItemsFromInventoryAndCentralStorage`. В одиночной игре локальный игрок и authority работают в одном процессе. В сетевой игре вызов RPC и его серверная реализация исполняются на разных сторонах.

Прототип подписывается через SML на `DoMultiStepPlacement`, вызывает штатную реализацию один раз и подменяет `true` на `false` для текущей голограммы Build Gun тестового игрока. Фундамент наследует реализацию `AFGBuildableHologram`. `AFGBlueprintHologram` и `AFGConveyorBeltHologram` переопределяют метод. В Blueprint есть вложенный вызов базовой реализации, поэтому подписка на базовый метод в прототипе ограничена сценарием фундамента. Ранний перехват оставляет игре промежуточные шаги и останавливает путь к запросу строительства. Штатный вызов голограммы уже мог обновить её состояние, поэтому перед использованием результата в P03–P05 нужно проверять состояние после следующего клика, смены рецепта и выхода из режима.

Перехват `Server_ConstructHologram` из [подтверждения строительства по плану](../../../../src/ShadowArchitect/Source/ShadowArchitect/Private/ShadowBuildConfirm.cpp) расположен после этой развилки. Он годится как граница авторитетного строительства в одиночной игре, но к этому моменту локальный Build Gun уже мог начать показ голограммы ожидания. Для сетевой игры нужен отдельный опыт на клиенте и сервере.

## Контрольный прогон Shipping

29 ноября 2026 года. Основа `f91762344cf7` и прототип SaveCheck из этой задачи. Satisfactory Steam 1.2.6 CL `520140`, SML `3.12.1`, Shadow Architect `0.3.2` включён. Игра одиночная, входной тестовый слот `SAQ_BASE_01`, отдельная библиотека `QA_A` и новый профиль для каждого запуска. Автосохранение отключено. Выходного слота нет. SHA-256 входного слота до и после прогонов совпал (`13D38B18F4128972F92D5D29516B8477C3AFC59988CC9167E1AA4ACAB098A54D`). Все шесть прогонов одной Shipping DLL завершились с `pass=1`. [Повторение прогона](../../../background-testing.md#p01-перехват-подтверждения-build-gun)

В контрольном прогоне финальный клик должен создать реальные объекты и списать материалы. В парном прогоне `final=1 blocked=1` должен оставить нулевые дельты и ни одного запроса строительства. Дельты по объектам получены сравнением класса и позиции реальных акторов и lightweight-экземпляров на площадке.

| Цель | Финальное событие | Штатный клик | Клик с перехватом |
| --- | --- | --- | --- |
| Фундамент FICSIT 8×1 | `PrimaryFire` → `DoMultiStepPlacement(0)`, шаг `0 → 0`, `final=1` | +1 фундамент, −5 бетона и −2 железные пластины | 0 новых построек, 0 расхода |
| Blueprint `QA_A` | `PrimaryFire` → `DoMultiStepPlacement(0)`, шаг `0 → 0`, `final=1` | +8 деталей, −4 усиленные пластины, −24 кабеля, −3 проволоки, −1 стержень, −14 пластин, −1 бетон | 0 новых построек, 0 расхода |
| Лента Mk.1 между портами двух контейнеров | Второй `PrimaryFire` → `DoMultiStepPlacement(0)`, шаг `2 → 2`, `final=1` | +1 лента, −17 железных пластин | 0 новых построек, 0 расхода |

Для всех трёх целей `PrimaryFireRelease` пришёл после решения. По итогам полного клика в контрольных прогонах `server_calls=1 attempts=1`, в парных прогонах `server_calls=0 attempts=0`. Дельты центрального хранилища по позициям стоимости были нулевыми. Первый клик ленты перевёл её из `FindStart` (0) в `PlacePoleOrSnapEnding` (2) без запросов, расхода и новых объектов. После первого клика ПКМ вызвала `SecondaryFire` и вернула шаг 0 с нулевыми дельтами в обоих прогонах. После перехвата второго клика лента осталась на шаге 2, поэтому P05 должен явно сбрасывать или завершать предпросмотр после фиксации плана.

### Трассы полного клика

Сокращённые строки `LogSaveCheckBuildInterception`. В полном журнале также есть `LMB` на обеих фазах, отдельный расход каждого материала и координаты новых построек.

```text
foundationControl.log:2820  PrimaryFire → DoMultiStepPlacement from_release=0 step_before=0 step_after=0 final=1 blocked=0
foundationControl.log:2838  После PrimaryFireRelease: settled attempts=1 server_calls=1 objects_delta=1 spent=7
foundationBlock.log:2818    PrimaryFire → DoMultiStepPlacement from_release=0 step_before=0 step_after=0 final=1 blocked=1
foundationBlock.log:2825    После PrimaryFireRelease: settled attempts=0 server_calls=0 objects_delta=0 spent=0

blueprintControl.log:2839  PrimaryFire → DoMultiStepPlacement from_release=0 step_before=0 step_after=0 final=1 blocked=0
blueprintControl.log:2896  После PrimaryFireRelease: settled attempts=1 server_calls=1 objects_delta=8 spent=47
blueprintBlock.log:2841    PrimaryFire → DoMultiStepPlacement from_release=0 step_before=0 step_after=0 final=1 blocked=1
blueprintBlock.log:2850    После PrimaryFireRelease: settled attempts=0 server_calls=0 objects_delta=0 spent=0

beltControl.log:2828  Первый клик: step_before=0 step_after=2 final=0 blocked=0
beltControl.log:2898  Второй PrimaryFire → DoMultiStepPlacement from_release=0 step_before=2 step_after=2 final=1 blocked=0
beltControl.log:2917  После PrimaryFireRelease: settled step=0 attempts=1 server_calls=1 objects_delta=1 spent=17
beltBlock.log:2827    Первый клик: step_before=0 step_after=2 final=0 blocked=0
beltBlock.log:2899    Второй PrimaryFire → DoMultiStepPlacement from_release=0 step_before=2 step_after=2 final=1 blocked=1
beltBlock.log:2904    После PrimaryFireRelease: settled step=2 attempts=0 server_calls=0 objects_delta=0 spent=0

beltControl.log:2825  trial=cancel event=settled step=0 attempts=0 server_calls=0 objects_delta=0 stock_same=1 spent=0
beltBlock.log:2824    trial=cancel event=settled step=0 attempts=0 server_calls=0 objects_delta=0 stock_same=1 spent=0
```

### Допуск P02 и границы проверки

P02 можно начинать для одиночной игры CL `520140`. Для трёх проверенных предпросмотров перехват финального шага останавливает запрос, списание и создание объектов. Для остальных типов есть общая точка отказа в состоянии Build. Можно поглощать оба `PrimaryFire_Implementation` и `PrimaryFireRelease_Implementation` до вызова логики голограммы, пока режим включён и текущий тип не поддержан. Внешнее отпускание в `AFGBuildGun` должно пройти штатно, чтобы сбросить ожидание отпускания. Эту блокировку неизвестного типа нужно подтвердить в P02 после смены рецепта и при выключении режима.

Два свободных конца ленты на полу прошли переходы `0 → 1 → 2 → 3`, но прицел на финальном шаге не прошёл штатный `CanTakeNextBuildStep` в обоих прогонах. Для подтверждения перехвата использована лента с двумя готовыми портами. Открыты финал с двумя регулируемыми опорами, стройка на отпускании, повторный клик после блокировки и сетевой режим.

[Индекс задач и условия игрового прогона](../../../work-plan.md)
