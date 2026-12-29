/** @file dw_main.c */

// Copyright (C) 2018-2026 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "config.h"

/** \cond */
#include <assert.h>
#include <glib-2.0/glib.h>
#include <libudev.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "public/ddcutil_types.h"
#include "public/ddcutil_status_codes.h"

#include "util/common_inlines.h"
#include "util/error_info.h"
#include "util/string_util.h"
#include "util/sysfs_util.h"
#include "util/timestamp.h"

#include "base/core.h"
#include "base/displays.h"
#include "base/dsa2.h"
#include "base/drm_connector_state.h"
#include "base/parms.h"
#include "base/rtti.h"
#include "base/sleep.h"
/** \endcond */

#include "i2c/i2c_bus_collections.h"
#include "i2c/i2c_bus_core.h"

#include "ddc/ddc_displays.h"
#include "ddc/ddc_display_ref_reports.h"

#include "dw_common.h"
#include "dw_recheck.h"
#include "dw_poll.h"
#ifdef USE_X11
#include "dw_xevent.h"
#endif

#include "dw_main.h"


// Trace class for this file
static DDCA_Trace_Group TRACE_GROUP = DDCA_TRC_CONN;

bool            enable_watch_displays = true;
bool            enable_dw_start_check_dev_i2c_devices_rw = DEFAULT_ENABLE_EARLY_PERMISSION_CHECKS;
int             dw_start_watch_delay_ms = START_WATCH_DELAY_MILLISEC;
DDC_Watch_Mode  watch_displays_mode = DEFAULT_WATCH_MODE;
bool            use_new_recheck_algorithm = true;

static GThread * watch_thread = NULL;
static GThread * recheck_thread = NULL;
// static GThread * callback_thread;
static GMutex         watch_thread_mutex;
// Flag watch_thread_active is written only under watch_thread_mutex (so mutations are serialized),
// but dw_is_watch_displays_executing() reads it atomically without the lock, so can never hang
// even when dw_stop_watch_displays(wait=true) is blocked inside g_thread_join() with the mutex held.
static _Atomic bool  watch_thread_active = false;
static DDCA_Display_Event_Class active_watch_displays_classes = DDCA_EVENT_CLASS_NONE;
static Watch_Displays_Data * global_wdd;     // needed to pass to dw_stop_watch_displays()


typedef enum {
   unchecked,
   failed,
   succeeded,
} Watch_Mode_X11_Initialization;

Watch_Mode_X11_Initialization x11_init_state = unchecked;

STATIC bool is_watch_mode_x11_available() {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "");

   bool result = false;
#ifdef USE_X11
   // Open a display rather than infer from the environment.  XDG_SESSION_TYPE and
   // DISPLAY were only ever proxies for the question that matters, and both answer
   // it wrongly: session type "wayland" does not imply XWayland is installed, and
   // DISPLAY arriving over ssh names a forwarding proxy, not the server driving the
   // monitors.  Where the proxies said yes and no display could be opened, the mode
   // was selected and then unwound in dw_start_watch_displays() when
   // dw_init_xevent_screen_change_notification() returned NULL.  Opening a display
   // here asks the same question that function asks, so the answers agree.
   // XInitThreads() has already run, in init_dw_services().
   if (x11_init_state != failed) {
      char * xdg_session_type = getenv("XDG_SESSION_TYPE");
      char * display          = getenv("DISPLAY");
      DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "XDG_SESSION_TYPE=|%s|, DISPLAY=|%s|",
                                            xdg_session_type, display);
      Display * dpy = XOpenDisplay(NULL);
      if (dpy) {
         result = true;
         XCloseDisplay(dpy);
      }
      else {
         // Reached only when xevent was explicitly requested: with
         // MODE_XEVENT_NOT_WORKING_DONT_RESOLVE_TO_IT undefined, watch mode dynamic
         // never asks.  resolve_watch_mode() silently substitutes another mode, so
         // this is the only notice the user gets that the request was not honored.
         MSG_W_SYSLOG(DDCA_SYSLOG_WARNING,
               "Watch mode xevent requires an X display, which cannot be opened."
               " DISPLAY=%s", (display) ? display : "unset");
      }
   }
#endif

   DBGTRC_RET_BOOL(debug, TRACE_GROUP, result, "");
   return result;
}


