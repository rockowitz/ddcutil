/** @file base_services.c
 *
 *  Initialize and release base services.
 */

// Copyright (C) 2014-2026 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "config.h"

#include "util/debug_util.h"
#include "util/error_info.h"

#include "core.h"
#include "ddc_packets.h"
#include "displays.h"
#ifdef USE_LIBDRM
#include "drm_connector_state.h"
#endif
#include "dynamic_features.h"
#include "dsa2.h"
#include "execution_stats.h"
#include "flock.h"
#include "feature_metadata.h"
#include "i2c_bus_base.h"
#include "i2c_bus_aux.h"
#include "linux_errno.h"
#include "monitor_model_key.h"
#include "per_display_data.h"
#include "per_thread_data.h"
#include "rtti.h"
#include "sleep.h"
#include "tuned_sleep.h"
#include "vcp_version_base.h"

#include "base_services.h"

/** Master initialization function for files in subdirectory base
 */
void init_base_services() {
   bool debug = false;
   DBGF(debug, "Starting.");

   errinfo_init(psc_name, psc_desc);
   init_core();
   init_sleep();
   init_monitor_model_key();
   init_base_dynamic_features();
   init_ddc_packets();
   init_dsa2();
   init_execution_stats();
   // init_linux_errno();
   init_per_display_data();
   init_per_thread_data();
   init_sleep_stats();
   init_status_code_mgt();
   init_tuned_sleep();
   init_displays();
   init_vcp_version_base();
   init_i2c_bus_base();
   init_i2c_bus_aux();
   init_feature_metadata();
#ifdef USE_LIBDRM
   init_drm_connector_state();
#endif
   init_flock();

   DBGF(debug, "Done");
}


/** Cleanup at termination helps to reveal where the real leaks are */
void terminate_base_services() {
   bool debug = false;
   DBGF(debug, "Starting");

   terminate_per_thread_data();
   terminate_per_display_data();
   terminate_execution_stats();
   terminate_dsa2();
   terminate_displays();
   terminate_rtti();

   DBGF(debug, "Done");
}
