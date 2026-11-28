/* NovaOS C-Kernel - Nova Background Diagnostics (NBD, 2026-11-27,
   Abschnitt 5 des Bootoptimierungs-Auftrags). Fuehrt die in testreg.h
   registrierten Kategorie-B-Selbsttests (siehe docs/kernel/
   BOOT_TEST_CLASSIFICATION.md) in einem eigenen, niedrig priorisierten
   Hintergrund-Thread aus - in der Release-Konfiguration automatisch,
   sobald der Desktop echt bereit ist (siehe kmain.c: derselbe
   `ushell_ok && shell_ok && ring3_ok`-Zustand, der auch
   `NOVA_KERNEL_READY` ausloest - kein künstliches Warten).

   Der Thread sitzt (wie compositor_thread/input_thread/
   desktop_shell_thread, siehe scheduler.h-Ordnungsinvariante) inaktiv in
   seinem Scheduler-Slot, bis `scheduler_enable()` (syscall.c) den echten
   Taskwechsel scharf schaltet - exakt dasselbe etablierte Muster, kein
   Sonderfall.

   ANFORDERUNGEN AUS ABSCHNITT 5, ehrlich zugeordnet:
   - Niedrige Scheduler-Prioritaet: QOS_CLASS_IDLE + Prioritaet 199
     (hoechstmoeglicher CFS-Prioritaetswert unterhalb SCHED_RT_THRESHOLD=
     200, siehe scheduler.c) - ergibt das kleinstmoegliche CFS-Gewicht,
     das ueber die bestehende Admission-API erreichbar ist, OHNE deren
     Gewichtsformel zu aendern.
   - Adaptive CPU-Zeitbudgets: zwischen JEDEM Test wird abgegeben
     (`pause`), nie zwei Tests ohne Zwischenabgabe.
   - Speicherbegrenzung: ECHTE Messung per kalloc_bytes_in_use() vor/nach
     jedem Test, Zyklus bricht ab, wenn das Budget ueberschritten ist.
   - I/O-Begrenzung: ECHTE Zaehlung der pro Zyklus gestarteten Tests mit
     TESTREG_RESOURCE_IO-Flag, hart begrenzt.
   - Beruecksichtigung der Benutzeraktivitaet: echte Ticks seit dem
     letzten Tastatur-/Mausereignis (input_idle_ticks(), neu in dieser
     Aenderung) - bei aktiver Nutzung wird kein neuer Test gestartet.
   - Unterbrechbarkeit zwischen Testabschnitten: der Thread gibt nach
     JEDEM einzelnen Test die CPU ab (kooperative Scheduler-Tick-Grenze).
   - Individuelle Test-Timeouts/Abhaengigkeitsverwaltung/Fehlerisolation:
     siehe testreg.h (dort implementiert, von NBD nur aufgerufen).
   - Geordnete Beendigung: nbd_request_shutdown() wird NUR zwischen zwei
     Tests geprueft, nie waehrend ein Test laeuft.
   - Keine blockierende Wirkung auf die Desktop-Shell/zeitkritische
     Prozesse: eigener, niedrig priorisierter Slot, keine gemeinsamen
     Locks mit Compositor/Input ausser den bereits SMP-sicheren,
     kurzlebigen testreg_lock/serial_lock-Spinlocks. */
#ifndef NOVA_NBD_H
#define NOVA_NBD_H

#include <stdint.h>

void nbd_initialize(void);
int nbd_self_test(void); /* 0 = ok */

/* Registriert einen echten, dynamischen Scheduler-Thread fuer
   nbd_thread_body() und setzt dessen Prioritaet auf das Minimum (siehe
   Dateikopf). Sitzt inaktiv bis scheduler_enable(). 0 = Erfolg, -1 wenn
   kein freier Scheduler-Slot mehr verfuegbar ist. */
int nbd_thread_start(void);

/* Fordert eine geordnete Beendigung an - wird vom Thread selbst NUR
   zwischen zwei Tests abgefragt (siehe Dateikopf), nie mitten in einem
   laufenden Testaufruf. */
void nbd_request_shutdown(void);
int nbd_shutdown_complete(void); /* 0 = Thread hat sich beendet */

uint32_t nbd_tests_run_count(void);
uint32_t nbd_tests_failed_count(void);

#endif
