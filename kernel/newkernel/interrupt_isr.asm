; NovaOS C-Kernel - ISR-Trampoline (Port aus interrupt32.inc, nur die reinen
; Hardware-Einsprungpunkte; Dispatch-Logik lebt in interrupt.c als
; interrupt_dispatch_c). CODE_SEGMENT/DATA_SEGMENT entsprechen der in
; boot.asm aufgebauten flachen GDT (0x08 Code, 0x10 Data).
bits 32

%define CODE_SEG 0x08
%define DATA_SEG 0x10

extern interrupt_dispatch_c

global isr_unexpected
global irq0_stub
global irq1_stub
global irq12_stub
global syscall_stub
global exception_stub_table

section .text

; FXSAVE/FXRSTOR-Bereichsgroesse: 512 Byte (legacy FXSAVE-Image) + 16 Byte
; Spielraum fuer die von FXSAVE/FXRSTOR verlangte 16-Byte-Ausrichtung des
; Speicheroperanden (ESP ist nach beliebig vielen 4-Byte-pushad/push-
; Operationen nur 4-Byte-, nicht 16-Byte-ausgerichtet).
%define FXAREA_SIZE 528

isr_common:
    pushad
    push ds
    push es
    push fs
    push gs
    mov ax, DATA_SEG
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov eax, [esp + 48]      ; normalisierter Vektor (liegt oberhalb der 48
                               ; Bytes aus pushad + 4 Segmentregistern)
    mov edx, esp              ; frame_ptr - UNVERAENDERT ab hier, damit
                               ; jede FRAME_OFF_*-Konstante in syscall.c
                               ; weiterhin auf dieselbe Adresse zeigt wie
                               ; vor diesem Fix.

    ; FXSAVE/FXRSTOR des unterbrochenen Prozesses (2026-12-05 - behebt
    ; einen durch echten Boot-Test gefundenen, nicht-deterministischen
    ; Bug: KEINE Stelle im Kernel sicherte je den FPU/SSE-Zustand [XMM-
    ; Register] ueber einen Interrupt hinweg, siehe project_nova_stdlib_
    ; mandate.md/feedback_missing_fpu_context_switch.md fuer die volle
    ; Herleitung inkl. direktem Nachweis per temporaerer XMM0-Vorher/
    ; Nachher-Diagnose. JEDE NovaLang-Double-Berechnung [sqrtsd/addsd/
    ; mulsd/cvttsd2si ueber SSE2] in einem per Timer-Tick verdraengten
    ; Ring-3-Prozess verlor dadurch ihren Registerzustand an den naechsten
    ; geplanten Prozess - nicht deterministisch, abhaengig vom exakten
    ; Interrupt-Timing. Reservierung ERST NACH dem Erfassen von frame_ptr
    ; (edx), damit der reservierte Bereich UNTERHALB (nicht ueberlappend
    ; mit) allem liegt, was interrupt_dispatch_c selbst noch auf den
    ; Stack legt.
    sub esp, FXAREA_SIZE
    mov ecx, esp
    add ecx, 15
    and ecx, 0xFFFFFFF0
    fxsave [ecx]

    push edx
    push eax
    call interrupt_dispatch_c
    add esp, 8

    ; eax ist jetzt der frame_ptr des naechsten einzulastenden Threads
    ; (identisch mit edx, falls kein Wechsel stattfand). Dessen FXSAVE-
    ; Bereich liegt nach EXAKT derselben Formel relativ zu DESSEN
    ; frame_ptr (eax statt edx) - dieser Thread hat ihn beim letzten
    ; Verlassen dieser Funktion nach derselben Rechnung gesichert.
    mov ecx, eax
    sub ecx, FXAREA_SIZE
    add ecx, 15
    and ecx, 0xFFFFFFF0

    ; Ausnahme: ein FRISCH erzeugter Thread (process_create() +
    ; scheduler_claim_dynamic_user_slot(), noch nie durch diese Function
    ; gelaufen) hat an dieser Adresse nur die beim Anlegen genullte
    ; Kernel-Stack-Seite, kein echtes FXSAVE-Abbild. Das MXCSR-Feld
    ; (Byte-Offset 24) ist bei einem ECHTEN, zuvor gesicherten Abbild NIE
    ; 0 (ein legitimes Programm setzt MXCSR nie auf "alle Ausnahmen
    ; demaskiert") - bei 0 also NICHT wiederherstellen (aktueller CPU-
    ; FPU/SSE-Zustand bleibt unveraendert, wie vor diesem Fix). Sobald
    ; dieser Thread zum ERSTEN Mal selbst unterbrochen wird, sichert er
    ; an genau dieser Stelle sein eigenes echtes Abbild - ab dem naechsten
    ; Einlasten greift die Wiederherstellung dann normal.
    cmp dword [ecx + 24], 0
    je .skip_fxrstor
    fxrstor [ecx]
.skip_fxrstor:

    mov esp, eax
    pop gs
    pop fs
    pop es
    pop ds
    popad
    add esp, 8                ; Vektor + Fehlercode verwerfen
    iretd

%macro ISR_NO_ERROR 1
global isr_%1
isr_%1:
    push dword 0
    push dword %1
    jmp isr_common
%endmacro

%macro ISR_WITH_ERROR 1
global isr_%1
isr_%1:
    push dword %1
    jmp isr_common
%endmacro

ISR_NO_ERROR 0
ISR_NO_ERROR 1
ISR_NO_ERROR 2
ISR_NO_ERROR 3
ISR_NO_ERROR 4
ISR_NO_ERROR 5
ISR_NO_ERROR 6
ISR_NO_ERROR 7
ISR_WITH_ERROR 8
ISR_NO_ERROR 9
ISR_WITH_ERROR 10
ISR_WITH_ERROR 11
ISR_WITH_ERROR 12
ISR_WITH_ERROR 13
ISR_WITH_ERROR 14
ISR_NO_ERROR 15
ISR_NO_ERROR 16
ISR_WITH_ERROR 17
ISR_NO_ERROR 18
ISR_NO_ERROR 19
ISR_NO_ERROR 20
ISR_WITH_ERROR 21
ISR_NO_ERROR 22
ISR_NO_ERROR 23
ISR_NO_ERROR 24
ISR_NO_ERROR 25
ISR_NO_ERROR 26
ISR_NO_ERROR 27
ISR_NO_ERROR 28
ISR_WITH_ERROR 29
ISR_WITH_ERROR 30
ISR_NO_ERROR 31

irq0_stub:
    push dword 0
    push dword 32
    jmp isr_common
irq1_stub:
    push dword 0
    push dword 33
    jmp isr_common
irq12_stub:
    push dword 0
    push dword 44
    jmp isr_common
syscall_stub:
    push dword 0
    push dword 0x80
    jmp isr_common
isr_unexpected:
    push dword 0
    push dword 255
    jmp isr_common

align 4
exception_stub_table:
%assign __vector 0
%rep 32
    dd isr_%+__vector
%assign __vector __vector + 1
%endrep
