; start of the music player (CMD_SNESAMP)

; play the music in the browser's folder (menu function, called via RTL). An
; entry that is shown as inactive can still be selected: tell why it is
; inactive, without asking the MCU. A firmware without the player would leave
; the handshake waiting.
snesamp_menu_play:
  php
  sep #$20
  .as
  lda @l ST_SNESAMP
  cmp #SNESAMP_OK
  beq +
  jsr snesamp_error
  plp
  rtl
+ rep #$20
  .al
  lda #$0000                    ; no file to start with
  sta @l MCU_PARAM+4
  sta @l MCU_PARAM+6
  jsr snesamp_start
  plp
  rtl

; have the MCU start the player for the browser's folder; the file entry to
; start with, or 0, is in MCU_PARAM+4. Returns only if it can't, after telling
; why.
snesamp_start:
  php
  phb
  rep #$30
  .al
  .xl
  lda #<>FILESEL_CWD
  sta @l MCU_PARAM
  lda #`FILESEL_CWD
  sta @l MCU_PARAM+2
  sep #$20
  .as
  lda #$00
  pha
  plb
  lda #CMD_SNESAMP
  jsr game_handshake
  lda @l SNESAMP_STATUS
  jsr snesamp_error
  plb
  plp
  rts

; show why the player can't start
; A (8-bit): SNESAMP_*
snesamp_error:
  php
  phb
  .as
  rep #$10
  .xl
  pha
  lda #$00
  pha
  plb
  pla
  ldx #<>text_snesamp_no_music
  cmp #SNESAMP_NO_MUSIC
  beq +
  ldx #<>text_snesamp_no_core
  cmp #SNESAMP_NO_CORE
  beq +
  ldx #<>text_snesamp_no_rom
  cmp #SNESAMP_NO_ROM
  beq +
  ldx #<>text_snesamp_no_ram
  cmp #SNESAMP_NO_RAM
  beq +
  ldx #<>text_snesamp_no_support
+ ldy #<>space64+64             ; no help text (empty string)
  stz cheat_msg_timer           ; (no message of the cheat editor pending)
  jsr cheat_alert
  jsr filesel_statusbar
  plb
  plp
  rts

.cerror ((`text_snesamp_no_music) != (`text_cheat)) || ((`text_snesamp_no_ram) != (`text_cheat)), "cheat_alert prints from the bank of text_cheat"
