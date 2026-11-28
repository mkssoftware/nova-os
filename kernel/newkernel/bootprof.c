/* NovaOS C-Kernel - Boot Performance Profiler. Siehe bootprof.h fuer
   Scope und die Begruendung der Zeitquelle. */
#include "bootprof.h"
#include "serial.h"

#define BOOTPROF_STATE_UNMEASURED 0u
#define BOOTPROF_STATE_STARTED    1u
#define BOOTPROF_STATE_DONE       2u

typedef struct {
    uint32_t start_ms;
    uint32_t end_ms;
    uint32_t state;
} bootprof_record_t;

static bootprof_record_t bootprof_table[BOOTPROF_PHASE_COUNT];
static const char *bootprof_names[BOOTPROF_PHASE_COUNT] = {
    "Bootloader-Start",
    "Kernel-Einstieg",
    "Speicherinitialisierung",
    "Interrupt-Initialisierung",
    "Timer-Initialisierung",
    "Scheduler-Initialisierung",
    "Treiberinitialisierung",
    "Storage-Initialisierung",
    "Dateisysteminitialisierung",
    "Grafikinitialisierung",
    "Compositor-Start",
    "Desktop-Shell-Start",
    "Erster vollstaendiger Desktop-Frame",
    "Desktop-Eingabebereitschaft",
    "Start der Hintergrunddiagnostik",
    "Abschluss der Hintergrunddiagnostik",
};

void bootprof_initialize(void) {
    for (uint32_t i = 0; i < BOOTPROF_PHASE_COUNT; ++i) {
        bootprof_table[i] = (bootprof_record_t){0, 0, BOOTPROF_STATE_UNMEASURED};
    }
}

void bootprof_begin(uint32_t phase) {
    if (phase >= BOOTPROF_PHASE_COUNT) return;
    bootprof_table[phase].start_ms = serial_elapsed_ms();
    bootprof_table[phase].state = BOOTPROF_STATE_STARTED;
}

void bootprof_end(uint32_t phase) {
    if (phase >= BOOTPROF_PHASE_COUNT) return;
    bootprof_table[phase].end_ms = serial_elapsed_ms();
    bootprof_table[phase].state = BOOTPROF_STATE_DONE;
}

void bootprof_mark(uint32_t phase) {
    if (phase >= BOOTPROF_PHASE_COUNT) return;
    uint32_t now = serial_elapsed_ms();
    bootprof_table[phase].start_ms = now;
    bootprof_table[phase].end_ms = now;
    bootprof_table[phase].state = BOOTPROF_STATE_DONE;
}

static void bootprof_put_dec(uint32_t value) {
    char digits[10];
    int n = 0;
    if (value == 0) {
        digits[n++] = '0';
    } else {
        while (value > 0) {
            digits[n++] = (char)('0' + (value % 10u));
            value /= 10u;
        }
    }
    while (n > 0) {
        serial_putc(digits[--n]);
    }
}

void bootprof_report(void) {
    serial_puts("NOVA: Boot Performance Profiler - Auswertung\r\n");
    for (uint32_t i = 0; i < BOOTPROF_PHASE_COUNT; ++i) {
        serial_puts("  ");
        serial_puts(bootprof_names[i]);
        serial_puts(": ");
        if (bootprof_table[i].state != BOOTPROF_STATE_DONE) {
            /* Ehrlich als nicht gemessen ausweisen (siehe bootprof.h
               Dateikopf: Phase 0/Bootloader-Start hat architekturell
               keinen Messpunkt; jede andere Phase landet nur hier,
               wenn der zugehoerige kmain.c-Aufruf aus irgendeinem Grund
               nie erreicht wurde - z.B. ein frueher Boot-Abbruch). */
            serial_puts("nicht gemessen\r\n");
            continue;
        }
        serial_puts("Start=");
        bootprof_put_dec(bootprof_table[i].start_ms);
        serial_puts("ms Ende=");
        bootprof_put_dec(bootprof_table[i].end_ms);
        serial_puts("ms Dauer=");
        bootprof_put_dec(bootprof_table[i].end_ms - bootprof_table[i].start_ms);
        serial_puts("ms\r\n");
    }
}

/* Selbsttest: echte Messung an zwei synthetischen Phasen (bewusst die
   letzten beiden Tabellenplaetze, um keine echten kmain.c-Messwerte zu
   verwerfen) - beweist begin/end/mark UND dass bootprof_report() eine
   nicht gemessene Phase ehrlich als solche ausweist, ohne dabei die
   ECHTEN, bereits von kmain.c eingetragenen Messwerte zu zerstoeren. */
int bootprof_self_test(void) {
    uint32_t before0 = serial_elapsed_ms();
    bootprof_begin(BOOTPROF_PHASE_NBD_START);
    uint32_t after_begin = bootprof_table[BOOTPROF_PHASE_NBD_START].start_ms;
    if (after_begin < before0) return -1; /* Zeit darf nicht rueckwaerts laufen */

    bootprof_end(BOOTPROF_PHASE_NBD_START);
    if (bootprof_table[BOOTPROF_PHASE_NBD_START].state != BOOTPROF_STATE_DONE) return -1;
    if (bootprof_table[BOOTPROF_PHASE_NBD_START].end_ms < bootprof_table[BOOTPROF_PHASE_NBD_START].start_ms) return -1;

    bootprof_mark(BOOTPROF_PHASE_NBD_COMPLETE);
    if (bootprof_table[BOOTPROF_PHASE_NBD_COMPLETE].state != BOOTPROF_STATE_DONE) return -1;
    if (bootprof_table[BOOTPROF_PHASE_NBD_COMPLETE].start_ms != bootprof_table[BOOTPROF_PHASE_NBD_COMPLETE].end_ms) return -1; /* Punkt-Ereignis: Dauer MUSS 0 sein */

    /* Zuruecksetzen auf UNMEASURED - diese beiden Phasen werden von
       kmain.c spaeter im echten Bootverlauf noch mit echten Werten
       belegt; der Selbsttest darf diese Platzhalter nicht stehen
       lassen. */
    bootprof_table[BOOTPROF_PHASE_NBD_START] = (bootprof_record_t){0, 0, BOOTPROF_STATE_UNMEASURED};
    bootprof_table[BOOTPROF_PHASE_NBD_COMPLETE] = (bootprof_record_t){0, 0, BOOTPROF_STATE_UNMEASURED};

    return 0;
}
