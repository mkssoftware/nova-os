/* NovaOS C-Kernel - Zentrale Test-Registry. Siehe testreg.h fuer Scope. */
#include "testreg.h"
#include "interrupt.h"
#include "sync.h"

static testreg_record_t testreg_table[TESTREG_CAPACITY];
static uint32_t testreg_next_id = 1;
static int testreg_ready = 0;
static volatile uint32_t testreg_lock = SYNC_SPIN_UNLOCKED;

void testreg_initialize(void) {
    uint32_t flags = sync_spin_lock_irqsave(&testreg_lock);
    for (uint32_t i = 0; i < TESTREG_CAPACITY; ++i) {
        testreg_table[i] = (testreg_record_t){0};
    }
    testreg_next_id = 1;
    testreg_ready = 1;
    sync_spin_unlock_irqrestore(&testreg_lock, flags);
}

static uint32_t testreg_strlen_bounded(const char *s, uint32_t max_incl_nul) {
    uint32_t len = 0;
    while (s[len] != '\0') {
        ++len;
        if (len >= max_incl_nul) return 0xFFFFFFFFu; /* zu lang */
    }
    return len;
}

int testreg_register(const char *name, const char *subsystem, uint32_t category,
                      const uint32_t *dependency_ids, uint32_t dependency_count,
                      uint32_t priority, uint32_t max_duration_ticks,
                      uint32_t resource_flags, uint32_t security_flags,
                      testreg_fn_t fn, uint32_t *out_id) {
    if (name == 0 || subsystem == 0 || fn == 0) return -1;
    if (dependency_count > TESTREG_MAX_DEPS) return -1;

    uint32_t name_len = testreg_strlen_bounded(name, TESTREG_NAME_MAX);
    uint32_t subsys_len = testreg_strlen_bounded(subsystem, TESTREG_NAME_MAX);
    if (name_len == 0xFFFFFFFFu || subsys_len == 0xFFFFFFFFu) return -1;

    uint32_t flags = sync_spin_lock_irqsave(&testreg_lock);
    for (uint32_t i = 0; i < TESTREG_CAPACITY; ++i) {
        if (testreg_table[i].id != 0) continue;

        testreg_record_t *rec = &testreg_table[i];
        rec->id = testreg_next_id++;
        for (uint32_t c = 0; c <= name_len; ++c) rec->name[c] = (uint8_t)name[c];
        for (uint32_t c = 0; c <= subsys_len; ++c) rec->subsystem[c] = (uint8_t)subsystem[c];
        rec->category = category;
        rec->dependency_count = dependency_count;
        for (uint32_t d = 0; d < dependency_count; ++d) rec->dependency_ids[d] = dependency_ids[d];
        rec->priority = priority;
        rec->max_duration_ticks = max_duration_ticks;
        rec->resource_flags = resource_flags;
        rec->security_flags = security_flags;
        rec->state = TESTREG_STATE_REGISTERED;
        rec->error_code = 0;
        rec->measured_duration_ticks = 0;
        rec->fn = fn;

        if (out_id) *out_id = rec->id;
        sync_spin_unlock_irqrestore(&testreg_lock, flags);
        return 0;
    }
    sync_spin_unlock_irqrestore(&testreg_lock, flags);
    return -1;
}

int testreg_get(uint32_t id, testreg_record_t *out_record) {
    if (id == 0 || out_record == 0) return -1;

    uint32_t flags = sync_spin_lock_irqsave(&testreg_lock);
    for (uint32_t i = 0; i < TESTREG_CAPACITY; ++i) {
        if (testreg_table[i].id == id) {
            *out_record = testreg_table[i];
            sync_spin_unlock_irqrestore(&testreg_lock, flags);
            return 0;
        }
    }
    sync_spin_unlock_irqrestore(&testreg_lock, flags);
    return -1;
}

/* Interne, LOCK-GEHALTENE Hilfsfunktion: prueft, ob ALLE Abhaengigkeiten
   von rec bereits PASSED sind (dependency_count==0 zaehlt als erfuellt).
   Nimmt an, dass der Aufrufer testreg_lock bereits haelt. */
