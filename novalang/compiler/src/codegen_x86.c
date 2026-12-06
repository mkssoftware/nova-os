#include "codegen_x86.h"
#include <stdlib.h>
#include <string.h>

/* Siehe specifications/NOVALANG_SPEC_v0.1.md Abschnitt 4: diese Werte
   sind NICHT erfunden, sondern aus syscall.c/syscall.h und
   tools/nef/nef_main.c cmd_build()/cmd_link() uebernommen. */
#define NC_SYSCALL_SERVICE_CORE  1u
#define NC_SYSCALL_ABI_VERSION   1u
#define NC_SYSCALL_CORE_YIELD    13u
#define NC_SYSCALL_CORE_DEBUG_WRITE 17u

typedef struct NcBuf {
    uint8_t *data;
    uint32_t len;
    uint32_t cap;
} NcBuf;

static void buf_init(NcBuf *b) { b->data = NULL; b->len = 0; b->cap = 0; }

static void buf_reserve(NcBuf *b, uint32_t extra) {
    if (b->len + extra <= b->cap) return;
    uint32_t new_cap = b->cap ? b->cap * 2 : 64;
    while (new_cap < b->len + extra) new_cap *= 2;
    b->data = (uint8_t *)realloc(b->data, new_cap);
    b->cap = new_cap;
}

static void buf_push_u8(NcBuf *b, uint8_t v) {
    buf_reserve(b, 1);
    b->data[b->len++] = v;
}