STATIC bool is_watch_mode_udev_available() {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "");

   bool result = false;
   struct udev* udev = udev_new();
   if (udev) {
      result = true;
      udev_unref(udev);
   }

   DBGTRC_RET_BOOL(debug, TRACE_GROUP, result, "");
   return result;
}


/** Determines the actual watch mode to be used
 *
 *  @param  initial_mode  mode requested
 *  @return actual watch mode to be used
 */
STATIC DDC_Watch_Mode
resolve_watch_mode(DDC_Watch_Mode initial_mode) {
  bool debug = false;
  DBGTRC_STARTING(debug, TRACE_GROUP, "initial_mode=%s", watch_mode_name(initial_mode));

   if (initial_mode == Watch_Mode_Xevent && !is_watch_mode_x11_available())
      initial_mode = Watch_Mode_Dynamic;
   if (initial_mode == Watch_Mode_Udev && !is_watch_mode_udev_available())
      initial_mode = Watch_Mode_Dynamic;
   DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "After availability check, initial_mode = %s",
                                         watch_mode_name(initial_mode));
   if (initial_mode == Watch_Mode_Xevent) {
      // issue warning
      MSG_W_SYSLOG(DDCA_SYSLOG_WARNING, "%s",
            "Watch mode xevent not working properly, Consider mode udev");
   }

   char * xdg_session_type = getenv("XDG_SESSION_TYPE");
   DDC_Watch_Mode resolved_watch_mode = Watch_Mode_Poll;   // always works, may be slow
   if (initial_mode == Watch_Mode_Dynamic) {
      if (streq(xdg_session_type, "x11")) {
#ifdef MODE_XEVENT_NOT_WORKING_DONT_RESOLVE_TO_IT
         if ( is_watch_mode_x11_available())
            resolved_watch_mode = Watch_Mode_Xevent;
         else
#endif
            if ( is_watch_mode_udev_available() )
            resolved_watch_mode = Watch_Mode_Udev;
      }
      else if (streq(xdg_session_type, "wayland")) {
         if (is_watch_mode_udev_available() )     // pathological if false
            resolved_watch_mode = Watch_Mode_Udev;
      }
      else {    // other session type, almost certainly "tty"
         if (is_watch_mode_udev_available() )
            resolved_watch_mode = Watch_Mode_Udev;
      }
      DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE,
            "After resolving watch_mode dynamic, resolved_watch_mode = %s",
            watch_mode_name(resolved_watch_mode));
   }
   else {
      resolved_watch_mode = initial_mode;
   }

   DBGTRC_DONE(debug, TRACE_GROUP, "resolved_watch_mode: %s", watch_mode_name(resolved_watch_mode));
   return resolved_watch_mode;
}


/** Starts thread that watches for changes in display connection status.
 *
 *  @param  event_classes  types of events to watch for
 *  @return  Error_Info struct if error, possible status codes:
 *           -  DDCRC_INVALID_OPERATION  e.g. watch thread already started, watching disabled
 *           -  DDCRC_ARG                event_classes == DDCA_EVENT_CLASS_NONE
 */
