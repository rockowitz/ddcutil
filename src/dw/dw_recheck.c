/** @file dw_recheck.c
 *
 *  Process the queue of display references added in
 *  the main loop for which DDC communication was not
 *  immediately detected as enabled.
 */

// Copyright (C) 2025-2026 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <glib-2.0/glib.h>

#include "public/ddcutil_types.h"

#include "util/dbus_util.h"
#include "util/timestamp.h"
#include "util/traced_function_stack.h"

#include "base/core.h"
#include "base/displays.h"
#include "base/rtti.h"
#include "base/sleep.h"

#include "ddc/ddc_displays.h"
#include "ddc/ddc_initial_checks.h"

#include "dw_common.h"
#include "dw_dref.h"
#include "dw_status_events.h"

#include "dw_recheck.h"
#include "ddc/ddc_open_close.h"

static DDCA_Trace_Group TRACE_GROUP = DDCA_TRC_CONN;


#ifdef UNUSED
static int simple_ipow(int base, int exponent) {
   assert(exponent >= 0);
   int result = 1;
   for (int i = 0; i < exponent; i++) {
      result = result * base;
   }
   return result;
}
#endif


void dw_free_recheck_displays_data(Recheck_Displays_Data * rdd) {
   if (rdd) {
      assert( memcmp(rdd->marker, RECHECK_DISPLAYS_DATA_MARKER, 4) == 0 );
      rdd->marker[3] = 'x';
      free(rdd);
   }
}



static void emit_recheck_debug_msg(
      bool debug,
      DDCA_Syslog_Level syslog_level,
      const char * format, ...)
{
   va_list args;
   va_start(args, format);
   char buffer[200];
   vsnprintf(buffer, 200, format, args);
   va_end(args);

#ifdef OLD
   DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "%s", buffer);
   SYSLOG2(syslog_level, "%s", buffer);
#endif
   DUAL_MSGNV(debug, syslog_level, "%s", buffer);
}


//
// Recheck Queue
//

typedef struct {
   Display_Ref*  dref;
   uint64_t      initial_ts_nanos;
   int           sleepctr;
} Recheck_Queue_Entry;


static void dw_free_recheck_queue_entry(Recheck_Queue_Entry * entry) {
   g_atomic_int_set(&entry->dref->recheck_pending, 0);
   free(entry);
}


GAsyncQueue *  recheck_queue = NULL;
// GMutex *  recheck_queue_mutex = NULL;

static GAsyncQueue *
init_recheck_queue() {
   bool debug = false;
   DBGTRC_EXECUTED(debug, TRACE_GROUP, "");
   DECORATED_SYSLOG(DDCA_SYSLOG_NOTICE, "Executing");

   recheck_queue = g_async_queue_new();
   return recheck_queue;
}


// Both the producer and consumer must have stopped. Redetection frees
// the display refs held by any entries the manager did not pick up.
void dw_clear_recheck_queue(void) {
   bool debug = false;
   DBGTRC_EXECUTED(debug, TRACE_GROUP, "recheck_queue=%p", recheck_queue);
   Recheck_Queue_Entry * entry;
   while ((entry = g_async_queue_try_pop(recheck_queue)) != NULL)
      dw_free_recheck_queue_entry(entry);
}


static void destroy_recheck_queue() {
   bool debug = false;
   DBGTRC_EXECUTED(debug, TRACE_GROUP,"recheck_queue=%p", recheck_queue);
   if (recheck_queue) {
      dw_clear_recheck_queue();
      g_async_queue_unref(recheck_queue);
      recheck_queue = NULL;
   }
}


// The initial scan may see EDID and a responsive DDC address before
// Get VCP works. EDID can then stay present without any hotplug event.
bool dw_needs_initial_recheck(Display_Ref * dref) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "dref=%s", dref_repr_t(dref));
   bool candidate = false;

   if (DREF_IO_MODE(dref) != DDCA_IO_I2C || dref->dispno != DISPNO_INVALID ||
       !(dref->flags & DREF_DDC_COMMUNICATION_CHECKED) ||
       (dref->flags & (DREF_DDC_COMMUNICATION_WORKING | DREF_TRANSIENT | DREF_MMK_IGNORED | DREF_DDC_BUSY)))
      goto bye;

   g_mutex_lock(&dref->disconnect_mutex);
   I2C_Bus_Info * bus = dref->detail;
   candidate = !dref->disconnected && bus && !bus->removed &&
               (bus->flags & I2C_BUS_ADDR_X37) &&
               !(bus->flags & (I2C_BUS_LAPTOP | I2C_BUS_DDC_DISABLED));
   g_mutex_unlock(&dref->disconnect_mutex);

