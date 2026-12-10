; On-card control panel. Loaded at $9000 by the ROM bootstrap.
;
; CPU:     NMOS 6502
; Input:   JMP $9000 after the loader. $8F00-$8F05 holds the ZP it saved.
;          $07F8 = $Cn for this slot.
; Output:  CSW points at the screen (40-col) or at slot 3 if 80-col was on.
;          ZP $06-$0B restored. JMP $E003 (Applesoft warm start).
;          The stack is reset on entry; the stock ROM's COUT frame is dropped
;          because the three output paths leave different depths on it.
; Zero page used: $06/$07 port, $08/$09 string pointer, $0A/$0B menu list.
;          All three pairs are saved by the loader and restored on exit.
; Memory: $8F00-$8F18 scratch, $0200 line, $0300-$0380 command build, this image.
;          $8F13 is 1 when the line editor was cancelled with Esc.
;          $8F14 is the title-word length while a screen is drawn.
;          $8F15 is the discovery-line index while that list is drawn.
;          $8F16 is 1 when a "choice?" line was printed; $8F17/$8F18 keep
;          CH/CV so the cursor can return there after a footer.
; Verified: apple2/panel/sim_boot.py

COUT     = $FDED
HOME     = $FC58
KEYIN    = $FD1B
VTAB     = $FC22
GETLN1   = $FD6F
WARM     = $E003

; Branch to a label that may be more than 127 bytes away.
.macro jeq target
    bne :+
    jmp target
:
.endmacro

.macro jne target
    beq :+
    jmp target
:
.endmacro

.segment "CODE"

panel:
    ldx #$FF
    txs
    cld
    lda $C01F
    sta $8F12
    bit $C051
    bit $C054
    bit $C052
    bit $C00C
    lda #$F0
    sta $36
    lda #$FD
    sta $37
    lda #$1B
    sta $38
    lda #$FD
    sta $39
    lda #$FF
    sta $32

main_loop:
    jsr home
    lda #<s_screen
    ldy #>s_screen
    jsr ptr_ay
    jsr send_str
    jsr read_line
    lda $0200
    cmp #'.'
    bne @title
    lda $0201
    beq @key
@title:
    lda #$3F
    sta $32
    jsr print_0200
    lda #$FF
    sta $32
    jsr show_reply
@key:
    jsr KEYIN
    and #$7F
    cmp #'0'
    jeq exit
    cmp #'1'
    jeq net_menu
    cmp #'2'
    jeq prn_menu
    cmp #'3'
    jeq diag_menu
    cmp #'4'
    jne main_loop
    lda #<s_sample
    ldy #>s_sample
    jsr ptr_ay
    jsr send_str
    jsr show_result
    jmp main_loop

; --- network ---------------------------------------------------------------
net_menu:
    lda #<net_items
    sta $0A
    lda #>net_items
    sta $0B
    lda #<w_network
    ldy #>w_network
    jsr menu
    cmp #'0'
    bne @k
    jmp main_loop
@k:
    cmp #'1'
    jeq do_ssid
    cmp #'2'
    jeq do_pw
    cmp #'3'
    jeq do_dhcp
    cmp #'4'
    jeq do_static
    cmp #'5'
    jeq do_cc
    cmp #'6'
    jeq do_dns
    cmp #'7'
    jeq do_scan
    cmp #'8'
    jeq do_join
    jmp net_menu

do_ssid:
    lda #<w_ssid
    ldy #>w_ssid
    jsr prompt_screen
    lda #<ask_ssid
    ldy #>ask_ssid
    jsr ptr_ay
    jsr ask
    jeq net_menu
    cpx #33
    bcc @s
    ldx #32
    stx $8F10
@s:
    lda #<p_ssid
    ldy #>p_ssid
    jsr ptr_ay
    jsr send_prefixed
    jmp after_net

do_pw:
    lda #<w_password
    ldy #>w_password
    jsr prompt_screen
    lda #<ask_pw
    ldy #>ask_pw
    jsr ptr_ay
    jsr print_str
    ldx #0
