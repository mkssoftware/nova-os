# AGENTS.md

Verbindliche Entwicklungsregeln für NovaOS – gelten für alle menschlichen
Entwickler und KI-Entwicklungsagenten gleichermaßen.

## NovaLang Standard Library

Die NovaLang Standard Library (`toolchain/stdlib/`, siehe
`toolchain/stdlib/README.md` für Architektur und Details) ist ein
permanenter Bestandteil von NovaOS. Ihre Quelldateien sind dauerhaft zu
erhalten. Jede Änderung muss beim nächsten Build automatisch
berücksichtigt werden. Die erzeugten Bibliotheken müssen auf dem
tatsächlichen NovaOS-Dateisystem installiert und durch den nativen Loader
nutzbar sein. Manuell gepflegte Quelldateien dürfen niemals durch
generierte Standardimplementierungen überschrieben werden.

Diese Regel gilt für sämtliche zukünftige Entwickler und
KI-Entwicklungsagenten.
