; Diagnostic ROM for the SNESAMP player (src/snesamp.c, src/snesamp.h).
;
; It plays the music in its folder, one track after the other, through the
; MSU-1 registers, and shows the numbers that the firmware puts into the ROM
; once a second. 64 KB HiROM: $C0:8000-FFFF is also at $00:8000-FFFF.

        .cpu "65816"
        .enc "ascii"
        .cdef " ~", 32
        .autsiz

; written by the firmware (src/snesamp.h)
TITLES          = $c00000       ; 64 bytes each
LIVE            = $c0df00
LIVE_SECONDS    = LIVE + 1
LIVE_BAR        = LIVE + 3
DIAG            = $c0df10
DIAG_STATE      = DIAG + 0
DIAG_TYPE       = DIAG + 1
DIAG_TRACK      = DIAG + 2
DIAG_RATE       = DIAG + 4
DIAG_KBPS       = DIAG + 6
DIAG_CPU        = DIAG + 8
DIAG_CPU_MAX    = DIAG + 9
DIAG_LEVEL      = DIAG + 10
DIAG_UNDERRUNS  = DIAG + 12
DIAG_SKIPPED    = DIAG + 14
DIAG_STACK      = DIAG + 16
DIAG_READ       = DIAG + 18
DIAG_PLAYED     = DIAG + 20
DIAG_ERRORS     = DIAG + 24
DIAG_DROPPED    = DIAG + 26
DIAG_MODEL      = DIAG + 28
COUNT           = $c0dff5

TRACK_TONE      = $ffff

; MSU-1 registers
MSU_STATUS      = $2000         ; 6: busy, 5: repeat, 4: playing, 3: error
MSU_ID          = $2002
MSU_TRACK       = $2004
MSU_VOLUME      = $2006
MSU_CONTROL     = $2007

; variables
frame           = $10           ; counts NMIs
dirty           = $12           ; the map is ready for the NMI
state           = $14           ; ST_*
track           = $16
seen            = $18           ; the track has been playing
paused          = $1a
repeat          = $1c
volume          = $1e
timer           = $20
pad             = $22
pad_new         = $24
num             = $26
digits          = $28           ; printed one already
ptr             = $2a           ; 24 bits

ST_IDLE         = 0
ST_WAIT         = 1
ST_PLAY         = 2
ST_ERROR        = 3

map             = $0400         ; copy of the BG1 map
MAP_VRAM        = $1000
MAP_SIZE        = 28 * 64

at      .function row, col
        .endf map + row * 64 + col * 2

; print the string at \1 to row \2, column \3
print   .macro
        ldy #\1
        ldx #map + \2 * 64 + \3 * 2
        jsr puts
        .endm

; print the 16 bit number at \1 to row \2, column \3
printnum .macro
        rep #$20
        lda \1
        sta num
        sep #$20
        ldx #map + \2 * 64 + \3 * 2
        jsr putnum
        .endm

*       = $0000
        .fill $8000, 0          ; titles

*       = $8000
reset   sei
        clc
        xce
        rep #$38
        ldx #$1fff
        txs
        lda #0
        tcd
        sep #$20
        pha
        plb
        lda #$8f
        sta $2100
        stz $4200
        stz $420b
        stz $420c
        ; clear the variables and the map
        ldx #$1ffd
-       stz 0,x
        dex
        bne -
        stz 0
        ; PPU: mode 0, BG1 only
        ldx #$2101
-       stz 0,x
        inx
        cpx #$210d
        bne -
        stz $210d
        stz $210d
        lda #$ff
        sta $210e
        sta $210e
        lda #$80
        sta $2115
        stz $211a
        ldx #$2123
-       stz 0,x
        inx
        cpx #$2130
        bne -
        lda #$30
        sta $2130
        stz $2131
        lda #$e0
        sta $2132
        stz $2133
        lda #(>MAP_VRAM) & $fc
        sta $2107
        stz $210b
        lda #1
        sta $212c
        stz $212d
        ; colors: blue background, white with an outline
        stz $2121
        ldx #0
-       lda palette,x
        sta $2122
        inx
        cpx #8
        bne -
        ; clear VRAM, then the font at character 32
        ldx #0
        stx $2116
        ldx #0
-       stz $2118
        stz $2119
        inx
        bpl -
        ldx #32 * 8
        stx $2116
        ldx #0
