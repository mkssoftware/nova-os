# NovaOS – Vision, Philosophie und verbindliche Entwicklungsgrundsätze

> **Status:** Dies ist die aktuelle, verbindliche Fassung (ersetzt die
> vorherige, kürzere Fassung dieses Dokuments vom 2026-11-19 ff. -
> siehe `git log -- docs/NovaOS_Vision.md` für deren Wortlaut). Die
> Kernthemen (Capabilities, Solutions, Aufgabe statt Anwendung, Daten
> statt Dateiformate, kontextbewusste Oberfläche, Self-Healing,
> Sicherheit, KI optional) sind identisch - diese Fassung formalisiert
> sie zu einem verbindlichen, nummerierten Regelwerk mit einem
> konkreten Algorithmus für den Capability-Graphen (Abschnitt 3) und
> einer expliziten Verbotsliste für Entwicklungsagenten (Abschnitt 15).

## 1. Die Vision

NovaOS ist nicht einfach ein weiteres Betriebssystem und soll weder eine Kopie von Windows noch von Linux oder macOS werden.
NovaOS verfolgt einen grundlegend anderen Ansatz in der Interaktion zwischen Mensch und Computer.
Das Betriebssystem soll den Menschen bei seiner Arbeit unterstützen, für ihn mitdenken, technische Komplexität übernehmen und ihm unnötige Entscheidungen abnehmen, ohne ihn zu bevormunden oder seine Entscheidungsfreiheit einzuschränken.
Der Benutzer soll sich auf sein Ziel konzentrieren können, während NovaOS sich um den technischen Weg dorthin kümmert.
NovaOS soll helfen, nicht erschlagen.

Die zentrale Philosophie lautet:

> Komplexität im Inneren. Einfachheit nach außen. Freiheit für den Menschen.

Sämtliche zukünftigen Architekturentscheidungen, Implementierungen, Systemkomponenten und Benutzeroberflächen müssen sich an dieser Philosophie orientieren.

## 2. Abkehr vom klassischen anwendungszentrierten Betriebssystem

Klassische Betriebssysteme stellen Programme in den Mittelpunkt. Der Benutzer muss wissen, welches Programm er benötigt, welche Dateiformate unterstützt werden und wie unterschiedliche Programme miteinander zusammenarbeiten.

NovaOS verfolgt stattdessen einen objekt- und absichtsorientierten Ansatz. Im Mittelpunkt stehen:

- Der Benutzer.
- Seine Absicht.
- Seine Daten und Objekte.
- Die verfügbaren Fähigkeiten.
- Die daraus entstehenden Arbeitsumgebungen.

Klassische Programme werden weiterhin unterstützt, sind jedoch nicht das primäre Arbeitsmodell von NovaOS.

NovaOS unterscheidet grundsätzlich zwischen:

**Programs**
Klassische, eigenständig ausführbare Programme mit eigener Funktionalität und gegebenenfalls eigener Benutzeroberfläche.

**Libraries**
Wiederverwendbare technische Bibliotheken, die Funktionen und Schnittstellen für Programme, Systemdienste und Capabilities bereitstellen.

**Capabilities**
Eigenständige, registrierbare, kombinierbare und wiederverwendbare Fähigkeiten. Eine Capability erfüllt eine definierte Aufgabe und beschreibt ihre Eingaben, Ausgaben, semantische Bedeutung, Voraussetzungen, Berechtigungen und Ressourcenanforderungen.

> **Begriffsabgrenzung (wichtig, siehe `docs/kernel/NOVAOS_VISION_GAP_ANALYSIS.md`):**
> Der Kernel kennt bereits `SECURITY_CAP_*` (z. B. `SECURITY_CAP_IPC`,
> `SECURITY_CAP_DISPLAY_SYSTEM_UI`) - das sind reine
> **Sicherheitsberechtigungen** (eine feste, kleine Bitmaske, die ein
> Prozess beim Start anfordert, siehe `security.h`/`cap.c`). Das ist
> NICHT dasselbe wie eine **Capability** im Sinne dieser Vision (eine
> registrierte, semantisch beschriebene, komponierbare Funktionseinheit
> mit typisierten Ein-/Ausgaben). Beide Konzepte werden gebraucht und
> dürfen nicht verwechselt werden - eine Vision-Capability BRAUCHT
> typischerweise eine oder mehrere Security-Caps, UM ausgeführt werden
> zu dürfen, ist aber selbst ein ganz anderes, höheres Konzept.