Error_Info *
dw_start_watch_displays(DDCA_Display_Event_Class event_classes) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP,
        "dw_watch_mode = %s, watch_thread=%p, event_classes=0x%02x, all_video_adapters_implement_drm=%s",
        watch_mode_name(watch_displays_mode), watch_thread, event_classes, SBOOL(all_video_adapters_implement_drm));
   DBGTRC_NOPREFIX(debug, TRACE_GROUP, "thread_id = %d, traced_function_stack=%p", TID(), traced_function_stack);
   Error_Info * err = NULL;

   if (!all_video_adapters_implement_drm) {
      err = ERRINFO_NEW(DDCRC_INVALID_OPERATION, "Requires DRM video drivers");
      goto bye;
   }

   if (!enable_watch_displays) {
      err = ERRINFO_NEW(DDCRC_INVALID_OPERATION, "Watching for display changes disabled");
      goto bye;
   }

   if (!(event_classes & (DDCA_EVENT_CLASS_DPMS|DDCA_EVENT_CLASS_DISPLAY_CONNECTION))) {
      err = ERRINFO_NEW(DDCRC_ARG, "Invalid event classes");
      goto bye;
   }

   skip_settling_pauses = i2c_all_relevant_buses_rw_by_inode();
   DUAL_MSGNV(debug, DDCA_SYSLOG_NOTICE, "skip_settling_pauses = %s",
                                        sbool(skip_settling_pauses));
   // DECORATED_SYSLOG(DDCA_SYSLOG_NOTICE, "skip_settling_pauses = %s",
   //                                      sbool(skip_settling_pauses));


   DECORATED_SYSLOG(DDCA_SYSLOG_DEBUG, "Time since library initialized: %s seconds",
         formatted_elapsed_time_t(6));
   DECORATED_SYSLOG(DDCA_SYSLOG_DEBUG, "Extra delay starting %s: %d millisec",
                                   __func__, dw_start_watch_delay_ms);
   if (dw_start_watch_delay_ms > 0) {
      SLEEP_MILLIS_WITH_SYSLOG2(DDCA_SYSLOG_DEBUG, dw_start_watch_delay_ms,
                                "Extra delay at function start");
   }

   if (!enable_dw_start_check_dev_i2c_devices_rw) {
      DUAL_MSGNV(debug, DDCA_SYSLOG_NOTICE, "Suppressing call to i2c_all_relevant_i2c_buses_rw()");
   }
   else {
      Error_Info * erec = i2c_all_relevant_i2c_buses_rw();
      if (erec) {
         DECORATED_SYSLOG(DDCA_SYSLOG_WARNING,
               "EDID(s) readable from /sys but not using I2C. Display change detection disabled.");
         DECORATED_SYSLOG(DDCA_SYSLOG_WARNING, "%s", erec->detail);
         for (int ndx = 0; ndx < erec->cause_ct; ndx++) {
            DECORATED_SYSLOG(DDCA_SYSLOG_WARNING, "   %s", erec->causes[ndx]->detail);
         }

         err = ERRINFO_NEW(DDCRC_INVALID_OPERATION, "Requires EDIDs readable using I2C");
         errinfo_add_cause(err, erec);
         goto bye;
      }
   }

   DDC_Watch_Mode resolved_watch_mode = resolve_watch_mode(watch_displays_mode);
#ifdef USE_X11
   XEvent_Data * xevdata  = NULL;
   if (resolved_watch_mode == Watch_Mode_Xevent) {
      xevdata  = dw_init_xevent_screen_change_notification();
      if (xevdata) {
         x11_init_state = succeeded;
      }
      else {
         x11_init_state = failed;
         DECORATED_SYSLOG(DDCA_SYSLOG_WARNING, "X11 RANDR API unavailable. Switching to Watch_Mode_Dynamic");
         resolved_watch_mode = resolve_watch_mode(Watch_Mode_Dynamic);
      }
   }