-       lda font,x
        sta $2118
        lda font + 1,x
        sta $2119
        inx
        inx
        cpx #font_end - font
        bne -

        jsr unmute
        jsr labels

        lda #$c0
        sta volume
        lda #$81
        sta $4200
        jsr vsync
        lda #$0f
        sta $2100

        ldx MSU_ID
        cpx #"S-"
        beq +
        #print txt_nocore, 24, 1
        lda #1
        sta dirty
-       jsr vsync
        bra -
+
        ; an empty folder still has the tone
        ldx #0
        lda COUNT
        bne +
        ldx #TRACK_TONE
+       stx track
        jsr request

main    jsr vsync
        jsr buttons
        jsr control
        jsr draw
        bra main

; ---- control ----

request ldx track
        stx MSU_TRACK           ; the high byte starts it
        lda #ST_WAIT
        sta state
        stz seen
        stz paused
        rts

play    lda volume
        sta MSU_VOLUME
        lda repeat
        asl
        ora #1
        sta MSU_CONTROL
        rts

control lda state
        cmp #ST_WAIT
        bne +
        bit MSU_STATUS
        bvs _done
        lda MSU_STATUS
        and #8
        bne _error
        jsr play
        lda #ST_PLAY
        sta state
        rts
_error  lda #ST_ERROR
        sta state
        lda #90
        sta timer
        rts
+       cmp #ST_PLAY
        bne +
        lda paused
        bne _done
        lda MSU_STATUS
        and #$10
        beq _stopped
        sta seen
_done   rts
_stopped lda seen
        beq _done
        bra next
+       cmp #ST_ERROR
        bne _done
        dec timer
        bne _done

next    ldx track
        inx
        beq _first              ; after the tone
        rep #$20
        lda COUNT
        and #$ff
        sta num
        sep #$20
        cpx num
        bcc +
_first  ldx #0
+       stx track
        jmp request

prev    ldx track
        bne +
        rep #$20
        lda COUNT
        and #$ff
        tax
        sep #$20
        cpx #0
        beq _none
+       dex
        cpx #TRACK_TONE - 1     ; from the tone to the first track
        bne +
        ldx #0
+       stx track
_none   jmp request

buttons lda $4212
        lsr
        bcs buttons
        rep #$20
        lda pad
        eor #$ffff
        and $4218
        sta pad_new
        lda $4218
        sta pad
        sep #$20
        lda pad_new
        bit #$10                ; R
        bne next
        bit #$20                ; L
        bne prev
        bit #$40                ; X
        beq +
        ldx #TRACK_TONE
        stx track
        jmp request
+       bit #$80                ; A
        beq +
        lda state
        cmp #ST_PLAY
        bne _done
        lda paused
        eor #1
        sta paused
        beq _play
        stz MSU_CONTROL
        rts
+       lda pad_new + 1
        bit #$40                ; Y
        beq +
        lda repeat
        eor #1
        sta repeat
        lda state
        cmp #ST_PLAY
        bne _done
        lda paused
        bne _done
_play   ; the firmware needs a moment to start again
        stz seen
        jmp play
+       bit #$08                ; up
        beq +
        lda volume
        clc
        adc #$10
        bcc _volume
        lda #$ff
        bra _volume
+       bit #$04                ; down
        beq _done
        lda volume
        sec
        sbc #$10
        bcs _volume
        lda #0
_volume sta volume
        sta MSU_VOLUME
_done   rts

; ---- display ----

labels  ldx #0
-       lda #' '
        sta map,x
        inx
        inx
        cpx #MAP_SIZE
        bne -
        ldx #0
_next   phx
        lda lines + 2,x
        ora lines + 3,x
        beq +
        ldy lines + 2,x
        rep #$20
        lda lines,x
        tax
        sep #$20
        jsr puts
        plx
        inx
        inx
        inx
        inx
        bra _next
+       plx
        rts

draw    ; model
        ldx #<>DIAG_MODEL
        stx ptr
        lda #`DIAG_MODEL
        sta ptr + 2
        ldx #at(1, 16)
        ldy #0
-       lda [ptr],y
        beq +
        sta 0,x
        inx
        inx
        iny
        cpy #15
        bne -
+
        ; track, state, type
        ldx track
        inx
        bne +
        #print txt_tone, 3, 7
        bra ++