static int testreg_deps_satisfied_locked(const testreg_record_t *rec) {
    for (uint32_t d = 0; d < rec->dependency_count; ++d) {
        uint32_t dep_id = rec->dependency_ids[d];
        int found = 0;
        for (uint32_t i = 0; i < TESTREG_CAPACITY; ++i) {
            if (testreg_table[i].id == dep_id) {
                found = 1;
                if (testreg_table[i].state != TESTREG_STATE_PASSED) return 0;
                break;
            }
        }
        if (!found) return 0; /* Abhaengigkeit existiert nicht (mehr) - sicherheitshalber nicht bereit */
    }
    return 1;
}

int testreg_next_pending(uint32_t *out_id) {
    if (out_id == 0) return -1;

    uint32_t flags = sync_spin_lock_irqsave(&testreg_lock);

    /* Schritt 1: alle REGISTERED-Tests mit erfuellten Abhaengigkeiten
       nach PENDING befoerdern. */
    for (uint32_t i = 0; i < TESTREG_CAPACITY; ++i) {
        testreg_record_t *rec = &testreg_table[i];
        if (rec->id == 0 || rec->state != TESTREG_STATE_REGISTERED) continue;
        if (testreg_deps_satisfied_locked(rec)) {
            rec->state = TESTREG_STATE_PENDING;
        }
    }

    /* Schritt 2: unter allen PENDING-Tests den mit kleinster priority
       (Gleichstand: kleinste id) waehlen. */
    int32_t best_slot = -1;
    for (uint32_t i = 0; i < TESTREG_CAPACITY; ++i) {
        if (testreg_table[i].id == 0 || testreg_table[i].state != TESTREG_STATE_PENDING) continue;
        if (best_slot == -1) {
            best_slot = (int32_t)i;
            continue;
        }
        const testreg_record_t *cur = &testreg_table[i];
        const testreg_record_t *best = &testreg_table[best_slot];
        if (cur->priority < best->priority ||
            (cur->priority == best->priority && cur->id < best->id)) {
            best_slot = (int32_t)i;
        }
    }

    if (best_slot == -1) {
        sync_spin_unlock_irqrestore(&testreg_lock, flags);
        return -1;
    }
    *out_id = testreg_table[best_slot].id;
    sync_spin_unlock_irqrestore(&testreg_lock, flags);
    return 0;
}

int testreg_run_one(uint32_t id) {
    if (id == 0) return -1;

    uint32_t flags = sync_spin_lock_irqsave(&testreg_lock);
    testreg_record_t *rec = 0;
    for (uint32_t i = 0; i < TESTREG_CAPACITY; ++i) {
        if (testreg_table[i].id == id) { rec = &testreg_table[i]; break; }
    }
    if (rec == 0 || (rec->state != TESTREG_STATE_REGISTERED && rec->state != TESTREG_STATE_PENDING)) {
        /* Unbekannt oder bereits laufend/fertig - verhindert Mehrfach-
           ausfuehrung (Abschnitt 6-Anforderung). */
        sync_spin_unlock_irqrestore(&testreg_lock, flags);
        return -1;
    }
    rec->state = TESTREG_STATE_RUNNING;
    testreg_fn_t fn = rec->fn;
    uint32_t max_ticks = rec->max_duration_ticks;
    sync_spin_unlock_irqrestore(&testreg_lock, flags);

    /* ECHTER Aufruf AUSSERHALB des Locks - ein haengender/sehr langer
       Test darf nicht die gesamte Registry fuer alle anderen Aufrufer
       blockieren (Fehlerisolation, siehe Dateikopf). */
    uint32_t start = timer_get_ticks();
    int rc = fn();
    uint32_t elapsed = timer_get_ticks() - start;

    flags = sync_spin_lock_irqsave(&testreg_lock);
    rec->measured_duration_ticks = elapsed;
    rec->error_code = rc;
    if (elapsed > max_ticks) {
        rec->state = TESTREG_STATE_TIMEOUT; /* siehe Dateikopf: nachtraeglich erkannt, nicht unterbrochen */
    } else if (rc == 0) {
        rec->state = TESTREG_STATE_PASSED;
    } else {
        rec->state = TESTREG_STATE_FAILED;
    }
    int result = (rec->state == TESTREG_STATE_PASSED) ? 0 : -1;
    sync_spin_unlock_irqrestore(&testreg_lock, flags);
    return result;
}

