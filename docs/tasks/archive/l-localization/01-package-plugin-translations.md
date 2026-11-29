# L01. Загрузить перевод из установочного архива

**Цель.** На одной существующей кнопке доказать, что Steam-клиент загружает перевод Shadow Architect согласно языку игры.

Создайте в Localization Dashboard цель типа **Plugin Target** для ShadowArchitect. Настройте сбор текста из C++ и ассетов самого плагина, английский исходный язык и русский перевод. Начните с ключа кнопки Move. Соберите текст, скомпилируйте ресурсы локализации и упакуйте мод обычным для проекта способом. Зафиксируйте файлы и настройки, необходимые для повторной сборки из чистого клона. [Меню плана](../../../../src/ShadowArchitect/Source/ShadowArchitect/Private/ShadowPlanMenu.cpp) · [Дескриптор плагина](../../../../src/ShadowArchitect/ShadowArchitect.uplugin) · [Руководство по локализации](https://docs.ficsit.app/satisfactory-modding/latest/Development/Localization.html)

## Независимая проверка

- [x] Установите ZIP в отдельный профиль без исходников и редакторских ресурсов. Выберите русский в самой игре, откройте меню плана и найдите «Переместить».
- [x] В том же профиле смените язык игры на английский штатным способом и примените настройку. Откройте то же меню — видно «Move». Если сама игра требует перезапуска, повторите после него. Отдельно укажите, на каком шаге сменился язык мода.
- [x] Передайте ревизию, SHA-256 архива, расположение скомпилированных ресурсов внутри сборки и два кадра одной кнопки. Если перевод отсутствует, проверьте сбор ключа, упаковку и загрузку ресурсов до вывода об ограничении автоматического выбора.

## Игровой прогон L01

29 ноября 2026 года. Steam Shipping `rel-main-1.2.6`, CL `520140`, SML `3.12.1` и Shadow Architect `0.3.2` из ревизии `8d198e8`. SHA-256 установочного ZIP `5394F12E8DD03C63273A9D8FD319EC1BD64F42632273FA4EE06DE36E930FE155`. В отдельном клиенте мод установлен только из ZIP. Входной слот `SAQ_BASE_01` сохранил контрольную сумму. Выходной слот не записывался. [Установочный ZIP](../../../../dist/ShadowArchitect-0.3.2-Steam-Windows.zip)

Штатный `UFGGameUserSettings::SetPrimaryLanguage` сменил язык с `en-US` на `ru`, затем на `en`. После каждого переключения F6 открыла меню с кнопкой «Переместить» или `Move` соответственно. Язык применился в текущем процессе. Имя «2 сборщика кабелей» и GUID `6E4E9A954896A9D95977ACB5FA91E0E4` совпали. [Кадр на русском](../../../evidence/L01-menu-ru.png) · [Кадр на английском](../../../evidence/L01-menu-en.png)

```text
language_route=SetPrimaryLanguage
requested=ru language=ru locale=ru
menu=Переместить blueprint=2 сборщика кабелей id=6E4E9A954896A9D95977ACB5FA91E0E4
language_route=SetPrimaryLanguage
requested=en language=en locale=en
menu=Move blueprint=2 сборщика кабелей id=6E4E9A954896A9D95977ACB5FA91E0E4
```

`UnrealPak -List` подтвердил наличие `ShadowArchitect.locmeta`, `en/ShadowArchitect.locres` и `ru/ShadowArchitect.locres` под `Content/Localization/ShadowArchitect/` внутри `Content/Paks/Windows/ShadowArchitectFactoryGame-Windows.pak`.