+       phx                     ; the 5 places overlap, right to left
        lda COUNT
        sta num
        stz num + 1
        ldx #at(3, 10)
        jsr putnum
        plx
        stx num
        ldx #at(3, 7)
        jsr putnum
        lda #'/'
        sta at(3, 12)
+       lda DIAG_STATE
        ldx #map + 3 * 64 + 18 * 2
        ldy #txt_states
        jsr putlist
        lda DIAG_TYPE
        ldx #map + 3 * 64 + 27 * 2
        ldy #txt_types
        jsr putlist

        ; title
        ldx track
        cpx #TRACK_TONE
        bne +
        ldx #0
        lda #' '
-       sta at(4, 1),x
        inx
        inx
        cpx #60
        bne -
        bra _time
+       rep #$20
        lda track
        asl
        asl
        asl
        asl
        asl
        asl
        sta ptr
        sep #$20
        lda #`TITLES
        sta ptr + 2
        ldx #0
        ldy #0
-       lda [ptr],y
        bne +
        lda #' '                ; stay on the 0
        dey
+       cmp #' '
        bcs +
        lda #'?'
+       sta at(4, 1),x
        iny
        inx
        inx
        cpx #60
        bne -

_time   #printnum LIVE_SECONDS, 6, 14
        #printnum DIAG_RATE, 7, 14
        #printnum DIAG_KBPS, 8, 14
        lda DIAG_CPU
        sta num
        stz num + 1
        ldx #at(10, 14)
        jsr putnum
        lda DIAG_CPU_MAX
        sta num
        stz num + 1
        ldx #at(11, 14)
        jsr putnum
        #printnum DIAG_LEVEL, 12, 14
        #printnum DIAG_UNDERRUNS, 13, 14
        #printnum DIAG_DROPPED, 14, 14
        #printnum DIAG_SKIPPED, 15, 14
        #printnum DIAG_READ, 16, 14
        #printnum DIAG_ERRORS, 17, 14
        #printnum DIAG_STACK, 18, 14
        #printnum DIAG_PLAYED, 19, 14
        lda volume
        sta num
        stz num + 1
        ldx #at(20, 14)
        jsr putnum
        lda repeat
        ldx #at(20, 21)
        ldy #txt_repeat
        jsr putlist

        lda #1
        sta dirty
        rts

; string at Y (0 at the end) to the map at X
puts    lda 0,y
        beq +
        sta 0,x
        inx
        inx
        iny
        bra puts
+       rts

; entry A of the list of 8 character strings at Y
putlist rep #$20
        and #$ff
        asl
        asl
        asl
        sta num
        tya
        clc
        adc num
        tay
        sep #$20
        lda #8
        sta num
-       lda 0,y
        beq +
        sta 0,x
        inx
        inx
        iny
        dec num
        bne -
+       rts

; num with 5 places, right aligned
putnum  stz digits
        ldy #0
_digit  lda #'0'
        pha
        rep #$20
        lda num
-       sec
        sbc powers,y
        bcc +
        sta num
        sep #$20
        pla
        inc a
        pha
        rep #$20
        lda num
        bra -
+       sep #$20
        pla
        cmp #'0'
        bne +
        cpy #8                  ; the last one always shows
        beq +
        pha
        lda digits
        beq _blank
        pla
        bra _put
+       inc digits
        bra _put
_blank  pla
        lda #' '
_put    sta 0,x
        inx
        inx
        iny
        iny
        cpy #10
        bne _digit
        rts

; ---- NMI ----

vsync   lda frame
-       wai
        cmp frame
        beq -
        rts

nmi     rep #$30
        pha
        phx
        phy
        phb
        phd
        lda #0
        tcd
        sep #$20
        pha
        plb
        lda $4210
        lda dirty
        beq +
        stz dirty
        ldx #MAP_VRAM
        stx $2116
        ldx #$1801              ; words to $2118
        stx $4300
        ldx #map
        stx $4302
        stz $4304
        ldx #MAP_SIZE
        stx $4305
        lda #1
        sta $420b
+       inc frame
        rep #$30
        pld
        plb
        ply
        plx
        pla
irq     rti

; ---- sound ----

; The S-DSP starts muted, the cartridge's sound included. The SPC700's boot ROM
; can write to the DSP by itself: two bytes to $F2 (register) and $F3 (value).
        .as
        .xl