bye:
   DBGTRC_RET_BOOL(debug, TRACE_GROUP, candidate, "");
   return candidate;
}


/** Adds a display reference to the recheck queue
 *
 *  @param dref display reference
 */
void dw_put_recheck_queue(Display_Ref* dref) {
   if (!g_atomic_int_compare_and_exchange(&dref->recheck_pending, 0, 1))
      return;
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_CONN, "dref=%s", dref_reprx_t(dref));
   DECORATED_SYSLOG(DDCA_SYSLOG_NOTICE, "Executing. dref=%s", dref_reprx_t(dref));

   Recheck_Queue_Entry * entry = calloc(1, sizeof(Recheck_Queue_Entry));
   entry->dref = dref;
   entry->initial_ts_nanos = cur_realtime_nanosec();
   entry->sleepctr = 0;

   // g_mutex_lock(recheck_queue_mutex);
   g_async_queue_push(recheck_queue, entry);
   // g_mutex_unlock(recheck_queue_mutex);

   DBGTRC_DONE(debug, DDCA_TRC_CONN, "");
}

//
// Caller holds master_dw_mutex to serialize with probes and removals.
void dw_recheck_retained_displays(Bit_Set_256 retained) {
   g_mutex_lock(&all_display_refs_mutex);
   for (guint i = 0; all_display_refs && i < all_display_refs->len; i++) {
      Display_Ref * ref = g_ptr_array_index(all_display_refs, i);
      if (dw_needs_initial_recheck(ref) && bs256_contains(retained, DREF_BUSNO(ref)))
         dw_put_recheck_queue(ref);
   }
   g_mutex_unlock(&all_display_refs_mutex);
}



#ifdef NO
typedef struct {
   GArray *    deferred_event_queue;
   GMutex *    deferred_event_queue_mutex;
} Recheck_Displays_Data;
#endif

//
// Function used by both the current algorithm and the new one
//

/** Waits, up to a bound, for the watch thread to finish processing any
 *  pending screen change event before a recheck acquires master_dw_mutex.
 *
 *  A recheck probe of a display whose DDC is not yet responsive can hold
 *  master_dw_mutex for seconds (DDC retries with sleeps).  Without this
 *  deferral, a probe started just before a screen change event arrives -
 *  or queued ahead of the watch thread on the mutex - stalls hotplug event
 *  processing exactly when events are most frequent, e.g. just after
 *  resume from sleep.  The wait is bounded so that a pathological stream
 *  of events cannot postpone rechecks indefinitely; on timeout the caller
 *  simply blocks on the mutex as before.
 */
STATIC void dw_defer_recheck_while_event_pending() {
   const int max_deferral_millis   = 10000;
   const int check_interval_millis = 100;
   int deferred_millis = 0;
   while (dw_event_processing_pending && !terminate_watch_thread &&
          deferred_millis < max_deferral_millis)
   {
      dw_split_sleep(check_interval_millis);
      deferred_millis += check_interval_millis;
   }
}


// Both recheck algorithms wait outside master_dw_mutex so the watch thread
// can process hotplug events. Only a successful caller owns the mutex.
bool dw_lock_for_recheck(Display_Ref * dref) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "dref=%s", dref_repr_t(dref));
   bool locked = false;

   while (!terminate_watch_thread) {
      dw_defer_recheck_while_event_pending();
      dw_wait_while_sleep_cycle_open();
      if (terminate_watch_thread)
         break;

      DBGTRC_NOPREFIX(debug, TRACE_GROUP, "Locking master_dw_mutex, thread_id = %d", TID());
      g_mutex_lock(&master_dw_mutex);
#ifdef USE_DBUS
      // PrepareForSleep may have arrived while we waited for the mutex.
      if (ldbus_in_open_sleep_cycle(NULL)) {
         DBGTRC_NOPREFIX(debug, TRACE_GROUP, "Unlocking master_dw_mutex, thread_id = %d", TID());
         g_mutex_unlock(&master_dw_mutex);
         continue;
      }
#endif
      g_mutex_lock(&dref->disconnect_mutex);
      bool disconnected = dref->disconnected;
      g_mutex_unlock(&dref->disconnect_mutex);
      locked = !terminate_watch_thread && !disconnected;
      if (!locked) {
         DBGTRC_NOPREFIX(debug, TRACE_GROUP, "Unlocking master_dw_mutex, thread_id = %d", TID());
         g_mutex_unlock(&master_dw_mutex);
      }
      break;
   }

   DBGTRC_RET_BOOL(debug, TRACE_GROUP, locked, "");
   return locked;
}


