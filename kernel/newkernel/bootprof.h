/* NovaOS C-Kernel - Boot Performance Profiler (2026-11-27, Abschnitt 8
   des Bootoptimierungs-Auftrags). Strukturierte Messung der in Abschnitt
   8 verlangten Boot-Hauptphasen, in BEIDEN Build-Konfigurationen
   verfuegbar (keine NOVA_DEBUG/NOVA_RELEASE-Unterscheidung - die Messung
   selbst ist kategorieneutral).

   Zeitquelle: serial_elapsed_ms() (serial.c) - dieselbe, bereits seit
   serial_init() (allererster Aufruf in kmain()) TSC-kalibrierte Quelle,
   die auch jede [NNNNms]-Logzeile praegt. KEINE eigene, zusaetzliche
   Kalibrierung, KEIN zusaetzlicher Hardware-Zugriff - ein Phasen-
   Start/Ende ist nur ein Lesen eines bereits laufenden TSC-Zaehlers plus
   eine einzige 64/32-Bit-Division (dieselbe, die serial.c fuer jede
   Logzeile ohnehin schon macht) - die Messung selbst fuehrt deshalb zu
   KEINER relevanten zusaetzlichen Bootverzoegerung (Abschnitt 8s eigene
   Vorgabe).

   EHRLICHE GRENZE: "Bootloader-Start" (der allererste in Abschnitt 8
   geforderte Messpunkt) kann NICHT gemessen werden - der UEFI-
   Bootloader laeuft vollstaendig VOR kmain() und uebergibt keinen
   eigenen Zeitstempel im Boot Info Block (bib.h). Phase 0 wird deshalb
   bewusst als "nicht messbar" statt mit einem erfundenen Wert
   ausgewiesen (siehe bootprof_report()). */
#ifndef NOVA_BOOTPROF_H
#define NOVA_BOOTPROF_H

#include <stdint.h>

#define BOOTPROF_PHASE_BOOTLOADER    0u /* nicht messbar, siehe Dateikopf */
#define BOOTPROF_PHASE_KERNEL_ENTRY  1u
#define BOOTPROF_PHASE_MEMORY        2u
#define BOOTPROF_PHASE_INTERRUPTS    3u
#define BOOTPROF_PHASE_TIMER         4u
#define BOOTPROF_PHASE_SCHEDULER     5u
#define BOOTPROF_PHASE_DRIVERS       6u
#define BOOTPROF_PHASE_STORAGE       7u
#define BOOTPROF_PHASE_FILESYSTEM    8u
#define BOOTPROF_PHASE_GRAPHICS      9u
#define BOOTPROF_PHASE_COMPOSITOR    10u
#define BOOTPROF_PHASE_DESKTOP_SHELL 11u
#define BOOTPROF_PHASE_FIRST_FRAME   12u
#define BOOTPROF_PHASE_INPUT_READY   13u
#define BOOTPROF_PHASE_NBD_START     14u
#define BOOTPROF_PHASE_NBD_COMPLETE  15u
#define BOOTPROF_PHASE_COUNT         16u

void bootprof_initialize(void);
int bootprof_self_test(void); /* 0 = ok */

/* Markiert den Beginn/das Ende einer Phase (echte ms seit Boot). Fuer
   Punkt-Ereignisse (z.B. "Erster vollstaendiger Desktop-Frame") wird
   bootprof_mark() genutzt (= begin+end mit demselben Zeitstempel,
   Dauer=0 - ein Zeitpunkt, keine Zeitspanne). Mehrfachaufrufe von
   bootprof_begin()/_end() fuer dieselbe Phase sind erlaubt und
   ueberschreiben den vorherigen Wert (z.B. falls ein Schritt einmal neu
   versucht wird) - bootprof_report() zeigt immer den letzten Stand. */
void bootprof_begin(uint32_t phase);
void bootprof_end(uint32_t phase);
void bootprof_mark(uint32_t phase);

/* Gibt die strukturierte Auswertung (Phase, Start, Ende, Dauer in ms)
   ueber serial_puts aus - EINMAL, am Ende der Hintergrunddiagnostik,
   siehe kmain.c. Nicht gemessene Phasen (begin ohne end, oder nie
   aufgerufen) werden ehrlich als solche ausgewiesen, nicht mit 0 oder
   einem erratenen Wert aufgefuellt. */
void bootprof_report(void);

#endif
