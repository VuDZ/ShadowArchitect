# Локализация Shadow Architect

Цель `ShadowArchitect` находится в разделе **Plugin Targets** в Localization Dashboard. Английский язык исходный. Русский каталог хранится в `src/ShadowArchitect/Content/Localization/ShadowArchitect/ru/ShadowArchitect.po`.

## Сборка перед упаковкой

Подключите плагин к Starter Project по [инструкции сборки](../README.md#сборка-и-установка-для-локального-теста). Подставьте пути к редактору CSS и Starter Project и выполните команды из корня репозитория.

```powershell
$editor = '<CSS>/Engine/Binaries/Win64/UnrealEditor-Cmd.exe'
$project = '<Starter>/FactoryGame.uproject'
$config = Join-Path $PWD 'src/ShadowArchitect/Config/Localization/ShadowArchitect.ini'
& $editor $project -run=GatherText "-config=$config" -unattended -nop4 -NullRHI -stdout | Write-Output
if ($LASTEXITCODE -ne 0) { throw "GatherText failed ($LASTEXITCODE)" }
```

Командлет собирает строки из C++ и ассетов плагина, импортирует русский PO, проверяет шаблоны и компилирует ресурсы. После него запустите **Alpakit Release** для Windows. В архиве распакуйте `.pak` или проверьте его список через `UnrealPak.exe <путь к pak> -List`. Под `Content/Localization/ShadowArchitect/` должны быть `ShadowArchitect.locmeta`, `en/ShadowArchitect.locres` и `ru/ShadowArchitect.locres`.

## Обновление перевода

1. Запустите командлет после добавления или изменения строк. Сверьте экспорт в `src/ShadowArchitect/Saved/LocalizationExport/` с исходниками. В экспорте `ru/ShadowArchitect.po` видны новые ключи с пустым `msgstr`.
2. Перенесите в исходный PO новые и изменённые записи. Сохраните `msgctxt` и `msgid`. В `msgstr` сохраните имена параметров в фигурных скобках и заполните формы числа, нужные целевому языку.
3. Запустите командлет ещё раз и сверьте экспорт с исходным переводом. Если исходная фраза для ключа изменилась, обновите в PO её `msgid` и перевод. Проверьте готовый ZIP в игре.

В английских шаблонах с `plural` сохраните все шесть форм. Unreal вычисляет форму по текущему языку игры, в том числе когда берёт английский текст из-за отсутствия перевода. CSS предупреждает о формах, которые сам английский язык не использует. В польском игровом прогоне `few` показал полный текст `Clear in view: 2 targets.`.

Для третьего языка добавьте культуру в цель панели Localization Dashboard, список `CulturesToGenerate` общего раздела и шага импорта, а также в список упаковки Starter Project, если её там ещё нет. Экспорт и импорт отдельных культур доступны в Localization Dashboard. Для изменения перевода существующей строки достаточно правки PO и пересборки ресурсов.
