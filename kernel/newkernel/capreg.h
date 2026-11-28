/* NovaOS C-Kernel - Capability Registry (NPSPEC-VISION-CAPABILITY-0001,
   erster Baustein der in docs/NovaOS_Vision.md Abschnitt 2/3/11/12
   beschriebenen "Capability" - das ist ein ANDERES, hoeheres Konzept als
   die bereits bestehenden `SECURITY_CAP_*`-Bitmasken (security.h) oder
   `cap_core.c`s Delegations-Engine (vgl. cap.h/cap_core.h) oder
   `vcapsafe.c`s Proof-Verifier - alle drei sind reine Sicherheits-
   mechanismen, DIESES Modul beschreibt dagegen eine registrierte,
   semantisch typisierte, komponierbare FUNKTIONSEINHEIT (Vision
   Abschnitt 2: "Eine Capability erfuellt eine definierte Aufgabe und
   beschreibt ihre Eingaben, Ausgaben, semantische Bedeutung,
   Voraussetzungen, Berechtigungen und Ressourcenanforderungen").

   SCOPE (bewusst erster, kleiner Baustein - siehe Vision Regel 15
   "Keine vollstaendige Initialisierung von Komponenten, die aktuell
   nicht benoetigt werden" und docs/kernel/NOVAOS_VISION_GAP_ANALYSIS.md):
   - Registrierung rein deklarativ (Abschnitt 3: "Die Graph-Ermittlung
     erfolgt ausschliesslich anhand registrierter Metadaten. Die blosse
     Suche nach moeglichen Faehigkeiten darf deren ausfuehrbaren Code
     nicht starten.") - `capreg_register()` startet und laedt NICHTS.
   - `capreg_find_compatible()` ist NUR der EINE Schritt "Abschnitt 3,
     Schritt 2/4" (unmittelbar kompatible Capabilities zu einem
     gegebenen Typ finden) - NICHT die volle rekursive Graph-Auflösung
     (Schritte 5-10: Rekursion, Bewertung nach Benutzerabsicht,
     Solution-Zusammenstellung, UI-Praesentation). Ein Aufrufer baut die
     Rekursion selbst, indem er `capreg_find_compatible()` mit dem
     `output_type` eines Treffers erneut aufruft (siehe capreg_self_test
     fuer ein zweistufiges Beispiel).
   - Kein Laden/Ausfuehren von NEF-Code, keine Vergabe von Security-Caps
     (Abschnitt 12: "Die Registrierung einer Komponente darf nicht
     automatisch deren Ausfuehrung oder die Vergabe zusaetzlicher
     Berechtigungen bewirken.") - `entry_point`/`owner_pid` bleiben hier
     bewusst 0 und werden erst von einem KUENFTIGEN Lade-Schritt gesetzt
     (siehe CAPREG_STATE_* unten fuer den vollen, in Abschnitt 11
     beschriebenen Lebenszyklus, von dem dieser erste Baustein nur die
     ersten zwei Zustaende tatsaechlich erreicht).
   - Keine Solutions, kein UI-Progressive-Disclosure, kein Benutzer-
     absichts-Ranking (Abschnitt 4/5/8-10) - das sind eigene, groessere
     Folgeprojekte auf dieser Grundlage. */
#ifndef NOVA_CAPREG_H
#define NOVA_CAPREG_H

#include <stdint.h>

#define CAPREG_CAPACITY  32u
#define CAPREG_NAME_MAX  32u

/* Typisierte Ein-/Ausgaben (Vision Abschnitt 3: "typisierte
   Schnittstellen") - bewusst eine kleine, geschlossene Aufzaehlung
   statt freier Strings, erweiterbar sobald ein echter Verwender einen
   neuen Typ braucht. CAPREG_TYPE_NONE bedeutet "keine Eingabe" (reine
   Quelle) bzw. "keine Ausgabe" (reine Senke, z.B. Bildschirmanzeige). */
