/* NovaOS C-Kernel - Interrupt- und Timer-Architektur (Port aus
   interrupt32.inc). ISR-Trampoline liegen in interrupt_isr.asm. */
#include "interrupt.h"
#include "serial.h"
#include "syscall.h"
#include "scheduler.h"
#include "taskdeadline.h"
#include "resilience.h"
#include "ps2.h"
#include "exception.h"
#include "panic.h"
#include "selfprot.h"

typedef struct {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t zero;
    uint8_t flags;
    uint16_t offset_high;
} __attribute__((packed)) idt_entry_t;

static idt_entry_t idt_table[IDT_ENTRY_COUNT];
static volatile uint32_t timer_ticks_value = 0;

/* ISR-Trampoline aus interrupt_isr.asm. Die __asm__-Labels verhindern das
   automatische Underscore-Praefix des PE-Targets, damit die Namen exakt auf
   die von NASM erzeugten Symbole passen (gleiches Problem wie bei kmain,
   nur umgekehrt: hier referenziert C ein von ASM definiertes Symbol). */
extern uint32_t exception_stub_table[32] __asm__("exception_stub_table");
extern void irq0_stub(void) __asm__("irq0_stub");
extern void irq1_stub(void) __asm__("irq1_stub");
extern void irq12_stub(void) __asm__("irq12_stub");
extern void syscall_stub(void) __asm__("syscall_stub");
extern void isr_unexpected(void) __asm__("isr_unexpected");