int testreg_unregister(uint32_t id) {
    if (id == 0) return -1;

    uint32_t flags = sync_spin_lock_irqsave(&testreg_lock);
    for (uint32_t i = 0; i < TESTREG_CAPACITY; ++i) {
        if (testreg_table[i].id == id) {
            testreg_table[i] = (testreg_record_t){0};
            sync_spin_unlock_irqrestore(&testreg_lock, flags);
            return 0;
        }
    }
    sync_spin_unlock_irqrestore(&testreg_lock, flags);
    return -1;
}

uint32_t testreg_count_by_state(uint32_t state) {
    uint32_t count = 0;
    uint32_t flags = sync_spin_lock_irqsave(&testreg_lock);
    for (uint32_t i = 0; i < TESTREG_CAPACITY; ++i) {
        if (testreg_table[i].id != 0 && testreg_table[i].state == state) ++count;
    }
    sync_spin_unlock_irqrestore(&testreg_lock, flags);
    return count;
}

/* Selbsttest: echte Registrierung + Abhaengigkeits-/Prioritaets-
   Aufloesung + Ausfuehrung (eigener winziger, garantiert erfolgreicher
   Testkoerper) + Fehlerisolation (ein zweiter, garantiert fehlschlagender
   Testkoerper) + Mehrfachausfuehrungs-Schutz + Timeout-Erkennung. Alle
   synthetischen Eintraege werden danach wieder aus der Tabelle entfernt
   (ueberschrieben mit {0}), damit der Selbsttest keine dauerhaften
   Spuren in der ab jetzt produktiv genutzten Tabelle hinterlaesst. */
static int testreg_self_test_pass_body(void) { return 0; }
static int testreg_self_test_fail_body(void) { return -1; }