#endif

   int calculated_watch_loop_millisec = dw_calc_watch_loop_millisec(resolved_watch_mode);
   // DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "calc_watch_loop_millisec() returned %d", calculated_watch_loop_millisec);
   char * msg = g_strdup_printf("Watching for display connection changes, resolved watch mode = %s, poll loop interval = %d millisec",
         watch_mode_name(resolved_watch_mode), calculated_watch_loop_millisec);
   DUAL_MSGNV(debug, DDCA_SYSLOG_NOTICE, "%s", msg);
   free(msg);
   msg = g_strdup_printf(
         "                                         initial_stabilization_millisec: %d,  stabilization_poll_millisec: %d",
         initial_stabilization_millisec, stabilization_poll_millisec);
   DUAL_MSGNV(debug, DDCA_SYSLOG_NOTICE, "%s", msg);
   free(msg);

   g_mutex_lock(&watch_thread_mutex);
   if (watch_thread) {
      err = ERRINFO_NEW(DDCRC_INVALID_OPERATION, "Watch thread already running");
   }
   else {
      terminate_watch_thread = false;

      g_mutex_lock(&all_display_refs_mutex);
      if ((event_classes & DDCA_EVENT_CLASS_DISPLAY_CONNECTION) && all_display_refs) {
         for (guint i = 0; i < all_display_refs->len; i++) {
            Display_Ref * dref = g_ptr_array_index(all_display_refs, i);
            if (dw_needs_initial_recheck(dref)) {
               // Published here, as dw_hotplug_change_handler() does before
               // it queues, because a client that listed only valid displays
               // was never given this dref, and the DDCA_EVENT_DDC_ENABLED
               // event a successful recheck emits names it.
               add_published_dref_id_by_dref(dref);
               dw_put_recheck_queue(dref);
            }
         }
      }
      g_mutex_unlock(&all_display_refs_mutex);

      // Start recheck thread
      Recheck_Displays_Data * rdd = calloc(1, sizeof(Recheck_Displays_Data));
      memcpy(rdd->marker, RECHECK_DISPLAYS_DATA_MARKER,4);
      recheck_thread = g_thread_new("display_recheck_thread",             // optional thread name
                                    use_new_recheck_algorithm
                                       ? dw_manager_recheck_thread_func
                                       : dw_recheck_displays_func,
                                    rdd);
      if (!stdout_stderr_redirected)
         DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "Started recheck_thread = %p", recheck_thread);
      DECORATED_SYSLOG(DDCA_SYSLOG_NOTICE, "libddcutil recheck thread %p started", recheck_thread);

      // Start watch thread
      Watch_Displays_Data * wdd = calloc(1, sizeof(Watch_Displays_Data));
      memcpy(wdd->marker, WATCH_DISPLAYS_DATA_MARKER, 4);
      wdd->main_process_id = pid();
      wdd->main_thread_id = tid();    // alt = syscall(SYS_gettid);
      // event_classes &= ~DDCA_EVENT_CLASS_DPMS;     // *** TEMP ***
      wdd->event_classes = event_classes;
      wdd->watch_mode = resolved_watch_mode;
      wdd->watch_loop_millisec = calculated_watch_loop_millisec;
#ifdef USE_X11
      if (xevdata)
         wdd->evdata = xevdata;
#endif
      global_wdd = wdd;   // so that it's available to ddc_stop_watch_displays() 

#ifdef CALLBACK_DISPLAYS_THREAD
      DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "Calling g_thread_new()...");
      Callback_Displays_Data * cdd = dw_new_callback_displays_data();
      callback_thread = g_thread_new(
                       "callback_displays_thread",             // optional thread name
                       dw_callback_displays_func,
                       cdd);
      if (!stdout_stderr_redirected)
         DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "Started callback_thread = %p", callback_thread);
      DECORATED_SYSLOG(DDCA_SYSLOG_NOTICE, "libddcutil callback thread %p started", callback_thread);
#endif

      GThreadFunc watch_thread_func = dw_watch_display_connections;

      // no-op unless use_eventfd is set
      dw_create_terminate_eventfd();

      // DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "Calling g_thread_new()...");
      watch_thread = g_thread_new(
                       "watch_displays",             // optional thread name
                       watch_thread_func,
                       wdd);
      watch_thread_active = true;
      active_watch_displays_classes = event_classes;
      if (!stdout_stderr_redirected)
         DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "Started watch_thread = %p", watch_thread);
      DECORATED_SYSLOG(DDCA_SYSLOG_NOTICE, "libddcutil watch thread %p started", watch_thread);
   }
   g_mutex_unlock(&watch_thread_mutex);

bye:
   DBGTRC_RET_ERRINFO(debug, TRACE_GROUP, err, "watch_thread=%p", watch_thread);
   return err;
}


/** Halts threads that watch for changes in display connection status.
 *
 *  @param   wait                if true, does not return until the watch thread exits,
 *                               if false, returns immediately
 *  @param   enabled_classes_loc  location at which to return watch classes that were active
 *  @retval  DDCRC_OK
 *  @retval  DDCRC_INVALID_OPERATION  watch thread not executing
 */
DDCA_Status
dw_stop_watch_displays(bool wait, DDCA_Display_Event_Class* enabled_classes_loc)
{
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "wait=%s, watch_thread=%p", SBOOL(wait), watch_thread );
   if (!wait) {
      wait = true;
      DECORATED_SYSLOG(DDCA_SYSLOG_NOTICE,"Forcing wait = true on dw_stop_watch_displays");
   }

   DDCA_Status ddcrc = DDCRC_OK;

   if (enabled_classes_loc)
      *enabled_classes_loc = DDCA_EVENT_CLASS_NONE;

   g_mutex_lock(&watch_thread_mutex);

   if (watch_thread) {
      DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "resolved_watch_mode = %s",
                                            watch_mode_name(global_wdd->watch_mode));
