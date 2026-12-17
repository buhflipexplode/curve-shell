/* SPDX-License-Identifier: 0BSD */
#ifndef CURVE_SHELL_BACKEND_H
#define CURVE_SHELL_BACKEND_H

#include "ui_draw.h"
#include "views.h"

#include <stdbool.h>
#include <stddef.h>

typedef struct backend_opts {
	bool daemon_mode;
	bool dock_only;
	shell_view_t initial_view;
	int listen_fd;
} backend_opts_t;

/* Shared daemon socket command handler */
void shell_handle_ipc_command(shell_state_t *st, const char *cmd,
                              char *reply, size_t cap, bool *should_quit);

/* Backend entry points */
int backend_wayland_run(shell_state_t *st, const ui_fonts_t *fonts,
                        const backend_opts_t *opts);
int backend_x11_run(shell_state_t *st, const ui_fonts_t *fonts,
                    const backend_opts_t *opts);

#endif /* CURVE_SHELL_BACKEND_H */
