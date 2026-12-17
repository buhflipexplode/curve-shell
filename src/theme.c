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
	.text_primary     = 0xFFF5ECEEu, /* #F5ECEE Tier B: White active status icons & primary values */
	.text_secondary   = 0xFF9E8E93u, /* #9E8E93 Tier C: Grey passive prefix icons */
	.text_muted       = 0xFF6E5E63u, /* #6E5E63 Tier C: Grey muted/disconnected icons */
	.accent           = 0xFFEA8383u, /* #EA8383 Tier A: Pink brand & active highlight ONLY */
	.accent_hover     = 0xFFF29A9Au, /* #F29A9A */
	.accent_soft      = 0x29EA8383u, /* 16% alpha coral */
	.accent_border    = 0x80EA8383u, /* 50% alpha coral */
	.on_accent        = 0xFF181416u, /* #181416 Tier D: Dark charcoal on solid #EA8383 (7.02:1 AAA) */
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
	.text_primary     = 0xFF181416u, /* #181416 Tier B: Primary ink active status icons & values */
	.text_secondary   = 0xFF5E5055u, /* #5E5055 Tier C: Grey passive prefix icons */
	.text_muted       = 0xFF8C7D82u, /* #8C7D82 Tier C: Grey muted/disconnected icons */
	.accent           = 0xFFC85656u, /* #C85656 Tier A: Pink brand & active highlight ONLY */
	.accent_hover     = 0xFFB44848u,
	.accent_soft      = 0x24C85656u,
	.accent_border    = 0x80C85656u,
	.on_accent        = 0xFFFFFFFFu, /* #FFFFFF Tier D: White on #C85656 for WCAG contrast */
	.shadow           = 0x00000000u, /* zero shell window shadow */
	.ok               = 0xFF15803Du,
	.warn             = 0xFFB45309u,
};

const curve_theme_t *curve_theme_get(bool light)
{
	return light ? &THEME_LIGHT : &THEME_DARK;
}