/** Perform initial checks on a Display_Ref being rechecked.
 *
 *  Locks the display ref, performs initial checks,
 *  then unlocks.
 *
 *  @param  dref   display reference
 *  @retval Error_Info(DDCRC_LOCKED)  from dref_lock()
 *
 *  from initial_checks_by_dref()
 *  DDCRC_DISCONNECTED
 *  from ddc_open_display()
 *  from initial_checks_by_dref(), _by_dh
 *  if DDCRC_OK, need to check DREF_COMMNICATION_WORKING
 */
STATIC Error_Info *
dw_recheck_dref(Display_Ref * dref) {
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_NONE, "dref=%s", dref_reprx_t(dref));
   Error_Info * err = NULL;

   DDCA_Status ddcrc = dref_lock(dref);
   if (ddcrc != 0) {
      err = ERRINFO_NEW(ddcrc, "dref_lock() failed for %s", dref_reprx_t(dref));
      DECORATED_SYSLOG(DDCA_SYSLOG_ERROR, "dref_lock() failed for %s", dref_reprx_t(dref));
   }
   else {
      DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "Obtained lock on %s:", dref_reprx_t(dref));
      err = ddc_initial_checks_by_dref(dref, false);
      dref_unlock(dref);
      DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "Released lock on %s:", dref_reprx_t(dref));
   }

   DBGTRC_RET_ERRINFO(debug, DDCA_TRC_NONE, err, "");
   return err;
}


// START NEW

static GAsyncQueue * finished_worker_queue = NULL;

GAsyncQueue *
init_finished_worker_queue() {
   finished_worker_queue = g_async_queue_new();
   return finished_worker_queue;
}


/**
 *  Runs in the worker thread
 */
Error_Info *
dw_recheck_and_emit( Recheck_Queue_Entry* rqe) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "rqe->dref=%s", dref_repr_t(rqe->dref));
   Error_Info * err = NULL;
   uint64_t cur_time_nanos = cur_realtime_nanosec();

   // DBGTRC_NOPREFIX(debug, TRACE_GROUP, "Locking master_dw_mutex, thread_id = %d", TID());
   // g_mutex_lock(&master_dw_mutex);

    Display_Ref * dref = rqe->dref;
    err = dw_recheck_dref(dref);    // <===
    DBGTRC_NOPREFIX(false, DDCA_TRC_NONE, "after dw_recheck_dref(), dref->flags=%s",
          interpret_dref_flags_t(dref->flags));
    // dbgrpt_display_ref(dref,false,2);
    // I2C_Bus_Info * businfo = (I2C_Bus_Info *) dref->detail;

    if (!err) {
       // success path
       if (dref->flags&DREF_DDC_COMMUNICATION_WORKING) {
          emit_recheck_debug_msg(debug, DDCA_SYSLOG_NOTICE,
              "ddc became enabled for %s after %ld milliseconds",
               dref_reprx_t(dref), NANOS2MILLIS(cur_realtime_nanosec() - rqe->initial_ts_nanos));
          dw_assign_display_number(dref);

          DBGTRC_NOPREFIX(false, DDCA_TRC_NONE, "locking process_event_mutex");
          g_mutex_lock(&process_event_mutex);
          dw_emit_or_queue_display_status_event(
                DDCA_EVENT_DDC_ENABLED,
                dref->drm_connector,
                dref,
                dref->io_path,
                NULL);    //  deferred_event_queue);
          g_mutex_unlock(&process_event_mutex);
          DBGTRC_NOPREFIX(false, DDCA_TRC_NONE, "unlocked process_event_mutex");
          // dw_free_recheck_queue_entry(rqe);
       }

       else {
          DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE,
                 "ddc still not enabled for %s, sleepctr=%d ",
                 dref_reprx_t(rqe->dref), rqe->sleepctr);
          // rqe->sleepctr++;   // not here
          // g_async_queue_push(recheck_queue, rqe);
       }
       // .. ERRINFO_FREE_WITH_REPORT(err, IS_DBGTRC(debug, DDCA_TRC_NONE) ||  is_report_ddc_errors_enabled() );
    }
    else if (err->status_code == DDCRC_DISCONNECTED) {
          emit_recheck_debug_msg(debug, DDCA_SYSLOG_NOTICE,
              "Display %s no longer detected after %"PRIu64" milliseconds",
              dref_reprx_t(dref),
              NANOS2MILLIS(cur_time_nanos - rqe->initial_ts_nanos));
          g_mutex_lock(&all_display_refs_mutex);
          dref->dispno = DISPNO_REMOVED;
          g_mutex_unlock(&all_display_refs_mutex);
          DBGTRC_NOPREFIX(false, DDCA_TRC_NONE, "locking process_event_mutex");
          g_mutex_lock(&process_event_mutex);
          dw_emit_or_queue_display_status_event(
                DDCA_EVENT_DISPLAY_DISCONNECTED,
                dref->drm_connector,
                dref,
                dref->io_path,
                NULL);   //                    rdd->deferred_event_queue);
          g_mutex_unlock(&process_event_mutex);
          DBGTRC_NOPREFIX(false, DDCA_TRC_NONE, "unlocked process_event_mutex");
          // dw_free_recheck_queue_entry(rqe);
    }
    else {
       // its a real error
       DBGTRC_NOPREFIX(true, DDCA_TRC_NONE, "Unexpected errors examining %s: %s",
             dref_repr_t(dref), errinfo_summary(err));
       // ERRINFO_FREE_WITH_REPORT(err, IS_DBGTRC(debug, DDCA_TRC_NONE) ||  is_report_ddc_errors_enabled() || true );
    }

    // DBGTRC_NOPREFIX(debug, TRACE_GROUP, "Unlocking master_dw_mutex, thread_id = %d", TID());
    // g_mutex_unlock(&master_dw_mutex);

    DBGTRC_RET_ERRINFO(debug, TRACE_GROUP, err, "");
    return err;
 }


