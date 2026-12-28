/** @file dw_recheck.h
 *
 *  Process the queue of display references added in
 *  the main loop for which DDC communication was
 *  not immediately detected as  enabled.
 */

// Copyright (C) 2025-2026 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef DW_RECHECK_H_
#define DW_RECHECK_H_

#include <glib-2.0/glib.h>

#include "base/displays.h"
#include "util/data_structures.h"

#define RECHECK_DISPLAYS_DATA_MARKER "RDDM"
typedef struct {
   char                     marker[4];
#ifdef UNUSED
   pid_t                    main_process_id;  //?
   pid_t                    main_thread_id;   //?
#endif
  } Recheck_Displays_Data;

void     dw_free_recheck_displays_data(Recheck_Displays_Data * rdd);
// On success the caller must release master_dw_mutex after the probe.
bool     dw_lock_for_recheck(Display_Ref * dref);
bool     dw_needs_initial_recheck(Display_Ref * dref);
void     dw_recheck_retained_displays(Bit_Set_256 retained);
void     dw_clear_recheck_queue(void);
void     dw_put_recheck_queue(Display_Ref* dref);
gpointer dw_recheck_displays_func(gpointer data);

// NEW WAY:
gpointer dw_manager_recheck_thread_func(gpointer data);

void     init_dw_recheck();
void     terminate_dw_recheck();

#endif /* DW_RECHECK_H_ */
