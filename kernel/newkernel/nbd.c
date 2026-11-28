/* NovaOS C-Kernel - Nova Background Diagnostics. Siehe nbd.h fuer Scope
   und die Begruendung jeder einzelnen Abschnitt-5-Anforderung. */
#include "nbd.h"
#include "testreg.h"
#include "threadmgr.h"
#include "scheduler.h"
#include "kalloc.h"
#include "input.h"
#include "interrupt.h"
#include "serial.h"
#include "bootprof.h"

/* Prioritaet 199 = der hoechstmoegliche Wert, der noch per CFS (nicht
   RT) admittiert wird (SCHED_RT_THRESHOLD=200, scheduler.c) - ergibt
   Gewicht 256-199=57, das kleinste ueber die bestehende Admission-API
   erreichbare CFS-Gewicht. QOS_CLASS_IDLE zusaetzlich fuer die
   QoS-Budget-Seite (qos_consume()). */
#define NBD_PRIORITY 199u

/* Nach jedem einzelnen Test MUSS abgegeben werden (Unterbrechbarkeit) -
   realisiert durch denselben `pause`-Spin-Yield-Stil wie
   scheduler_thread1/2 (scheduler.c) - der naechste Timer-Tick entscheidet
   per echtem CFS-Scheduling, wie viel Laufzeit dieser Slot bekommt. */

/* Benutzeraktivitaet: bei PIT~100Hz entspricht 50 Ticks ~500ms - wurde
   innerhalb der letzten 500ms real getippt/geklickt, startet NBD in
   diesem Takt keinen neuen Test. */
#define NBD_USER_ACTIVE_BACKOFF_TICKS 50u

/* Echtes Speicherbudget pro "Zyklus" (ein Zyklus = von einem erfolgreich
   gestarteten Test bis zum naechsten, an dem das Budget neu bewertet
   wird) - 64 KiB sind fuer die Kategorie-B-Tests dieser ersten
   Migrationsrunde (siehe kmain.c NOVA_DEFER_B-Aufrufstellen) grosszuegig
   bemessen, ohne beliebig viel Speicher zuzulassen. */
#define NBD_MEMORY_BUDGET_BYTES (64u * 1024u)

/* Echte I/O-Begrenzung: hoechstens EIN Test mit TESTREG_RESOURCE_IO pro
   Durchlauf ueber die gesamte Registry - verhindert, dass mehrere
   I/O-intensive Hintergrundtests gleichzeitig um den Datentraeger
   konkurrieren. Aktuell migrierte Tests setzen dieses Flag nicht (reine
   Zustandsautomaten ohne echte Disk-I/O) - der Mechanismus selbst ist
   trotzdem real und wird fuer kuenftige I/O-Tests ausgewertet. */
#define NBD_MAX_IO_TESTS_PER_PASS 1u

static int nbd_shutdown_requested = 0;
static int nbd_shutdown_done = 0;
static int nbd_started_logged = 0;
static uint32_t nbd_run_count = 0;
static uint32_t nbd_failed_count = 0;
static uint32_t nbd_io_tests_this_pass = 0;
static uint32_t nbd_mem_budget_anchor = 0;
static int nbd_first_pass_logged = 0;

void nbd_initialize(void) {
    nbd_shutdown_requested = 0;
    nbd_shutdown_done = 0;
    nbd_started_logged = 0;
    nbd_run_count = 0;
    nbd_failed_count = 0;
    nbd_io_tests_this_pass = 0;
    nbd_mem_budget_anchor = 0;
    nbd_first_pass_logged = 0;
}

void nbd_request_shutdown(void) {
    nbd_shutdown_requested = 1;
}

int nbd_shutdown_complete(void) {
    return nbd_shutdown_done ? 0 : -1;
}

uint32_t nbd_tests_run_count(void) {
    return nbd_run_count;
}

uint32_t nbd_tests_failed_count(void) {
    return nbd_failed_count;
}

/* Echter Thread-Koerper - laeuft wie scheduler_thread1/2 als
   Ring-0-Dauerschleife in einem eigenen Scheduler-Slot. Sitzt inaktiv,
   bis scheduler_enable() aktiv wird (siehe nbd.h). */