@k:
    txa
    pha
    jsr KEYIN
    and #$7F
    cmp #$0D
    beq @done
    cmp #$1B
    beq @esc
    cmp #$08
    beq @bs
    tay
    pla
    tax
    tya
    cpx #63
    bcs @k
    sta $0200, x
    inx
    lda #'*'
    ora #$80
    jsr COUT
    jmp @k
@bs:
    pla
    tax
    cpx #0
    beq @k
    dex
    lda #$88
    jsr COUT
    lda #$A0
    jsr COUT
    lda #$88
    jsr COUT
    jmp @k
@esc:
    pla
    jmp net_menu
@done:
    pla
    tax
    cpx #0
    jeq net_menu
    stx $8F10
    lda #<p_pw
    ldy #>p_pw
    jsr ptr_ay
    jsr send_prefixed
    jmp after_net

do_dhcp:
    lda #<s_dhcp
    ldy #>s_dhcp
    jsr ptr_ay
    jsr send_str
    jmp after_net

do_static:
    lda #<w_static
    ldy #>w_static
    jsr prompt_screen
    lda #<ask_ip
    ldy #>ask_ip
    jsr ptr_ay
    jsr ask
    jeq net_menu
    jsr clip15
    lda #$00
    sta $08
    lda #$03
    sta $09
    jsr grab
    lda #<ask_gw
    ldy #>ask_gw
    jsr ptr_ay
    jsr ask
    jeq net_menu
    jsr clip15
    lda #$14
    sta $08
    lda #$03
    sta $09
    jsr grab
    lda #<ask_mask
    ldy #>ask_mask
    jsr ptr_ay
    jsr ask
    jeq net_menu
    jsr clip15
    lda #$28
    sta $08
    lda #$03
    sta $09
    jsr grab
    jsr build_static
    lda #$40
    sta $08
    lda #$03
    sta $09
    jsr send_str
    jmp after_net

do_cc:
    lda #<w_country
    ldy #>w_country
    jsr prompt_screen
    lda #<ask_cc
    ldy #>ask_cc
    jsr ptr_ay
    jsr ask
    jeq net_menu
    cpx #2
    jne net_menu
    lda #<p_cc
    ldy #>p_cc
    jsr ptr_ay
    jsr send_prefixed
    jmp after_net

do_dns:
    lda #<w_dns
    ldy #>w_dns
    jsr prompt_screen
    lda #<ask_dns
    ldy #>ask_dns
    jsr ptr_ay
    jsr ask
    lda $8F13
    jne net_menu
    lda $8F10
    bne @set
    lda #<s_dnsclear
    ldy #>s_dnsclear
    jsr ptr_ay
    jsr send_str
    jmp after_net
@set:
    lda #<p_dns
    ldy #>p_dns
    jsr ptr_ay
    jsr send_prefixed
    jmp after_net

do_scan:
    lda #<s_scan
    ldy #>s_scan
    jsr ptr_ay
    jsr send_str
    jmp after_net

do_join:
    lda #<w_join
    ldy #>w_join
    jsr prompt_screen
    lda #<ask_join
    ldy #>ask_join
    jsr ptr_ay
    jsr ask
    jeq net_menu
    lda #<p_join
    ldy #>p_join
    jsr ptr_ay
    jsr send_prefixed
    jmp after_net

after_net:
    jsr show_result
    jmp net_menu

; --- printer ---------------------------------------------------------------
prn_menu:
    lda #<prn_items
    sta $0A
    lda #>prn_items
    sta $0B
    lda #<w_printer
    ldy #>w_printer
    jsr menu
    cmp #'0'
    bne @k
    jmp main_loop
@k:
    cmp #'1'
    jeq do_disc
    cmp #'2'
    jeq do_find
    cmp #'3'
    jeq do_dpi
    cmp #'4'
    jeq color_menu
    cmp #'5'
    jeq page_menu
    jmp prn_menu

color_menu:
    lda #<color_items
    sta $0A
    lda #>color_items
    sta $0B
    lda #<w_color
    ldy #>w_color
    jsr menu
    cmp #'0'
    jeq prn_menu
    cmp #'1'
    jeq do_color
    cmp #'2'
    jeq do_mono
    jmp color_menu