#ifdef USE_X11
      if (global_wdd->watch_mode == Watch_Mode_Xevent) {
         if (terminate_using_x11_event) {   // for testing, does not currently work
            dw_send_x11_termination_message(global_wdd->evdata);
            SLEEP_MILLIS_WITH_SYSLOG(2*1000, "After ddc_send_x11_termination_message()");
         }
         else {
            terminate_watch_thread = true;
         }
      }
      else {
         terminate_watch_thread = true;  // signal watch thread to terminate
      }
#else
      terminate_watch_thread = true;
#endif

      // wake a watch thread blocked in poll(); no-op if the eventfd does not exist
      dw_signal_terminate_eventfd();

      // DBGTRC_NOPREFIX(debug, TRACE_GROUP, "Waiting %d millisec for watch thread to terminate...", 4000);
      // usleep(4000*1000);  // greater than the sleep in watch_displays_using_poll()
      if (wait) {
         g_thread_join(watch_thread);
         g_thread_join(recheck_thread);
         dw_clear_recheck_queue();
      }
      else {
         g_thread_unref(watch_thread);
         g_thread_unref(recheck_thread);
      }
      watch_thread = NULL;
      recheck_thread = NULL;
      watch_thread_active = false;
      dw_close_terminate_eventfd();
      if (enabled_classes_loc)
         *enabled_classes_loc = active_watch_displays_classes;
      DECORATED_SYSLOG(DDCA_SYSLOG_NOTICE, "Watch thread terminated.");
   }
   else {
      ddcrc = DDCRC_INVALID_OPERATION;
   }

   g_mutex_unlock(&watch_thread_mutex);

   DBGTRC_RET_DDCRC(debug, TRACE_GROUP, ddcrc, "watch_thread=%p", watch_thread);
   return ddcrc;
}


bool dw_is_watch_displays_executing() {
   return watch_thread_active;
}


/** If the watch thread is currently executing, returns the
 *  currently active display event classes as a bit flag.
 *
 *  @param  classes_loc  where to return bit flag
 *  @retval DDCRC_OK
 *  @retval DDCRC_INVALID_OPERATION watch thread not executing
 */
DDCA_Status
dw_get_active_watch_classes(DDCA_Display_Event_Class * classes_loc) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "classes_loc = %p", classes_loc);
   assert(classes_loc);

   DDCA_Status ddcrc = DDCRC_INVALID_OPERATION;
   *classes_loc = DDCA_EVENT_CLASS_NONE;
   g_mutex_lock(&watch_thread_mutex);
   if (watch_thread) {
      *classes_loc = active_watch_displays_classes;
      ddcrc = DDCRC_OK;
   }
   g_mutex_unlock(&watch_thread_mutex);

   DBGTRC_RET_DDCRC(debug, TRACE_GROUP, ddcrc, "*classes_loc=0x%02x", *classes_loc);
   return ddcrc;
}


/** Completely redetect displays
 *
 *  @return Error_Info struct  if error
 *
 *  @remark Error_Info comes from dw_start_watch_displays()
 */