**Solutions**
Dynamisch zusammengesetzte Arbeitsumgebungen, die aus Capabilities, Datenobjekten, Benutzeroberflächen, Zuständen und Arbeitsabläufen entstehen.

Eine Solution muss nicht vollständig im Voraus programmiert worden sein. Sie kann zur Laufzeit entsprechend der Benutzerabsicht entstehen und sich während der Arbeit erweitern. Vordefinierte, gespeicherte und reproduzierbare Solutions bleiben ebenfalls möglich.

## 3. Dynamischer Capability-Graph

Der Capability-Graph ist eine zentrale technologische Grundlage von NovaOS.

Ausgehend von einem oder mehreren Benutzerobjekten ermittelt NovaOS sämtliche registrierten Capabilities, die mit diesen Objekten arbeiten können.

Beispiel: Der Benutzer öffnet eine JPEG-Datei. NovaOS muss:

1. Den tatsächlichen Datentyp und die Eigenschaften des Objekts ermitteln.
2. Alle unmittelbar kompatiblen Capabilities erfassen.
3. Die möglichen Ausgaben dieser Capabilities ermitteln.
4. Weitere Capabilities finden, welche diese Ausgaben entgegennehmen können.
5. Diesen Vorgang rekursiv fortführen.
6. Technisch mögliche Verbindungen erkennen.
7. Voraussetzungen und zusätzliche Eingaben berücksichtigen.
8. Die erreichbaren Möglichkeiten anhand der Benutzerabsicht bewerten.
9. Eine geeignete Solution zusammenstellen.
10. Ausschließlich relevante Funktionen in der Benutzeroberfläche präsentieren.

Beispielhafte Verbindungen:

```
JPEG
 ├── Bildanzeige
 ├── JPEG-Decoder
 │    └── PixelBuffer
 │         ├── Zuschneiden
 │         ├── Farbkorrektur
 │         ├── Freistellen
 │         ├── PNG-Encoder
 │         └── WebP-Encoder
 │
 ├── Texterkennung
 │    └── Text
 │         ├── Übersetzung
 │         ├── Textbearbeitung
 │         ├── Sprachausgabe
 │         └── Dokumentenerstellung
 │
 └── Metadatenanalyse
      ├── Standortinformationen
      ├── Aufnahmedatum
      └── Kamerainformationen
```

Capabilities dürfen nicht voraussetzen müssen, dass sie andere Capabilities kennen. NovaOS erkennt kompatible Verbindungen selbstständig anhand typisierter Schnittstellen, semantischer Informationen und deklarierter Voraussetzungen.

Der Graph muss mehrere Eingaben und Ausgaben unterstützen und daher über die Eigenschaften eines einfachen Baumes hinausgehen.

Die Graph-Ermittlung erfolgt ausschließlich anhand registrierter Metadaten. Die bloße Suche nach möglichen Fähigkeiten darf deren ausführbaren Code nicht starten.

Zyklen, redundante Konvertierungen, kombinatorische Explosionen und unnötige Verarbeitung müssen verhindert werden. Der Graph muss bedarfsgerecht, inkrementell, ressourcenbewusst und deterministisch auflösbar sein.

## 4. Benutzerabsicht als Grundlage

Technische Kompatibilität allein entscheidet nicht darüber, welche Funktionen dem Benutzer angeboten werden. NovaOS muss zusätzlich berücksichtigen, was der Benutzer wahrscheinlich erreichen möchte.

Hierfür können unter anderem folgende Informationen verwendet werden:

- Aktuelle Benutzeraktion.
- Ausgewählte Objekte.
- Aktueller Arbeitskontext.
- Bereits ausgeführte Arbeitsschritte.
- Explizit formulierte Ziele.
- Eigenschaften der Ausgangsdaten.
- Benutzerpräferenzen.
- Verfügbare Hardware.
- Aktive Arbeitsumgebung.