page_menu:
    lda #<page_items
    sta $0A
    lda #>page_items
    sta $0B
    lda #<w_page
    ldy #>w_page
    jsr menu
    cmp #'0'
    jeq prn_menu
    cmp #'1'
    jeq do_letter
    cmp #'2'
    jeq do_a4
    jmp page_menu

; Browse first, with a status line. The reply is a menu: the lines the
; card sent, then 0 Back, a rule, and choice?. 1-9 send that printer.
do_disc:
    lda #<w_printer
    ldy #>w_printer
    jsr frame
    lda #<m_busy
    ldy #>m_busy
    jsr ptr_ay
    jsr print_line
    lda #<s_disc
    ldy #>s_disc
    jsr ptr_ay
    jsr send_str
    jsr collect_disc
@show:
    lda #<w_printer
    ldy #>w_printer
    jsr frame
    jsr print_disc
    lda #<m_back
    ldy #>m_back
    jsr ptr_ay
    jsr print_line
    lda #<m_rule
    ldy #>m_rule
    jsr ptr_ay
    jsr print_line
    lda #<m_choice
    ldy #>m_choice
    jsr ptr_ay
    jsr print_str
    jsr KEYIN
    and #$7F
    cmp #'0'
    jeq prn_menu
    cmp #'1'
    bcc @show
    cmp #':'
    bcs @show
    sta $0200
    lda #1
    sta $8F10
    lda #<p_disc
    ldy #>p_disc
    jsr ptr_ay
    jsr send_prefixed
    jmp after_prn

do_find:
    lda #<w_find
    ldy #>w_find
    jsr prompt_screen
    lda #<ask_find
    ldy #>ask_find
    jsr ptr_ay
    jsr ask
    jeq prn_menu
    lda #<p_find
    ldy #>p_find
    jsr ptr_ay
    jsr send_prefixed
    jmp after_prn

do_dpi:
    lda #<w_dpi
    ldy #>w_dpi
    jsr prompt_screen
    lda #<ask_dpi
    ldy #>ask_dpi
    jsr ptr_ay
    jsr ask
    jeq prn_menu
    lda #<p_dpi
    ldy #>p_dpi
    jsr ptr_ay
    jsr send_prefixed
    jmp after_prn

do_color:
    lda #<s_color
    ldy #>s_color
    jsr ptr_ay
    jsr send_str
    jmp after_prn

do_mono:
    lda #<s_mono
    ldy #>s_mono
    jsr ptr_ay
    jsr send_str
    jmp after_prn

do_letter:
    lda #<s_letter
    ldy #>s_letter
    jsr ptr_ay
    jsr send_str
    jmp after_prn

do_a4:
    lda #<s_a4
    ldy #>s_a4
    jsr ptr_ay
    jsr send_str
    jmp after_prn

after_prn:
    jsr show_result
    jmp prn_menu

; --- diagnostics -----------------------------------------------------------
diag_menu:
    lda #<diag_items
    sta $0A
    lda #>diag_items
    sta $0B
    lda #<w_diag
    ldy #>w_diag
    jsr menu
    cmp #'0'
    bne @k
    jmp main_loop
@k:
    cmp #'1'
    jeq do_tron
    cmp #'2'
    jeq do_troff
    cmp #'3'
    jeq do_pages
    jmp diag_menu

do_tron:
    lda #<s_tron
    ldy #>s_tron
    jsr ptr_ay
    jsr send_str
    jmp after_diag

do_troff:
    lda #<s_troff
    ldy #>s_troff
    jsr ptr_ay
    jsr send_str
    jmp after_diag

after_diag:
    jsr show_result
    jmp diag_menu

do_pages:
    lda #1
    sta $8F11
@page:
    jsr home
    jsr send_diag
    jsr show_reply
    jsr KEYIN
    and #$7F
    cmp #'0'
    jeq diag_menu
    cmp #'B'
    jeq diag_menu
    cmp #'b'
    jeq diag_menu
    cmp #'P'
    jeq @prn
    cmp #'p'
    jeq @prn
    cmp #'S'
    jeq @snd
    cmp #'s'
    jeq @snd
    cmp #' '
    beq @next
    cmp #$0D
    bne @page
