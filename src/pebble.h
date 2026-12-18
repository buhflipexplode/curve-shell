/* SPDX-License-Identifier: 0BSD */
#ifndef CURVE_SHELL_PEBBLE_H
#define CURVE_SHELL_PEBBLE_H

#include <stdint.h>

/* Pebble 1.1.0 PUA glyph codepoints (verified against pebble.json) */
#define PB_POWER              0xE000
#define PB_REBOOT             0xE001
#define PB_SUSPEND            0xE002
#define PB_LOCK               0xE004
#define PB_LOGOUT             0xE006
#define PB_SETTINGS           0xE008
#define PB_SEARCH             0xE00B
#define PB_APP_GRID           0xE00C
#define PB_INFO               0xE00D

#define PB_WIN_CLOSE          0xE02E
#define PB_WIN_MINIMIZE       0xE02F
#define PB_WIN_MAXIMIZE       0xE030
#define PB_WIN_RESTORE        0xE031
#define PB_WIN_FULLSCREEN     0xE032
#define PB_WIN_PIN            0xE033
#define PB_WIN_FLOATING       0xE034
#define PB_LAYOUT_GRID        0xE038
#define PB_LAYOUT_MASTER      0xE03A
#define PB_LAYOUT_OVERVIEW    0xE03C
#define PB_DISPLAY_SINGLE     0xE03D
#define PB_DISPLAY_DUAL       0xE03E

#define PB_VOLUME_MUTE        0xE040
#define PB_VOLUME_LOW         0xE041
#define PB_VOLUME_MED         0xE042
#define PB_VOLUME_HIGH        0xE043
#define PB_SPEAKER            0xE044
#define PB_HEADPHONES         0xE045
#define PB_MIC                0xE048
#define PB_MIC_MUTE           0xE049
#define PB_PLAY               0xE04A
#define PB_PAUSE              0xE04B
#define PB_PREV               0xE04D
#define PB_NEXT               0xE04E
#define PB_MUSIC              0xE054

#define PB_WIFI_OFF           0xE060
#define PB_WIFI_4             0xE065
#define PB_ETHERNET           0xE067
#define PB_BLUETOOTH          0xE069
#define PB_BLUETOOTH_OFF      0xE06A
#define PB_BLUETOOTH_CONN     0xE06B
#define PB_GLOBE              0xE072

#define PB_CPU                0xE0A0
#define PB_RAM                0xE0A1
#define PB_ACTIVITY           0xE0A6
#define PB_BRIGHTNESS_LOW     0xE0A7
#define PB_BRIGHTNESS_MED     0xE0A8
#define PB_BRIGHTNESS_HIGH    0xE0A9
#define PB_DARK_MODE          0xE0AB
#define PB_LIGHT_MODE         0xE0AC

#define PB_USB                0xE0B1
#define PB_BELL               0xE0C0
#define PB_BELL_BADGE         0xE0C1
#define PB_BELL_OFF           0xE0C2
#define PB_CLOCK              0xE0C4
#define PB_CALENDAR           0xE0C7
#define PB_FOLDER             0xE0E0
#define PB_TRASH              0xE0E5
#define PB_SCREENSHOT         0xE0ED
#define PB_COLOR_PICKER       0xE0EF
#define PB_BOOKMARK           0xE0F2
#define PB_PIN                0xE0F3

#define PB_CHEVRON_UP         0xE100
#define PB_CHEVRON_DOWN       0xE101
#define PB_CHEVRON_LEFT       0xE102
#define PB_CHEVRON_RIGHT      0xE103
#define PB_PLUS               0xE10B
#define PB_MINUS              0xE10C
#define PB_CHECK              0xE10D
#define PB_REFRESH            0xE114
#define PB_EYE                0xE116
#define PB_EYE_OFF            0xE117
#define PB_SHIELD             0xE11B

#define PB_APP_TERMINAL       0xE130
#define PB_APP_BROWSER        0xE131
#define PB_APP_FILES          0xE132
#define PB_APP_CODE           0xE133
#define PB_APP_TEXT           0xE134
#define PB_APP_MAIL           0xE135
#define PB_APP_CHAT           0xE136
#define PB_APP_VIDEO          0xE137
#define PB_APP_IMAGE          0xE138
#define PB_APP_STORE          0xE139
#define PB_APP_CONTAINER      0xE13C
#define PB_APP_GRAPHICS       0xE13E
#define PB_APP_MULTIMEDIA     0xE13F
#define PB_APP_OFFICE         0xE140
#define PB_APP_UTILITIES      0xE141
#define PB_MIC_LOW            0xE146
#define PB_MIC_MED            0xE147
#define PB_MIC_HIGH           0xE148
#define PB_CURVE_LINUX        0xE15A

#endif /* CURVE_SHELL_PEBBLE_H */
