# NovaLang 0.21 – `Try ... Catch ... End Try` (einfache, nicht verschachtelbare Version)

Baut auf v0.20 auf. Erste echte Kontrollfluss-Abfederung fuer `Throw`
(v0.19) - OHNE ein Exception-Objektmodell oder Stack-Unwinding ueber
Funktionsgrenzen zu erfinden (siehe Abschnitt 4 fuer die bewusste
Grenze).

## 1. Grammatik

```
Try
    <Statements, moeglicherweise mit "Throw New ...(...)">
Catch ex As Exception
    <Statements>
End Try
```

`Catch <Name> As <Typ>` ist optional und wird, wie der Exception-
Typname bei `Throw New ...`, NUR geparst und verworfen - es gibt kein
Exception-Objektmodell, `ex` ist nirgendwo nutzbar.

## 2. Semantik: Throw INNERHALB eines aktiven Try

Ein `Throw` AUSSERHALB jedes Try verhaelt sich unveraendert zu v0.19
(Nachricht ausgeben, Prozess PERMANENT anhalten). Ein `Throw`
INNERHALB eines Try-Koerpers (auch verschachtelt in einem `If`/`While`
darin) gibt die Nachricht GENAUSO aus, springt danach aber zum Beginn
des passenden `Catch`-Koerpers, statt anzuhalten - der Prozess laeuft
nach dem `Catch`-Koerper normal weiter.

**Codegen (`emit_try()`/`NcCodegenCtx::catch_active` in
`codegen_x86.c`):** waehrend `try_body` emittiert wird, erzeugt ein
`Throw` statt der Print+YIELD-Endlosschleife NUR einen Backpatch-
Sprung (dieselbe `emit_jump_placeholder()`/`patch_jump()`-Technik wie
bei `If`/`While`). Sobald `try_body` vollstaendig emittiert ist, wird
dessen natuerliches Ende per Sprung ueber `catch_body` hinweg
verbunden, und ALLE gesammelten Throw-Sprungziele werden auf den
Beginn von `catch_body` gepatcht. **Verifiziert per Disassemblierung**
(siehe Abschnitt 3) - nicht nur "es kompiliert fehlerfrei", sondern
der erzeugte Maschinencode wurde Byte fuer Byte nachvollzogen.

## 3. Bewusste Grenzen

- **Kein Exception-Typsystem**: JEDER `Throw` innerhalb eines Try wird
  abgefangen, unabhaengig vom (nur geparsten, nie gespeicherten)
  Exception-Typnamen - es gibt kein typselektives `Catch`.
- **Nicht verschachtelbar**: ein `Try` INNERHALB eines anderen `Try`
  ist ein ECHTER Compile-Fehler (`"verschachteltes Try nicht
  unterstuetzt (v0.21-Grenze)"`, per `NcParser::in_try` erzwungen) -
  bewusst klar abgelehnt statt stillschweigend falschen Code zu
  erzeugen (`NcCodegenCtx` haelt nur EINEN aktiven Catch-Kontext, kein
  Stack).
- **KEIN Stack-Unwinding ueber Funktionsgrenzen**: ein `Throw` in einer
  AUFGERUFENEN Function wird von einem `Try` in der AUFRUFENDEN
  Function NICHT abgefangen (es gibt keine Call-Stack-/Unwind-
  Infrastruktur, siehe `NOVALANG_SPEC_v0.1.md` Abschnitt 3) - nur ein
  `Throw` IM SELBEN Funktionskoerper wie das `Try` wird erfasst.
- **Kein `Finally`.**

## 4. Verifikation

- Eigenes Testprogramm (`Try` mit `If`-geschuetztem `Throw`, `Catch`,
  Code nach `End Try`) kompiliert fehlerfrei UND wurde per
  `objdump -D -b binary -m i386` disassembliert: der Throw-Pfad springt
  nachweislich ueber die Zeile `"Das sollte NICHT ausgegeben werden"`
  direkt zum Catch-Koerper (`"Im Catch-Block gefangen"`), und beide
  Pfade vereinigen sich korrekt bei `"Nach dem Try/Catch..."` -
  bitgenau nachvollzogen, nicht nur am Compile-Erfolg abgelesen.
- `nef link`/`nef validate` liefert `GUELTIG` (596 Byte, 3 Sections).
- Verschachteltes `Try` schlaegt wie gefordert mit einer klaren
  Fehlermeldung fehl.
- **Regressionstest:** alle 8 boot-verifizierten `novalang/examples/
  *.nova`-Programme UND `toolchain/Test/main.nova` (mit `--ref
  integer.nova`) kompilieren unveraendert fehlerfrei weiter.
- NovaStudio (`dotnet build`) weiterhin 0 Warnungen/0 Fehler; `Try`/
  `Catch` sind in Syntaxhervorhebung/IntelliSense/Sprachreferenz
  dokumentiert.

## 5. Explizit weiterhin NICHT Teil dieser Version

- Verschachtelte `Try`-Bloecke.
- `Finally`.
- Stack-Unwinding/Catch ueber Funktionsgrenzen hinweg.
- Ein echtes Exception-Objektmodell (Typpruefung, Nachricht/Feld-Zugriff
  ueber `ex.Message` o.ae.).