@next:
    inc $8F11
    lda $8F11
    cmp #100
    bcc @page
    lda #99
    sta $8F11
    jmp @page
@prn:
    lda #<s_dprint
    ldy #>s_dprint
    jsr ptr_ay
    jsr send_str
    jmp @hold
@snd:
    lda #<w_email
    ldy #>w_email
    jsr prompt_screen
    lda #<ask_mail
    ldy #>ask_mail
    jsr ptr_ay
    jsr ask
    lda $8F13
    jne @page
    lda $8F10
    jeq @saved
    lda #<p_send
    ldy #>p_send
    jsr ptr_ay
    jsr send_prefixed
    jmp @hold
@saved:
    lda #<s_send
    ldy #>s_send
    jsr ptr_ay
    jsr send_str
@hold:
    jsr show_result
    jmp @page

send_diag:
    ldy #0
@c:
    lda dpre, y
    beq @n
    sta $0330, y
    iny
    jmp @c
@n:
    lda $8F11
    ldx #0
@tens:
    cmp #10
    bcc @put
    sec
    sbc #10
    inx
    jmp @tens
@put:
    cpx #0
    beq @one
    pha
    txa
    ora #$30
    sta $0330, y
    iny
    pla
@one:
    ora #$30
    sta $0330, y
    iny
    lda #0
    sta $0330, y
    lda #$30
    sta $08
    lda #$03
    sta $09
    jmp send_str

; --- exit ------------------------------------------------------------------
exit:
    bit $8F12
    bmi @wide
    lda #$F0
    sta $36
    lda #$FD
    sta $37
    lda #$1B
    sta $38
    lda #$FD
    sta $39
    bit $C00C
    jmp @bye
@wide:
    lda #$00
    sta $36
    lda #$C3
    sta $37
    lda #$05
    sta $38
    lda #$C3
    sta $39
    bit $C00D
@bye:
    lda #$FF
    sta $32
    lda #$42
    jsr putb
@ack:
    jsr getb
    cmp #$42
    bne @ack
    ldx #0
@zp:
    lda $8F00, x
    sta $06, x
    inx
    cpx #6
    bne @zp
    jmp WARM

; --- helpers ---------------------------------------------------------------
; HOME, then force a 40-column window. On a IIgs that was in 80 columns,
; HOME can leave WNDWDTH at 80 after this program has switched the
; display to 40. GETLN's clear-to-end then writes through the screen
; holes and the machine crashes on the way back to a menu.
home:
    jsr HOME
    lda #0
    sta $20
    sta $22
    sta $24
    sta $25
    lda #40
    sta $21
    lda #24
    sta $23
    rts

; Print the prompt at ($08) and read a line. X = $8F10 = length.
; Z set when the line is empty. Length capped at 63.
; Characters are stored with the high bit clear.
;
; This does not call the monitor GETLN. On this IIgs, Return in GETLN
; goes through CLREOL and the machine hits a BRK at $FDF4 (COUT1).
; KEYIN plus our own echo is the same path the menus already use.
; Clobbers A, X, Y. NMOS 6502.
ask:
    lda #0
    sta $8F13
    jsr print_str
    lda #40
    sta $21
    ldx #0
@k:
    txa
    pha
    jsr KEYIN
    and #$7F
    cmp #$0D
    beq @cr
    cmp #$1B
    beq @esc
    cmp #$08
    beq @bs
    cmp #$7F
    beq @bs
    tay
    pla
    tax
    tya
    cpx #63
    bcs @k
    sta $0200, x
    inx
    ora #$80
    jsr COUT
    jmp @k
@bs:
    pla
    tax
    cpx #0
    beq @k
    dex
    lda #$88
    jsr COUT
    lda #$A0
    jsr COUT
    lda #$88
    jsr COUT
    jmp @k
@esc:
    pla
    lda #1
    sta $8F13
    ldx #0
    beq @fin
@cr:
    pla
    tax
