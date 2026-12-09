; On-card control panel. Loaded at $9000 by the ROM bootstrap.
;
; CPU:     NMOS 6502
; Input:   JMP $9000 after the loader. $8F00-$8F05 holds the ZP it saved.
;          $07F8 = $Cn for this slot.
; Output:  CSW points at the screen (40-col) or at slot 3 if 80-col was on.
;          ZP $06-$0B restored. JMP $E003 (Applesoft warm start).
;          The stack is reset on entry; the stock ROM's COUT frame is dropped
;          because the three output paths leave different depths on it.
; Zero page used: $06/$07 port, $08/$09 string pointer. Both saved by the loader.
; Memory: $8F00-$8F12 scratch, $0200 line, $0300-$0380 command build, this image.
; Verified: apple2/panel/sim_boot.py

COUT     = $FDED
HOME     = $FC58
KEYIN    = $FD1B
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
    jsr show_reply
    jsr KEYIN
    jmp main_loop

; --- network ---------------------------------------------------------------
net_menu:
    jsr home
    lda #<t_net
    ldy #>t_net
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<m_rule
    ldy #>m_rule
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<n1
    ldy #>n1
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<n2
    ldy #>n2
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<n3
    ldy #>n3
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<n4
    ldy #>n4
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<n5
    ldy #>n5
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<n6
    ldy #>n6
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<n7
    ldy #>n7
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<n8
    ldy #>n8
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<m_back
    ldy #>m_back
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<m_choice
    ldy #>m_choice
    jsr ptr_ay
    jsr print_str
    jsr KEYIN
    and #$7F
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
    lda #<ask_dns
    ldy #>ask_dns
    jsr ptr_ay
    jsr ask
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
    jsr show_reply
    jsr KEYIN
    jmp net_menu

; --- printer ---------------------------------------------------------------
prn_menu:
    jsr home
    lda #<t_prn
    ldy #>t_prn
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<p1
    ldy #>p1
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<p2
    ldy #>p2
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<p3
    ldy #>p3
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<p4
    ldy #>p4
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<p5
    ldy #>p5
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<p6
    ldy #>p6
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<p7
    ldy #>p7
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<m_back
    ldy #>m_back
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<m_choice
    ldy #>m_choice
    jsr ptr_ay
    jsr print_str
    jsr KEYIN
    and #$7F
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
    jeq do_color
    cmp #'5'
    jeq do_mono
    cmp #'6'
    jeq do_letter
    cmp #'7'
    jeq do_a4
    jmp prn_menu

do_disc:
    jsr home
    lda #<s_disc
    ldy #>s_disc
    jsr ptr_ay
    jsr send_str
    jsr show_reply
    lda #<ask_pick
    ldy #>ask_pick
    jsr ptr_ay
    jsr ask
    jeq prn_menu
    cpx #1
    bne @go
    lda $0200
    cmp #'0'
    jeq prn_menu
@go:
    lda #<p_disc
    ldy #>p_disc
    jsr ptr_ay
    jsr send_prefixed
    jmp after_prn

do_find:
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
    jsr show_reply
    jsr KEYIN
    jmp prn_menu

; --- diagnostics -----------------------------------------------------------
diag_menu:
    jsr home
    lda #<t_diag
    ldy #>t_diag
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<d1
    ldy #>d1
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<d2
    ldy #>d2
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<d3
    ldy #>d3
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<m_back
    ldy #>m_back
    jsr ptr_ay
    jsr print_str
    jsr crout
    lda #<m_choice
    ldy #>m_choice
    jsr ptr_ay
    jsr print_str
    jsr KEYIN
    and #$7F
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
    jsr show_reply
    jsr KEYIN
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
    lda #<ask_mail
    ldy #>ask_mail
    jsr ptr_ay
    jsr ask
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
    jsr home
    jsr show_reply
    jsr KEYIN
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
    lda $25
    cmp #23
    bcs @stay
    cpy #0
    beq crout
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
t_net:      .asciiz "NETWORK"
t_prn:      .asciiz "PRINTER"
t_diag:     .asciiz "DIAGNOSTICS"
m_rule:     .asciiz "----------------------------------------"
n1:         .asciiz "1 SSID"
n2:         .asciiz "2 password"
n3:         .asciiz "3 DHCP"
n4:         .asciiz "4 static ip"
n5:         .asciiz "5 country"
n6:         .asciiz "6 DNS"
n7:         .asciiz "7 scan"
n8:         .asciiz "8 join"
p1:         .asciiz "1 discover"
p2:         .asciiz "2 find by ip"
p3:         .asciiz "3 dpi"
p4:         .asciiz "4 color"
p5:         .asciiz "5 mono"
p6:         .asciiz "6 letter"
p7:         .asciiz "7 a4"
d1:         .asciiz "1 trace on"
d2:         .asciiz "2 trace off"
d3:         .asciiz "3 view printer diagnostics"
m_back:     .asciiz "0 back"
m_choice:   .asciiz "choice?"
ask_ssid:   .asciiz "ssid? "
ask_pw:     .asciiz "password? "
ask_ip:     .asciiz "ip? "
ask_gw:     .asciiz "gateway? "
ask_mask:   .asciiz "mask? "
ask_cc:     .asciiz "country? "
ask_dns:    .asciiz "dns (empty=auto)? "
ask_join:   .asciiz "network #? "
ask_find:   .asciiz "printer ip? "
ask_dpi:    .asciiz "dpi? "
ask_pick:   .asciiz "printer # (0=back)? "
ask_mail:   .asciiz "email (return=saved)? "
s_dprint:   .asciiz "diag print"
s_send:     .asciiz "report send"
p_send:     .asciiz "report send "
