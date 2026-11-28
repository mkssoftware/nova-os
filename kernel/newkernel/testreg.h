/* NovaOS C-Kernel - Zentrale Test-Registry (2026-11-27, Abschnitt 6 des
   Bootoptimierungs-Auftrags "NovaOS - Bootoptimierung, Timer-Interrupt
   und Debug-/Release-Buildsystem"). Datengrundlage fuer Nova Background
   Diagnostics (nbd.h, Abschnitt 5): haelt pro Selbsttest Metadaten
   (Name, Subsystem, Kategorie A/B/C - siehe docs/kernel/
   BOOT_TEST_CLASSIFICATION.md), Abhaengigkeiten, Prioritaet, maximale
   Laufzeit, Ressourcen-/Sicherheitsanforderungen sowie den tatsaechlich
   gemessenen Ausfuehrungszustand.

   SCOPE-GRENZEN (bewusst, wie bei capreg.h):
   - "Sicherheitsanforderungen" (security_flags) sind REIN DEKLARATIV
     (Bitmaske aus SECURITY_CAP_*, siehe security.h) - werden hier NICHT
     geprueft/durchgesetzt, da diese Tests ausschliesslich kernelintern
     laufen (keine Ring-3-Grenze zu pruefen). Vorbereitet fuer einen
     kuenftigen Schritt, falls Tests einmal mit expliziten Rechten laufen
     sollen.
   - "Individuelle Test-Timeouts" werden NACHTRAEGLICH durchgesetzt
     (gemessene Dauer > max_duration_ticks -> TIMEOUT), NICHT durch echte
     Unterbrechung mitten im laufenden Testaufruf - dieser Kernel hat
     keinen Mechanismus, eine synchrone C-Funktion von aussen zu
     unterbrechen/abzubrechen, ohne dass die Funktion selbst an
     Kontrollpunkten kooperiert (die 217 Kategorie-B-Selbsttests tun das
     nicht - sie sind bereits bei jedem Boot dieser Sitzung nachweislich
     schnell durchgelaufen). Ehrliche Grenze, keine verschleierte Luecke.
   - "Ressourcenanforderungen" (resource_flags) sind deklarativ UND
     werden von nbd.c fuer echte Budget-Entscheidungen ausgewertet (siehe
     dort) - kein Dekorationsfeld. */
#ifndef NOVA_TESTREG_H
#define NOVA_TESTREG_H

#include <stdint.h>

#define TESTREG_CAPACITY   64u
#define TESTREG_NAME_MAX   48u
#define TESTREG_MAX_DEPS   4u

/* Zustaende aus Abschnitt 6 des Auftrags, 1:1. */
#define TESTREG_STATE_REGISTERED 0u
#define TESTREG_STATE_PENDING    1u
#define TESTREG_STATE_RUNNING    2u
#define TESTREG_STATE_PASSED     3u
#define TESTREG_STATE_FAILED     4u
#define TESTREG_STATE_TIMEOUT    5u
#define TESTREG_STATE_SKIPPED    6u
#define TESTREG_STATE_CANCELLED  7u

/* Kategorien aus docs/kernel/BOOT_TEST_CLASSIFICATION.md. */
#define TESTREG_CATEGORY_A 0u /* Boot Critical - wird NICHT ueber diese Registry verzoegert */
#define TESTREG_CATEGORY_B 1u /* Deferred - Ziel fuer Nova Background Diagnostics */
#define TESTREG_CATEGORY_C 2u /* Development Only - wird in Release nie automatisch ausgefuehrt */

#define TESTREG_RESOURCE_NONE   0x00u
#define TESTREG_RESOURCE_MEMORY 0x01u /* Test alloziert nennenswert Speicher - siehe nbd.c Budget */
#define TESTREG_RESOURCE_IO     0x02u /* Test fuehrt echte Block-/Dateisystem-I/O aus */

typedef int (*testreg_fn_t)(void);

typedef struct {
    uint32_t id; /* 0 = ungueltig/frei */
    uint8_t  name[TESTREG_NAME_MAX];
    uint8_t  subsystem[TESTREG_NAME_MAX];
    uint32_t category;
    uint32_t dependency_ids[TESTREG_MAX_DEPS];
    uint32_t dependency_count;
    uint32_t priority; /* kleinerer Wert = frueher dran, siehe testreg_next_pending() */
    uint32_t max_duration_ticks;
    uint32_t resource_flags;
    uint32_t security_flags; /* rein deklarativ, siehe Dateikopf */
    uint32_t state;
    int      error_code;
    uint32_t measured_duration_ticks;
    testreg_fn_t fn;
} testreg_record_t;

void testreg_initialize(void);
int testreg_self_test(void); /* 0 = ok */

/* 0 = Erfolg (*out_id gesetzt, falls out_id != 0; state=REGISTERED),
   -1 wenn Tabelle voll, name zu lang, oder fn==0. dependency_ids darf 0
   sein, wenn dependency_count==0. */
int testreg_register(const char *name, const char *subsystem, uint32_t category,
                      const uint32_t *dependency_ids, uint32_t dependency_count,
                      uint32_t priority, uint32_t max_duration_ticks,
                      uint32_t resource_flags, uint32_t security_flags,
                      testreg_fn_t fn, uint32_t *out_id);

/* 0 = Erfolg (*out_record gefuellt), -1 wenn id unbekannt. */
int testreg_get(uint32_t id, testreg_record_t *out_record);

/* Abhaengigkeitsverwaltung (Abschnitt 6: "Verhindere, dass Tests
   versehentlich mehrfach oder vor der Initialisierung ihrer
   Abhaengigkeiten ausgefuehrt werden"): durchsucht alle REGISTERED/
   PENDING Tests, befoerdert jeden mit vollstaendig PASSTEN
   Abhaengigkeiten (oder dependency_count==0) nach PENDING, und liefert
   unter allen PENDING-Kandidaten den mit der kleinsten `priority`
   (Gleichstand: kleinste id - das IST die Registrierungsreihenfolge).
   0 = Erfolg (*out_id gesetzt), -1 wenn kein Kandidat bereit ist. */
int testreg_next_pending(uint32_t *out_id);

/* Fuehrt GENAU EINEN Test real aus - Fehlerisolation: ein fehlschlagender
   oder zu lange laufender Test eskaliert NICHT zu einem Kernel-Panic,
   sondern wird als FAILED/TIMEOUT verbucht, die Funktion kehrt normal
   zurueck. Verhindert Mehrfachausfuehrung: no-op (-1), falls der Test
   nicht mehr REGISTERED/PENDING ist (also schon laeuft oder fertig ist).
   0 = PASSED, -1 sonst (state zeigt den genauen Grund). */
int testreg_run_one(uint32_t id);

uint32_t testreg_count_by_state(uint32_t state);

/* Entfernt einen Eintrag vollstaendig (id=0) - fuer Selbsttests, die
   ihre eigenen synthetischen Eintraege wieder aufraeumen muessen
   (gleiches Muster wie capreg_unregister()/rt_task_release()). 0 =
   Erfolg, -1 wenn id unbekannt. */
int testreg_unregister(uint32_t id);

#endif