@fin:
    lda #0
    sta $0200, x
    stx $8F10
    cpx #0
    php
    lda #$8D
    jsr COUT
    plp
    rts

clip15:
    cpx #16
    bcc @ok
    ldx #15
    stx $8F10
@ok:
    rts

; Copy $8F10 bytes from $0200 to ($08) and NUL-terminate.
grab:
    ldy #0
@l:
    cpy $8F10
    beq @z
    lda $0200, y
    sta ($08), y
    iny
    jmp @l
@z:
    lda #0
    sta ($08), y
    rts

build_static:
    ldx #0
    lda #<lit_static
    ldy #>lit_static
    jsr ptr_ay
    jsr append
    lda #$00
    sta $08
    lda #$03
    sta $09
    jsr append
    lda #' '
    sta $0340, x
    inx
    lda #$14
    sta $08
    lda #$03
    sta $09
    jsr append
    lda #' '
    sta $0340, x
    inx
    lda #$28
    sta $08
    lda #$03
    sta $09
    jsr append
    lda #0
    sta $0340, x
    rts

; Append the string at ($08) to $0340,x. X advances. Y clobbered.
append:
    ldy #0
@l:
    lda ($08), y
    beq @d
    sta $0340, x
    inx
    iny
    jmp @l
@d:
    rts

ptr_ay:
    sta $08
    sty $09
    rts

print_str:
    ldy #0
@l:
    lda ($08), y
    beq @d
    ora #$80
    iny
    tax
    tya
    pha
    txa
    jsr COUT
    pla
    tay
    jmp @l
@d:
    rts

crout:
    lda #$8D
    jmp COUT

; Print ($08) and land on the next row. A full 40-column line has already
; wrapped, and a Return on the last row would scroll through the screen holes.
print_line:
    jsr print_str
    lda $25
    cmp #23
    bcs @stay
    lda $24
    beq @stay
    jmp crout
@stay:
    rts

; Length of ($08) in A. Y clobbered.
strlen_08:
    ldy #0
@l:
    lda ($08), y
    beq @d
    iny
    jmp @l
@d:
    tya
    rts

; Home, then "IW-PICO SETUP" with the word in A/Y flush right, then a rule.
; The right-hand word is at most 27 characters.
frame:
    pha
    tya
    pha
    jsr home
    lda #<t_brand
    ldy #>t_brand
    jsr ptr_ay
    jsr print_str
    pla
    sta $09
    pla
    sta $08
    jsr strlen_08
    sta $8F14
    lda #27
    sec
    sbc $8F14
    bcc @word
    beq @word
    tax
@sp:
    lda #$A0
    jsr COUT
    dex
    bne @sp
@word:
    jsr print_line
    lda #<m_rule
    ldy #>m_rule
    jsr ptr_ay
    jmp print_line

; ($0A) is a list of string addresses ending in a 0 word. A/Y is the
; right-hand title word. Returns the key in A, high bit clear.
menu:
    jsr frame
    ldy #0
@next:
    lda ($0A), y
    sta $08
    iny
    lda ($0A), y
    sta $09
    iny
    lda $08
    ora $09
    beq @foot
    tya
    pha
    jsr print_line
    pla
    tay
    jmp @next
@foot:
    lda #<m_rule
    ldy #>m_rule
    jsr ptr_ay
    jsr print_line
    lda #<m_choice
    ldy #>m_choice
    jsr ptr_ay
    jsr print_str
    jsr KEYIN
    and #$7F
    rts

; Title in A/Y, then the "esc back" legend on its own line.
prompt_screen:
    jsr frame
    lda #<m_esc
    ldy #>m_esc
    jsr ptr_ay
    jmp print_line

; A reply that is already waiting on the port, then "any key".
show_result:
    lda #<w_result
    ldy #>w_result
    jsr frame
    jsr show_reply
    lda #<m_rule
    ldy #>m_rule
    jsr ptr_ay
    jsr print_line
    lda #<m_any
    ldy #>m_any
    jsr ptr_ay
    jsr print_line
    jmp KEYIN