static void buf_push_bytes(NcBuf *b, const void *src, uint32_t n) {
    buf_reserve(b, n);
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

static void push_u32_le(NcBuf *b, uint32_t v) {
    uint8_t le[4];
    le[0] = (uint8_t)(v & 0xFFu);
    le[1] = (uint8_t)((v >> 8) & 0xFFu);
    le[2] = (uint8_t)((v >> 16) & 0xFFu);
    le[3] = (uint8_t)((v >> 24) & 0xFFu);
    buf_push_bytes(b, le, 4);
}

/* mov <reg>, imm32 - Opcode B8+reg (reg: eax=0,ecx=1,edx=2,ebx=3,esi=6) */
static void emit_mov_imm32(NcBuf *b, uint8_t reg, uint32_t imm) {
    buf_push_u8(b, (uint8_t)(0xB8u + reg));
    push_u32_le(b, imm);
}

#define REG_EAX 0u
#define REG_ECX 1u
#define REG_EDX 2u
#define REG_EBX 3u
#define REG_ESI 6u

static void emit_int80(NcBuf *b) {
    buf_push_u8(b, 0xCDu);
    buf_push_u8(b, 0x80u);
}

/* <opcode> eax, [addr] bzw. [addr], eax - direkte 32-Bit-Speicher-
   Adressierung ohne Basisregister: ModRM = mod=00,reg=000(eax),rm=101
   = 0x05, gefolgt von disp32 = addr. Deckt mov/add/sub/cmp mit EAX und
   einem absoluten Adressoperanden ab (die einzige Speicherzugriffsform,
   die dieser Codegenerator braucht). */
static void emit_eax_memop32(NcBuf *b, uint8_t opcode, uint32_t addr) {
    buf_push_u8(b, opcode);
    buf_push_u8(b, 0x05u);
    push_u32_le(b, addr);
}

/* add/sub eax, <reg> (Register-Register, mod=11) - NUR fuer EAX als
   Ziel gebraucht (Scratch-Register-Operand bei PeekByte-Verkettung,
   siehe emit_int_expr()). ModRM = 0xC0 | reg_field (reg=eax=000 im
   reg-Feld ist implizit durch den Opcode selbst festgelegt). */
static void emit_add_eax_reg(NcBuf *b, uint8_t reg_field) { buf_push_u8(b, 0x03u); buf_push_u8(b, (uint8_t)(0xC0u | reg_field)); }
static void emit_sub_eax_reg(NcBuf *b, uint8_t reg_field) { buf_push_u8(b, 0x2Bu); buf_push_u8(b, (uint8_t)(0xC0u | reg_field)); }

/* push/pop <reg> (v0.27, siehe NOVALANG_SPEC_v0.27.md) - einzelne
   Opcode-Bytes 0x50+reg/0x58+reg (reg_field 0-7 passt direkt, keine
   ModRM noetig). Gebraucht, um einen bereits in EAX berechneten
   Zwischenwert (z.B. den Offset von PeekIntAt/PeekDoubleAt/PokeIntAt/
   PokeDoubleAt) sicher ueber eine ZWEITE emit_int_expr()/emit_dbl_
   expr()-Auswertung hinweg zu retten - der echte x86-Stack wird
   NIRGENDS sonst in diesem Codegenerator benutzt, also keine
   Kollisionsgefahr mit eigenem Zustand. */
static void emit_push_reg(NcBuf *b, uint8_t reg_field) { buf_push_u8(b, (uint8_t)(0x50u + reg_field)); }
static void emit_pop_reg(NcBuf *b, uint8_t reg_field) { buf_push_u8(b, (uint8_t)(0x58u + reg_field)); }

/* mov <destReg>, <srcReg> (Register-Register, v0.27) - ModRM mod=11,
   reg=srcReg (Quelle steht im reg-Feld bei Opcode 0x89 "MOV r/m,r"),
   rm=destReg. */
static void emit_mov_reg_reg(NcBuf *b, uint8_t dest_reg_field, uint8_t src_reg_field) {
    buf_push_u8(b, 0x89u);
    buf_push_u8(b, (uint8_t)(0xC0u | (src_reg_field << 3) | dest_reg_field));
}

/* "mov <reg>, [baseReg]" bzw. "movsd <xmm>, [baseReg]" (v0.27, KEIN
   disp32 - ModRM mod=00, rm=baseReg) - das lesende Gegenstueck zu
   emit_mem_base_from_reg() unten. base_reg_field darf NIE REG_EBP(101)
   sein (mod=00+rm=101 ist auf x86 reserviert fuer "disp32 ohne
   Basisregister", siehe emit_mov_reg_from_mem32) - dieser Codegenerator
   nutzt dafuer ausschliesslich REG_EBX (siehe PeekIntAt/PeekDoubleAt/
   PokeIntAt/PokeDoubleAt-Codegen), daher unkritisch. */
static void emit_reg_from_mem_base(NcBuf *b, int is_double_sse, uint8_t dest_reg_field, uint8_t base_reg_field) {
    if (is_double_sse) { buf_push_u8(b, 0xF2u); buf_push_u8(b, 0x0Fu); buf_push_u8(b, 0x10u); }
    else buf_push_u8(b, 0x8Bu);
    buf_push_u8(b, (uint8_t)((dest_reg_field << 3) | base_reg_field));
}

/* "mov [baseReg], <reg>" bzw. "movsd [baseReg], <xmm>" (v0.27, KEIN
   disp32) - das schreibende Gegenstueck, siehe emit_reg_from_mem_base()
   oben fuer die base_reg_field-Einschraenkung (nie REG_EBP). */
static void emit_mem_base_from_reg(NcBuf *b, int is_double_sse, uint8_t base_reg_field, uint8_t src_reg_field) {
    if (is_double_sse) { buf_push_u8(b, 0xF2u); buf_push_u8(b, 0x0Fu); buf_push_u8(b, 0x11u); }
    else buf_push_u8(b, 0x89u);
    buf_push_u8(b, (uint8_t)((src_reg_field << 3) | base_reg_field));
}

/* mov <reg>, [addr] fuer ein BELIEBIGES Zielregister (nicht nur EAX wie
   emit_eax_memop32) - ModRM = mod=00, reg=reg_field, rm=101 (disp32,
   kein Basisregister). Gebraucht, um SysCall(...)-Argumente direkt in
   ihr Zielregister zu laden, ohne einen Zwischenschritt ueber EAX. */
static void emit_mov_reg_from_mem32(NcBuf *b, uint8_t reg_field, uint32_t addr) {
    buf_push_u8(b, 0x8Bu);
    buf_push_u8(b, (uint8_t)((reg_field << 3) | 0x05u));
    push_u32_le(b, addr);
}
#define OP_MOV_EAX_FROM_MEM 0x8Bu /* mov eax, [addr] */
#define OP_MOV_MEM_FROM_EAX 0x89u /* mov [addr], eax */
#define OP_ADD_EAX_MEM      0x03u /* add eax, [addr] */
#define OP_SUB_EAX_MEM      0x2Bu /* sub eax, [addr] */
#define OP_CMP_EAX_MEM      0x3Bu /* cmp eax, [addr] */

static void emit_add_eax_imm32(NcBuf *b, uint32_t imm) { buf_push_u8(b, 0x05u); push_u32_le(b, imm); }
static void emit_sub_eax_imm32(NcBuf *b, uint32_t imm) { buf_push_u8(b, 0x2Du); push_u32_le(b, imm); }
static void emit_cmp_eax_imm32(NcBuf *b, uint32_t imm) { buf_push_u8(b, 0x3Du); push_u32_le(b, imm); }

/* Echte Ganzzahl-Multiplikation/-Division (v0.25, siehe
   NOVALANG_SPEC_v0.25.md) - vorher gab es NUR +/- Ketten fuer Integer
   (siehe emit_int_expr()-Kommentar unten). */
/* imul eax, [addr] (0F AF /r, ModRM mod=00,reg=eax=000,rm=101=disp32). */
static void emit_imul_eax_mem32(NcBuf *b, uint32_t addr) {
    buf_push_u8(b, 0x0Fu);
    buf_push_u8(b, 0xAFu);
    buf_push_u8(b, 0x05u);
    push_u32_le(b, addr);
}
/* imul eax, reg_field (0F AF /r, ModRM mod=11,reg=eax,rm=reg_field). */
static void emit_imul_eax_reg(NcBuf *b, uint8_t reg_field) {
    buf_push_u8(b, 0x0Fu);
    buf_push_u8(b, 0xAFu);
    buf_push_u8(b, (uint8_t)(0xC0u | reg_field));
}
/* imul eax, eax, imm32 (0x69 /r id, Drei-Operanden-Form - der einzige
   Weg, EAX mit einem IMMEDIATE zu multiplizieren, x86 kennt kein
   "imul eax, imm32" als Zwei-Operanden-Form). */
static void emit_imul_eax_imm32(NcBuf *b, uint32_t imm) {
    buf_push_u8(b, 0x69u);
    buf_push_u8(b, 0xC0u);
    push_u32_le(b, imm);
}
/* cdq - Vorzeichenerweiterung EAX -> EDX:EAX, PFLICHT vor jedem idiv
   (idiv dividiert IMMER EDX:EAX durch den Operanden, nie nur EAX). */
static void emit_cdq(NcBuf *b) { buf_push_u8(b, 0x99u); }
/* idiv [addr] (F7 /7, ModRM mod=00,reg=111,rm=101=disp32) - Quotient
   nach idiv in EAX, Rest in EDX. */
static void emit_idiv_mem32(NcBuf *b, uint32_t addr) {
    buf_push_u8(b, 0xF7u);
    buf_push_u8(b, 0x3Du);
    push_u32_le(b, addr);
}
/* idiv reg_field (F7 /7, ModRM mod=11,reg=111,rm=reg_field). */
static void emit_idiv_reg(NcBuf *b, uint8_t reg_field) {
    buf_push_u8(b, 0xF7u);
    buf_push_u8(b, (uint8_t)(0xF8u | reg_field));
}
/* mov eax, edx (0x89 /r, ModRM mod=11,reg=edx=010,rm=eax=000 -> 0xD0) -
   holt den idiv-Rest (EDX) nach EAX fuer "Mod" (der Akkumulator ist
   IMMER EAX, siehe emit_int_expr()). */
static void emit_mov_eax_from_edx(NcBuf *b) { buf_push_u8(b, 0x89u); buf_push_u8(b, 0xD0u); }

/* movzx <reg>, byte [addr] (v0.7, PeekByte) - Opcode 0F B6 /r, ModRM
   wie emit_mov_reg_from_mem32 (mod=00,reg=reg_field,rm=101,disp32).
   ANDERS als ein blosses "mov al,[addr]": movzx setzt die oberen 24
   Bit des Zielregisters explizit auf 0 - ein reiner 8-Bit-Load wuerde
   sie undefiniert lassen, was fuer einen Ausdruckswert (z.B. in einem
   Vergleich) unsicher waere. */
static void emit_movzx_reg_byte_mem(NcBuf *b, uint8_t reg_field, uint32_t addr) {
    buf_push_u8(b, 0x0Fu);
    buf_push_u8(b, 0xB6u);
    buf_push_u8(b, (uint8_t)((reg_field << 3) | 0x05u));
    push_u32_le(b, addr);
}

/* mov [addr], al (v0.7, PokeByte) - Opcode 0x88 /r, gleiches ModRM-
   Schema. Schreibt NUR das niedrigste Byte von EAX - der Aufrufer muss
   den vollen Wert vorher nach EAX geladen haben (ueblicher Weg ueber
   emit_mov_imm32/emit_eax_memop32), nur das Low-Byte zaehlt. */
static void emit_mov_mem_from_al(NcBuf *b, uint32_t addr) {
    buf_push_u8(b, 0x88u);
    buf_push_u8(b, 0x05u);
    push_u32_le(b, addr);
}

/* "mov [reg+disp32], al" (opcode 0x88) bzw. "mov [reg+disp32], eax"
   (opcode 0x89) - Basisregister+disp32-Adressierung (v0.12, siehe
   NOVALANG_SPEC_v0.12.md PokeInt/PokeByte mit Laufzeit-Offset-Variable).
   ModRM = mod=10 (disp32 folgt), reg=000 (Quelle AL/EAX ist durch den
   Opcode selbst festgelegt, nicht durch das reg-Feld), rm=reg_field
   (Basisregister). Reine Schreiboperation - der Aufrufer laedt den zu
   schreibenden Wert VORHER nach EAX und die Basisadresse+Offset-Summe
   wird hier erst zur Laufzeit gebildet (disp32 = Puffer-BASISADRESSE,
   reg_field haelt den bereits geladenen Laufzeit-Offset). */
static void emit_mem_base_disp32_from_reg(NcBuf *b, uint8_t opcode, uint8_t base_reg_field, uint32_t disp32) {
    buf_push_u8(b, opcode);
    buf_push_u8(b, (uint8_t)(0x80u | base_reg_field));
    push_u32_le(b, disp32);
}

/* "mov <reg>, [baseReg+disp32]" (Opcode 0x8B) bzw. "movzx <reg>, byte
   [baseReg+disp32]" (Opcode 0F B6) - das LESENDE Gegenstueck zu
   emit_mem_base_disp32_from_reg() oben (v0.15, siehe
   NOVALANG_SPEC_v0.15.md PeekInt/PeekByte mit Laufzeit-Offset-Variable).
   ModRM = mod=10 (disp32 folgt), reg=dest_reg_field (BELIEBIGES
   Zielregister - anders als die Schreib-Variante, die nur AL/EAX
   kennt, da das Quellregister dort implizit durch den Opcode
   festgelegt ist), rm=base_reg_field (haelt den bereits geladenen
   Laufzeit-Offset, ueblicherweise ECX). disp32 = Puffer-BASISADRESSE. */
static void emit_reg_from_mem_base_disp32(NcBuf *b, int is_byte, uint8_t dest_reg_field,
                                           uint8_t base_reg_field, uint32_t disp32) {
    if (is_byte) {
        buf_push_u8(b, 0x0Fu);
        buf_push_u8(b, 0xB6u);
    } else {
        buf_push_u8(b, 0x8Bu);
    }
    buf_push_u8(b, (uint8_t)(0x80u | (dest_reg_field << 3) | base_reg_field));
    push_u32_le(b, disp32);
}

#define JCC_JE  0x74u
#define JCC_JNE 0x75u
#define JCC_JL  0x7Cu
#define JCC_JGE 0x7Du
#define JCC_JLE 0x7Eu
#define JCC_JG  0x7Fu
#define JMP_SHORT 0xEBu

/* jmp/jcc rel32 mit Backpatching (v0.12-Aufwertung von rel8, siehe
   NOVALANG_SPEC_v0.12.md - der v0.3-Kommentar hier sagte bereits "eine
   spaetere Version koennte auf rel32 wechseln": ein tief verschachtelter
   If-Koerper mit mehreren Function-Aufrufen (v0.12s ProcessOneVkey)
   ueberschritt real den 8-Bit-Bereich, boot-verifiziert als Codegen-
   Fehler gefunden). emit_jump_placeholder() schreibt den Opcode + ein
   4-Byte-Platzhalter und liefert dessen Offset; patch_jump() berechnet
   NACH dem Erzeugen des Sprungziels das tatsaechliche Relativ-Offset
   und schreibt es ein. rel32 deckt jede realistische Programmgroesse
   ab, daher kein Bereichsfehler mehr moeglich (anders als zuvor bei
   rel8). Kodierung: Jcc rel32 = "0F" (Jcc_short_opcode+0x10) rel32 (der
   Short-Opcode-Bereich 0x70-0x7F mappt linear auf den passenden
   0F-praefigierten Long-Opcode 0x80-0x8F); JMP rel32 = "E9" rel32
   (einzelnes Opcode-Byte, kein 0F-Praefix - JMP_SHORT=0xEB wird hier
   als Sentinel fuer "es ist ein unbedingter Sprung" wiederverwendet). */
static uint32_t emit_jump_placeholder(NcBuf *b, uint8_t opcode) {
    if (opcode == JMP_SHORT) {
        buf_push_u8(b, 0xE9u);
    } else {
        buf_push_u8(b, 0x0Fu);
        buf_push_u8(b, (uint8_t)(opcode + 0x10u));
    }
    uint32_t patch_at = b->len;
    push_u32_le(b, 0u);
    return patch_at;
}
static int patch_jump(NcBuf *b, uint32_t patch_at) {
    int32_t rel = (int32_t)b->len - (int32_t)(patch_at + 4u);
    uint32_t rel_u = (uint32_t)rel;
    b->data[patch_at + 0] = (uint8_t)(rel_u & 0xFFu);
    b->data[patch_at + 1] = (uint8_t)((rel_u >> 8) & 0xFFu);
    b->data[patch_at + 2] = (uint8_t)((rel_u >> 16) & 0xFFu);
    b->data[patch_at + 3] = (uint8_t)((rel_u >> 24) & 0xFFu);
    return 0;
}

/* jmp/jcc rel32 zu einem BEREITS BEKANNTEN (typischerweise rueckwaerts
   liegenden) Ziel - fuer Schleifen (siehe emit_while()/die STMT_RETURN-
   YIELD-Schleife unten), wo das Ziel schon vor dem Sprung erzeugt wurde
   und daher kein Backpatching braucht. Gleiche rel32-Kodierung wie
   emit_jump_placeholder()/patch_jump(). */
static int emit_jmp_to(NcBuf *b, uint8_t opcode, uint32_t target_offset) {
    if (opcode == JMP_SHORT) {
        buf_push_u8(b, 0xE9u);
    } else {
        buf_push_u8(b, 0x0Fu);
        buf_push_u8(b, (uint8_t)(opcode + 0x10u));
    }
    uint32_t next_instr_offset = b->len + 4u;
    int32_t rel = (int32_t)target_offset - (int32_t)next_instr_offset;
    push_u32_le(b, (uint32_t)rel);
    return 0;
}

/* Invertierter Sprung: "wenn die Bedingung NICHT zutrifft, ueberspringe
   den Then-Koerper" - siehe emit_if() unten. */
static uint8_t inverse_jcc(NcCmpOp op) {
    switch (op) {
        case CMP_EQ: return JCC_JNE;
        case CMP_NE: return JCC_JE;
        case CMP_LT: return JCC_JGE;
        case CMP_GT: return JCC_JLE;
        case CMP_LE: return JCC_JG;
        default: return JCC_JL; /* CMP_GE */
    }
}

/* Von nc_codegen_x86() einmalig am Anfang gesetzt (siehe dortigen
   Kommentar "is_library") - static statt eines zusaetzlichen Parameters
   durch jede emit_*-Funktion, da nc_codegen_x86() nicht rekursiv/
   reentrant aufgerufen wird (ein novac-Prozess compiliert genau eine
   Datei). */
static uint32_t g_nc_data_vaddr = NC_DATA_VADDR;
static uint32_t g_nc_rodata_vaddr = NC_RODATA_VADDR;
static uint32_t g_nc_buffer_vaddr = NC_BUFFER_VADDR;

static uint32_t int_var_addr(uint32_t var_index) {
    return g_nc_data_vaddr + var_index * 4u;
}

/* Laufzeit-Double-Variablen (v0.22, siehe NOVALANG_SPEC_v0.22.md): 8-
   Byte-Slots DIREKT HINTER den 4-Byte-Integer-Slots in derselben DATA-
   Section, auf 8 Byte ausgerichtet (SSE2-mov/add/sub/mul/divsd verlangt
   keine Ausrichtung auf x86, aber sie vereinfacht die Adressrechnung und
   vermeidet Cache-Line-Splits). mod->int_var_count bestimmt dabei den
   Beginn der Double-Region - IDENTISCH zur Byteanzahl, die
   nc_codegen_x86() tatsaechlich fuer die Integer-Slots in die DATA-
   Section schreibt (siehe dort), daher immer konsistent. */
static uint32_t dbl_region_base(const NcModule *mod) {
    uint32_t int_bytes = mod->int_var_count * 4u;
    return g_nc_data_vaddr + ((int_bytes + 7u) & ~7u);
}
static uint32_t dbl_var_addr(const NcModule *mod, uint32_t var_index) {
    return dbl_region_base(mod) + var_index * 8u;
}

/* SSE2-Skalar-Double-Operationen (v0.22) - alle Formen "op xmm_reg,
   [addr]" mit absoluter 32-Bit-Adresse (ModRM mod=00,reg=xmm_reg,
   rm=101=disp32 - exakt wie emit_eax_memop32() fuer GP-Register, nur mit
   dem F2-0F-Praefix und dem jeweiligen SSE2-Opcode). */
#define SSE_MOVSD_LOAD  0x10u /* movsd xmm, [addr] */
#define SSE_MOVSD_STORE 0x11u /* movsd [addr], xmm */
#define SSE_ADDSD       0x58u
#define SSE_MULSD       0x59u
#define SSE_SUBSD       0x5Cu
#define SSE_DIVSD       0x5Eu
#define SSE_SQRTSD      0x51u /* v0.24, siehe NOVALANG_SPEC_v0.24.md - "Sqrt(DblExpr)"-Intrinsic */
#define XMM0 0u
#define XMM1 1u

static void emit_sse_op_mem(NcBuf *b, uint8_t op2, uint8_t xmm_reg, uint32_t addr) {
    buf_push_u8(b, 0xF2u);
    buf_push_u8(b, 0x0Fu);
    buf_push_u8(b, op2);
    buf_push_u8(b, (uint8_t)((xmm_reg << 3) | 0x05u));
    push_u32_le(b, addr);
}

/* "op xmm_dst, xmm_src" (Register-Register, v0.24) - ModRM mod=11,
   reg=xmm_dst, rm=xmm_src. Gebraucht fuer sqrtsd (IMMER Register-
   Register, es gibt keinen Speicheroperanden-Bedarf - das Ergebnis
   steht schon in einem Register) UND um ein Sqrt(...)-Zwischenergebnis
   (in XMM1 berechnet, siehe emit_dbl_expr()) mit dem laufenden XMM0-
   Akkumulator zu verknuepfen, ohne ueber eine DATA-Adresse umzuleiten. */
static void emit_sse_op_reg(NcBuf *b, uint8_t op2, uint8_t xmm_dst, uint8_t xmm_src) {
    buf_push_u8(b, 0xF2u);
    buf_push_u8(b, 0x0Fu);
    buf_push_u8(b, op2);
    buf_push_u8(b, (uint8_t)(0xC0u | (xmm_dst << 3) | xmm_src));
}

/* "movsd <xmm>, [baseReg+disp32]" (v0.27, siehe NOVALANG_SPEC_v0.27.md)
   - das SSE-Gegenstueck zu emit_reg_from_mem_base_disp32() (PeekInt/
   PeekByte mit Laufzeit-Offset-Variable), gebraucht fuer PeekDouble mit
   Laufzeit-Offset-Variable (benannter Puffer + Variable-Offset in
   ECX). ModRM mod=10 (disp32 folgt), reg=xmm_dst, rm=base_reg_field. */
static void emit_sse_from_mem_base_disp32(NcBuf *b, uint8_t xmm_dst, uint8_t base_reg_field, uint32_t disp32) {
    buf_push_u8(b, 0xF2u);
    buf_push_u8(b, 0x0Fu);
    buf_push_u8(b, 0x10u);
    buf_push_u8(b, (uint8_t)(0x80u | (xmm_dst << 3) | base_reg_field));
    push_u32_le(b, disp32);
}

/* "movsd [baseReg+disp32], <xmm>" (v0.27) - das schreibende Gegenstueck
   zu emit_sse_from_mem_base_disp32() oben, gebraucht fuer PokeDouble
   mit Laufzeit-Offset-Variable. */
static void emit_sse_op_mem_base_disp32_store(NcBuf *b, uint8_t xmm_src, uint8_t base_reg_field, uint32_t disp32) {
    buf_push_u8(b, 0xF2u);
    buf_push_u8(b, 0x0Fu);
    buf_push_u8(b, 0x11u);
    buf_push_u8(b, (uint8_t)(0x80u | (xmm_src << 3) | base_reg_field));
    push_u32_le(b, disp32);
}

/* cvtsi2sd xmm_dst, eax (v0.26, siehe NOVALANG_SPEC_v0.26.md) - F2 0F 2A
   /r, ModRM mod=11,reg=xmm_dst,rm=eax(000). Wandelt den per
   emit_int_expr() in EAX berechneten Ganzzahlwert in eine echte IEEE-
   754-Double um - die Umkehrung von cvttsd2si (ToInt(), siehe
   STMT_ASSIGN_INT_FROM_DBL). */
static void emit_cvtsi2sd_eax(NcBuf *b, uint8_t xmm_dst) {
    buf_push_u8(b, 0xF2u);
    buf_push_u8(b, 0x0Fu);
    buf_push_u8(b, 0x2Au);
    buf_push_u8(b, (uint8_t)(0xC0u | (xmm_dst << 3)));
}

/* Liefert die Adresse eines einzelnen NcDblArg (Double-Funktionsargument,
   v0.23, siehe NOVALANG_SPEC_v0.23.md/ast.h) - Variable ODER frischer
   RODATA-Literal-Pool-Eintrag, IDENTISCHE Logik wie der Literal-Zweig
   in emit_dbl_expr() (siehe dessen Kommentar), nur fuer GENAU EINEN
   Wert statt einer ganzen Kette. -1 bei RODATA-Ueberlauf. */
static int dbl_arg_addr(NcBuf *rodata, const NcModule *mod, const NcDblArg *a, uint32_t *out_addr) {
    if (a->is_var) {
        *out_addr = dbl_var_addr(mod, a->var_index);
        return 0;
    }
    uint32_t pad = (8u - (rodata->len % 8u)) % 8u;
    if ((uint64_t)rodata->len + pad + 8u > (uint64_t)NC_RODATA_MAX_SIZE) return -1;
    for (uint32_t i = 0; i < pad; ++i) buf_push_u8(rodata, 0u);
    *out_addr = g_nc_rodata_vaddr + rodata->len;
    uint8_t bytes[8];
    memcpy(bytes, &a->literal, 8u);
    buf_push_bytes(rodata, bytes, 8u);
    return 0;
}

/* Vorwaertsdeklaration (v0.26, siehe NOVALANG_SPEC_v0.26.md) - emit_dbl_
   expr() braucht emit_int_expr() fuer "ToDouble(IntExpr)", das aber erst
   WEITER UNTEN in dieser Datei definiert ist. */
static int emit_int_expr(NcBuf *code, NcBuf *rodata, NcIntTerm *expr);

/* Wertet expr nach XMM0 aus - echte Laufzeit-Gleitkomma-Arithmetik
   (v0.22), kein Constant Folding, analog zu emit_int_expr() oben. Jeder
   Literal-Term braucht eine ADRESSE (SSE2 kennt kein "movsd xmm,
   imm64") - landet dafuer 8-Byte-ausgerichtet im RODATA-Pool (derselbe
   Puffer wie String-Literale, nur mit rohen IEEE-754-Bytes statt Text;
   unschaedlich, RODATA ist reiner Byte-Speicher). Gibt -1 zurueck, wenn
   der RODATA-Pool (NC_RODATA_MAX_SIZE) dabei ueberlaufen wuerde - ein
   ehrlicher Codegen-Fehler statt stillschweigend falscher Adressen. */
static int emit_dbl_expr(NcBuf *code, NcBuf *rodata, const NcModule *mod, NcDblTerm *expr) {
    for (NcDblTerm *t = expr; t; t = t->next) {
        /* v0.26 (siehe NOVALANG_SPEC_v0.26.md): "ToDouble(IntExpr)" -
           ANDERS als jeder andere Term BRAUCHT dieser Fall KEINE
           DATA/RODATA-Adresse (der Wert kommt aus einer Ganzzahl-
           Berechnung in EAX, nicht aus dem Speicher) - deshalb VOR der
           allgemeinen Adressberechnung behandelt und per `continue`
           uebersprungen. */
        if (t->is_to_double) {
            if (emit_int_expr(code, rodata, t->to_double_expr) != 0) return -1;
            if (t == expr) {
                emit_cvtsi2sd_eax(code, XMM0);
            } else {
                emit_cvtsi2sd_eax(code, XMM1);
                uint8_t op2 = (t->op == '+') ? SSE_ADDSD : (t->op == '-') ? SSE_SUBSD :
                              (t->op == '*') ? SSE_MULSD : SSE_DIVSD;
                emit_sse_op_reg(code, op2, XMM0, XMM1);
            }
            continue;
        }
        /* v0.27 (siehe NOVALANG_SPEC_v0.27.md): "PeekDouble(buffer,
           byteOffset)" - parser.c garantiert bereits "nur als einziger
           Term", also ist t hier IMMER == expr (t->next ist NULL). */
        if (t->is_peek_double) {
            if (t->peek_dbl_offset_is_var) {
                emit_mov_reg_from_mem32(code, REG_ECX, int_var_addr(t->peek_dbl_offset_var_index));
                emit_sse_from_mem_base_disp32(code, XMM0, REG_ECX, t->peek_dbl_addr);
            } else {
                emit_sse_op_mem(code, SSE_MOVSD_LOAD, XMM0, t->peek_dbl_addr);
            }
            continue;
        }
        /* v0.27: "PeekDoubleAt(AddrExpr, OffsetExpr)" - generalisierte
           Speicherlese-Operation mit LAUFZEIT-berechneter Adresse
           (kein benannter Puffer). Offset ZUERST nach EAX, dann ueber
           den echten x86-Stack gerettet (siehe emit_push_reg()-
           Kommentar), damit die anschliessende Addr-Auswertung EAX/ECX
           frei benutzen darf, ohne den geretteten Offset zu
           gefaehrden. */
        if (t->is_peek_dbl_at) {
            if (emit_int_expr(code, rodata, t->peek_dbl_at_offset_expr) != 0) return -1;
            emit_push_reg(code, REG_EAX);
            if (emit_int_expr(code, rodata, t->peek_dbl_at_addr_expr) != 0) return -1;
            emit_pop_reg(code, REG_ECX);
            emit_add_eax_reg(code, REG_ECX);
            emit_mov_reg_reg(code, REG_EBX, REG_EAX);
            emit_reg_from_mem_base(code, 1, XMM0, REG_EBX);
            continue;
        }
        uint32_t addr;
        if (t->is_var) {
            addr = dbl_var_addr(mod, t->var_index);
        } else {
            uint32_t pad = (8u - (rodata->len % 8u)) % 8u;
            if ((uint64_t)rodata->len + pad + 8u > (uint64_t)NC_RODATA_MAX_SIZE) return -1;
            for (uint32_t i = 0; i < pad; ++i) buf_push_u8(rodata, 0u);
            addr = g_nc_rodata_vaddr + rodata->len;
            uint8_t bytes[8];
            memcpy(bytes, &t->literal, 8u);
            buf_push_bytes(rodata, bytes, 8u);
        }
        /* v0.24 (siehe NOVALANG_SPEC_v0.24.md): "Sqrt(...)"-Intrinsic -
           ECHTE Hardware-Instruktion (sqrtsd), kein Software-Fallback
           (IEEE-754-korrekt gerundet, exakt wie jede andere x86-FPU-
           Operation - analog zu +,-,*,/ seit v0.22, siehe dortigen
           Kommentar). Als ERSTER Term: direkt in XMM0 (das Ergebnis
           WIRD der Akkumulator). Als SPAETERER Term: in XMM1 berechnen
           (der laufende XMM0-Akkumulator darf nicht ueberschrieben
           werden), dann per Register-Register-Op mit XMM0 verknuepft -
           kein Umweg ueber eine DATA-Adresse noetig. */
        if (t->is_sqrt) {
            if (t == expr) {
                emit_sse_op_mem(code, SSE_MOVSD_LOAD, XMM0, addr);
                emit_sse_op_reg(code, SSE_SQRTSD, XMM0, XMM0);
            } else {
                emit_sse_op_mem(code, SSE_MOVSD_LOAD, XMM1, addr);
                emit_sse_op_reg(code, SSE_SQRTSD, XMM1, XMM1);
                uint8_t op2 = (t->op == '+') ? SSE_ADDSD : (t->op == '-') ? SSE_SUBSD :
                              (t->op == '*') ? SSE_MULSD : SSE_DIVSD;
                emit_sse_op_reg(code, op2, XMM0, XMM1);
            }
            continue;
        }
        if (t == expr) {
            emit_sse_op_mem(code, SSE_MOVSD_LOAD, XMM0, addr);
        } else {
            uint8_t op2 = (t->op == '+') ? SSE_ADDSD : (t->op == '-') ? SSE_SUBSD :
                          (t->op == '*') ? SSE_MULSD : SSE_DIVSD;
            emit_sse_op_mem(code, op2, XMM0, addr);
        }
    }
    return 0;
}

/* Wertet expr nach EAX aus - echte Laufzeit-Addition/Subtraktion, kein
   Constant Folding: jeder Term erzeugt tatsaechlich ausgefuehrten Code.
   is_peek (v0.5) liest von einer compile-time-bekannten Pufferadresse
   statt einer Variablenadresse - fuer EAX-Operationen identisch zu
   is_var (beide sind nur "lies/addiere/subtrahiere von [addr]"), daher
   hier einheitlich behandelt. */
static int emit_int_expr(NcBuf *code, NcBuf *rodata, NcIntTerm *expr) {
    /* v0.15: ein Peek mit Laufzeit-Offset-Variable ist (siehe parser.c
       parse_int_expr()) NUR als dieser allererste Term moeglich - die
       Reihenfolge ECX-Offset-Laden -> EAX-Ergebnis-Laden ist daher
       immer sicher (keine andere EAX/ECX-Nutzung lief vorher). */
    /* v0.27 (siehe NOVALANG_SPEC_v0.27.md): "PeekIntAt(AddrExpr,
       OffsetExpr)" - parser.c garantiert bereits "nur als einziger
       Term". Offset ZUERST nach EAX, dann ueber den echten x86-Stack
       gerettet (siehe emit_push_reg()-Kommentar), damit die
       anschliessende Addr-Auswertung EAX/ECX frei benutzen darf. */
    if (expr->is_peek_at) {
        if (emit_int_expr(code, rodata, expr->peek_at_offset_expr) != 0) return -1;
        emit_push_reg(code, REG_EAX);
        if (emit_int_expr(code, rodata, expr->peek_at_addr_expr) != 0) return -1;
        emit_pop_reg(code, REG_ECX);
        emit_add_eax_reg(code, REG_ECX);
        emit_mov_reg_reg(code, REG_EBX, REG_EAX);
        emit_reg_from_mem_base(code, 0, REG_EAX, REG_EBX);
    }
    else if (expr->is_peek && expr->peek_offset_is_var) {
        emit_mov_reg_from_mem32(code, REG_ECX, int_var_addr(expr->peek_offset_var_index));
        emit_reg_from_mem_base_disp32(code, expr->peek_width == 1, REG_EAX, REG_ECX, expr->peek_addr);
    }
    else if (expr->is_peek && expr->peek_width == 1) emit_movzx_reg_byte_mem(code, REG_EAX, expr->peek_addr);
    else if (expr->is_peek) emit_eax_memop32(code, OP_MOV_EAX_FROM_MEM, expr->peek_addr);
    else if (!expr->is_var) emit_mov_imm32(code, REG_EAX, (uint32_t)expr->literal);
    else emit_eax_memop32(code, OP_MOV_EAX_FROM_MEM, int_var_addr(expr->var_index));

    for (NcIntTerm *t = expr->next; t; t = t->next) {
        if (t->is_peek && t->peek_width == 1) {
            /* Kein einzelner "op r32, zx byte [mem]"-Opcode auf x86 -
               erst per ECX-Scratch zero-extend laden, dann Register-
               Register verknuepfen. */
            emit_movzx_reg_byte_mem(code, REG_ECX, t->peek_addr);
            if (t->op == '+') emit_add_eax_reg(code, REG_ECX);
            else if (t->op == '-') emit_sub_eax_reg(code, REG_ECX);
            else if (t->op == '*') emit_imul_eax_reg(code, REG_ECX);
            else { /* '/' oder '%' (v0.25, siehe NOVALANG_SPEC_v0.25.md) */
                emit_cdq(code);
                emit_idiv_reg(code, REG_ECX);
                if (t->op == '%') emit_mov_eax_from_edx(code);
            }
            continue;
        }
        if (t->op == '+' || t->op == '-') {
            uint32_t addr = t->is_peek ? t->peek_addr : int_var_addr(t->var_index);
            if (t->op == '+') {
                if (t->is_peek || t->is_var) emit_eax_memop32(code, OP_ADD_EAX_MEM, addr);
                else emit_add_eax_imm32(code, (uint32_t)t->literal);
            } else {
                if (t->is_peek || t->is_var) emit_eax_memop32(code, OP_SUB_EAX_MEM, addr);
                else emit_sub_eax_imm32(code, (uint32_t)t->literal);
            }
            continue;
        }
        /* '*'/'/'/'%' (v0.25, siehe NOVALANG_SPEC_v0.25.md) - vorher gab
           es fuer Integer NUR +/- Ketten. Ein Literal-Operand braucht
           fuer '*' KEINE Adresse (imul eax,eax,imm32 - Drei-Operanden-
           Form), fuer idiv (kein "idiv imm32" auf x86) dagegen SCHON -
           landet dafuer im RODATA-Pool, analog zum Double-Literal-Pool
           seit v0.22 (emit_dbl_expr()), nur mit rohen 4-Byte-Werten
           statt 8-Byte-IEEE-754. */
        if (t->op == '*' && !t->is_peek && !t->is_var) {
            emit_imul_eax_imm32(code, (uint32_t)t->literal);
            continue;
        }
        uint32_t addr;
        if (t->is_peek || t->is_var) {
            addr = t->is_peek ? t->peek_addr : int_var_addr(t->var_index);
        } else {
            addr = g_nc_rodata_vaddr + rodata->len;
            if ((uint64_t)rodata->len + 4u > (uint64_t)NC_RODATA_MAX_SIZE) return -1;
            push_u32_le(rodata, (uint32_t)t->literal);
        }
        if (t->op == '*') {
            emit_imul_eax_mem32(code, addr);
        } else { /* '/' oder '%' */
            emit_cdq(code);
            emit_idiv_mem32(code, addr);
            if (t->op == '%') emit_mov_eax_from_edx(code);
        }
    }
    return 0;
}

/* v0.9 (siehe NOVALANG_SPEC_v0.9.md): Aufruf-Kontext fuer mehrere
   Functions. func_offset[i]/func_offset_known[i] verfolgt den bereits
   bekannten Code-Offset jeder Function - Main (immer Index 0) ist per
   Konvention Offset 0 (siehe NEF-Link-entry_offset), jede weitere
   Function bekommt ihren Offset ERST, wenn ihre Emission tatsaechlich
   beginnt (siehe nc_codegen_x86()). Ein "call"-Vorwaertsverweis (die
   aufgerufene Function ist zum Zeitpunkt des "call" noch nicht emittiert
   - der haeufige Fall, da Main immer ALS ERSTES emittiert wird) wird als
   Patch vermerkt und NACH der Emission ALLER Functions aufgeloest (alle
   Offsets sind dann bekannt) - analog zum bestehenden If/While-rel8-
   Backpatching, nur mit rel32 (Functions koennen weiter als 127 Byte
   voneinander entfernt liegen). */
#define NC_MAX_CALL_PATCHES 64u
/* v0.21 (siehe NOVALANG_SPEC_v0.21.md): Catch-Backpatch-Ziele fuer
   "Throw" INNERHALB eines aktiven Try-Koerpers - siehe emit_try()/
   STMT_THROW in emit_stmt_list(). EINFACHE, NICHT verschachtelbare
   Version (vom Parser erzwungen, siehe parse_try()): GENAU EIN
   aktiver Try-Kontext zur gleichen Zeit, daher reicht ein einzelnes
   Flag + eine einzelne Patch-Liste statt eines Stacks. */
#define NC_MAX_CATCH_PATCHES 16u

typedef struct NcCodegenCtx {
    const NcModule *mod;
    uint32_t func_offset[16];
    int      func_offset_known[16];
    uint32_t patch_at[NC_MAX_CALL_PATCHES];
    uint32_t patch_func[NC_MAX_CALL_PATCHES];
    uint32_t patch_count;
    int      catch_active;
    uint32_t catch_patch_at[NC_MAX_CATCH_PATCHES];
    uint32_t catch_patch_count;
} NcCodegenCtx;

/* call rel32 (Opcode 0xE8 /rel32) - rel ist relativ zur Adresse DIREKT
   NACH der 5-Byte-Instruktion (x86-Konvention). Ist der Ziel-Offset
   schon bekannt, wird rel sofort berechnet; sonst wird ein Patch
   vermerkt (siehe NcCodegenCtx-Kommentar oben). 0 = Erfolg, -1 =
   Patch-Tabelle voll (ehrlicher Codegen-Fehler statt stillschweigend
   falscher Code). */
static int emit_call_rel32(NcBuf *code, NcCodegenCtx *ctx, uint32_t func_index) {
    buf_push_u8(code, 0xE8u);
    uint32_t patch_at = code->len;
    push_u32_le(code, 0u); /* Platzhalter */
    if (ctx->func_offset_known[func_index]) {
        int32_t rel = (int32_t)ctx->func_offset[func_index] - (int32_t)(patch_at + 4u);
        uint32_t rel_u = (uint32_t)rel;
        code->data[patch_at + 0] = (uint8_t)(rel_u & 0xFFu);
        code->data[patch_at + 1] = (uint8_t)((rel_u >> 8) & 0xFFu);
        code->data[patch_at + 2] = (uint8_t)((rel_u >> 16) & 0xFFu);
        code->data[patch_at + 3] = (uint8_t)((rel_u >> 24) & 0xFFu);
        return 0;
    }
    if (ctx->patch_count >= NC_MAX_CALL_PATCHES) return -1;
    ctx->patch_at[ctx->patch_count] = patch_at;
    ctx->patch_func[ctx->patch_count] = func_index;
    ctx->patch_count++;
    return 0;
}

static int emit_stmt_list(NcBuf *code, NcBuf *rodata, NcStmt *stmts, NcCodegenCtx *ctx);

/* Gemeinsame Bedingungsauswertung von If UND While (siehe ast.h-
   Kommentar zu den geteilten if_*-Feldern): mov eax,[lhs] / cmp eax,rhs.
   Liefert den Backpatch-Offset des INVERTIERTEN Sprungs ("wenn die
   Bedingung NICHT zutrifft, ueberspringe/verlasse") - der Aufrufer
   patcht ihn auf das passende Ziel (Then-Ende bzw. Schleifenende). */
static uint32_t emit_cond_inverse_jump(NcBuf *code, NcStmt *st) {
    emit_eax_memop32(code, OP_MOV_EAX_FROM_MEM, int_var_addr(st->if_lhs_var_index));
    if (st->if_rhs_is_var) emit_eax_memop32(code, OP_CMP_EAX_MEM, int_var_addr(st->if_rhs_var_index));
    else emit_cmp_eax_imm32(code, (uint32_t)st->if_rhs_literal);
    return emit_jump_placeholder(code, inverse_jcc(st->if_cmp_op));
}

static int emit_if(NcBuf *code, NcBuf *rodata, NcStmt *st, NcCodegenCtx *ctx) {
    uint32_t skip_then_patch = emit_cond_inverse_jump(code, st);
    if (emit_stmt_list(code, rodata, st->if_then_body, ctx) != 0) return -1;

    if (st->if_else_body) {
        uint32_t skip_else_patch = emit_jump_placeholder(code, JMP_SHORT);
        if (patch_jump(code, skip_then_patch) != 0) return -1; /* Then-Ende -> hierher bei FALSE */
        if (emit_stmt_list(code, rodata, st->if_else_body, ctx) != 0) return -1;
        if (patch_jump(code, skip_else_patch) != 0) return -1;
    } else {
        if (patch_jump(code, skip_then_patch) != 0) return -1;
    }
    return 0;
}

/* While lhs <op> rhs ... End While (v0.6, siehe NOVALANG_SPEC_v0.6.md):
   Bedingung pruefen, bei FALSE aus der Schleife springen (Backpatch,
   Ziel erst nach dem Koerper bekannt), Koerper erzeugen, unbedingt
   zurueck zur Bedingungspruefung springen (Ziel schon bekannt, siehe
   emit_jmp_to - KEIN Backpatching noetig), dann das Verlassen-Ziel
   patchen. */
static int emit_while(NcBuf *code, NcBuf *rodata, NcStmt *st, NcCodegenCtx *ctx) {
    uint32_t loop_start = code->len;
    uint32_t exit_patch = emit_cond_inverse_jump(code, st);
    if (emit_stmt_list(code, rodata, st->if_then_body, ctx) != 0) return -1;
    if (emit_jmp_to(code, JMP_SHORT, loop_start) != 0) return -1;
    if (patch_jump(code, exit_patch) != 0) return -1;
    return 0;
}

/* Try/Catch (v0.21, siehe NOVALANG_SPEC_v0.21.md): try_body wird MIT
   ctx->catch_active=1 emittiert - jedes "Throw" darin (siehe
   STMT_THROW in emit_stmt_list()) erzeugt statt der Print+YIELD-
   Endlosschleife NUR einen Backpatch-Sprung, dessen Ziel hier,
   NACHDEM try_body vollstaendig emittiert ist, auf den Beginn von
   catch_body gepatcht wird. Der NORMALE (nicht throwende) Pfad am Ende
   von try_body ueberspringt catch_body per eigenem Sprung. */
static int emit_try(NcBuf *code, NcBuf *rodata, NcStmt *st, NcCodegenCtx *ctx) {
    ctx->catch_active = 1;
    ctx->catch_patch_count = 0;
    if (emit_stmt_list(code, rodata, st->if_then_body, ctx) != 0) return -1;
    ctx->catch_active = 0;

    uint32_t skip_catch_patch = emit_jump_placeholder(code, JMP_SHORT);
    /* code->len ist JETZT, vor jeglichem catch_body-Code, exakt der
       Beginn von catch_body - patch_jump() berechnet das Sprungziel
       relativ zum AKTUELLEN code->len (siehe dessen Kommentar), daher
       muessen die catch_patch_at-Eintraege HIER, vor emit_stmt_list()
       fuer catch_body, gepatcht werden. */
    for (uint32_t i = 0; i < ctx->catch_patch_count; ++i) {
        if (patch_jump(code, ctx->catch_patch_at[i]) != 0) return -1;
    }
    ctx->catch_patch_count = 0;

    if (emit_stmt_list(code, rodata, st->if_else_body, ctx) != 0) return -1;
    if (patch_jump(code, skip_catch_patch) != 0) return -1;
    return 0;
}

static int emit_stmt_list(NcBuf *code, NcBuf *rodata, NcStmt *stmts, NcCodegenCtx *ctx) {
    for (NcStmt *st = stmts; st; st = st->next) {
        if (st->kind == STMT_WRITELINE) {
            uint32_t str_total_len = st->string_len + 2u; /* + "\r\n" */
            if (rodata->len + str_total_len > NC_RODATA_MAX_SIZE) return -1; /* siehe codegen_x86.h */
            uint32_t str_vaddr = g_nc_rodata_vaddr + rodata->len;
            buf_push_bytes(rodata, st->string_arg, st->string_len);
            buf_push_u8(rodata, '\r');
            buf_push_u8(rodata, '\n');

            emit_mov_imm32(code, REG_EDX, str_vaddr);
            emit_mov_imm32(code, REG_ESI, str_total_len);
            emit_mov_imm32(code, REG_EAX, NC_SYSCALL_SERVICE_CORE);
            emit_mov_imm32(code, REG_EBX, NC_SYSCALL_CORE_DEBUG_WRITE);
            emit_mov_imm32(code, REG_ECX, NC_SYSCALL_ABI_VERSION);
            emit_int80(code);
        } else if (st->kind == STMT_THROW) {
            /* "Throw New <Typname>(Msg)" (v0.19/v0.21, siehe NOVALANG_
               SPEC_v0.19.md/v0.21.md) - Nachricht IMMER ausgeben
               (IDENTISCH zu STMT_WRITELINE). Danach: INNERHALB eines
               aktiven Try (ctx->catch_active, siehe emit_try()) nur ein
               Backpatch-Sprung zum Catch-Koerper; AUSSERHALB ein
               PERMANENTES Anhalten (IDENTISCH zur STMT_RETURN-YIELD-
               Endlosschleife) - NovaOS kennt sonst kein Stack-
               Unwinding (siehe NOVALANG_SPEC_v0.1.md Abschnitt 3). */
            uint32_t str_total_len = st->string_len + 2u;
            if (rodata->len + str_total_len > NC_RODATA_MAX_SIZE) return -1;
            uint32_t str_vaddr = g_nc_rodata_vaddr + rodata->len;
            buf_push_bytes(rodata, st->string_arg, st->string_len);
            buf_push_u8(rodata, '\r');
            buf_push_u8(rodata, '\n');

            emit_mov_imm32(code, REG_EDX, str_vaddr);
            emit_mov_imm32(code, REG_ESI, str_total_len);
            emit_mov_imm32(code, REG_EAX, NC_SYSCALL_SERVICE_CORE);
            emit_mov_imm32(code, REG_EBX, NC_SYSCALL_CORE_DEBUG_WRITE);
            emit_mov_imm32(code, REG_ECX, NC_SYSCALL_ABI_VERSION);
            emit_int80(code);

            if (ctx->catch_active) {
                if (ctx->catch_patch_count >= NC_MAX_CATCH_PATCHES) return -1;
                ctx->catch_patch_at[ctx->catch_patch_count++] = emit_jump_placeholder(code, JMP_SHORT);
            } else {
                uint32_t loop_start = code->len;
                emit_mov_imm32(code, REG_EAX, NC_SYSCALL_SERVICE_CORE);
                emit_mov_imm32(code, REG_EBX, NC_SYSCALL_CORE_YIELD);
                emit_mov_imm32(code, REG_ECX, NC_SYSCALL_ABI_VERSION);
                emit_int80(code);
                if (emit_jmp_to(code, JMP_SHORT, loop_start) != 0) return -1;
            }
        } else if (st->kind == STMT_TRY) {
            if (emit_try(code, rodata, st, ctx) != 0) return -1;
        } else if (st->kind == STMT_ASSIGN_INT) {
            if (emit_int_expr(code, rodata, st->assign_expr) != 0) return -1;
            emit_eax_memop32(code, OP_MOV_MEM_FROM_EAX, int_var_addr(st->assign_var_index));
        } else if (st->kind == STMT_ASSIGN_DBL) {
            /* "x = DblExpr" bzw. der Init-Code von "Dim x As Double =
               DblExpr" (v0.22, siehe NOVALANG_SPEC_v0.22.md) - echte
               SSE2-Laufzeit-Gleitkomma-Arithmetik nach XMM0, dann
               zurueckgeschrieben in den 8-Byte-Slot der Zielvariable. */
            if (emit_dbl_expr(code, rodata, ctx->mod, st->assign_dbl_expr) != 0) return -1;
            emit_sse_op_mem(code, SSE_MOVSD_STORE, XMM0, dbl_var_addr(ctx->mod, st->assign_dbl_var_index));
        } else if (st->kind == STMT_ASSIGN_INT_FROM_DBL) {
            /* "x = ToInt(DblExpr)" (v0.22, siehe NOVALANG_SPEC_v0.22.md) -
               cvttsd2si eax, xmm0 (Opcode F2 0F 2C /r, ModRM mod=11,
               reg=eax=000, rm=xmm0=000 -> 0xC0): Gleitkomma-nach-
               Ganzzahl-Konvertierung, Abschneiden Richtung Null (wie
               C-"(int)double"), KEIN Runden. */
            if (emit_dbl_expr(code, rodata, ctx->mod, st->assign_dbl_expr) != 0) return -1;
            buf_push_u8(code, 0xF2u);
            buf_push_u8(code, 0x0Fu);
            buf_push_u8(code, 0x2Cu);
            buf_push_u8(code, 0xC0u);
            emit_eax_memop32(code, OP_MOV_MEM_FROM_EAX, int_var_addr(st->assign_var_index));
        } else if (st->kind == STMT_ASSIGN_SYSCALL) {
            /* service/operation/arg1/arg2 -> EAX/EBX/ECX/EDX/ESI, int
               0x80, Ergebnis in EAX - siehe syscall.c syscall_dispatch().
               Jedes Argument wird DIREKT in sein Zielregister geladen
               (emit_mov_reg_from_mem32/emit_mov_imm32 nehmen beide ein
               beliebiges Zielregister) - kein Umweg ueber EAX, also
               keine Reihenfolge-/Ueberschreibungsgefahr zwischen den
               vier Argumenten. ECX (ABI-Version) ist IMMER fest
               NC_SYSCALL_ABI_VERSION, kein NovaLang-Operand. */
            NcSysArg *a = st->syscall_args; /* [0]=service [1]=operation [2]=arg1 [3]=arg2 */
            static const uint8_t arg_reg[4] = { REG_EAX, REG_EBX, REG_EDX, REG_ESI };
            for (int i = 0; i < 4; ++i) {
                /* v0.15: arg_reg ist nie ECX (nur EAX/EBX/EDX/ESI), ECX
                   bleibt also immer frei fuer den Laufzeit-Offset. */
                if (a[i].is_peek && a[i].peek_offset_is_var) {
                    emit_mov_reg_from_mem32(code, REG_ECX, int_var_addr(a[i].peek_offset_var_index));
                    emit_reg_from_mem_base_disp32(code, a[i].peek_width == 1, arg_reg[i], REG_ECX, a[i].peek_addr);
                }
                else if (a[i].is_peek && a[i].peek_width == 1) emit_movzx_reg_byte_mem(code, arg_reg[i], a[i].peek_addr);
                else if (a[i].is_peek) emit_mov_reg_from_mem32(code, arg_reg[i], a[i].peek_addr);
                else if (a[i].is_var) emit_mov_reg_from_mem32(code, arg_reg[i], int_var_addr(a[i].var_index));
                else emit_mov_imm32(code, arg_reg[i], (uint32_t)a[i].literal);
            }
            emit_mov_imm32(code, REG_ECX, NC_SYSCALL_ABI_VERSION);
            emit_int80(code);
            emit_eax_memop32(code, OP_MOV_MEM_FROM_EAX, int_var_addr(st->assign_var_index));
        } else if (st->kind == STMT_POKE) {
            /* PokeInt(buffer, byteOffset, value) bzw. PokeByte(...) -
               schreibt 4 bzw. 1 Byte. Der Wert wird immer erst
               vollstaendig nach EAX geladen (auch bei PokeByte - nur
               das anschliessende "mov [...],al" beschraenkt sich dann
               auf das niedrigste Byte).
               poke_offset_is_var==0 (v0.5/v0.7, unveraendert):
               poke_addr ist bereits die fertige absolute Compile-Zeit-
               Adresse.
               poke_offset_is_var==1 (v0.12, siehe NOVALANG_SPEC_v0.12.md):
               poke_addr ist nur die Puffer-BASISADRESSE - der Laufzeit-
               Offset wird NACH dem Wert-Load (das nur EAX anfasst) in
               ECX geladen, dann per Basisregister+disp32-Adressierung
               geschrieben ("mov [ecx+poke_addr], al/eax"). */
            NcSysArg *v = &st->poke_value;
            /* v0.15: der Wert-Load laeuft IMMER zuerst komplett durch
               (auch wenn er selbst transient ECX braucht) - das
               anschliessende Laden des SCHREIB-Offsets nach ECX (siehe
               unten) folgt erst danach, kein Konflikt. */
            if (v->is_peek && v->peek_offset_is_var) {
                emit_mov_reg_from_mem32(code, REG_ECX, int_var_addr(v->peek_offset_var_index));
                emit_reg_from_mem_base_disp32(code, v->peek_width == 1, REG_EAX, REG_ECX, v->peek_addr);
            }
            else if (v->is_peek && v->peek_width == 1) emit_movzx_reg_byte_mem(code, REG_EAX, v->peek_addr);
            else if (v->is_peek) emit_eax_memop32(code, OP_MOV_EAX_FROM_MEM, v->peek_addr);
            else if (v->is_var) emit_eax_memop32(code, OP_MOV_EAX_FROM_MEM, int_var_addr(v->var_index));
            else emit_mov_imm32(code, REG_EAX, (uint32_t)v->literal);
            if (st->poke_offset_is_var) {
                emit_mov_reg_from_mem32(code, REG_ECX, int_var_addr(st->poke_offset_var_index));
                if (st->poke_width == 1) emit_mem_base_disp32_from_reg(code, 0x88u, REG_ECX, st->poke_addr);
                else emit_mem_base_disp32_from_reg(code, 0x89u, REG_ECX, st->poke_addr);
            } else {
                if (st->poke_width == 1) emit_mov_mem_from_al(code, st->poke_addr);
                else emit_eax_memop32(code, OP_MOV_MEM_FROM_EAX, st->poke_addr);
            }
        } else if (st->kind == STMT_POKE_DOUBLE) {
            /* PokeDouble(buffer, byteOffset, DblExpr) (v0.27, siehe
               NOVALANG_SPEC_v0.27.md) - 8-Byte-Variante von STMT_POKE.
               Der Wert wird per emit_dbl_expr() komplett nach XMM0
               ausgewertet (kein EAX-Umweg wie bei STMT_POKE), DANACH
               erst der Schreib-Offset (falls Variable) nach ECX
               geladen - emit_dbl_expr() fasst ECX nirgends dauerhaft
               an (nur transient innerhalb is_to_double, dort bereits
               VOR dem naechsten Zugriff wieder verbraucht), daher kein
               Konflikt, exakt wie beim EAX-Wert-Load in STMT_POKE. */
            if (emit_dbl_expr(code, rodata, ctx->mod, st->poke_dbl_value) != 0) return -1;
            if (st->poke_dbl_offset_is_var) {
                emit_mov_reg_from_mem32(code, REG_ECX, int_var_addr(st->poke_dbl_offset_var_index));
                emit_sse_op_mem_base_disp32_store(code, XMM0, REG_ECX, st->poke_dbl_addr);
            } else {
                emit_sse_op_mem(code, SSE_MOVSD_STORE, XMM0, st->poke_dbl_addr);
            }
        } else if (st->kind == STMT_POKE_INT_AT || st->kind == STMT_POKE_DOUBLE_AT) {
            /* PokeIntAt(AddrExpr, OffsetExpr, ValueExpr) bzw.
               PokeDoubleAt(..., DblExpr) (v0.27) - generalisierte
               Speicherschreib-Operation mit LAUFZEIT-berechneter
               Adresse. Reihenfolge: Offset -> EAX -> Stack retten,
               Addr -> EAX, Offset zurueckholen+addieren, Summe nach
               EBX (fertige Zieladresse, bleibt dort stehen WAEHREND
               der Wert ausgewertet wird - emit_int_expr()/emit_dbl_
               expr() fassen EBX nirgends an), dann Wert -> EAX/XMM0,
               zuletzt "mov [ebx],eax" bzw. "movsd [ebx],xmm0". */
            if (emit_int_expr(code, rodata, st->poke_at_offset_expr) != 0) return -1;
            emit_push_reg(code, REG_EAX);
            if (emit_int_expr(code, rodata, st->poke_at_addr_expr) != 0) return -1;
            emit_pop_reg(code, REG_ECX);
            emit_add_eax_reg(code, REG_ECX);
            emit_mov_reg_reg(code, REG_EBX, REG_EAX);
            if (st->kind == STMT_POKE_DOUBLE_AT) {
                if (emit_dbl_expr(code, rodata, ctx->mod, st->poke_at_dbl_value) != 0) return -1;
                emit_mem_base_from_reg(code, 1, REG_EBX, XMM0);
            } else {
                if (emit_int_expr(code, rodata, st->poke_at_int_value) != 0) return -1;
                emit_mem_base_from_reg(code, 0, REG_EBX, REG_EAX);
            }
        } else if (st->kind == STMT_WRITEBUFFER) {
            /* Console.WriteBuffer(buffer, laenge) - gibt `laenge` Byte
               aus `buffer` 1:1 auf die serielle Konsole aus (SYSCALL_
               CORE_DEBUG_WRITE), OHNE automatisches "\r\n" (anders als
               WriteLine) - die Laenge ist haeufig eine Laufzeit-Groesse
               (Variable), nicht aus einem Compile-Zeit-Literal bekannt. */
            emit_mov_imm32(code, REG_EDX, st->writebuf_addr);
            NcSysArg *len = &st->writebuf_len;
            if (len->is_peek && len->peek_offset_is_var) {
                emit_mov_reg_from_mem32(code, REG_ECX, int_var_addr(len->peek_offset_var_index));
                emit_reg_from_mem_base_disp32(code, len->peek_width == 1, REG_ESI, REG_ECX, len->peek_addr);
            }
            else if (len->is_peek && len->peek_width == 1) emit_movzx_reg_byte_mem(code, REG_ESI, len->peek_addr);
            else if (len->is_peek) emit_mov_reg_from_mem32(code, REG_ESI, len->peek_addr);
            else if (len->is_var) emit_mov_reg_from_mem32(code, REG_ESI, int_var_addr(len->var_index));
            else emit_mov_imm32(code, REG_ESI, (uint32_t)len->literal);
            emit_mov_imm32(code, REG_EAX, NC_SYSCALL_SERVICE_CORE);
            emit_mov_imm32(code, REG_EBX, NC_SYSCALL_CORE_DEBUG_WRITE);
            emit_mov_imm32(code, REG_ECX, NC_SYSCALL_ABI_VERSION);
            emit_int80(code);
        } else if (st->kind == STMT_IF) {
            if (emit_if(code, rodata, st, ctx) != 0) return -1;
        } else if (st->kind == STMT_WHILE) {
            if (emit_while(code, rodata, st, ctx) != 0) return -1;
        } else if (st->kind == STMT_ASSIGN_CALL) {
            /* "x = FuncName(arg1, ...)" (v0.9, siehe NOVALANG_SPEC_v0.9.md):
               jedes Argument wird VOR dem "call" in den Parameter-Slot
               der aufgerufenen Function geschrieben (siehe ast.h/
               parser.c - Parameter sind ganz normale Integer- ODER (seit
               v0.23, siehe NOVALANG_SPEC_v0.23.md) Double-Variablen mit
               gemangeltem Namen). KEINE echte Stackframe - ein
               rekursiver/wiedereintretender Aufruf wuerde sich seine
               eigenen Parameter-Slots ueberschreiben (dokumentierte
               Grenze dieser Version). Nach dem "call" steht der
               Rueckgabewert in EAX (Integer, unveraendert) ODER XMM0
               (Double, v0.23, siehe STMT_FUNC_RETURN unten). */
            const NcFunction *callee = ctx->mod->functions[st->call_func_index];
            for (uint32_t i = 0; i < st->call_arg_count && i < callee->param_count; ++i) {
                if (st->call_arg_is_double[i]) {
                    uint32_t src_addr;
                    if (dbl_arg_addr(rodata, ctx->mod, &st->call_dbl_args[i], &src_addr) != 0) return -1;
                    emit_sse_op_mem(code, SSE_MOVSD_LOAD, XMM0, src_addr);
                    emit_sse_op_mem(code, SSE_MOVSD_STORE, XMM0, dbl_var_addr(ctx->mod, callee->param_var_index[i]));
                    continue;
                }
                NcSysArg *a = &st->call_args[i];
                if (a->is_peek && a->peek_offset_is_var) {
                    emit_mov_reg_from_mem32(code, REG_ECX, int_var_addr(a->peek_offset_var_index));
                    emit_reg_from_mem_base_disp32(code, a->peek_width == 1, REG_EAX, REG_ECX, a->peek_addr);
                }
                else if (a->is_peek && a->peek_width == 1) emit_movzx_reg_byte_mem(code, REG_EAX, a->peek_addr);
                else if (a->is_peek) emit_eax_memop32(code, OP_MOV_EAX_FROM_MEM, a->peek_addr);
                else if (a->is_var) emit_eax_memop32(code, OP_MOV_EAX_FROM_MEM, int_var_addr(a->var_index));
                else emit_mov_imm32(code, REG_EAX, (uint32_t)a->literal);
                emit_eax_memop32(code, OP_MOV_MEM_FROM_EAX, int_var_addr(callee->param_var_index[i]));
            }
            if (emit_call_rel32(code, ctx, st->call_func_index) != 0) return -1;
            if (st->assign_is_double) {
                emit_sse_op_mem(code, SSE_MOVSD_STORE, XMM0, dbl_var_addr(ctx->mod, st->assign_var_index));
            } else {
                emit_eax_memop32(code, OP_MOV_MEM_FROM_EAX, int_var_addr(st->assign_var_index));
            }
        } else if (st->kind == STMT_FUNC_RETURN) {
            /* Echter Funktionsrueckgabewert (v0.9, Double seit v0.23) -
               ANDERS als Mains STMT_RETURN (siehe unten): beliebiger
               IntExpr nach EAX ODER (return_is_double) DblExpr nach
               XMM0, dann ein echtes "ret" statt der YIELD-Endlosschleife. */
            if (st->return_is_double) {
                if (emit_dbl_expr(code, rodata, ctx->mod, st->return_dexpr) != 0) return -1;
            } else {
                if (emit_int_expr(code, rodata, st->return_expr) != 0) return -1;
            }
            buf_push_u8(code, 0xC3u); /* ret */
        } else { /* STMT_RETURN */
            /* Der Rueckgabewert selbst (st->int_arg) wird bewusst NICHT
               kodiert - siehe NOVALANG_SPEC_v0.1.md Abschnitt 3 (kein
               Prozess-Exitcode-Mechanismus in NovaOS, SYSCALL_CORE_EXIT
               ist ein Einweg-Mechanismus fuer genau einen bestimmten
               Ring-3-Demoprozess). Return geht wie "Hello Nova" in eine
               dauerhafte SYSCALL_CORE_YIELD-Schleife. */
            uint32_t loop_start = code->len;
            emit_mov_imm32(code, REG_EAX, NC_SYSCALL_SERVICE_CORE);
            emit_mov_imm32(code, REG_EBX, NC_SYSCALL_CORE_YIELD);
            emit_mov_imm32(code, REG_ECX, NC_SYSCALL_ABI_VERSION);
            emit_int80(code);
            if (emit_jmp_to(code, JMP_SHORT, loop_start) != 0) return -1; /* rel32, siehe emit_jmp_to()-Kommentar */
        }
    }
    return 0;
}

int nc_codegen_x86(const NcModule *mod, int is_library,
                    uint8_t **out_code_buf, uint32_t *out_code_len,
                    uint8_t **out_rodata_buf, uint32_t *out_rodata_len,
                    uint8_t **out_data_buf, uint32_t *out_data_len,
                    uint8_t **out_buffer_buf, uint32_t *out_buffer_len,
                    uint32_t *out_func_offsets) {
    *out_code_buf = NULL; *out_code_len = 0;
    *out_rodata_buf = NULL; *out_rodata_len = 0;
    *out_data_buf = NULL; *out_data_len = 0;
    *out_buffer_buf = NULL; *out_buffer_len = 0;

    g_nc_data_vaddr = is_library ? NC_LIB_DATA_VADDR : NC_DATA_VADDR;
    g_nc_rodata_vaddr = is_library ? NC_LIB_RODATA_VADDR : NC_RODATA_VADDR;
    g_nc_buffer_vaddr = is_library ? NC_LIB_BUFFER_VADDR : NC_BUFFER_VADDR;

    if (mod->function_count == 0) return -1;

    NcBuf code, rodata, data, bufregion;
    buf_init(&code);
    buf_init(&rodata);
    buf_init(&data);
    buf_init(&bufregion);

    for (uint32_t i = 0; i < mod->int_var_count; ++i) {
        push_u32_le(&data, (uint32_t)mod->int_var_initial[i]);
    }

    /* v0.22 (siehe NOVALANG_SPEC_v0.22.md): Laufzeit-Double-Slots DIREKT
       HINTER den Integer-Slots, auf 8 Byte ausgerichtet (siehe
       dbl_region_base() oben - MUSS mit dieser Schreibreihenfolge/
       -ausrichtung konsistent bleiben). Der hier geschriebene Wert ist
       IMMER 0.0 (siehe ast.h dbl_var_initial-Kommentar/parse_dim()) -
       ein etwaiger echter Initialwert wird vom emittierten
       STMT_ASSIGN_DBL-Init-Code beim allerersten Ausfuehren ueberschrieben,
       nicht hier als statisches DATA-Literal. */
    while (data.len % 8u != 0u) buf_push_u8(&data, 0u);
    for (uint32_t i = 0; i < mod->dbl_var_count; ++i) {
        uint8_t bytes[8];
        memcpy(bytes, &mod->dbl_var_initial[i], 8u);
        buf_push_bytes(&data, bytes, 8u);
    }

    /* v0.9 (siehe NOVALANG_SPEC_v0.9.md): Main (immer functions[0]) wird
       IMMER ALS ERSTES emittiert - entry_offset=0 bei "nef link" bleibt
       dadurch trivial. Jede weitere Function bekommt ihren Code-Offset
       erst unmittelbar vor ihrer eigenen Emission; ein "call" auf eine
       noch nicht emittierte Function (der Normalfall fuer von Main
       aufgerufene Helfer-Functions) wird ueber NcCodegenCtx vorgemerkt
       und erst ganz am Ende aufgeloest (siehe emit_call_rel32()). */
    NcCodegenCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.mod = mod;
    ctx.func_offset[0] = 0u;
    ctx.func_offset_known[0] = 1;

    if (emit_stmt_list(&code, &rodata, mod->functions[0]->body, &ctx) != 0) {
        free(code.data); free(rodata.data); free(data.data); free(bufregion.data);
        return -1;
    }

    for (uint32_t i = 1; i < mod->function_count; ++i) {
        ctx.func_offset[i] = code.len;
        ctx.func_offset_known[i] = 1;
        if (emit_stmt_list(&code, &rodata, mod->functions[i]->body, &ctx) != 0) {
            free(code.data); free(rodata.data); free(data.data); free(bufregion.data);
            return -1;
        }
    }

    for (uint32_t i = 0; i < ctx.patch_count; ++i) {
        uint32_t patch_at = ctx.patch_at[i];
        uint32_t target_offset = ctx.func_offset[ctx.patch_func[i]];
        int32_t rel = (int32_t)target_offset - (int32_t)(patch_at + 4u);
        uint32_t rel_u = (uint32_t)rel;
        code.data[patch_at + 0] = (uint8_t)(rel_u & 0xFFu);
        code.data[patch_at + 1] = (uint8_t)((rel_u >> 8) & 0xFFu);
        code.data[patch_at + 2] = (uint8_t)((rel_u >> 16) & 0xFFu);
        code.data[patch_at + 3] = (uint8_t)((rel_u >> 24) & 0xFFu);
    }

    /* BUFFER-Section (v0.5, siehe codegen_x86.h) - EIGENE, SCHREIBBARE
       Section, getrennt von der read-only RODATA-Section (siehe dortigen
       Kommentar: ein frueherer Versuch legte Puffer faelschlich IN
       RODATA, was bei jedem Schreibzugriff - PokeInt() oder ein
       zurueckschreibender Syscall wie VFS_OP_LOOKUPs result_handle -
       einen echten Seitenfehler ausloeste, boot-verifiziert gefunden).
       Nur erzeugt, wenn tatsaechlich Puffer deklariert wurden. */
    if (mod->buf_count > 0u) {
        uint32_t buf_total = 0u;
        for (uint32_t i = 0; i < mod->buf_count; ++i) buf_total += mod->buf_size[i];
        for (uint32_t i = 0; i < buf_total; ++i) buf_push_u8(&bufregion, 0u);

        /* "PokeString(...)"-Patches (v0.5) anwenden - rein eine Daten-
           Initialisierung zur Compile-Zeit, siehe ast.h-Kommentar zu
           NcModule::patch_*. */
        for (uint32_t i = 0; i < mod->patch_count; ++i) {
            uint32_t rel = mod->patch_addr[i] - g_nc_buffer_vaddr;
            if ((uint64_t)rel + (uint64_t)mod->patch_len[i] > (uint64_t)bufregion.len) {
                free(code.data); free(rodata.data); free(data.data); free(bufregion.data);
                return -1; /* sollte durch die Parser-Pruefung nie vorkommen */
            }
            memcpy(bufregion.data + rel, mod->patch_bytes[i], mod->patch_len[i]);
        }
    }

    *out_code_buf = code.data; *out_code_len = code.len;
    *out_rodata_buf = rodata.data; *out_rodata_len = rodata.len;
    *out_data_buf = data.data; *out_data_len = data.len;
    *out_buffer_buf = bufregion.data; *out_buffer_len = bufregion.len;
    if (out_func_offsets != NULL) {
        for (uint32_t i = 0; i < mod->function_count; ++i) out_func_offsets[i] = ctx.func_offset[i];
    }
    return 0;
}