Error_Info *
dw_redetect_displays() {
   bool debug = false || debug_locks;
   DBGTRC_STARTING(debug, TRACE_GROUP, "all_display_refss=%p", all_display_refs);
   DECORATED_SYSLOG(DDCA_SYSLOG_NOTICE, "Display redetection starting.");

   Error_Info * err = NULL;
   DDCA_Display_Event_Class enabled_classes = DDCA_EVENT_CLASS_NONE;
   DDCA_Status active_rc = dw_get_active_watch_classes(&enabled_classes);
   DDCA_Status stop_watch_rc = DDCRC_OK;
   if (active_rc == DDCRC_OK) {
      DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "Calling ddc_stop_watch_displays()");
      stop_watch_rc = dw_stop_watch_displays(/*wait*/ true, &enabled_classes);
      DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "ddc_stop_watch_displays() returned %s",
                                            psc_name(stop_watch_rc));
      if (stop_watch_rc != DDCRC_OK)
         DECORATED_SYSLOG(DDCA_SYSLOG_WARNING, "ddc_stop_watch_displays() returned %s",
                                      psc_name(stop_watch_rc));
      // stop watch rc != 0 indicates watch displays not running
   }

   if (use_drm_connector_states)
      redetect_drm_connector_states();

   err = ddc_redetect_displays();
   if (err) {
      DECORATED_SYSLOG(DDCA_SYSLOG_ERROR, "ddc_redetect_displays() returned %s",
                                          errinfo_summary(err));
   }

   if (active_rc == DDCRC_OK && stop_watch_rc==DDCRC_OK && !err) {
      err = dw_start_watch_displays(enabled_classes);
      if (err)
         DECORATED_SYSLOG(DDCA_SYSLOG_WARNING, "dw_start_watch_displays() returned %s",
                                           errinfo_summary(err));
   }
   else {
      if (active_rc != DDCRC_OK)
         DECORATED_SYSLOG(DDCA_SYSLOG_WARNING,
               "watch displays not started because no prior watch classes detected");
      if (stop_watch_rc != DDCRC_OK)
         DECORATED_SYSLOG(DDCA_SYSLOG_WARNING,
               "watch displays not restarted because dw_stop_watch_displays() failed");
   }

   DECORATED_SYSLOG(DDCA_SYSLOG_NOTICE, "Display redetection finished.");
   DBGTRC_RET_ERRINFO(debug, TRACE_GROUP, err, "all_displays=%p, all_displays->len = %d",
                                   all_display_refs, all_display_refs->len);
   return err;
}


/** Returns the current Display Watch parameter settings in a
 *  buffer provided by the caller.
 *
 *  @param settings  #DDCA_DW_Settings struct to fill in
 */
void dw_get_display_watch_settings(DDCA_DW_Settings * settings) {
   assert(settings);
   // settings->watch_mode = dw_watch_mode;

   // settings->udev_watch_interval_millisec   = udev_watch_loop_millisec;
   settings->poll_watch_interval_millisec    = poll_watch_loop_millisec;
   settings->xevent_watch_interval_millisec  = xevent_watch_loop_millisec;

   settings->initial_stabilization_millisec  = initial_stabilization_millisec;
   settings->stabilization_poll_millisec     = stabilization_poll_millisec;

   settings->watch_retry_interval_millisec = retry_thread_sleep_factor_millisec;
}


/** Updates Display Watch tuning parameters
 *
 *  The intervals must be nonzero: a 0 poll or retry interval would reach
 *  dw_split_sleep(), which asserts a positive time.  The initial stabilization
 *  delay may be 0, meaning no delay.  If any interval is 0, no setting is
 *  changed.
 *
 *  @param settings  #DDCA_DW_Settings struct containing the parameters
 *  @retval DDCRC_OK
 *  @retval DDCRC_ARG  an interval is 0
 */
DDCA_Status dw_set_display_watch_settings(DDCA_DW_Settings * settings) {
   assert(settings);
   DDCA_Status ddcrc = DDCRC_OK;

   if (settings->poll_watch_interval_millisec   == 0 ||
       settings->xevent_watch_interval_millisec == 0 ||
       settings->stabilization_poll_millisec    == 0 ||
       settings->watch_retry_interval_millisec  == 0)
   {
      ddcrc = DDCRC_ARG;
   }
   else {
      // udev_watch_loop_millisec   =     settings->udev_watch_udev_interval_millisec;
      poll_watch_loop_millisec   =     settings->poll_watch_interval_millisec;
      xevent_watch_loop_millisec =     settings->xevent_watch_interval_millisec;

      initial_stabilization_millisec = settings->initial_stabilization_millisec;
      stabilization_poll_millisec =    settings->stabilization_poll_millisec;

      retry_thread_sleep_factor_millisec = settings->watch_retry_interval_millisec;
   }

   return ddcrc;
}


void init_dw_main() {
   RTTI_ADD_FUNC(dw_get_active_watch_classes);
   RTTI_ADD_FUNC(dw_redetect_displays);
   RTTI_ADD_FUNC(dw_start_watch_displays);
   RTTI_ADD_FUNC(dw_stop_watch_displays);
   RTTI_ADD_FUNC(is_watch_mode_udev_available);
   RTTI_ADD_FUNC(is_watch_mode_x11_available);
   RTTI_ADD_FUNC(resolve_watch_mode);
}
