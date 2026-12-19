# DESIGN

## Стан

У `replay` стан тримається у двох `std::unordered_map`:

- `balances` (`std::unordered_map<std::string, StockEntry>`): поточні залишки по ключу `warehouse + '\n' + sku` (`'\n'` у валідних іменах не буває, тому колізій між різними парами немає). `qty` у `std::int64_t`, бо `max_stock` до 10^9, проміжна сума при `MOVE` доходить до 2*10^9, а `total_units` вилітає за 32 біти.
- `seen` (`std::unordered_map<std::string, Row>`): уже зааплаєні івенти по `event_id`.

У фінальний `report.stock` потрапляють тільки пари з `qty > 0`, далі `std::sort` лексикографічно по `warehouse`, потім по `sku`. Так вивід детермінований незалежно від порядку бакетів у `unordered_map`.

## Порядок чеків і дублікати

На кожен рядок у `replay` порядок жорсткий:

1. Формат (`parse_row`): рівно 6 полів, `A-Z`/`0-9`/`_` до 32 символів, валідний `op`, правильні порожні `from`/`to`, `qty` 1..10^9 без нулів спереду. `MOVE` на той самий склад відлітає тут же.
2. Повтор (`seen.find`): лукап по `event_id`. Якщо інші 5 полів ті самі, просто скіпаємо і крутимо `duplicates++`, поточний залишок вже не чекаємо. Якщо хоч одне поле інше, кидаємо конфлікт з номером рядка і ID.
3. Аплай (`apply_row`): чек залишків і `max_stock`. Для `MOVE` спочатку чекаємо і source, і destination, і тільки потім міняємо обидва баланси, щоб фейл нічого не поламав.

## Публікація репорту

Поки не пройшли `read_config` і весь `replay`, на диск нічого не пишеться. `run_with_publisher` викликає `publisher.publish` рівно один раз в самому кінці. При будь-якій помилці `publish` взагалі не смикається.

`FilePublisher::publish`:
1. Шукає вільний `<report>.tmpN` у тій самій папці.
2. Пише туди JSON у binary-режимі, робить `close()` і чекає стрім вже після закриття (щоб зловити фейл flush).
3. Перейменовує через `std::filesystem::rename` без видалення старого файлу до цього.

Якщо щось впало, прибирається тільки свій `.tmpN`, старий `report.json` лишається байт-в-байт цілий (або не створюється, якщо його не було). Exit codes: `0` ок, `1` помилка + діагностика в `stderr`, `2` криві аргументи (`main.cpp`).

## Приклад помилки (repro)

Беремо `examples/conflict.csv` (рядок 4: `E02` повторюється з `qty=3` замість `4`) поверх вже готового `report.json`.

Команди (macOS, `zsh`):

```sh
c++ -std=c++17 -Wall -Wextra -pedantic main.cpp inventory.cpp -o inventory
cp examples/expected.json report.json
shasum -a 256 report.json
./inventory examples/config.json examples/conflict.csv report.json; echo "exit code: $?"
shasum -a 256 report.json
ls report.json.tmp*
```

Очікувано: exit code `1`, у `stderr` шлях `examples/conflict.csv`, `line 4` і `E02`, хеш `report.json` не помінявся, `.tmp*` файлів немає.

Фактичний вивід:

```text
df5f00862381ff5c3be15f097598fe8aff083fc800fecf0c1d0326edbf0862c8  report.json
inventory: examples/conflict.csv: line 4: event E02 conflict
exit code: 1
df5f00862381ff5c3be15f097598fe8aff083fc800fecf0c1d0326edbf0862c8  report.json
zsh: no matches found: report.json.tmp*
```

Для контрасту, валідний `examples/events.csv`:

```text
$ ./inventory examples/config.json examples/events.csv report.json; echo "exit code: $?"
exit code: 0
$ diff -u examples/expected.json report.json && echo BYTE-IDENTICAL
BYTE-IDENTICAL
```