Die Benutzerabsicht darf nicht als unumstößliche Tatsache behandelt werden, wenn sie lediglich vermutet wird. NovaOS muss Vorschläge machen können, ohne Entscheidungen zu erzwingen.

Eine lokale KI kann die Ermittlung der Benutzerabsicht unterstützen, darf jedoch niemals Voraussetzung für die grundlegende Funktionsfähigkeit des Betriebssystems sein. Die grundlegende Capability-Auflösung muss vollständig offline und ohne KI möglich sein.

## 5. Dynamische und dezente Benutzeroberflächen

NovaOS darf den Benutzer nicht mit Funktionen überfluten, nur weil diese installiert oder technisch verfügbar sind.

Die Benutzeroberfläche muss dem Prinzip der Progressive Disclosure folgen. Es werden zunächst nur diejenigen Werkzeuge angezeigt, die für die aktuelle Tätigkeit relevant sind. Weitere Funktionen werden bei Bedarf eingeblendet oder über zusätzliche Bereiche und eine gezielte Suche zugänglich gemacht.

Dabei gelten folgende Anforderungen:

- Keine überladenen Ribbons.
- Keine unnötigen Schaltflächen.
- Keine permanent sichtbaren Spezialfunktionen.
- Keine unaufgeforderten Wechsel der gesamten Arbeitsumgebung.
- Keine unnötigen Dialoge.
- Keine ständig wiederkehrenden Benachrichtigungen.
- Keine unvorhersehbaren Änderungen grundlegender Bedienelemente.
- Angeheftete Werkzeuge behalten ihre Position.
- Selten verwendete Funktionen bleiben erreichbar.
- Erweiterte Funktionen können bei Bedarf nachgeladen werden.

Die Oberfläche soll sich an die Arbeit des Benutzers anpassen, ohne ihre Verlässlichkeit und Wiedererkennbarkeit zu verlieren.

Das Liquid-Glass-Design bildet die visuelle Identität von NovaOS (siehe `docs/...Liquid_Glass...`-Spezifikation). Es muss ruhig, hochwertig, leicht, modern und funktional wirken. Visuelle Effekte dürfen niemals die Bedienbarkeit, Lesbarkeit oder Systemleistung unverhältnismäßig beeinträchtigen.

## 6. Verbindliches Grundprinzip: Benutzerorientierung

Der Mensch steht über der technischen Architektur. NovaOS muss technische Komplexität möglichst selbst übernehmen. Der Benutzer soll nicht gezwungen werden, interne Systemstrukturen, Bibliotheksabhängigkeiten, Dateiformatkonvertierungen oder technische Arbeitsabläufe zu verstehen, um alltägliche Aufgaben erledigen zu können.

Experten müssen dennoch jederzeit Zugang zu erweiterten Funktionen und technischen Informationen erhalten.

Einfachheit bedeutet nicht, Funktionen zu entfernen. Einfachheit bedeutet, vorhandene Komplexität sinnvoll zu organisieren.

NovaOS denkt für den Benutzer mit, aber niemals über seinen Kopf hinweg.

## 7. Verbindliches Grundprinzip: Datenhoheit

Sämtliche Benutzerdaten gehören dem Benutzer. Programme, Capabilities und Solutions dürfen keine künstlichen Abhängigkeiten schaffen, durch welche der Benutzer den Zugriff auf seine eigenen Daten verliert.

Es gelten folgende Anforderungen:

- Keine verpflichtende Cloud.
- Kein verpflichtendes Online-Benutzerkonto.
- Keine künstliche Bindung an NovaOS.
- Keine unnötigen proprietären Dokumentenformate.
- Keine unberechtigte Datenübertragung.
- Keine Vernichtung von Benutzerdaten bei der Deinstallation von Komponenten.
- Erhalt einer zugänglichen klassischen Datei- und Ordnerstruktur.
- Kontrollierter Zugriff auf Daten durch Programme und Capabilities.
- Nachvollziehbare Speicherung und Verarbeitung.