; Print $0200. A Return on the last row scrolls, and on this IIgs that
; scroll copies 80 columns through the screen holes and smashes the
; bottom of the page. A full 40-character line already wrapped inside
; COUT, so a second Return would scroll too.
print_0200:
    ldy #0
@l:
    lda $0200, y
    beq @end
    ora #$80
    iny
    tax
    tya
    pha
    txa
    jsr COUT
    pla
    tay
    jmp @l
@end:
    tya
    pha
    jsr note_choice
    pla
    tay
    lda $25
    cmp #23
    bcs @stay
    cpy #0
    bne @col
    jmp crout
@col:
    lda $24
    beq @stay
    jmp crout
@stay:
    rts

read_line:
    ldy #0
@l:
    tya
    pha
    jsr getb
    tax
    pla
    tay
    txa
    cmp #$0A
    beq @l
    cmp #$0D
    beq @z
    cpy #40
    bcs @l
    sta $0200, y
    iny
    jmp @l
@z:
    lda #0
    sta $0200, y
    rts

show_reply:
    lda #0
    sta $8F16
@l:
    jsr read_line
    lda $0200
    cmp #'.'
    bne @show
    lda $0201
    beq @d
@show:
    jsr print_0200
    jmp @l
@d:
    lda $8F16
    beq @out
    lda $8F18
    sta $25
    jsr VTAB
    lda $8F17
    sta $24
@out:
    rts

; Remember the cursor when this line is exactly "choice?". The home
; screen prints a footer after that prompt; VTAB brings the cursor back.
note_choice:
    ldy #0
@c:
    lda m_choice, y
    beq @end
    cmp $0200, y
    bne @no
    iny
    jmp @c
@end:
    lda $0200, y
    bne @no
    lda $24
    sta $8F17
    lda $25
    sta $8F18
    lda #1
    sta $8F16
@no:
    rts

; Read the discover reply into disc_text. A lone "." ends it. At most
; 16 lines are kept; the rest are discarded so the terminator is still read.
collect_disc:
    lda #0
    sta disc_count
@l:
    jsr read_line
    lda $0200
    cmp #'.'
    bne @keep
    lda $0201
    beq @d
@keep:
    lda disc_count
    cmp #16
    bcs @l
    jsr disc_ptr
    jsr copy_line
    inc disc_count
    jmp @l
@d:
    rts

; A = line index. ($08) = disc_text + index * 41. Clobbers A, X.
disc_ptr:
    pha
    lda #<disc_text
    sta $08
    lda #>disc_text
    sta $09
    pla
    beq @d
    tax
@m:
    lda $08
    clc
    adc #41
    sta $08
    lda $09
    adc #0
    sta $09
    dex
    bne @m
@d:
    rts

; Copy the NUL-terminated line at $0200 to ($08), at most 40 characters.
copy_line:
    ldy #0
@c:
    lda $0200, y
    sta ($08), y
    beq @d
    iny
    cpy #40
    bcc @c
    lda #0
    sta ($08), y
@d:
    rts

print_disc:
    lda #0
    sta $8F15
@p:
    lda $8F15
    cmp disc_count
    bcs @d
    jsr disc_ptr
    jsr print_line
    inc $8F15
    jmp @p
@d:
    rts

send_str:
    ldy #0
@l:
    lda ($08), y
    beq @cr
    iny
    jsr put_y
    jmp @l
@cr:
    lda #$0D
    jmp putb

; Prefix at ($08), then $8F10 bytes from $0200, then CR.
send_prefixed:
    ldy #0
@p:
    lda ($08), y
    beq @b
    iny
    jsr put_y
    jmp @p
@b:
    ldy #0
@c:
    cpy $8F10
    beq @cr
    lda $0200, y
    iny
    jsr put_y
    jmp @c
@cr:
    lda #$0D
    jmp putb

put_y:
    tax
    tya
    pha
    txa
    jsr putb
    pla
    tay
    rts

bind_port:
    lda $07F8
    and #$0F
    asl
    asl
    asl
    asl
    ora #$88
    sta $06
    lda #$C0
    sta $07
    rts

putb:
    pha
    jsr bind_port