/** Worker thread for checking if communication has become enabled
 *  on a single DIsplay Ref
 *
 *  @param  data  pointer to a RecheckQueueEntry struct
 */
// NEW
gpointer dw_worker_thread_func(gpointer data) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "data=%p", data);
   Recheck_Queue_Entry *  rqe = (Recheck_Queue_Entry*) data;
   Display_Ref * dref = rqe->dref;
   const int max_sleepctr      = 4;

   bool retry = true;
    while (!terminate_watch_thread && retry) {
       int sleep_ms = retry_thread_sleep_factor_millisec * (1 << rqe->sleepctr);
       dw_split_sleep(sleep_ms);
       if (!dw_lock_for_recheck(dref))
          break;

       Error_Info * err = dw_recheck_and_emit(rqe);
       DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "after dw_recheck_and_emit(), dref->flags=%s",
             interpret_dref_flags_t(dref->flags));

       int tries = rqe->sleepctr + 1;
       if (ERRINFO_STATUS(err) == DDCRC_DISCONNECTED) {
          DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE,
                "Display %s has become disconnected, will be handled on next iteration of main watch loop",
                dref_repr_t(dref));
          errinfo_free(err);
          retry = false;
       }
       else if (!err && (dref->flags & DREF_DDC_COMMUNICATION_WORKING)) {
          DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "DDC communication for %s became enabled on attempt %d.",
                dref_repr_t(dref), tries);
          retry = false;
       }
       else {
          // Errors and probes that leave the working flag clear share the same retry budget.
          ERRINFO_FREE_WITH_REPORT(err, IS_DBGTRC(debug, DDCA_TRC_NONE) || is_report_ddc_errors_enabled());
          if (rqe->sleepctr >= max_sleepctr) {
             emit_recheck_debug_msg(debug, DDCA_SYSLOG_NOTICE,
                   "ddc did not become enabled for %s after %d retries",
                   dref_reprx_t(dref), max_sleepctr);
             DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "DDC communication for %s did not become enabled after %d tries.",
                   dref_repr_t(dref), tries);
             retry = false;
          }
          else {
             DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "ddc still not enabled for %s after attempt %d.  Retrying",
                   dref_reprx_t(dref), tries);
          }
       }

       DBGTRC_NOPREFIX(debug, TRACE_GROUP, "Unlocking master_dw_mutex, thread_id = %d", TID());
       g_mutex_unlock(&master_dw_mutex);
       rqe->sleepctr++;
    }

    g_async_queue_push(finished_worker_queue, g_thread_self());
    DBGTRC_DONE(debug, TRACE_GROUP, "terminating recheck worker thread");
    free_current_traced_function_stack();
    return rqe;
}