unmute  ldx #$bbaa
-       cpx $2140
        bne -
        lda #$cc
        ldy #0
_next   ldx #$00f2
        stx $2142
        xba
        lda #1
        sta $2141
        xba
        sta $2140
-       cmp $2140
        bne -
        ldx #0                  ; of the two bytes
_byte   lda dspregs,y
        iny
        sta $2141
        txa
        sta $2140
-       cmp $2140
        bne -
        inx
        cpx #2
        bne _byte
        ; the next block starts with the last number + 2, but not with 0
        lda #3
        cpy #dspregs_end - dspregs
        bne _next
        rts

; ---- data ----

dspregs .byte $5c, $ff          ; all voices off
        .byte $0c, 0, $1c, 0    ; main volume, of the DSP only
        .byte $2c, 0, $3c, 0    ; echo volume
        .byte $6c, $20          ; not muted, no echo writes
dspregs_end

palette .word $3000, $7fff, $1400, $56b5

powers  .word 10000, 1000, 100, 10, 1

lines   .word at(1, 1), txt_name
        .word at(3, 1), txt_track
        .word at(6, 1), txt_time
        .word at(7, 1), txt_rate
        .word at(8, 1), txt_kbps
        .word at(10, 1), txt_cpu
        .word at(11, 1), txt_cpumax
        .word at(12, 1), txt_level
        .word at(13, 1), txt_dry
        .word at(14, 1), txt_dropped
        .word at(15, 1), txt_skipped
        .word at(16, 1), txt_read
        .word at(17, 1), txt_errors
        .word at(18, 1), txt_stack
        .word at(19, 1), txt_played
        .word at(20, 1), txt_volume
        .word at(24, 1), txt_help1
        .word at(25, 1), txt_help2
        .word at(26, 1), txt_help3
        .word 0, 0

txt_name        .null "SNESAMP test"
txt_track       .null "Track"
txt_time        .null "Time                s"
txt_rate        .null "Sample rate         Hz"
txt_kbps        .null "Bit rate            kbps"
txt_cpu         .null "CPU                 %"
txt_cpumax      .null "CPU max             %"
txt_level       .null "FIFO min            frames"
txt_dry         .null "FIFO ran dry        times"
txt_dropped     .null "FIFO dropped        frames"
txt_skipped     .null "Bad frames"
txt_read        .null "Slow read           /10 ms"
txt_errors      .null "Card errors"
txt_stack       .null "Free stack          bytes"
txt_played      .null "Played              s total"
txt_volume      .null "Volume"
txt_help1       .null "L/R: track    A: pause"
txt_help2       .null "X: test tone  Y: repeat"
txt_help3       .null "Up/Down: volume"
txt_nocore      .null "NO SNESAMP CORE              "
txt_tone        .null "TONE    "
txt_states      .text "STOPPED OPENING READY   PLAYING ENDED   ERROR   "
txt_types       .text "    ", 0, 0, 0, 0, "MP3 ", 0, 0, 0, 0, "WAV ", 0, 0, 0, 0
                .text "PCM ", 0, 0, 0, 0, "TONE", 0, 0, 0, 0
txt_repeat      .text "        REPEAT  "

; characters 32-255 (CP1252) of the menu's font: the left half of 16x8 cells
; with 4 bits per pixel, of which 2 are used
font    .block
        .for c := 32, c < 256, c += 1
        .binary "../skin/font.chr", (c - 16) * 64, 16
        .next
        .endblock
font_end

        .cerror * > $df00, "too large"
        .fill $dff0 - *, 0
*       = $dff0
        .text "SAMP"
        .byte 2                 ; SNESAMP_VERSION
        .fill 11, 0             ; number of tracks, reserved

        .fill $ffb0 - *, $ff
*       = $ffb0
        .text "00"              ; maker
        .text "SAMP"            ; game code
        .fill 7, 0
        .byte 0, 0, 0
        .text "SNESAMP DIAGNOSTIC   "
        .byte $21               ; HiROM, 2.68 MHz
        .byte 0                 ; ROM only
        .byte 6                 ; 64 KB
        .byte 0                 ; no RAM
        .byte 1                 ; NTSC
        .byte $33
        .byte 0
        .word $ffff, 0          ; set by sneschksum
        .word irq, irq, irq, irq, irq, nmi, irq, irq
        .word irq, irq, irq, irq, irq, irq, reset, irq