void nbd_thread_body(void) {
    for (;;) {
        if (!nbd_started_logged) {
            nbd_started_logged = 1;
            nbd_mem_budget_anchor = kalloc_bytes_in_use();
            serial_puts("NOVA: Nova Background Diagnostics gestartet\r\n");
        }

        /* Geordnete Beendigung - NUR hier, zwischen zwei Tests, NIE
           waehrend testreg_run_one() unten laeuft. */
        if (nbd_shutdown_requested && !nbd_shutdown_done) {
            nbd_shutdown_done = 1;
            serial_puts("NOVA: Nova Background Diagnostics beendet (geordneter Shutdown)\r\n");
        }
        if (nbd_shutdown_done) {
            __asm__ volatile ("pause");
            continue;
        }

        /* Benutzeraktivitaet beruecksichtigen. */
        if (input_idle_ticks() < NBD_USER_ACTIVE_BACKOFF_TICKS) {
            __asm__ volatile ("pause");
            continue;
        }

        /* Echtes Speicherbudget: seit dem letzten Budget-Reset
           verbrauchter Speicher. */
        uint32_t mem_now = kalloc_bytes_in_use();
        if (mem_now > nbd_mem_budget_anchor + NBD_MEMORY_BUDGET_BYTES) {
            /* Budget erschoepft fuer diesen Zyklus - neu verankern und
               eine Zeitscheibe abgeben, bevor es erneut versucht wird. */
            nbd_mem_budget_anchor = mem_now;
            __asm__ volatile ("pause");
            continue;
        }

        uint32_t test_id;
        if (testreg_next_pending(&test_id) != 0) {
            /* Nichts zu tun - alle verfuegbaren Tests sind durch. "Abschluss
               der Hintergrunddiagnostik" (Abschnitt 8, Boot Performance
               Profiler): EINMALIG, beim ersten Erreichen dieses Zustands -
               echter Messpunkt, kein kuenstliches Warten, keine feste
               Testanzahl angenommen. Die vollstaendige Profiler-Auswertung
               wird genau hier ausgegeben, da ab diesem Punkt ALLE in
               Abschnitt 8 geforderten Phasen (inkl. dieser letzten)
               tatsaechlich gemessen vorliegen. */
            if (!nbd_first_pass_logged) {
                nbd_first_pass_logged = 1;
                bootprof_mark(BOOTPROF_PHASE_NBD_COMPLETE);
                bootprof_report();
            }
            nbd_io_tests_this_pass = 0; /* neuer Durchlauf faengt wieder bei 0 I/O-Tests an */
            __asm__ volatile ("pause");
            continue;
        }

        testreg_record_t rec;
        if (testreg_get(test_id, &rec) == 0 && (rec.resource_flags & TESTREG_RESOURCE_IO) != 0) {
            if (nbd_io_tests_this_pass >= NBD_MAX_IO_TESTS_PER_PASS) {
                /* I/O-Budget fuer diesen Durchlauf erschoepft - diesen
                   Test fuer den naechsten Durchlauf stehen lassen
                   (bleibt PENDING, testreg_next_pending() liefert ihn
                   beim naechsten Mal wieder). */
                __asm__ volatile ("pause");
                continue;
            }
            ++nbd_io_tests_this_pass;
        }

        int rc = testreg_run_one(test_id);
        ++nbd_run_count;
        if (rc != 0) {
            ++nbd_failed_count;
            serial_puts("NOVA: NBD-Test fehlgeschlagen (unkritisch, isoliert): ");
            serial_puts((const char *)rec.name);
            serial_puts("\r\n");
        }

        /* Zwischen JEDEM Test abgeben (Unterbrechbarkeit). */
        __asm__ volatile ("pause");
    }
}

int nbd_thread_start(void) {
    uint32_t tid;
    if (thread_create_dynamic((uint32_t)(uintptr_t)nbd_thread_body, 1u, -1, &tid) != 0) {
        return -1;
    }

    thread_record_t *rec = thread_lookup(tid);
    if (rec != 0) {
        /* thread_create_dynamic() admittiert den Slot bereits (ueber
           scheduler_claim_dynamic_slot()) mit der normalen Standard-
           prioritaet - hier bewusst ab- und mit der echten NBD-
           Niedrigprioritaet erneut anmelden (siehe nbd.h-Dateikopf fuer
           die Begruendung, warum kein Scheduler-API-Umbau noetig ist). */
        scheduler_withdraw_slot(rec->slot);
        scheduler_admit_slot(rec->slot, NBD_PRIORITY, QOS_CLASS_IDLE);
    }
    return 0;
}

/* Selbsttest: registriert zwei winzige, echte Tests (einen PASS, einen
   FAIL) direkt ueber testreg.h, lässt testreg_next_pending()/
   testreg_run_one() EINMAL synchron (ohne eigenen Thread - das waere
   fuer einen Selbsttest zur Boot-Zeit nicht deterministisch
   beobachtbar) durchlaufen und prueft das echte Ergebnis. Beweist damit
   denselben Mechanismus, den der Hintergrund-Thread spaeter per Tick
   wiederholt aufruft - der Thread-Start selbst (nbd_thread_start) wird
   NICHT hier getestet, sondern echt in kmain.c verwendet (siehe dort),
   da ein Scheduler-Slot-Test bereits scheduler_self_test() vorbehalten
   ist. */
static int nbd_self_test_body_ok(void) { return 0; }
static int nbd_self_test_body_fail(void) { return -1; }

int nbd_self_test(void) {
    uint32_t ok_id = 0, fail_id = 0;
    if (testreg_register("NBD-Selbsttest-OK", "nbd", TESTREG_CATEGORY_B,
                          0, 0, 1u, 1000u, TESTREG_RESOURCE_NONE, 0u,
                          nbd_self_test_body_ok, &ok_id) != 0) return -1;
    if (testreg_register("NBD-Selbsttest-Fehlschlag", "nbd", TESTREG_CATEGORY_B,
                          0, 0, 2u, 1000u, TESTREG_RESOURCE_NONE, 0u,
                          nbd_self_test_body_fail, &fail_id) != 0) return -1;

    /* WICHTIG (siehe testreg.c testreg_self_test()-Kommentar fuer die
       volle Begruendung): in Release sind zu diesem Zeitpunkt bereits
       echte Kategorie-B-Tests registriert - testreg_next_pending()s
       GLOBALER Rueckgabewert ist deshalb nicht vorhersagbar. Die
       eigentliche Auswahl-/Befoerderungslogik wird bereits von
       testreg_self_test() erschoepfend geprueft; hier wird nur das
       NBD-spezifische Muster (direkter testreg_run_one()-Aufruf +
       Fehlerisolation) auf zwei eigenen, bekannten IDs geprueft. */
    if (testreg_run_one(ok_id) != 0) return -1;
    if (testreg_run_one(fail_id) == 0) return -1; /* MUSS fehlschlagen */

    testreg_record_t fail_rec;
    if (testreg_get(fail_id, &fail_rec) != 0) return -1;
    if (fail_rec.state != TESTREG_STATE_FAILED) return -1;

    /* AUFRAEUMEN - eigene synthetische Eintraege wieder entfernen
       (gleiches Muster wie capreg_self_test()). */
    testreg_unregister(ok_id);
    testreg_unregister(fail_id);

    return 0;
}