#define CAPREG_TYPE_NONE        0u
#define CAPREG_TYPE_BYTES       1u  /* rohe Bytes, kein bekannter Typ */
#define CAPREG_TYPE_TEXT_UTF8   2u
#define CAPREG_TYPE_IMAGE_SVG   3u  /* SVG-1.1-Tiny-Subset, siehe svgicon.h */
#define CAPREG_TYPE_PIXELBUFFER 4u  /* render2d_surface_t-kompatibel */

/* Lebenszyklus (Vision Abschnitt 11, voller 8-Zustands-Automat) - dieser
   erste Baustein setzt/liest nur REGISTERED und DISCOVERED selbst; die
   spaeteren Zustaende sind bereits benannt, damit ein kuenftiger Lade-
   Schritt dieselbe Tabelle weiterfuehren kann, statt eine zweite zu
   erfinden. */
#define CAPREG_STATE_REGISTERED 0u /* Metadaten bekannt, Code nicht geladen */
#define CAPREG_STATE_DISCOVERED 1u /* von capreg_find_compatible() gefunden */
#define CAPREG_STATE_LOADED     2u /* (noch ungenutzt) NEF-Code geladen */
#define CAPREG_STATE_ACTIVE     3u /* (noch ungenutzt) tatsaechlich in Nutzung */
#define CAPREG_STATE_CACHED     4u /* (noch ungenutzt) inaktiv, noch geladen */
#define CAPREG_STATE_UNLOADED   5u /* (noch ungenutzt) wieder entladen */

typedef struct {
    uint32_t id;    /* 0 = ungueltig/frei */
    uint8_t  name[CAPREG_NAME_MAX];
    uint32_t input_type;
    uint32_t output_type;
    /* Bitmaske aus SECURITY_CAP_* (security.h) - rein deklarativ, wird
       hier NICHT geprueft oder gewaehrt (siehe Dateikopf). */
    uint32_t required_security_caps;
    uint32_t state;
    /* 0 = kein Prozess-Eigentuemer (eingebaute Kernel-Capability, per
       capreg_register() registriert - nie automatisch entfernt). != 0 =
       PID des NEF-Prozesses, der diese Capability per
       capreg_register_process() eingetragen hat - wird bei dessen Ende
       automatisch wieder entfernt (siehe capreg_release_owned()). */
    uint32_t owner_pid;
} capreg_record_t;

void capreg_initialize(void);
int capreg_self_test(void); /* 0 = ok */

/* 0 = Erfolg (*out_id gesetzt, state=CAPREG_STATE_REGISTERED), -1 wenn
   Tabelle voll oder name zu lang (>= CAPREG_NAME_MAX inkl. Nullbyte). */
int capreg_register(const char *name, uint32_t input_type, uint32_t output_type,
                     uint32_t required_security_caps, uint32_t *out_id);

/* Schritt 2/4 aus Vision Abschnitt 3: findet alle registrierten
   Capabilities mit input_type==type (oder CAPREG_TYPE_NONE als
   Platzhalter fuer "jede Eingabe", falls jemals gebraucht - aktuell
   nicht genutzt). Schreibt bis zu out_capacity Treffer-IDs nach
   out_ids, *out_count = Anzahl Treffer (kann 0 sein). Setzt bei jedem
   Treffer state=CAPREG_STATE_DISCOVERED (rein buchhalterisch, laedt
   nichts). 0 = Erfolg (auch bei 0 Treffern), -1 bei ungueltigen
   Parametern (out_ids==0 oder out_capacity==0). */
int capreg_find_compatible(uint32_t type, uint32_t *out_ids, uint32_t out_capacity,
                            uint32_t *out_count);

/* 0 = Erfolg (*out_record gefuellt), -1 wenn id ungueltig/unbekannt. */
int capreg_get(uint32_t id, capreg_record_t *out_record);

/* Gibt einen Eintrag wieder frei (id=0, state=0) - genutzt, damit
   capreg_self_test() seine eigenen synthetischen Eintraege nicht
   dauerhaft in der (ab jetzt auch produktiv genutzten) Tabelle
   hinterlaesst, siehe das etablierte Muster bei rt_task_release()/
   cfs_task_release() in scheduler.c. 0 = Erfolg, -1 wenn id unbekannt. */
int capreg_unregister(uint32_t id);

