# NovaLang Spec v0.23 — Double-Funktionsparameter und -Rückgabewerte

Teil des "Nova Standard Library"-Auftrags (2026-11-28), Baustein (b) nach
v0.22 ("Echte Laufzeit-Gleitkomma-Arithmetik", siehe
NOVALANG_SPEC_v0.22.md). v0.22 brachte echte Double-Variablen und
-Arithmetik, aber Functions blieben bei Integer-Parametern/Int32-
Rückgabe (siehe NOVALANG_SPEC_v0.9.md) - Math-Functions wie `Sqrt(x As
Double) As Double` waren damit unmöglich. v0.23 schließt diese Lücke.

## Neu in v0.23

### 1. Double-Funktionsparameter

```
Function Square(x As Double) As Double
    Return x * x
End Function
```

Ein Parameter ist jetzt `As Integer` (unverändert) ODER `As Double`
(NEU) - eine Function darf beide Typen mischen. Ein Double-Parameter
wird wie ein Integer-Parameter als gemangelte Variable
(`"<FuncName>.<ParamName>"`) registriert, nur in `mod->dbl_var_*` statt
`mod->int_var_*` (siehe `ast.h` `NcFunction::param_is_double[]`).

### 2. Double-Rückgabewerte

```
Function Square(x As Double) As Double
    Return x * x
End Function
```

Der Rückgabetyp ist `As Int32` (unverändert) ODER `As Double` (NEU).
`Return` innerhalb einer solchen Function erwartet einen `DblExpr`
(siehe NOVALANG_SPEC_v0.22.md) statt eines `IntExpr`, und das Ergebnis
geht nach `XMM0` statt `EAX` vor dem `ret`. **`Main` MUSS weiterhin
`Int32` zurückgeben** - `Function Main() As Double` ist ein
Compile-Fehler (Mains `Return` kennt sowieso nur ein Literal, siehe
NOVALANG_SPEC_v0.1.md Abschnitt 3).

### 3. Aufrufe mit gemischten Argumenttypen

```
Dim result As Double = 0.0
result = Square(2.5)
```

Ein Aufrufargument wird OHNE Kenntnis der Callee-Signatur als Double
erkannt: ein Gleitkommaliteral (`2.5`) ODER eine bereits bekannte
Double-Variable. Alles andere (Ganzzahlliteral, Integer-Variable,
`AddressOf(...)`, `PeekInt(...)`) bleibt ein Integer-Argument wie bisher.
Das vermeidet ein Henne-Ei-Problem: die aufgerufene Function ist beim
Parsen eines Aufrufs typischerweise noch nicht vollständig geparst (nur
per Namen vorab bekannt, siehe `all_func_names`-Vorab-Scan), ihre
Parametertypen stehen also noch nicht fest.

**Bewusst KEINE Signaturprüfung** (Arity ODER Typ) - wie schon bei der
Argumentanzahl in v0.9 verlässt sich der Compiler darauf, dass Aufrufer
und Callee übereinstimmen. Ein Typ-/Arity-Fehler wird NICHT erkannt,
sondern erzeugt stillschweigend falschen Code - eine dokumentierte,
bewusste Grenze dieser Version (siehe `emit_stmt_list()`-Kommentar).

### Aufruf-ABI

Wie bei Integer-Argumenten: JEDES Argument wird VOR dem `call` direkt in
den Parameter-Slot der Callee geschrieben (`movsd` statt `mov`, da kein
Register-Calling-Convention existiert - siehe NOVALANG_SPEC_v0.9.md für
die Begründung: keine echte Stackframe/Rekursionsunterstützung). Der
Rückgabewert kommt in `XMM0` (Double) oder `EAX` (Integer) zurück, je
nach Rückgabetyp der Callee - der Aufrufer muss das über den
Zuweisungsziel-Typ (`x = ...` vs. `y = ...` mit `y As Double`) konsistent
behandeln.

## Bewusste Grenzen dieser Version

- Keine Signatur-/Arity-Prüfung (siehe oben).
- Keine Double-Vergleichsoperatoren in `If`/`While` - ein Math-Function-
  Ergebnis muss weiterhin über `ToInt()` in die Integer-Welt gebracht
  werden, um es zu verzweigen (siehe NOVALANG_SPEC_v0.22.md).
- Keine Mehrfachrückgabewerte, keine `ByRef`-Parameter.

## Beweisprogramm

`novalang/examples/hello_double_func.nova`: `Square(x As Double) As
Double` (`Return x * x`), `result = Square(2.5)` → `6.25`, `ToInt(result)`
→ `6`, per bestehendem If/WriteLine bewiesen - boot-verifiziert in
`kmain.c` (Debug UND Release, 0 FEHLGESCHLAGEN).
