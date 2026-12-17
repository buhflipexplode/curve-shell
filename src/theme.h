/* SPDX-License-Identifier: 0BSD */
#ifndef CURVE_SHELL_THEME_H
#define CURVE_SHELL_THEME_H

#include <stdbool.h>
#include <stdint.h>

/* Colors are 0xAARRGGBB (non-premultiplied ARGB) */
typedef struct curve_theme {
	bool is_light;
	uint32_t bg_popover;
	uint32_t bg_shell;       /* translucent shell/dock backdrop */
	uint32_t bg_surface;
	uint32_t bg_surface_hover;
	uint32_t bg_input;
	uint32_t border;
	uint32_t border_subtle;
	uint32_t text_primary;
	uint32_t text_secondary;
	uint32_t text_muted;
	uint32_t accent;
	uint32_t accent_hover;
	uint32_t accent_soft;
	uint32_t accent_border;
	uint32_t on_accent;      /* WCAG AAA dark charcoal on coral in dark mode */
	uint32_t shadow;
	uint32_t ok;
	uint32_t warn;
} curve_theme_t;

const curve_theme_t *curve_theme_get(bool light);

#endif /* CURVE_SHELL_THEME_H */