// NEW
gpointer dw_manager_recheck_thread_func(gpointer data) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "data=%p", data);
   Recheck_Displays_Data*  rdd = (Recheck_Displays_Data *) data;
   //  init_recheck_queue();  done by caller

   GPtrArray* worker_threads = g_ptr_array_new();
   init_finished_worker_queue();
   int pop_interval_millis = 100;
   uint64_t pop_interval_micros = MILLIS2MICROS(pop_interval_millis);

   bool retry = true;
   while (!terminate_watch_thread && retry) {
      // check if any worker threads have terminated
      // if so, note its return value and remove it from worker_threads array
      GThread * done_worker = NULL;
      while ((done_worker = g_async_queue_try_pop(finished_worker_queue)) != NULL) {
         g_ptr_array_remove(worker_threads, done_worker);
         gpointer retval = g_thread_join(done_worker);   // consumes the thread reference
         Recheck_Queue_Entry * rqe = (Recheck_Queue_Entry*) retval;
         DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "Joined terminated worker thread %p, retval=%p", done_worker, retval);
         dw_free_recheck_queue_entry(rqe);
      }

      Recheck_Queue_Entry* rqe = g_async_queue_timeout_pop(recheck_queue, pop_interval_micros);
      if (rqe)  {  // pop
         // create and start worker thread
         GThread * worker_thread = g_thread_new(
               "recheck_worker_thread",             // optional thread name
               dw_worker_thread_func, (void*) rqe);
         g_ptr_array_add(worker_threads, worker_thread);
         DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "Started worker_thread = %p", worker_thread);
         DECORATED_SYSLOG(DDCA_SYSLOG_NOTICE, "libddcutil recheck worker_thread %p started", worker_thread);
      }
   }

   // join any remaining threads
   while (worker_threads->len > 0) {
         GThread* worker_thread = g_ptr_array_index(worker_threads, 0);
         gpointer retval = g_thread_join(worker_thread);   // returns eventually
         Recheck_Queue_Entry * rqe = (Recheck_Queue_Entry*) retval;
         DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "Joined terminated worker thread %p, retval=%p", worker_thread, retval);
         dw_free_recheck_queue_entry(rqe);
         g_ptr_array_remove_index(worker_threads, 0);
   }

   g_ptr_array_free(worker_threads, true);
   g_async_queue_unref(finished_worker_queue);
   finished_worker_queue = NULL;

   dw_free_recheck_displays_data(rdd);   // actually just a free()
   DBGTRC_DONE(debug, TRACE_GROUP, "terminating recheck manager thread");
   free_current_traced_function_stack();
   // recheck_thread_active = false;
   return NULL;     // terminates thread
}
// END NEW


// TODO: make code conform to doc
/** Function that executes in the recheck thread to check if DDC
 *  communication has become enabled for newly added display refs for which
 *  DDC communication was not initially detected as working.
 *
 *  @param   data  pointer to a #Recheck_Displays_Data struct
 *
 *  At increasing time intervals, each display ref is checked to see if DDC
 *  communication is working.  If so, a #DDC_Display_Status event of type
 *  #DDCA_EVENT_DDC_ENABLED is emitted, and the display ref is removed from
 *  from the array.
 *
 *  The time intervals are calculated as follows. The intervals are numbered
 *  from 0. The base interval is global variable #retry_thread_sleep_factor_millis.
 *  An adjustment factor is calculated as 2**i, where i is the interval number,
 *  i.e. 1, 2, 4, 8 etc.
 *
 *  The thread terminates when either all display refs have been removed from
 *  the array because communication has succeeded, or because the maximum of
 *  sleep intervals have occurred, i.e. until a total of
 *  (1+2+4+8)*retry_thread_sleep_factor_millis milliseconds have been slept.
 *
 *  On termination the **displays to recheck** array is freed.  Note that the
 *  display references themselves are not; display references are persistent.
 */