/* Registriert die ECHTEN, bereits im Kernel existierenden Capabilities
   als Produktions-Metadaten (nicht nur im Selbsttest) - aktueller
   Umfang bewusst klein, siehe docs/kernel/NOVAOS_VISION_GAP_ANALYSIS.md:
   - SVG-Icon-Renderer (svgicon_render(), svgicon.c)
   - PixelBuffer-Anzeige (render2d_blit(), render2d.c)
   - NovaFS-Datei-Lesen (novafs_read(), novafs.c)
   Registriert nur Metadaten, ruft keine der Funktionen auf (siehe
   Dateikopf: rein deklarativ). 0 = Erfolg, -1 wenn eine Registrierung
   fehlschlug (z.B. Tabelle voll). */
int capreg_register_builtins(void);

/* Mehrstufige Graph-Aufloesung (Vision Abschnitt 3, Schritte 5-10 -
   NUR die Rekursion selbst; Bewertung nach Benutzerabsicht, Solution-
   Zusammenstellung und UI-Praesentation bleiben eigene Folgeprojekte,
   siehe capreg_find_compatible() oben). Sucht ausgehend von input_type
   per Tiefensuche eine Kette registrierter Capabilities, deren letztes
   Glied output_type == target_type liefert. Schreibt bis zu out_capacity
   IDs (in Aufrufreihenfolge) nach out_path_ids, *out_len = Kettenlaenge.
   Zyklenerkennung: eine Capability-ID wird innerhalb EINER Kette nie
   zweimal verwendet, ein Ringschluss im Graphen fuehrt also zu
   Backtracking statt einer Endlosschleife.

   WICHTIG (rekursive Tiefensuche - Kernel-Stack ist begrenzt):
   out_capacity ist zugleich die maximale Rekursionstiefe. Aufrufer
   MUESSEN eine zur erwarteten Kettenlaenge passende kleine Zahl
   uebergeben (z.B. 4-8), NIEMALS CAPREG_CAPACITY (32) "um sicher zu
   sein" - das waere im pathologischen Fall ein Stack-Risiko. Diese
   Grenze ist eine bewusste, dokumentierte Einschraenkung dieses
   ersten Rekursionsbausteins, keine versteckte.

   0 = Erfolg (Kette gefunden, *out_len gesetzt), -1 wenn keine Kette
   bis zur Tiefengrenze existiert oder bei ungueltigen Parametern. */
int capreg_resolve_chain(uint32_t input_type, uint32_t target_type,
                          uint32_t *out_path_ids, uint32_t out_capacity,
                          uint32_t *out_len);

/* Erster Baustein von Vision Abschnitt 4 ("Bewertung nach Benutzer-
   absicht"): anders als capreg_resolve_chain() (liefert die ERSTE
   funktionierende Kette in Tabellenreihenfolge) durchsucht diese
   Funktion ALLE einfachen Pfade bis out_capacity Hops und liefert die
   nach objektiven Kriterien beste (siehe capreg_score_chain() in
   capreg.c: kuerzere Ketten, bereits ACTIVE/LOADED statt nur
   REGISTERED/DISCOVERED, weniger angeforderte Security-Capabilities).

   EHRLICHE EINSCHRAENKUNG: dies ist KEINE echte Benutzerabsichts-
   Bewertung - es gibt in diesem Kernel noch keine Eingabequelle fuer
   "was der Benutzer eigentlich will" (keine UI-Anbindung, siehe
   docs/kernel/NOVAOS_VISION_GAP_ANALYSIS.md). Die hier verwendeten
   Kriterien sind objektiv und schon jetzt sinnvoll, ersetzen aber nicht
   ein kuenftiges, auf echter Benutzereingabe basierendes Ranking-
   Modell - sie sind die Grundlage, auf der ein solches Modell spaeter
   zusaetzliche, subjektive Gewichtungen anwenden kann.

   Gleiche Tiefenbegrenzungs-Warnung wie bei capreg_resolve_chain()
   oben gilt hier genauso (sogar staerker: diese Funktion durchsucht ALLE
   Pfade statt beim ersten Treffer abzubrechen, ist also bei gleicher
   Tiefe rechenintensiver). 0 = Erfolg (*out_len gesetzt, *out_score
   falls != 0 gesetzt), -1 wenn keine Kette existiert. */