NovaOS muss mehrere offene Dokumenten- und Austauschstandards unterstützen. Dazu gehören insbesondere OpenDocument-Formate wie ODT, ODS und ODP sowie weitere geeignete Standards für Dokumente, Bilder, Audio, Video, 3D-Modelle und strukturierte Daten. Verbreitete Austauschformate wie DOCX, XLSX und PPTX sollen ebenfalls möglichst umfassend unterstützt werden.

Der Benutzer soll Daten unkompliziert mit anderen Betriebssystemen austauschen können. Formatkonvertierungen sollen durch Capabilities vermittelt werden. Mögliche Informations- oder Qualitätsverluste müssen verständlich kommuniziert werden.

Der Benutzer darf niemals Gefangener seiner Software werden – auch nicht Gefangener von NovaOS.

## 8. Verbindliches Grundprinzip: Adaptive Selbstheilung

NovaOS soll Fehler nicht lediglich melden, sondern nach Möglichkeit selbstständig beheben. Das Betriebssystem muss zwischen ungefährlichen, reversiblen und kritischen Fehlern unterscheiden.

Folgende Mechanismen sind vorzusehen:

- Automatische sichere Fehlerbehebung.
- Isolation fehlerhafter Komponenten.
- Wiederherstellung abgestürzter Capabilities.
- Schutz ungespeicherter Benutzerarbeit.
- Transaktionale Systemänderungen.
- Automatischer Rollback fehlgeschlagener Änderungen.
- Integritätsprüfungen.
- Verifizierte Wiederherstellung beschädigter Systemkomponenten.
- Konsistente Wiederherstellung von Systemzuständen.
- Verständliche Fehlermeldungen.
- Abrufbare technische Diagnosedaten.

Ungefährliche Fehler sollen möglichst ohne Unterbrechung der Benutzerarbeit behoben werden. Kritische Probleme dürfen niemals verschwiegen werden. Riskante Reparaturen oder irreversible Veränderungen an Benutzerdaten dürfen nicht ohne entsprechende Zustimmung erfolgen.

Ein Fehler des Systems soll möglichst nicht zum Problem des Benutzers werden.

## 9. Verbindliches Grundprinzip: Kontrollierte Autonomie

NovaOS darf eigenständig vorausdenken, vorbereiten, optimieren und sichere Aufgaben übernehmen. Das Betriebssystem muss zwischen vorbereitenden, reversiblen und folgenreichen Handlungen unterscheiden.

Automatisch zulässig sind insbesondere:

- Ermittlung kompatibler Capabilities.
- Vorbereitung von Solutions.
- Ressourcenoptimierung.
- Verwaltung temporärer Systemdaten.
- Sichere Hintergrundwartung.
- Vorbereitung möglicher Arbeitsabläufe.
- Kontextbezogene Vorschläge.

Folgenreiche Handlungen benötigen eine entsprechende Benutzerabsicht oder ausdrückliche Berechtigung. Dazu gehören insbesondere:

- Dauerhafte Veränderung persönlicher Daten.
- Endgültiges Löschen von Daten.
- Übertragung persönlicher Daten an Dritte.
- Erweiterung von Zugriffsrechten.
- Kritische Systemänderungen.

Der Benutzer kann wiederkehrende Aufgaben durch eigene Regeln automatisieren. Diese Regeln müssen einsehbar, veränderbar und widerrufbar sein.

NovaOS handelt im Interesse des Benutzers, nicht eigenmächtig an seiner Stelle.

## 10. Verbindliches Grundprinzip: Adaptive Sicherheit

Sicherheit muss integraler Bestandteil von NovaOS sein. Sie darf nicht ausschließlich von nachträglich installierter Sicherheitssoftware abhängen.

NovaOS muss ein integriertes Schutzsystem besitzen, das möglichst unauffällig im Hintergrund arbeitet. Hierzu gehören:

- Integrierter Antivirenschutz.
- Echtzeitüberwachung.
- Signaturbasierte Schadsoftwareerkennung.
- Heuristische Analyse.
- Verhaltensbasierte Erkennung.
- Ransomware-Schutz.
- Netzwerküberwachung.
- Prozess- und Speicherisolation.
- Sandbox-Technologien.
- Integritätsüberwachung.
- Quarantäne.
- Verifizierte Systemwiederherstellung.
- Signierte Systemkomponenten und Updates.
- Kontrollierte Capability-Berechtigungen.