@w:
    ldy #1
    lda ($06), y
    and #$10
    beq @w
    pla
    ldy #0
    sta ($06), y
    rts

getb:
    jsr bind_port
@w:
    ldy #1
    lda ($06), y
    and #$08
    beq @w
    ldy #0
    lda ($06), y
    rts

s_screen:   .asciiz "screen"
s_sample:   .asciiz "sample"
s_dhcp:     .asciiz "net dhcp"
s_dnsclear: .asciiz "net dns clear"
s_scan:     .asciiz "scan"
s_disc:     .asciiz "ipp discover"
s_color:    .asciiz "color color"
s_mono:     .asciiz "color mono"
s_letter:   .asciiz "page letter"
s_a4:       .asciiz "page a4"
s_tron:     .asciiz "trace on"
s_troff:    .asciiz "trace off"
p_ssid:     .asciiz "ssid "
p_pw:       .asciiz "password "
p_cc:       .asciiz "country "
p_dns:      .asciiz "net dns "
p_join:     .asciiz "join "
p_find:     .asciiz "ipp find "
p_dpi:      .asciiz "dpi "
p_disc:     .asciiz "ipp discover "
lit_static: .asciiz "net static "
dpre:       .asciiz "diag "
t_brand:    .asciiz "IW-PICO SETUP"
w_network:  .asciiz "network"
w_printer:  .asciiz "printer"
w_diag:     .asciiz "diagnostics"
w_ssid:     .asciiz "ssid"
w_password: .asciiz "password"
w_static:   .asciiz "static"
w_country:  .asciiz "country"
w_dns:      .asciiz "dns"
w_join:     .asciiz "join"
w_find:     .asciiz "find"
w_dpi:      .asciiz "dpi"
w_email:    .asciiz "email"
w_result:   .asciiz "result"
m_rule:     .asciiz "----------------------------------------"
m_esc:      .asciiz "esc back"
m_busy:     .asciiz "discovery in progress"
m_any:      .asciiz "any key"
n1:         .asciiz "1 SSID"
n2:         .asciiz "2 Password"
n3:         .asciiz "3 DHCP"
n4:         .asciiz "4 Static address"
n5:         .asciiz "5 Country"
n6:         .asciiz "6 DNS"
n7:         .asciiz "7 Scan"
n8:         .asciiz "8 Join"
p1:         .asciiz "1 Discover"
p2:         .asciiz "2 Find by IP"
p3:         .asciiz "3 DPI"
p4:         .asciiz "4 select color/mono"
p5:         .asciiz "5 select page size"
c1:         .asciiz "1 Color"
c2:         .asciiz "2 Mono"
g1:         .asciiz "1 Letter"
g2:         .asciiz "2 A4"
w_color:    .asciiz "color"
w_page:     .asciiz "page"
d1:         .asciiz "1 Trace on"
d2:         .asciiz "2 Trace off"
d3:         .asciiz "3 View printer diagnostics"
m_back:     .asciiz "0 Back"
m_choice:   .asciiz "choice?"
ask_ssid:   .asciiz "ssid? "
ask_pw:     .asciiz "password? "
ask_ip:     .asciiz "ip? "
ask_gw:     .asciiz "gateway? "
ask_mask:   .asciiz "mask? "
ask_cc:     .asciiz "country? "
ask_dns:    .asciiz "dns (empty=auto)? "
ask_join:   .asciiz "number? "
ask_find:   .asciiz "printer ip? "
ask_dpi:    .asciiz "dpi? "
ask_pick:   .asciiz "number? "
ask_mail:   .asciiz "email (return=saved)? "
net_items:
    .word n1, n2, n3, n4, n5, n6, n7, n8, m_back, 0
prn_items:
    .word p1, p2, p3, p4, p5, m_back, 0
color_items:
    .word c1, c2, m_back, 0
page_items:
    .word g1, g2, m_back, 0
diag_items:
    .word d1, d2, d3, m_back, 0
s_dprint:   .asciiz "diag print"
s_send:     .asciiz "report send"
p_send:     .asciiz "report send "
disc_count: .res 1
disc_text:  .res 16*41