int capreg_resolve_best_chain(uint32_t input_type, uint32_t target_type,
                               uint32_t *out_path_ids, uint32_t out_capacity,
                               uint32_t *out_len, uint32_t *out_score);

/* Findet eine registrierte Capability per exaktem Namen (lineare Suche,
   Tabelle hat nur CAPREG_CAPACITY=32 Eintraege). Fuer Aufrufstellen wie
   svgicon_render(), die ihre eigene capreg-ID nicht als globalen Zustand
   vorhalten wollen. 0 = Erfolg (*out_id gesetzt), -1 wenn kein exakter
   Treffer existiert. */
int capreg_find_by_name(const char *name, uint32_t *out_id);

/* Echte Laufzeit-Zustandsuebergaenge (Vision Abschnitt 11) fuer eine
   bereits registrierte, im Kernel-Binary resident geladene Capability -
   siehe Dateikopf von capreg.c fuer die Begruendung von ACTIVE/CACHED
   statt LOADED/UNLOADED bei diesen eingebauten Capabilities. Beide
   bewusst non-fatal (0 = ok, -1 = id unbekannt/0) - ein fehlgeschlagener
   Zustandsuebergang darf den eigentlichen, umschlossenen Aufruf NICHT
   verhindern. */
int capreg_mark_active(uint32_t id);
int capreg_mark_idle(uint32_t id);

/* Registriert eine Capability, die ein ECHTER, bereits laufender NEF-
   Prozess anbietet (siehe syscall.h SYSCALL_CORE_CAPABILITY_REGISTER
   fuer die vollstaendige Begruendung, warum state sofort LOADED statt
   REGISTERED ist). owner_pid MUSS != 0 sein (0 bleibt fuer eingebaute
   Kernel-Capabilities reserviert, siehe owner_pid-Feld in
   capreg_record_t). 0 = Erfolg (*out_id gesetzt), -1 bei owner_pid==0,
   ungueltigen Parametern oder voller Tabelle. */
int capreg_register_process(const char *name, uint32_t input_type, uint32_t output_type,
                             uint32_t required_security_caps, uint32_t owner_pid,
                             uint32_t *out_id);

/* Besitzergeschuetzte Varianten von capreg_mark_active()/_mark_idle()
   fuer SYSCALL_CORE_CAPABILITY_ACTIVATE (syscall.h) - ein NEF-Prozess
   darf nur den Laufzeit-Zustand SEINER EIGENEN, per
   capreg_register_process() angelegten Capabilities umschalten, NIE die
   eines fremden Prozesses und NIE die der eingebauten Kernel-
   Capabilities (deren owner_pid ist immer 0, kann also nie mit einem
   echten caller_pid uebereinstimmen - dieselbe Pruefung schuetzt beide
   Faelle). 0 = Erfolg, -1 wenn id unbekannt ODER owner_pid nicht
   uebereinstimmt (bewusst derselbe Fehlercode fuer beide Faelle - ein
   Prozess soll aus der Fehlerantwort nicht unterscheiden koennen, ob
   eine fremde ID existiert oder gar nicht existiert). */
int capreg_mark_active_owned(uint32_t id, uint32_t owner_pid);
int capreg_mark_idle_owned(uint32_t id, uint32_t owner_pid);

/* Entfernt ALLE Capabilities mit owner_pid == dem uebergebenen Wert -
   aufgerufen von process_reap() (process.c) beim Prozessende, gleiches
   Muster wie der IPC-Endpoint-Reaper (siehe project_ipc_endpoint_
   reaper.md) und scheduler_withdraw_slot() in scheduler.c. owner_pid==0
   wird ignoriert (0 Treffer), damit niemand versehentlich alle
   eingebauten Kernel-Capabilities loescht. Gibt die Anzahl entfernter
   Eintraege zurueck. */
uint32_t capreg_release_owned(uint32_t owner_pid);

#endif
