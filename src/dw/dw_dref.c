/** @file dw_dref.c
 *  Functions that modify persistent Display_Ref related data structures
 *  when display connection and disconnection are detected.
 */

// Copyright (C) 2024-2026 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "config.h"

/** \cond */
#include <assert.h>
#include <glib-2.0/glib.h>
#include <stdbool.h>

#include "util/edid.h"
#include "util/error_info.h"
/** \endcond */

#include "public/ddcutil_types.h"

#include "base/core.h"
#include "base/displays.h"
#include "base/i2c_bus_base.h"
#include "base/monitor_model_key.h"
#include "base/rtti.h"

#include "ddc/ddc_displays.h"
#include "ddc/ddc_initial_checks.h"

#include "dw_dref.h"


// Default trace class for this file
static DDCA_Trace_Group TRACE_GROUP = DDCA_TRC_CONN;


// The caller holds master_dw_mutex, which serializes updates to dispno_max.
// API threads filtering all_display_refs read dref->dispno under the list
// mutex.  A dref being rechecked is already in that list.
void dw_assign_display_number(Display_Ref * dref) {
   bool debug = false;
   DBGTRC_EXECUTED(debug, TRACE_GROUP, "dref=%s", dref_repr_t(dref));
   g_mutex_lock(&all_display_refs_mutex);
   dref->dispno = ++dispno_max;
   g_mutex_unlock(&all_display_refs_mutex);
}


/** Adds a Display_Ref to the array of all Display_Refs
 *  in a thread safe manner.
 *
 *  @param dref pointer to Display_Ref to add.
 */
void dw_add_display_ref(Display_Ref * dref) {
   bool debug = false;
   debug = debug || debug_locks;
   DBGTRC_STARTING(debug, TRACE_GROUP, "dref=%s", dref_repr_t(dref));
   g_mutex_lock(&all_display_refs_mutex);
   g_ptr_array_add(all_display_refs, dref);
   g_mutex_unlock(&all_display_refs_mutex);
   DBGTRC_DONE(debug, TRACE_GROUP, "dref=%s", dref_repr_t(dref));
}


/** If a display is present on a specified bus, adds a Display_Ref
 *  for that display.
 *
 *  @param businfo  I2C_Bus_Info record for the bus
 *  @return         Display_Ref if created and added, NULL if not
 *
 *  @remark
 *  Called only when ddc_watch_displays_common.c handling display change
 */
Display_Ref * dw_add_display_by_businfo(I2C_Bus_Info * businfo) {
   bool debug = false;
   assert(businfo);
   DBGTRC_STARTING(debug, TRACE_GROUP, "businfo=%p, busno=%d", businfo, businfo->busno);
   if (IS_DBGTRC(debug, DDCA_TRC_NONE)) {
      i2c_dbgrpt_bus_info(businfo, /* include sysinfo*/ true, 4);
   //    ddc_dbgrpt_display_refs_summary(/* include_invalid_displays*/ true, /* report_businfo */ false, 2 );
   }

   // bool ok = false;
   Display_Ref * dref = NULL;
   Error_Info * err = NULL;

   // Sys_Drm_Connector * conrec = find_sys_drm_connector(-1, NULL, drm_connector_name);  // unused

   assert(businfo->flags & I2C_BUS_PROBED);
   // businfo->flags &= ~I2C_BUS_PROBED;
   // unnecessary, already done by i2c_get_and_check_bus_info() call in our only caller, ddc_i2c_hotplug_change_handler()
   // i2c_check_bus2(businfo);  // if display on bus was previously removed, info in businfo, particularly EDID, will be stale
   if (!businfo->edid) {
      DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "No display detected on bus %d", businfo->busno);
      goto bye;
   }

   dref = create_bus_display_ref(businfo->busno);
   // dref->dispno = DISPNO_INVALID;   // -1, guilty until proven innocent
   // dref->dispno = ++dispno_max;   // dispno not used in libddcutil except to indicate invalid
   dref->pedid = copy_parsed_edid(businfo->edid);
   dref->mmid  = mmk_new(
                    dref->pedid->mfg_id,
                    dref->pedid->model_name,
                    dref->pedid->product_code);

   // dref->detail.bus_detail = businfo;
   dref->detail = businfo;
   dref->flags |= DREF_DDC_IS_MONITOR_CHECKED;
   dref->flags |= DREF_DDC_IS_MONITOR;
   dref->drm_connector = g_strdup(businfo->drm_connector_name);
   dref->drm_connector_id = businfo->drm_connector_id;

   bool detected_disconnected = false;
   if (businfo->flags & I2C_BUS_ADDR_X37) {
      DDCA_Status lock_rc = dref_lock(dref);
      if (lock_rc != 0) {
         DBGMSG("dref_lock() returned %s",psc_desc(lock_rc));
         err = ERRINFO_NEW(lock_rc, "dref_lock() failed");
         DECORATED_SYSLOG(DDCA_SYSLOG_ERROR, "dref_lock() returned %s",psc_desc(lock_rc));
      }
      else {
         err = ddc_initial_checks_by_dref(dref, true);
         dref_unlock(dref);
         if (err) {
            DBGMSG("ddc_initial_checks_by_dref() returned error:");
            if (err->cause_ct > 0) {
               DECORATED_SYSLOG(DDCA_SYSLOG_ERROR,
                     "ddc_initial_checks_by_dref() returned %s", errinfo_summary(err));
            }
            else {
               DECORATED_SYSLOG(DDCA_SYSLOG_ERROR,
                     "ddc_initial_checks_by_dref() returned %s",psc_desc(err->status_code));
            }
            errinfo_report(err, 2);
         }
      }

      if (err && err->status_code == DDCRC_DISCONNECTED) {
         // The display went away during initial checks (a hot-unplug race, e.g.
         // a DP-MST dock unplug or sleep/wake).  dref->disconnected is not
         // necessarily set: ddc_initial_checks_by_dref() -> ddc_open_display()
         // returns DDCRC_DISCONNECTED without setting it when the connector's
         // sysfs status is still "disconnected" after a 1 second delay and retry,
         // for drivers whose sysfs status is considered reliable.  (A failed DDC
         // exchange in ddc_write_read_with_retry() does set it, via
         // mark_display_ref_disconnected().)  So the flag must not be asserted --
         // aborting here takes down the libddcutil host process (e.g.
         // org_kde_powerdevil) on a routine disconnect.  Either way the display
         // is gone; other ddc_initial_checks_by_dref() callers, e.g. dw_recheck.c,
         // likewise key off the DDCRC_DISCONNECTED status, not the flag.
         DBGTRC_NOPREFIX(debug, TRACE_GROUP,
               "Display on bus %d went away during initial checks, dref=%s",
               businfo->busno, dref_reprx_t(dref));
         DECORATED_SYSLOG(DDCA_SYSLOG_WARNING,
               "ddc_initial_checks_by_dref() returned %s",psc_desc(err->status_code));

         detected_disconnected = true;
      }
   }

   if (detected_disconnected) {
      free_display_ref(dref);
      dref = NULL;
   }
   else {
      DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE,
            "Display %s found on bus %d", dref_repr_t(dref), businfo->busno);
      if (!(dref->flags & DREF_DDC_COMMUNICATION_WORKING))
         dref->dispno = DISPNO_INVALID;
      else
         dw_assign_display_number(dref);
      dw_add_display_ref(dref);
   }
   errinfo_free(err);

   // ddc_dbgrpt_display_refs_summary(/* include_invalid_displays*/ true, /* report_businfo */ true, 2 );