Das Sicherheitsmodell folgt dem Prinzip der geringstmöglichen Berechtigungen. Programme und Capabilities erhalten ausschließlich diejenigen Rechte, die sie für ihre jeweilige Aufgabe benötigen. Eine Capability darf nicht automatisch sämtliche Berechtigungen einer Solution erben. Berechtigungen sollen aufgabenbezogen, zeitlich begrenzbar und widerrufbar sein.

Unbekannte Software darf nicht pauschal als Schadsoftware behandelt werden. Sie muss entsprechend ihres Risikos geprüft, eingeschränkt oder isoliert werden.

Sicherheitsmaßnahmen müssen ressourcenbewusst arbeiten. Unnötige Wiederholungsprüfungen und übermäßige Hintergrundlast sind zu vermeiden. Kritische Sicherheitsereignisse müssen verständlich kommuniziert werden.

Sicherheit soll Freiheit ermöglichen, nicht Freiheit ersetzen.

## 11. Verbindliches Grundprinzip: Adaptive Ressourcennutzung

NovaOS muss sowohl auf älterer und leistungsschwacher Hardware als auch auf modernen Hochleistungssystemen effizient arbeiten können. Das Betriebssystem passt sich der Hardware an und verlangt nicht, dass sich die Hardware dem Betriebssystem anpasst.

Insbesondere gelten folgende Anforderungen:

- Bedarfsgerechtes Laden von Komponenten.
- Lazy Loading.
- Demand Paging.
- Freigebbare Zwischenspeicher.
- Gemeinsame Nutzung unveränderlicher Speicherbereiche.
- Zero-Copy-Datenübertragung, sofern technisch sinnvoll.
- Entladen nicht benötigter Komponenten.
- Adaptive Grafikqualität.
- Priorisierung aktiver Benutzerarbeit.
- Intelligente Hintergrundverarbeitung.
- Energieeffiziente Verarbeitung.
- Berücksichtigung von Echtzeitanforderungen.
- Vermeidung unnötiger Speicherallokationen.
- Vermeidung redundanter Datenkopien.

Eine registrierte Capability darf nicht automatisch vollständig in den Arbeitsspeicher geladen werden. Es muss eine klare Trennung zwischen folgenden Zuständen bestehen:

```
Registriert
    ↓
Entdeckt
    ↓
Als relevant bewertet
    ↓
In der Oberfläche verfügbar
    ↓
Bei Bedarf geladen
    ↓
Aktiv ausgeführt
    ↓
Inaktiv oder zwischengespeichert
    ↓
Entladen
```

Die Sichtbarkeit einer Funktion in der Benutzeroberfläche darf nicht voraussetzen, dass deren vollständige Implementierung bereits geladen wurde. Inaktive Capabilities müssen unter Berücksichtigung ihres Arbeitszustands sicher entladen werden können.

Ungenutzter Arbeitsspeicher darf sinnvoll als Cache verwendet werden, sofern dieser bei Bedarf wieder freigegeben werden kann. Ressourcenoptimierungen dürfen weder Benutzerdaten gefährden noch sicherheitskritische Funktionen unzulässig einschränken.

Ressourcen sind ein Werkzeug, kein Selbstzweck.

## 12. Registrierung und Komponentenauflösung

Die Registrierung von Programmen, Bibliotheken, Capabilities, Solutions und weiteren Systemkomponenten muss die dynamische Arbeitsweise von NovaOS unterstützen. Komponenten sollen sich durch deklarative Manifeste selbst beschreiben.

Die Registrierungsarchitektur muss insbesondere folgende Anforderungen erfüllen:

