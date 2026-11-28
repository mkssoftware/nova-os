# NovaLang 0.19 – `Throw New <Typ>(Nachricht)`, unäres Minus vor einem Ausdruck

Baut auf v0.18 auf. Schliesst die letzte in `toolchain/Test/main.nova`
verbleibende Luecke (`Throw New OverflowException(...)` in `Math.Abs()`)
- `main.nova` kompiliert nach dieser Version VOLLSTAENDIG (verifiziert
inklusive `nef link`/`nef validate`, siehe Abschnitt 3).

## 1. `Throw New <Typname>(StringExpr)`

```
Throw New OverflowException(
    "Math.Abs: Integer overflow")
```

**Kein echtes Exception-/Catch-System.** NovaOS hat keinen allgemeinen,
sicheren Stack-Unwinding-/Terminierungsmechanismus (siehe
`NOVALANG_SPEC_v0.1.md` Abschnitt 3 - derselbe Grund, aus dem `Return`
in `Main` schon seit v0.1 in eine YIELD-Endlosschleife statt in einen
echten Prozessausstieg geht). `Throw New ...(...)` ist deshalb bewusst
NUR:

1. Die Nachricht wird ausgegeben (byteidentischer Code zu
   `Console.WriteLine`, siehe `STMT_WRITELINE`/`STMT_THROW` in
   `codegen_x86.c`).
2. Der Prozess haelt danach PERMANENT an (dieselbe SYSCALL_CORE_YIELD-
   Endlosschleife wie `Return` in `Main`).

**Was bewusst NICHT passiert:** kein Rueckgabewert, keine Fortsetzung
des Aufrufers, kein `Catch`, keine Stackabwicklung, kein echtes
Exception-Objekt. Der Exception-Typname (`OverflowException`) wird
geparst, aber NICHT gespeichert/geprueft - es gibt kein Exception-
Typsystem, jeder beliebige Bezeichner wird akzeptiert. Dieselbe
Semantik gilt unabhaengig davon, ob `Throw` in `Main` oder in einer
anderen Function steht (beide kennen ohnehin keinen echten Prozess-
ausstieg).

## 2. Unäres Minus vor einem Ausdruck (`-value`)

`parse_int_expr()` akzeptierte bisher ein fuehrendes `-` NUR innerhalb
einer `Const`-Deklaration (`parse_const_int_literal_expr()`, v0.17),
NICHT in einer gewoehnlichen `IntExpr` (`Return`/Zuweisung). `main.nova`s
`Return -value` (negiert eine LAUFZEIT-Variable, kein Literal) brauchte
das:

```
If value < 0 Then
    Return -value
End If
```

**Implementierung:** kein neuer Codegen-Pfad - ein fuehrendes `-`
erzeugt einen synthetischen Literal-Term `0` gefolgt vom eigentlichen
Term mit `op='-'` (`"0 - value"`), nutzt also die SEIT v0.3 bestehende
`+`/`-`-Ketten-Codegenerierung unveraendert. Gilt nur fuer den
allerersten Term einer `IntExpr` (ausreichend fuer `Return -value`);
`If`/`While`-Bedingungen und `SysCall`/`Poke`-Argumente (eigene,
engere Grammatik) bleiben unveraendert ohne unaeres Minus.

## 3. Verifikation

- `toolchain/Test/main.nova` (vollstaendiger Nutzerstand, mit `--ref
  integer.nova`) kompiliert jetzt OHNE JEDEN Fehler: `Namespace`,
  `Public`, mehrzeilige Parameterlisten, `Const`, `Nova.Types.
  Int32.MinValue` (ueber `--ref`), `Throw New OverflowException(...)`
  UND `Return -value` sind ALLE aufgeloest.
- **End-to-End bis zur echten NEF-Datei**: `novac main.nova -o out
  --ref integer.nova` -> `nef link` -> `nef validate` liefert
  `GUELTIG` (508 Byte, 3 Sections: CODE/RODATA/DATA).
- **Regressionstest:** alle 8 boot-verifizierten `novalang/examples/
  *.nova`-Programme UND alle v0.17/v0.18-Testprogramme kompilieren
  unveraendert fehlerfrei weiter.
- NovaStudio (`dotnet build`) weiterhin 0 Warnungen/0 Fehler;
  Syntaxhervorhebung/IntelliSense/Sprachreferenz kennen `Throw`/`New`.

## 4. Explizit weiterhin NICHT Teil dieser Version

- **`Double`** - `main.nova`s PI-Konstante bleibt bewusst auskommentiert
  (Nutzer-eigene Entscheidung, siehe Datei).
- **Echtes Exception-/Catch-System** - `Throw` bleibt "Nachricht ausgeben
  + dauerhaft anhalten", kein Stack-Unwinding, kein `Try`/`Catch`.
- **Unaeres Minus ausserhalb des allerersten `IntExpr`-Terms** (z. B. in
  `If x = -1 Then` oder als SysCall-Argument) - nicht von `main.nova`
  gebraucht, bewusst nicht verallgemeinert.
