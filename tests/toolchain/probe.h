/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef SLATE_TOOLCHAIN_PROBE_H
#define SLATE_TOOLCHAIN_PROBE_H

#ifdef __cplusplus
extern "C" {
#endif

int slate_probe_cpp(void);
int slate_probe_c(void);

#ifdef __cplusplus
}
#endif

#endif