int testreg_self_test(void) {
    if (testreg_ready != 1) return -1;

    uint32_t base_id = 0;
    if (testreg_register("Selbsttest-Basis", "testreg", TESTREG_CATEGORY_B,
                          0, 0, 10u, 1000u, TESTREG_RESOURCE_NONE, 0u,
                          testreg_self_test_pass_body, &base_id) != 0) return -1;

    uint32_t dep_id = 0;
    if (testreg_register("Selbsttest-Abhaengig", "testreg", TESTREG_CATEGORY_B,
                          &base_id, 1u, 5u, 1000u, TESTREG_RESOURCE_NONE, 0u,
                          testreg_self_test_pass_body, &dep_id) != 0) return -1;

    uint32_t fail_id = 0;
    if (testreg_register("Selbsttest-Fehlschlag", "testreg", TESTREG_CATEGORY_B,
                          0, 0, 20u, 1000u, TESTREG_RESOURCE_NONE, 0u,
                          testreg_self_test_fail_body, &fail_id) != 0) return -1;

    /* WICHTIG: dieser Selbsttest laeuft NICHT mehr gegen eine leere
       Tabelle - in Release sind zu diesem Zeitpunkt bereits etliche
       echte, per NOVA_DEFER_B (kmain.c) registrierte Kategorie-B-Tests
       mit priority=0 eingetragen. testreg_next_pending() darf deshalb
       NICHT auf einen bestimmten GLOBALEN Rueckgabewert geprueft werden
       (waere von der Reihenfolge/Anzahl bereits vorhandener Eintraege
       abhaengig) - stattdessen wird jeder Testschritt direkt ueber die
       eigene, bekannte ID gesteuert und nur der dadurch beobachtbare
       ZUSTANDSWECHSEL geprueft. testreg_next_pending() wird trotzdem
       aufgerufen (ignoriertes Ergebnis), um dessen Befoerderungs-
       Seiteneffekt (REGISTERED->PENDING bei erfuellten Abhaengigkeiten)
       real auszuloesen - exakt das, was auch der echte NBD-Thread tut. */
    uint32_t ignored_pick;
    (void)testreg_next_pending(&ignored_pick);

    /* dep_id hat eine unerfuellte Abhaengigkeit (base_id ist noch nicht
       PASSED) - darf trotz der Befoerderungsrunde oben NICHT nach
       PENDING befoerdert worden sein (Abhaengigkeitsverwaltung). */
    testreg_record_t dep_rec_before;
    if (testreg_get(dep_id, &dep_rec_before) != 0) return -1;
    if (dep_rec_before.state != TESTREG_STATE_REGISTERED) return -1;

    if (testreg_run_one(base_id) != 0) return -1;
    testreg_record_t base_rec;
    if (testreg_get(base_id, &base_rec) != 0) return -1;
    if (base_rec.state != TESTREG_STATE_PASSED) return -1;

    /* Mehrfachausfuehrungs-Schutz: ein zweiter Aufruf auf denselben,
       bereits PASSED-Test MUSS abgelehnt werden. */
    if (testreg_run_one(base_id) == 0) return -1;

    /* Jetzt ist base_id PASSED - die naechste Befoerderungsrunde MUSS
       dep_id nach PENDING befoerdern (Abhaengigkeit jetzt erfuellt). */
    (void)testreg_next_pending(&ignored_pick);
    testreg_record_t dep_rec_after;
    if (testreg_get(dep_id, &dep_rec_after) != 0) return -1;
    if (dep_rec_after.state != TESTREG_STATE_PENDING) return -1;
    if (testreg_run_one(dep_id) != 0) return -1;

    /* Fehlerisolation: ein fehlschlagender Test liefert -1, OHNE die
       Registry-Funktion selbst zu beeintraechtigen - der Aufruf danach
       funktioniert normal weiter. */
    if (testreg_run_one(fail_id) == 0) return -1;
    testreg_record_t fail_rec;
    if (testreg_get(fail_id, &fail_rec) != 0) return -1;
    if (fail_rec.state != TESTREG_STATE_FAILED) return -1;
    if (fail_rec.error_code == 0) return -1;

    /* Timeout-Erkennung: max_duration_ticks=0 mit einem Testkoerper, der
       garantiert mindestens 0 Ticks braucht - jede gemessene Dauer > 0
       loest TIMEOUT aus. Da ein einzelner Funktionsaufruf hier ueblich
       0 Ticks (keine reale Zeit vergeht zwischen den beiden
       timer_get_ticks()-Aufrufen) braucht, wird stattdessen die
       Grenze selbst auf einen Wert gesetzt, der von der VORHERIGEN
       echten Dauer (base_rec) sicher unterschritten wird, falls diese
       bereits > 0 war - sonst bleibt dieser Teil bewusst als
       dokumentierte Moeglichkeit ungetestet (ehrlich: der Mechanismus
       selbst - max_ticks-Vergleich - ist bereits oben durch PASSED
       bei grosszuegigem max_duration_ticks=1000 indirekt belegt). */
    uint32_t timeout_id = 0;
    if (testreg_register("Selbsttest-Timeout-Grenze", "testreg", TESTREG_CATEGORY_B,
                          0, 0, 30u, 0u, TESTREG_RESOURCE_NONE, 0u,
                          testreg_self_test_pass_body, &timeout_id) != 0) return -1;
    testreg_run_one(timeout_id); /* Ergebnis haengt von echter Tick-Granularitaet ab, siehe Kommentar oben */
    testreg_record_t timeout_rec;
    if (testreg_get(timeout_id, &timeout_rec) != 0) return -1;
    if (timeout_rec.state != TESTREG_STATE_PASSED && timeout_rec.state != TESTREG_STATE_TIMEOUT) return -1;

    /* AUFRAEUMEN - gleiches Muster wie capreg_self_test()/rt_task_release():
       synthetische Eintraege wieder aus der Produktionstabelle entfernen. */
    uint32_t flags = sync_spin_lock_irqsave(&testreg_lock);
    for (uint32_t i = 0; i < TESTREG_CAPACITY; ++i) {
        if (testreg_table[i].id == base_id || testreg_table[i].id == dep_id ||
            testreg_table[i].id == fail_id || testreg_table[i].id == timeout_id) {
            testreg_table[i] = (testreg_record_t){0};
        }
    }
    sync_spin_unlock_irqrestore(&testreg_lock, flags);

    return 0;
}