- Schnelle Komponentenauflösung.
- Typisierte Ein- und Ausgabeschnittstellen.
- Semantische Capability-Beschreibungen.
- Versionsverwaltung.
- ABI-Kompatibilitätsprüfung.
- Abhängigkeitsauflösung.
- Parallele Komponenten-Versionen.
- Signatur- und Integritätsprüfung.
- Transaktionale Installation und Deinstallation.
- Wiederherstellbarkeit.
- Effiziente Abfragen nach Datentypen und Fähigkeiten.
- Dynamische Erkennung neu installierter Komponenten.

Eine hybride Architektur aus selbstbeschreibenden Komponenten, persistentem Index und dynamischem Resolver ist der bevorzugte Architekturansatz, dessen konkrete Implementierung gesondert spezifiziert werden muss.

Eine vollständige rekursive Durchsuchung sämtlicher Installationsverzeichnisse bei jeder Benutzeraktion ist zu vermeiden.

Die Registrierung einer Komponente darf nicht automatisch deren Ausführung oder die Vergabe zusätzlicher Berechtigungen bewirken.

## 13. Technologische Unabhängigkeit

NovaOS soll grundsätzlich eigenständig funktionieren. Das Betriebssystem darf für seine Kernfunktionen nicht abhängig sein von:

- Cloud-Diensten.
- Externen KI-Anbietern.
- Online-Konten.
- Permanenter Internetverbindung.
- Externen Lizenzservern.
- Einzelnen proprietären Softwareanbietern.

Netzwerkdienste, Cloud-Integrationen und KI-Funktionen können optional angeboten werden, sofern der Benutzer diese bewusst verwenden möchte. Die grundlegenden Systemfunktionen müssen auch ohne diese Dienste verfügbar bleiben.

Deterministische und reproduzierbare Verarbeitung ist insbesondere für Systemfunktionen, Capability-Auflösung und gespeicherte Arbeitsabläufe sicherzustellen.

## 14. Verhältnis zur bestehenden NovaOS-Architektur

Die bereits entwickelte und spezifizierte technische Architektur bildet das Fundament dieser Vision. Dazu gehören insbesondere:

- Nova Kernel.
- Bootloader und Bootmanager.
- NEF 1.0.
- NovaLang.
- NovaLang Toolchain.
- Nova Standardbibliothek.
- Nova Framework.
- NovaFS und VFS.
- System ABI.
- Speicherverwaltung.
- Prozessverwaltung.
- Treiberarchitektur.
- Audioarchitektur.
- Grafiksubsystem.
- Compositor.
- Desktop-Shell.
- Kompatibilitätsarchitektur.
- Sicherheits- und Recovery-Systeme.

Diese Komponenten sind kein Selbstzweck. Sie dienen dazu, die objektorientierte, absichtsorientierte und Capability-basierte Arbeitsweise von NovaOS zu ermöglichen.

Vorhandene Architekturentscheidungen und funktionierende Implementierungen müssen berücksichtigt werden. Bestehende Komponenten dürfen nicht ohne technischen Grund ersetzt werden. Wenn vorhandene Implementierungen den Grundprinzipien widersprechen, müssen diese Konflikte dokumentiert und durch nachvollziehbare Architekturänderungen behoben werden.

## 15. Verbindliche Entwicklungsrichtlinien

Jeder Entwickler und jeder automatisierte Entwicklungsagent muss vor der Implementierung einer neuen Funktion prüfen, ob diese mit der Vision von NovaOS vereinbar ist.

Es gelten folgende Regeln:

1. Keine Implementierung ausschließlich um ihrer technischen Existenz willen.
2. Keine unnötige Komplexität für den Benutzer.
3. Keine unnötige Ressourcenbelastung.
4. Keine künstliche Abhängigkeit zwischen Komponenten.
5. Keine unnötige Duplizierung vorhandener Funktionen.
6. Keine versteckten Einschränkungen der Benutzerfreiheit.
7. Keine verpflichtende Cloud oder KI für Kernfunktionen.
8. Keine Dummy-Implementierungen, die als funktionsfähig ausgegeben werden.
9. Keine vorgetäuschten Testergebnisse.
10. Keine Verschleierung technischer Einschränkungen.
11. Keine unbegründete Abweichung von bestehenden Architekturentscheidungen.
12. Keine Sicherheitsmechanismen, die lediglich eine Schutzwirkung vortäuschen.
13. Keine unnötige Fragmentierung der Benutzererfahrung.
14. Keine vorschnelle Einführung klassischer Programme, wenn eine Solution sinnvoller ist.
15. Keine vollständige Initialisierung von Komponenten, die aktuell nicht benötigt werden.