static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile ("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint8_t inb(uint16_t port) {
    uint8_t ret;
    __asm__ volatile ("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static inline void io_wait(void) {
    outb(0x80, 0);
}

static void idt_set_gate(uint32_t vector, uint32_t handler_addr) {
    idt_entry_t *entry = &idt_table[vector];
    entry->offset_low = (uint16_t)(handler_addr & 0xFFFFu);
    entry->selector = 0x08; /* CODE_SEGMENT aus boot.asm's GDT */
    entry->zero = 0;
    entry->flags = (uint8_t)IDT_GATE_FLAGS;
    entry->offset_high = (uint16_t)((handler_addr >> 16) & 0xFFFFu);
}

/* Minimaler Dispatch (cdecl, aus interrupt_isr.asm aufgerufen): zaehlt
   Timer-Ticks, quittiert IRQs, pollt Task-Deadlines und reicht den
   Timer-Tick an scheduler_on_tick weiter (echter Taskwechsel, siehe
   scheduler.h - bis scheduler_enable() aufgerufen wird, ist das ein
   No-Op und frame_ptr kommt unveraendert zurueck). `task_deadline_poll`
   hat ebenfalls ein eigenes Ready-Flag und ist deshalb schon vor
   scheduler_enable() ein sicheres No-Op, falls task_deadline_manager_
   initialize() noch nicht gelaufen ist. `io_request_poll_deadlines`/
   `io_cancel_for_requested_tasks` (io32.inc) werden weiterhin NICHT
   aufgerufen - das I/O-Request-Subsystem ist nicht portiert (siehe
   task.h). Tastatur/Maus (IRQ1/IRQ12) werden seit dem Input-System (siehe
   ps2.h/input.h) an echte Scancode-/Mauspaket-Decoder weitergereicht,
   nicht mehr nur quittiert. */
uint32_t interrupt_dispatch_c(uint32_t vector, uint32_t frame_ptr) __asm__("interrupt_dispatch_c");
uint32_t interrupt_dispatch_c(uint32_t vector, uint32_t frame_ptr) {
    if (vector == 32) {
        ++timer_ticks_value;
        outb(PIC1_COMMAND, PIC_EOI);
        task_deadline_poll();
        resilience_tick();
        return scheduler_on_tick(frame_ptr);
    }
    if (vector == 33) {
        /* IRQ1 (Tastatur): echter Scancode-Decoder+Ringpuffer seit dem
           Input-System (siehe ps2.h/input.h) - ps2_keyboard_isr_byte
           verwaltet den 0xE0-Praefix-Zustand selbst und pusht bei einem
           vollstaendigen Ergebnis ein input_event_t. */
        ps2_keyboard_isr_byte(inb(0x60));
        outb(PIC1_COMMAND, PIC_EOI);
        return frame_ptr;
    }
    if (vector == 44) {
        /* IRQ12 (PS/2-Maus, am Slave-PIC kaskadiert): EOI-Reihenfolge wie
           beim generischen Slave-Fallback unten - zuerst Slave (PIC2),
           dann Master (PIC1), da IRQ12 ueber die Kaskade (IRQ2) laeuft. */
        ps2_mouse_isr_byte(inb(0x60));
        outb(PIC2_COMMAND, PIC_EOI);
        outb(PIC1_COMMAND, PIC_EOI);
        return frame_ptr;
    }
    if (vector >= 32 && vector < 48) {
        /* Slave-IRQs (34..47, ausser 44 oben): minimaler EOI-Fallback. */
        outb(PIC2_COMMAND, PIC_EOI);
        outb(PIC1_COMMAND, PIC_EOI);
        return frame_ptr;
    }
    if (vector < 32) {
        /* KERNEL_GAP_ANALYSIS.md Abschnitt "Exception-/Panic-Handling"
           (2026-11-24): exception.h dokumentiert bewusst, dass der volle
           exception_manager_dispatch() (inkl. Userspace-Thread-Beendigung
           + Scheduler-Interaktion) NICHT angebunden ist, da er echten,
           hier noch fehlenden Taskwechsel voraussetzt - das bleibt so
           (nicht Teil dieser Aenderung, siehe exception.h-Kopfkommentar).
           Bis dahin HIELT dieser Pfad die gesamte Maschine nur mit einer
           einzigen generischen Zeile an, OHNE jede Diagnose (kein EIP,
           kein CR2, keine Fehlerklasse) - exc_build_record()/kernel_panic()
           existieren bereits vollstaendig und eigenstaendig getestet
           (exception.c/panic.c), wurden aber nie von hier aus aufgerufen.
           Jetzt: echter strukturierter Crash-Report (Fehlercode/
           Kategorie/EIP/CR2/Boot-Phase/CPU/Security-State, siehe
           panic.c:kernel_panic) statt der bisherigen reinen Textzeile -
           das Verhalten (anhalten) bleibt fuer DIESEN Schritt identisch,
           nur die Diagnose wird real. */
        exception_record_t exc_record;
        exc_build_record(&exc_record, (const uint32_t *)(uintptr_t)frame_ptr, vector);
        serial_puts("NOVA: CPU-Exception vector=");
        serial_put_hex32(vector);
        serial_puts(" ursprung=");
        serial_puts((exc_record.flags & EXC_FLAG_ORIGIN_USER) ? "RING3" : "RING0");
        serial_puts("\r\n");

        /* selfprot.c-Verdrahtung (2026-11-26, siehe docs/kernel/
           NOVAOS_VISION_GAP_ANALYSIS.md Abschnitt 10): bisher eine real
           getestete, aber nie von echtem Code aufgerufene Engine (nur
           selfprot_self_test()). Zeichnet jede von einem ECHTEN Ring-3-
           Prozess ausgeloeste Exception als Threat-Event auf (process_id
           ist jetzt real, siehe exception.c) - rein Buchfuehrung, KEINE
           Handlung (keine Prozessbeendigung): ein sicherer Weg, EINEN
           einzelnen fehlerhaften Prozess statt der gesamten Maschine
           anzuhalten, existiert bewusst noch nicht (siehe Kommentar oben:
           bräuchte echten, hier fehlenden Taskwechsel). quarantined wird
           nur in der Diagnoseausgabe sichtbar gemacht, aendert das
           Verhalten (weiterhin Vollhalt) NICHT - das waere ein groesserer,
           eigener, hier bewusst nicht vorgenommener Schritt. */
        if ((exc_record.flags & EXC_FLAG_ORIGIN_USER) && exc_record.process_id != 0) {
            uint32_t threat_type;
            switch (exc_record.category) {
                case EXC_CAT_MEMORY:     threat_type = SELFPROT_INTRUSION; break;
                case EXC_CAT_SECURITY:   threat_type = SELFPROT_TAMPERING; break;
                case EXC_CAT_ARITHMETIC: threat_type = SELFPROT_OVERFLOW;  break;
                case EXC_CAT_INSTRUCTION:threat_type = SELFPROT_INJECTION; break;
                default:                 threat_type = SELFPROT_INTRUSION; break;
            }
            int rc = selfprot_threat(exc_record.process_id, threat_type, 3u);
            serial_puts("NOVA: selfprot pid=");
            serial_put_hex32(exc_record.process_id);
            serial_puts(rc != 0 ? " quarantaenisiert\r\n" : " vermerkt\r\n");
        }

        kernel_panic(exc_record.code, exc_record.category,
                     "NOVA: CPU-Exception ohne Prozessabbruch-Mechanismus - ganzes System angehalten");
    }
    if (vector == 0x80) {
        /* Echter Syscall-Dispatch (siehe syscall.c): wertet Service/Op/ABI
           aus dem Trap-Frame aus. Bei SYSCALL_CORE_READY wird der
           unveraenderte Frame zurueckgegeben (iretd kehrt nach Ring 3
           zurueck); bei SYSCALL_CORE_EXIT ist der Frame so umgeschrieben,
           dass iretd statt dessen nach Ring 0 zurueckkehrt. */
        return syscall_dispatch(frame_ptr);
    }
    /* isr_unexpected (255): noch kein Dispatch. */
    return frame_ptr;
}

void interrupt_initialize(void) {
    __asm__ volatile ("cli");

    for (uint32_t v = 0; v < IDT_ENTRY_COUNT; ++v) {
        idt_set_gate(v, (uint32_t)isr_unexpected);
    }
    for (uint32_t v = 0; v < 32; ++v) {
        idt_set_gate(v, exception_stub_table[v]);
    }
    idt_set_gate(32, (uint32_t)irq0_stub);
    idt_set_gate(33, (uint32_t)irq1_stub);
    idt_set_gate(44, (uint32_t)irq12_stub);
    idt_set_gate(0x80, (uint32_t)syscall_stub);
    idt_table[0x80].flags = 0xEE; /* present, Ring-3, Interrupt-Gate */

    struct {
        uint16_t limit;
        uint32_t base;
    } __attribute__((packed)) idtr = {
        .limit = (uint16_t)(IDT_ENTRY_COUNT * 8u - 1u),
        .base = (uint32_t)idt_table,
    };
    __asm__ volatile ("lidt %0" : : "m"(idtr));

    /* UEFI/OVMF kann externe Interrupts ueber den APIC-Pfad hinterlassen;
       der Bootstrap-Interruptmanager arbeitet noch mit dem 8259 PIC, daher
       Local APIC und IMCR deterministisch in den Legacy-INTR-Zustand
       bringen (Port aus interrupt32.inc, nicht-APIC-Zweig). */
    uint32_t msr_lo, msr_hi;
    __asm__ volatile ("rdmsr" : "=a"(msr_lo), "=d"(msr_hi) : "c"(0x1Bu));
    msr_lo &= 0xFFFFF7FFu; /* globales APIC-Enable (Bit 11) loeschen */
    __asm__ volatile ("wrmsr" : : "a"(msr_lo), "d"(msr_hi), "c"(0x1Bu));

    outb(0x22, 0x70);
    uint8_t imcr = inb(0x23);
    imcr &= 0xFEu;
    outb(0x23, imcr);

    /* 8259 PIC: IRQs auf Vektoren 32..47 verschieben. */
    outb(PIC1_COMMAND, 0x11);
    io_wait();
    outb(PIC2_COMMAND, 0x11);
    io_wait();
    outb(PIC1_DATA, 0x20);
    io_wait();
    outb(PIC2_DATA, 0x28);
    io_wait();
    outb(PIC1_DATA, 0x04);
    io_wait();
    outb(PIC2_DATA, 0x02);
    io_wait();
    outb(PIC1_DATA, 0x01);
    io_wait();
    outb(PIC2_DATA, 0x01);
    io_wait();
    /* Timer+Tastatur+Kaskade (IRQ2, fuer die am Slave-PIC haengende Maus)
       freigeben. IRQ12 (PS/2-Maus) wird NUR auf dem Slave-PIC freigegeben
       - ohne die Kaskade auf dem Master waere IRQ12 trotzdem maskiert,
       da der Slave-PIC komplett ueber IRQ2 am Master haengt. */
    outb(PIC1_DATA, 0xF8);
    outb(PIC2_DATA, 0xEFu); /* nur IRQ12 (Bit 4) freigeben */
}

int interrupt_self_test(void) {
    int errors = 0;

    struct {
        uint16_t limit;
        uint32_t base;
    } __attribute__((packed)) idtr;
    __asm__ volatile ("sidt %0" : "=m"(idtr));

    if (idtr.base != (uint32_t)idt_table) ++errors;
    if (idtr.limit != (uint16_t)(IDT_ENTRY_COUNT * 8u - 1u)) ++errors;

    uint32_t vec0 = idt_table[0].offset_low | ((uint32_t)idt_table[0].offset_high << 16);
    if (vec0 == (uint32_t)isr_unexpected) ++errors; /* Vektor 0 muss den echten Exception-Stub tragen, nicht den Default */

    uint32_t vec32 = idt_table[32].offset_low | ((uint32_t)idt_table[32].offset_high << 16);
    if (vec32 != (uint32_t)irq0_stub) ++errors;

    uint32_t vec44 = idt_table[44].offset_low | ((uint32_t)idt_table[44].offset_high << 16);
    if (vec44 != (uint32_t)irq12_stub) ++errors;

    uint32_t vec80 = idt_table[0x80].offset_low | ((uint32_t)idt_table[0x80].offset_high << 16);
    if (vec80 != (uint32_t)syscall_stub) ++errors;

    if (idt_table[0x80].flags != 0xEE) ++errors;

    return (errors == 0) ? 0 : -1;
}

void timer_initialize(void) {
    outb(PIT_COMMAND, 0x36);
    outb(PIT_CHANNEL0, (uint8_t)(PIT_DIVISOR & 0xFFu));
    outb(PIT_CHANNEL0, (uint8_t)((PIT_DIVISOR >> 8) & 0xFFu));
    timer_ticks_value = 0;
}

uint32_t timer_get_ticks(void) {
    return timer_ticks_value;
}

void interrupt_enable(void) {
    __asm__ volatile ("sti");
}

void interrupt_disable(void) {
    __asm__ volatile ("cli");
}

int timer_self_test(void) {
    uint32_t spins = 50000000u;
    while (timer_ticks_value < 2) {
        __asm__ volatile ("pause");
        if (--spins == 0) {
            return -1;
        }
    }
    return 0;
}