gpointer dw_recheck_displays_func(gpointer data) {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "data=%p", data);
   Recheck_Displays_Data*  rdd = (Recheck_Displays_Data *) data;
   // recheck_thread_active = true;

   // GPtrArray * displays_to_recheck = g_ptr_array_new();
#ifdef DEBUG
   for (int ndx = 0; ndx < displays_to_recheck->len; ndx++) {
      Display_Ref * dref = g_ptr_array_index(displays_to_recheck, ndx);
      DBGMSG("dref=%s", dref_reprx_t(dref));
   }
#endif

   GQueue * to_check_again = g_queue_new();

   int sleep_interval_millis = 200;    // temp
   int max_sleep_time_millis = 3000;
   int pop_interval_millis   = 100;

   while (!terminate_watch_thread) {
      SLEEP_MILLIS_WITH_SYSLOG(sleep_interval_millis, "Recheck interval");   // move to end of loop
      uint64_t cur_time_nanos = cur_realtime_nanosec();

      Recheck_Queue_Entry* rqe = NULL;
      while (!rqe && !terminate_watch_thread) {
         while (g_queue_get_length(to_check_again) > 0) {
            rqe = g_queue_pop_head(to_check_again);
            g_async_queue_push_front(recheck_queue, rqe);
         }
         rqe = NULL;
         uint64_t pop_interval_micros = MILLIS2MICROS(pop_interval_millis);
         rqe = g_async_queue_timeout_pop(recheck_queue, pop_interval_micros);
         if (terminate_watch_thread) {
            if (rqe) {
               dw_free_recheck_queue_entry(rqe);
               rqe = NULL;
            }
        }
      }
      // rqe is NULL here only if terminate_watch_thread was observed set in
      // the pop loop.  Test rqe rather than re-reading the flag: a fresh
      // read is an independent atomic load that could diverge from the one
      // that ended the loop, and a re-read that races to true here would
      // leak a successfully popped rqe.  A non-NULL rqe proceeds; the
      // deferral check below still notices termination and frees it.
      if (!rqe) {
         DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "terminating recheck thread execution");
         break;
      }

      // check if max recheck time has elapsed
      if (cur_time_nanos > rqe->initial_ts_nanos + MILLIS2NANOS(max_sleep_time_millis)) {
         emit_recheck_debug_msg(debug, DDCA_SYSLOG_NOTICE,
               "ddc did not become enabled for %s after %d milliseconds",
                dref_reprx_t(rqe->dref), max_sleep_time_millis);
         dw_free_recheck_queue_entry(rqe);
         continue;
      }

      Display_Ref * dref = rqe->dref;
      if (!dw_lock_for_recheck(dref)) {
         dw_free_recheck_queue_entry(rqe);
         continue;
      }

      Error_Info * err = dw_recheck_dref(dref);
      DBGTRC_NOPREFIX(false, DDCA_TRC_NONE, "after dw_recheck_dref(), dref->flags=%s",
            interpret_dref_flags_t(dref->flags));
      // dbgrpt_display_ref(dref,false,2);
      if (!err) {
         if (dref->flags & DREF_DDC_COMMUNICATION_WORKING) {
            emit_recheck_debug_msg(debug, DDCA_SYSLOG_NOTICE,
                "ddc became enabled for %s after %ld milliseconds",
                 dref_reprx_t(dref), NANOS2MILLIS(cur_realtime_nanosec() - rqe->initial_ts_nanos));
            dw_assign_display_number(dref);

            DBGTRC_NOPREFIX(false, DDCA_TRC_NONE, "locking process_event_mutex");
            g_mutex_lock(&process_event_mutex);
            dw_emit_or_queue_display_status_event(
                  DDCA_EVENT_DDC_ENABLED,
                  dref->drm_connector,
                  dref,
                  dref->io_path,
                  NULL);    //  deferred_event_queue);
            g_mutex_unlock(&process_event_mutex);
            DBGTRC_NOPREFIX(false, DDCA_TRC_NONE, "unlocked process_event_mutex");
            dw_free_recheck_queue_entry(rqe);
         }
         else {
            // dw_recheck_dref() can succeed while DDC communication is still
            // not working.  Emitting DDCA_EVENT_DDC_ENABLED in that state
            // would trip the assert in dw_create_display_status_event(); in
            // releases before the assert (and before the wrong-constant fix
            // in commit 94b0a03b) it produced a DDCA_EVENT_DDC_ENABLED event
            // misleadingly reporting ddc working: false
            // (https://bugs.kde.org/show_bug.cgi?id=517290).  Requeue for
            // another attempt; the max recheck time test above bounds the
            // retries.
            DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE,
                   "ddc still not enabled for %s after %d milliseconds, retrying ...",
                   dref_reprx_t(rqe->dref), sleep_interval_millis);
            g_queue_push_head(to_check_again, rqe);
         }
      }
      else {
         if (err->status_code == DDCRC_DISCONNECTED) {
            emit_recheck_debug_msg(debug, DDCA_SYSLOG_NOTICE,
                "Display %s no longer detected after %"PRIu64" milliseconds",
                dref_reprx_t(dref),
                NANOS2MILLIS(cur_time_nanos - rqe->initial_ts_nanos));

            g_mutex_lock(&all_display_refs_mutex);
            dref->dispno = DISPNO_REMOVED;
            g_mutex_unlock(&all_display_refs_mutex);
             dw_emit_or_queue_display_status_event(
                   DDCA_EVENT_DISPLAY_DISCONNECTED,
                   dref->drm_connector,
                   dref,
                   dref->io_path,
                   NULL);   //                    rdd->deferred_event_queue);
             dw_free_recheck_queue_entry(rqe);
         }
         else {
            DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE,
                   "ddc still not enabled for %s after %d milliseconds, retrying ...",
                   dref_reprx_t(rqe->dref), sleep_interval_millis);
            g_queue_push_head(to_check_again, rqe);
         }
         ERRINFO_FREE_WITH_REPORT(err, IS_DBGTRC(debug, DDCA_TRC_NONE) ||  is_report_ddc_errors_enabled() );
      }

      DBGTRC_NOPREFIX(debug, TRACE_GROUP, "Unlocking master_dw_mutex, thread_id = %d", TID());
      g_mutex_unlock(&master_dw_mutex);
   }

   if (terminate_watch_thread) {
      DUAL_MSGN(debug, DDCA_SYSLOG_NOTICE, "recheck thread terminating because watch thread terminated");

      // free what's left on the queues
      while (g_queue_get_length(to_check_again) > 0) {
         Recheck_Queue_Entry * rqe = g_queue_pop_head(to_check_again);
         emit_recheck_debug_msg(debug, DDCA_SYSLOG_ERROR,
               "Flushing to_check_again entry for %s",
                  dref_reprx_t(rqe->dref));
         dw_free_recheck_queue_entry(rqe);
      }
      while (true) {
         Recheck_Queue_Entry * rqe = g_async_queue_try_pop(recheck_queue);
         if (!rqe)
            break;
         emit_recheck_debug_msg(debug, DDCA_SYSLOG_ERROR,
               "Flushing recheck_queue entry for %s",
                  dref_reprx_t(rqe->dref));
         dw_free_recheck_queue_entry(rqe);
      }
   }

   g_queue_free(to_check_again);
   dw_free_recheck_displays_data(rdd);   // actually just a free()
   DBGTRC_DONE(debug, TRACE_GROUP, "terminating recheck thread");
   free_current_traced_function_stack();
   // recheck_thread_active = false;
   g_thread_exit(NULL);
   return NULL;     // no effect, but avoids compiler error
}


void init_dw_recheck() {
   bool debug = false;
   DBGTRC_EXECUTED(debug, TRACE_GROUP, "");
   init_recheck_queue();
   RTTI_ADD_FUNC(dw_clear_recheck_queue);
   RTTI_ADD_FUNC(dw_needs_initial_recheck);
   RTTI_ADD_FUNC(dw_lock_for_recheck);
   RTTI_ADD_FUNC(dw_recheck_and_emit);
   RTTI_ADD_FUNC(dw_worker_thread_func);
   RTTI_ADD_FUNC(dw_manager_recheck_thread_func);
   RTTI_ADD_FUNC(dw_put_recheck_queue);
   RTTI_ADD_FUNC(dw_recheck_dref);
   RTTI_ADD_FUNC(dw_recheck_displays_func);
   RTTI_ADD_FUNC(init_dw_recheck);
   RTTI_ADD_FUNC(terminate_dw_recheck);
}


void terminate_dw_recheck() {
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "");
   destroy_recheck_queue();
   DBGTRC_DONE(debug, TRACE_GROUP, "");
}