Neue Funktionen müssen nach Möglichkeit modular, wiederverwendbar, testbar, sicher und ressourcenschonend implementiert werden. Technische Entscheidungen müssen anhand nachvollziehbarer Kriterien getroffen werden. Behauptete Leistungsverbesserungen, Sicherheitsmechanismen und funktionale Eigenschaften müssen durch geeignete Tests, Messungen oder überprüfbare Nachweise bestätigt werden.

## 16. Bewertung jeder Architekturentscheidung

Vor jeder wesentlichen Architekturentscheidung sind folgende Fragen zu beantworten:

- Erleichtert diese Entscheidung dem Benutzer seine Arbeit?
- Nimmt sie dem Benutzer unnötige technische Komplexität ab?
- Bleibt der Benutzer vollständig Herr seiner Entscheidungen?
- Ist die Funktion als Capability wiederverwendbar?
- Kann sie sinnvoll in unterschiedliche Solutions integriert werden?
- Werden ausschließlich benötigte Ressourcen beansprucht?
- Bleiben die Benutzerdaten unter der Kontrolle des Benutzers?
- Funktioniert die Lösung unabhängig von verpflichtenden Online-Diensten?
- Ist das Verhalten sicher, nachvollziehbar und vorhersehbar?
- Kann die Funktion bei Fehlern kontrolliert wiederhergestellt werden?
- Bleibt die Benutzeroberfläche ruhig und verständlich?
- Ist die Lösung langfristig wartbar und erweiterbar?

Wenn eine Architekturentscheidung diesen Grundsätzen widerspricht, muss sie überprüft und gegebenenfalls überarbeitet werden.

## 17. Weiterentwicklung der Grundprinzipien

Dieses Dokument definiert die verbindliche Entwicklungsrichtung von NovaOS. Weitere Grundprinzipien können ergänzt und konkretisiert werden.

Noch nicht abschließend festgelegte Bereiche, insbesondere Individualisierung, Kontinuität, Transparenz, Barrierefreiheit, digitale Ruhe und langfristige Systemweiterentwicklung, müssen im Einklang mit der bestehenden Vision spezifiziert werden.

Vorschläge dürfen nicht ohne entsprechende Entscheidung als bereits verbindlich festgelegte Architektur ausgegeben werden.

## 18. Auftrag an Entwickler und Entwicklungsagenten

Behandle dieses Dokument als übergeordnete Entwicklungsrichtlinie für NovaOS. Analysiere bei zukünftigen Entwicklungsaufgaben zunächst die vorhandene Projektstruktur, Architektur, Implementierungen und Dokumentation. Berücksichtige bestehende Entscheidungen. Erkenne Abweichungen von der Vision und dokumentiere diese nachvollziehbar.

Entwickle keine isolierten Funktionen, ohne deren Bedeutung für das Gesamtsystem zu berücksichtigen. Die technische Architektur muss der Vision dienen, nicht umgekehrt.

Das langfristige Ziel besteht nicht darin, lediglich ein bootfähiges Betriebssystem mit einer modernen Benutzeroberfläche zu entwickeln. Das Ziel ist ein Betriebssystem, das eine grundlegend andere, menschlichere und effizientere Form der Computerbenutzung ermöglicht.

## Das Selbstverständnis von NovaOS

Liquid Glass ist das Gesicht von NovaOS.
Der Kernel ist sein Fundament.
NovaLang ist seine Sprache.
Capabilities sind seine Fähigkeiten.
Solutions sind seine Arbeitsweise.
Die Benutzerabsicht ist sein Antrieb.
Sicherheit ist sein Schutz.
Effizienz ist seine Verantwortung.
Der Mensch ist sein Mittelpunkt.

> NovaOS – Das Betriebssystem, das mitdenkt, ohne zu bevormunden.
> NovaOS soll helfen, nicht erschlagen.