bye:
   DBGTRC_DONE(debug, TRACE_GROUP, "Returning dref %s", dref_reprx_t(dref));
   if (IS_DBGTRC(debug, DDCA_TRC_NONE) && dref)
      dbgrpt_display_ref_summary(dref, /* include_businfo*/ false, 2);
   return dref;
}


/** Given a #I2C_Bus_Info instance, checks if there is a currently active #Display_Ref
 *  for that bus (i.e. one with the DREF_DISCONNECTED flag not set).
 *  If found, sets the DREF_DISCONNECTED flag.
 *
 *  If there is no valid display, a display with dispno DISPNO_INVALID on the
 *  bus is retired and returned instead.  The caller emits a disconnect event
 *  for the returned display.  An invalid display added by
 *  dw_hotplug_change_handler() had a connect event emitted for it.
 *
 *  @param  businfo
 *  @return Display_Ref, NULL if none found
 */
Display_Ref * dw_remove_display_by_businfo(I2C_Bus_Info * businfo) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "businfo=%p, busno=%d", businfo, businfo->busno);

   int busno = businfo->busno;
   Display_Ref * dref = GET_DREF_BY_BUSNO(busno, /*ignore_invalid*/ true);
   // An invalid display is invisible to the lookup above but may have a
   // pending DDC recheck. Retire it before the bus is reset or reused.
   // The first one found is returned, so that it is marked disconnected below
   // and the caller emits a disconnect event for it.  There should be no other.
   if (!dref) {
      GPtrArray * refs = ddc_get_filtered_display_refs(true, false);
      for (guint i = 0; i < refs->len; i++) {
         Display_Ref * pending = g_ptr_array_index(refs, i);
         if (pending->dispno == DISPNO_INVALID && DREF_IO_MODE(pending) == DDCA_IO_I2C &&
             DREF_BUSNO(pending) == busno)
         {
            if (!dref)
               dref = pending;
            else
               mark_display_ref_disconnected(pending);
         }
      }
      g_ptr_array_free(refs, true);
   }
   i2c_reset_bus_info(businfo);
   char buf[100];
   g_snprintf(buf, 100, "Removing connected display on bus %d", busno);
   DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE,"%s", buf);
   DECORATED_SYSLOG(DDCA_SYSLOG_NOTICE, "%s", buf);
   if (dref) {
      if (dref->disconnected) {
         MSG_W_SYSLOG(DDCA_SYSLOG_WARNING, "(%s) Dref %s already marked disconnected", __func__, dref_reprx_t(dref));
         DBGTRC_NOPREFIX(debug, TRACE_GROUP,  "Dref %s already marked disconnected", dref_reprx_t(dref));
      }
      mark_display_ref_disconnected(dref);
      DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "Updated flags: %s", interpret_dref_flags_t(dref->flags));
   }
   else {
      char s[80];
      g_snprintf(s, 80, "No Display_Ref found for i2c bus: %d", busno);
      DBGTRC_NOPREFIX(debug, TRACE_GROUP,"%s", s);
      DECORATED_SYSLOG(DDCA_SYSLOG_ERROR, "(%s) %s", __func__, s);
   }

   DBGTRC_DONE(debug, TRACE_GROUP, "Returning dref=%p=%s", dref, dref_reprx_t(dref));
   return dref;
}


void init_dw_dref()  {
   RTTI_ADD_FUNC(dw_assign_display_number);
   RTTI_ADD_FUNC(dw_add_display_by_businfo);
   RTTI_ADD_FUNC(dw_add_display_ref);
   RTTI_ADD_FUNC(dw_remove_display_by_businfo);
}
