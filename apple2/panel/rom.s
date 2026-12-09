; Bootstrap ROM for $C800-$C6FF. The slot page ($Cn00) stays the stock
; SSC image, so printing is unchanged. Offsets that the stock output
; path jumps to are jumps here; everything else is the loader.
;
; CPU:     NMOS 6502
; Input:   entered at $C800, $C805, $C89B, $C8B5, $C8BF, or $C8FC
;          $07F8 = $Cn for this slot (the stock prologue stored it)
; Output:  $8F00-$8F05 = previous $06-$0B
;          $06/$07 = ACIA data register ($C088 + slot*16)
;          bytes of the panel image at $9000, then JMP $9000
;          A, X, Y, flags clobbered. Stack: a few frames, not restored.
; Zero page used: $06-$0B (saved first)
; Verified: apple2/panel/sim_boot.py loads the linked image in py65.

PORT     = $06
LEN      = $08
DEST     = $0A

.segment "CODE"
base:
    jmp start
    .res $05 - (* - base), $EA
    jmp start
    .res $9B - (* - base), $EA
    jmp start
    .res $B5 - (* - base), $EA
    jmp start
    .res $BF - (* - base), $EA
    jmp start
    .res $FC - (* - base), $EA
    jmp start

start:
    cld
    ldx #0
@save:
    lda $06, x
    sta $8F00, x
    inx
    cpx #6
    bne @save

    lda $07F8
    and #$0F
    asl
    asl
    asl
    asl
    ora #$88
    sta PORT
    lda #$C0
    sta PORT+1

    ; 8-bit word so the image bytes survive the data-register mask.
    lda #0
    ldy #3
    sta (PORT), y

    lda #$A5
    jsr putb
@sync:
    jsr getb
    cmp #$5A
    bne @sync
    jsr getb
    sta LEN
    jsr getb
    sta LEN+1

    lda #0
    sta DEST
    lda #$90
    sta DEST+1
@copy:
    lda LEN
    ora LEN+1
    beq @go
    jsr getb
    ldy #0
    sta (DEST), y
    inc DEST
    bne @dec
    inc DEST+1
@dec:
    lda LEN
    bne @dlo
    dec LEN+1
@dlo:
    dec LEN
    jmp @copy
@go:
    jmp $9000

; A = byte. X preserved. Y clobbered.
putb:
    pha
@w:
    ldy #1
    lda (PORT), y
    and #$10
    beq @w
    pla
    ldy #0
    sta (PORT), y
    rts

; A = byte read. X preserved. Y clobbered.
getb:
@w:
    ldy #1
    lda (PORT), y
    and #$08
    beq @w
    ldy #0
    lda (PORT), y
    rts

    .res $0700 - (* - base), $00
