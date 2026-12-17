/* SPDX-License-Identifier: 0BSD */
#include "theme.h"

/* Matte Dark (default Curve Linux palette, WCAG AAA on solid coral) */
static const curve_theme_t THEME_DARK = {
	.is_light         = false,
	.bg_popover       = 0xFF181416u, /* #181416 */
	.bg_shell         = 0xEB181416u, /* ~92% alpha #181416 */
	.bg_surface       = 0xFF211B1Eu, /* #211B1E */
	.bg_surface_hover = 0xFF2B2327u, /* #2B2327 */
	.bg_input         = 0xFF120F11u, /* #120F11 */
	.border           = 0xFF32282Bu, /* #32282B */
	.border_subtle    = 0x1AFFF0F2u,
	.text_primary     = 0xFFF5ECEEu, /* #F5ECEE (15.75:1 on #181416) */
	.text_secondary   = 0xFFB0A0A5u, /* #B0A0A5 (6.79:1) */
	.text_muted       = 0xFF7E6E73u, /* #7E6E73 */
	.accent           = 0xFFEA8383u, /* #EA8383 (7.02:1 on #181416) */
	.accent_hover     = 0xFFF29A9Au, /* #F29A9A */
	.accent_soft      = 0x29EA8383u, /* 16% alpha coral */
	.accent_border    = 0x80EA8383u, /* 50% alpha coral */
	.on_accent        = 0xFF181416u, /* #181416 on #EA8383 = 7.02:1 WCAG AAA */
	.shadow           = 0x00000000u, /* zero shell window shadow */
	.ok               = 0xFF86EFACu,
	.warn             = 0xFFFCD34Du,
};

/* Daylight Paper (light theme when curvewm theme=light) */
static const curve_theme_t THEME_LIGHT = {
	.is_light         = true,
	.bg_popover       = 0xFFFFFFFFu, /* #FFFFFF */
	.bg_shell         = 0xEBF7F4F5u, /* ~92% #F7F4F5 */
	.bg_surface       = 0xFFF2ECEEu, /* #F2ECEE */
	.bg_surface_hover = 0xFFE8DFE2u, /* #E8DFE2 */
	.bg_input         = 0xFFF7F4F5u,
	.border           = 0xFFD9CDD1u, /* #D9CDD1 */
	.border_subtle    = 0x18181416u,
	.text_primary     = 0xFF181416u, /* #181416 (18.25:1 on #FFFFFF) */
	.text_secondary   = 0xFF54474Bu, /* #54474B */
	.text_muted       = 0xFF7A6A6Fu,
	.accent           = 0xFFC85656u, /* #C85656 (4.27:1 on white) */
	.accent_hover     = 0xFFB44848u,
	.accent_soft      = 0x24C85656u,
	.accent_border    = 0x80C85656u,
	.on_accent        = 0xFFFFFFFFu, /* white on #C85656 */
	.shadow           = 0x00000000u, /* zero shell window shadow */
	.ok               = 0xFF15803Du,
	.warn             = 0xFFB45309u,
};

const curve_theme_t *curve_theme_get(bool light)
{
	return light ? &THEME_LIGHT : &THEME_DARK;
}
