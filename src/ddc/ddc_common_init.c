/** @file ddc_common_init.c
 *  Initialization that must be performed very early by both ddcutil and libddcutil
 */

// Copyright (C) 2021-2026 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

// Contains initialization functions extracted from main.c so they can
// be shared with libmain/api.base.c

#include "config.h"

#include <assert.h>
#include <errno.h>
#include <glib-2.0/glib.h>
#include <stdbool.h>

#include "util/debug_util.h"
#ifdef USE_LIBDRM
#include "util/drm_card_connector_util.h"
#endif
#ifdef ENABLE_FAILSIM
#include "util/failsim.h"
#endif
#include "util/linux_util.h"
#include "util/report_util.h"
#include "util/string_util.h"
#include "util/subprocess_util.h"
#include "util/sysfs_i2c_util.h"
#include "util/timestamp.h"
#include "util/traced_function_stack.h"

#include "base/core.h"
#include "base/dsa2.h"
#ifdef USE_LIBDRM
#include "base/drm_connector_state.h"
#endif
#include "base/flock.h"
#include "base/i2c_bus_base.h"
#include "base/parms.h"
#include "base/per_display_data.h"
#include "base/per_thread_data.h"
#include "base/rtti.h"
#include "base/stats.h"
#include "base/tuned_sleep.h"

#include "sysfs/sysfs_simple.h"
#include "sysfs/sysfs_base.h"
#ifdef USE_LIBDRM
#include "sysfs/sysfs_sys_drm_connector.h"
#endif

#include "vcp/persistent_capabilities.h"

#include "i2c/i2c_bus_collections.h"
#include "i2c/i2c_bus_core.h"
#include "i2c/i2c_x37.h"
#include "i2c/i2c_bus_open_close.h"
#include "i2c/i2c_bus_sysfs.h"
#include "i2c/i2c_edid.h"
#include "i2c/i2c_execute.h"
#include "i2c/i2c_strategy_dispatcher.h"

#include "ddc_displays.h"
#include "ddc_initial_checks.h"
#include "ddc_multi_part_io.h"
#include "ddc_phantom_displays.h"
#include "ddc_serialize.h"
#include "ddc_services.h"
#include "ddc_try_data.h"
#include "ddc_vcp.h"

#ifdef WATCH_DISPLAYS
#include "dw/dw_common.h"
#include "dw/dw_main.h"
#include "dw/dw_poll.h"
#include "dw/dw_udev.h"
#endif

#include "ddc_common_init.h"


// more naturally in ahi_base.c, but that would violate layering
bool enable_ddci_init_check_dev_i2c_devices_rw = DEFAULT_ENABLE_EARLY_PERMISSION_CHECKS;

/** Assembles a #Error_Info struct and appends it to an array.
 *
 *  @param errinfo_accumulator  array of #Error_Info
 *  @param func                 function generating the error
 *  @param errcode              status code
 *  @param format               msg template
 *  @param ...                  substitution arguments
 */
STATIC void
emit_init_tracing_error(
      GPtrArray*   errinfo_accumulator,
      const char * func,
      DDCA_Status  errcode,
      const char * format, ...)
{
   assert(errinfo_accumulator);
   va_list args;
   va_start(args, format);
   char buffer[200];
   vsnprintf(buffer, 200, format, args);
   va_end(args);
   g_ptr_array_add(errinfo_accumulator, errinfo_new(errcode, func, "%s", buffer));
}


void
i2c_discard_caches(Cache_Types caches) {
   bool debug = false;
   if (caches & CAPABILITIES_CACHE) {
      DBGMSF(debug, "Erasing capabilities cache");
      delete_capabilities_file();
   }
   if (caches & DISPLAYS_CACHE) {
      DBGMSF(debug, "Erasing displays cache");
      ddc_erase_displays_cache();
   }
   if (caches & DSA2_CACHE) {
      DBGMSF(debug, "Erasing dynamic sleep cache");
      dsa2_erase_persistent_stats();
   }
}

/** Initialize the traced function subsystem.
 *
 *  @param  parsed_cmd
 *  @return Error_Info instance if error
 *
 *  @remark
 *  This function is called directly from main.c and ahi_base.c because
 *  tracing has to be initialized early.
 */
Error_Info *
init_tracing(Parsed_Cmd * parsed_cmd)
{
   bool debug = false;
   Error_Info * result = NULL;
   GPtrArray* errinfo_accumulator = g_ptr_array_new_with_free_func((GDestroyNotify) errinfo_free);
   DBGF(debug, "Starting.");
   if (parsed_cmd->flags & CMD_FLAG_TIMESTAMP_TRACE)    // timestamps on debug and trace messages?
       dbgtrc_show_time = true;                         // extern in core.h
   if (parsed_cmd->flags & CMD_FLAG_WALLTIME_TRACE)     // wall timestamps on debug and trace messages?
       dbgtrc_show_wall_time = true;                    // extern in core.h
   if (parsed_cmd->flags & CMD_FLAG_THREAD_ID_TRACE)    // thread id on debug and trace messages?
       dbgtrc_show_thread_id = true;                    // extern in core.h
   if (parsed_cmd->flags & CMD_FLAG_PROCESS_ID_TRACE)   // process id on debug and trace messages?
       dbgtrc_show_process_id = true;                   // extern in core.h
   if (parsed_cmd->flags & CMD_FLAG_TRACE_TO_SYSLOG_ONLY) {
       dbgtrc_trace_to_syslog_only = true;              // extern in core.h
       xrpt_trc_to_syslog_only = true;
   }
   if (parsed_cmd->flags & CMD_FLAG_TRACE_TO_SYSLOG ||
       parsed_cmd->flags & CMD_FLAG_TRACE_TO_SYSLOG_ONLY)
   {
      xrpt_trc_to_syslog = true;
      dbgtrc_trace_to_syslog = true;
      syslog_level = DDCA_SYSLOG_DEBUG;               // extern in core.h // why doesn't this work?
   }

   report_freed_exceptions = parsed_cmd->flags & CMD_FLAG_REPORT_FREED_EXCP;   // extern in core.h
   add_trace_groups(parsed_cmd->traced_groups);
   // if (parsed_cmd->s1)
   //    set_trace_destination(parsed_cmd->s1, parser_mode_name(parsed_cmd->parser_mode));

   if (parsed_cmd->traced_functions) {
       for (int ndx = 0; ndx < ntsa_length(parsed_cmd->traced_functions); ndx++) {
          DBGF(debug, "Adding traced function: %s", parsed_cmd->traced_functions[ndx]);
          char * curfunc = parsed_cmd->traced_functions[ndx];
          bool found = add_traced_function(curfunc);
          if (!found) {
             emit_init_tracing_error(errinfo_accumulator, __func__, -EINVAL,
                                     "Traced function not found: %s", curfunc);
          }
       }
    }

   if (parsed_cmd->backtraced_functions) {
       for (int ndx = 0; ndx < ntsa_length(parsed_cmd->backtraced_functions); ndx++) {
          DBGF(debug, "Adding backtraced function: %s", parsed_cmd->backtraced_functions[ndx]);
          char * curfunc = parsed_cmd->backtraced_functions[ndx];
          bool found = add_backtraced_function(curfunc);
          if (!found) {
             emit_init_tracing_error(errinfo_accumulator, __func__, -EINVAL,
                                     "Back traced function not found: %s", curfunc);
          }
       }
    }

    if (parsed_cmd->traced_api_calls) {
       for (int ndx = 0; ndx < ntsa_length(parsed_cmd->traced_api_calls); ndx++) {
          char * curfunc = parsed_cmd->traced_api_calls[ndx];
          DBGF(debug, "Adding traced api_call: %s", curfunc);
          bool found = add_traced_api_call(curfunc);
          if (!found) {
             emit_init_tracing_error(errinfo_accumulator, __func__, -EINVAL,
                                     "Traced API call not found: %s", curfunc);
          }
       }
   }

   if (parsed_cmd->traced_calls) {
      for (int ndx = 0; ndx < ntsa_length(parsed_cmd->traced_calls); ndx++) {
         char * curfunc = parsed_cmd->traced_calls[ndx];
         DBGF(debug, "Adding traced call stack function: %s", curfunc);
         bool found = add_traced_callstack_call(curfunc);
         if (!found) {
            emit_init_tracing_error(errinfo_accumulator, __func__, -EINVAL,
                                     "Traced call stack function not found: %s", curfunc);
         }
      }
   }

   if (parsed_cmd->traced_files) {
       for (int ndx = 0; ndx < ntsa_length(parsed_cmd->traced_files); ndx++) {
          DBGF(debug, "Adding traced file: %s", parsed_cmd->traced_files[ndx]);
          add_traced_file(parsed_cmd->traced_files[ndx]);
       }
   }

   ptd_api_profiling_enabled = parsed_cmd->flags & CMD_FLAG_PROFILE_API;

   // dbgrpt_traced_function_table(2);
   if (errinfo_accumulator->len > 0)
      result = errinfo_new_with_causes_gptr(
            DDCRC_CONFIG_ERROR, errinfo_accumulator, __func__, "Invalid trace option(s):");
   g_ptr_array_set_free_func(errinfo_accumulator, (GDestroyNotify) errinfo_free);
   g_ptr_array_free(errinfo_accumulator, true);

   traced_function_stack_enabled = parsed_cmd->flags & CMD_FLAG_ENABLE_TRACED_FUNCTION_STACK;
   DBGF(debug, "traced_function_stack_enabled=%s", SBOOL(traced_function_stack_enabled));
   traced_function_stack_errors_fatal = parsed_cmd->flags & CMD_FLAG_TRACED_FUNCTION_STACK_ERRORS_FATAL;
   if (parsed_cmd->flags2 & CMD_FLAG2_F26)
      traced_function_stack_errors_fatal = true;

   tracing_initialized = true;
   return result;
}


STATIC void init_ignored_display_models(Parsed_Cmd * parsed_cmd, GPtrArray * errinfo_accumulator) {
   bool debug = false;
   if (parsed_cmd->ddc_disabled) {
      for (int ndx = 0; ndx < ntsa_length(parsed_cmd->ddc_disabled); ndx++) {
         char * cur_mmid = parsed_cmd->ddc_disabled[ndx];
         bool found = ignore_mmk_by_string(cur_mmid);
         if (!found)
            g_ptr_array_add(errinfo_accumulator,
                  ERRINFO_NEW(DDCRC_CONFIG_ERROR, "Invalid mmid: %s", cur_mmid));
      }
   }
   if (debug)
      dbgrpt_ignored_mmk_table(2);
}


STATIC void
init_failsim(Parsed_Cmd * parsed_cmd, GPtrArray * errinfo_accumulator) {
#ifdef ENABLE_FAILSIM
   fsim_set_name_to_number_funcs(
         status_name_to_modulated_number,
         status_name_to_unmodulated_number);
   if (parsed_cmd->failsim_control_fn) {
      bool loaded = fsim_load_control_file(parsed_cmd->failsim_control_fn);
      if (loaded) {
         printf("Loaded failure simulation control file %s\n", parsed_cmd->failsim_control_fn);
         fsim_report_failure_simulation_table(2);
      }
      else {
         // fprintf(stderr, "Error loading failure simulation control file %s.\n",
         //                 parsed_cmd->failsim_control_fn);
         g_ptr_array_add(errinfo_accumulator,
               ERRINFO_NEW(DDCRC_CONFIG_ERROR,
                           "Error loading failure simulation control file %s",
                           parsed_cmd->failsim_control_fn));
      }
   }
#endif
}


STATIC void
init_max_tries(Parsed_Cmd * parsed_cmd)
{
   // n. MAX_MAX_TRIES checked during command line parsing
   if (parsed_cmd->max_tries[0] > 0) {
      // resets highest, lowest:
      try_data_init_retry_type(WRITE_ONLY_TRIES_OP, parsed_cmd->max_tries[0]);
   }

   if (parsed_cmd->max_tries[1] > 0) {
      try_data_init_retry_type(WRITE_READ_TRIES_OP, parsed_cmd->max_tries[1]);
   }

   // one option value seeds both multi-part types
   if (parsed_cmd->max_tries[2] > 0) {
      try_data_init_retry_type(MULTI_PART_READ_OP,  parsed_cmd->max_tries[2]);
      try_data_init_retry_type(MULTI_PART_WRITE_OP, parsed_cmd->max_tries[2]);
   }
}


STATIC void
init_performance_options(Parsed_Cmd * parsed_cmd, GPtrArray * errinfo_accumulator)
{
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_NONE,
                         "deferred sleeps: %s, sleep_multiplier: %5.2f",
                         SBOOL(parsed_cmd->flags & CMD_FLAG_DEFER_SLEEPS),
                         parsed_cmd->sleep_multiplier);
   enable_deferred_sleep( parsed_cmd->flags & CMD_FLAG_DEFER_SLEEPS);

#ifdef OLD
   int threshold = DISPLAY_CHECK_ASYNC_NEVER;
   if (parsed_cmd->flags & CMD_FLAG_ASYNC) {
      threshold = DEFAULT_DDC_CHECK_ASYNC_MIN;
      ddc_set_async_threshold(threshold);
   }
   if (parsed_cmd->flags & CMD_FLAG_I3_SET) {
      ddc_set_async_threshold(parsed_cmd->i3);
   }

   if (parsed_cmd->flags & CMD_FLAG_ASYNC_I2C_CHECK)
      i2c_businfo_async_threshold = I2C_BUS_CHECK_ASYNC_MIN;
   else
      i2c_businfo_async_threshold = 999;
#endif

   int threshold = DEFAULT_BUS_CHECK_ASYNC_THRESHOLD;
   if (parsed_cmd->i2c_bus_check_async_min >= 0) {
      threshold = parsed_cmd->i2c_bus_check_async_min;
   }
   i2c_businfo_async_threshold = threshold;
   DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "set i2c_businfo_async_threshold = %d", threshold);

   threshold = DEFAULT_DDC_CHECK_ASYNC_THRESHOLD;
   if (parsed_cmd->ddc_check_async_min >= 0) {
      threshold= parsed_cmd->ddc_check_async_min;
   }
   ddc_set_async_threshold(threshold);
   // DBGMSG("called ddc_set_async_threshold(%d)", threshold);


   if (parsed_cmd->sleep_multiplier >= 0) {
      User_Multiplier_Source  source =
            (parsed_cmd->flags & CMD_FLAG_EXPLICIT_SLEEP_MULTIPLIER) ? Explicit : Default;
      pdd_set_default_sleep_multiplier_factor(parsed_cmd->sleep_multiplier, source);
   }

   bool dsa2_enabled = parsed_cmd->flags & CMD_FLAG_DSA2;
   dsa2_enable(dsa2_enabled);
   if (dsa2_enabled) {
      // Set the floor first, so the initial step is not below it
      if (parsed_cmd->min_dynamic_multiplier >= 0.0f) {
          dsa2_step_floor = dsa2_multiplier_to_step(parsed_cmd->min_dynamic_multiplier);
          DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE,
                "min_dynamic_multiplier = %3.1f, setting dsa2_step_floor = %d",
                parsed_cmd->min_dynamic_multiplier, dsa2_step_floor);
      }
      if (parsed_cmd->flags & CMD_FLAG_EXPLICIT_SLEEP_MULTIPLIER) {
         // Dynamic sleep cannot go above its last step, so a larger explicit
         // multiplier is used only where dynamic sleep is suspended.
         DDCA_Sleep_Multiplier dsa2_max = dsa2_get_maximum_multiplier();
         if (parsed_cmd->sleep_multiplier > dsa2_max) {
            MSG_W_SYSLOG(DDCA_SYSLOG_WARNING,
                  "Dynamic sleep is enabled and caps sleep-multiplier %.2f at %.2f."
                  " Use --disable-dynamic-sleep with a larger fixed multiplier.",
                  parsed_cmd->sleep_multiplier, dsa2_max);
         }
         dsa2_reset_multiplier(parsed_cmd->sleep_multiplier);
         dsa2_erase_persistent_stats();
      }
      else {
         Error_Info * stats_errs = dsa2_restore_persistent_stats();
         if (stats_errs)
            g_ptr_array_add(errinfo_accumulator, stats_errs);
      }
   }
   else {
      // dsa2_erase_persistent_stats();   // do i want to do this ?
   }

   if (display_caching_enabled)
      ddc_restore_displays_cache();
   // else
   //    ddc_erase_displays_cache();

   DBGTRC_DONE(debug, DDCA_TRC_NONE, "");
}

#ifdef WATCH_DISPLAYS
STATIC void
init_display_watch_options(Parsed_Cmd* parsed_cmd) {
   watch_displays_mode        = parsed_cmd->watch_mode;
   enable_watch_displays      = parsed_cmd->flags & CMD_FLAG_WATCH_DISPLAY_EVENTS;
   poll_watch_loop_millisec   = parsed_cmd->poll_watch_loop_millisec;
   xevent_watch_loop_millisec = parsed_cmd->xevent_watch_loop_millisec;

   if (parsed_cmd->i8 >= 0 && (parsed_cmd->flags2 & CMD_FLAG2_I8_SET))
      udev_watch_loop_millisec = parsed_cmd->i8;
   if (parsed_cmd->flags2 & CMD_FLAG2_F18)
      report_udev_events = true;
   if (parsed_cmd->flags2 & CMD_FLAG2_F13)
      interpret_reported_udev_events = true;
   if (parsed_cmd->i15 >= 0 && (parsed_cmd->flags2 & CMD_FLAG2_I15_SET))
      udev_watch_stats_interval_sec = parsed_cmd->i15;   // 0 = do not report
   if (parsed_cmd->flags2 & CMD_FLAG2_I1_SET)
      initial_stabilization_millisec = parsed_cmd->i1;
   if (parsed_cmd->i7 >= 0 && (parsed_cmd->flags2 & CMD_FLAG2_I7_SET))
      stabilization_poll_millisec = parsed_cmd->i7;
}
#endif


STATIC void init_algorithm_options(Parsed_Cmd * parsed_cmd) {
   try_get_edid_from_sysfs_first = parsed_cmd->flags & CMD_FLAG_TRY_GET_EDID_FROM_SYSFS;
   force_sysfs_unreliable = parsed_cmd->flags2 & CMD_FLAG2_F21;
   force_sysfs_reliable   = parsed_cmd->flags2 & CMD_FLAG2_F22;
   // The detection table spares a probe only where a bus is rechecked, which happens in
   // libddcutil, not within a single command, so in MODE_DDCUTIL every query would be a
   // miss by construction.  execution_mode is set before this runs: main.c for the
   // executable, api_base.c for the shared library.
   use_x37_detection_table = (execution_mode == MODE_LIBDDCUTIL) &&
                             !(parsed_cmd->flags2 & CMD_FLAG2_F20);
#ifdef WATCH_DISPLAYS
   if (parsed_cmd->resume_after_sleep_ms >= 0)
      pause_after_resume_ms = parsed_cmd->resume_after_sleep_ms;
   if (parsed_cmd->eacces_retry_ms >= 0)
      max_eacces_retry_ms = parsed_cmd->eacces_retry_ms;
#endif
   if (parsed_cmd->flags & CMD_FLAG_ENABLE_EARLY_PERMISSION_CHECKS) {
#ifdef WATCH_DISPLAYS
      enable_dw_start_check_dev_i2c_devices_rw = true;
#endif
      enable_ddci_init_check_dev_i2c_devices_rw = true;
   }
   else {
#ifdef WATCH_DISPLAYS
      enable_dw_start_check_dev_i2c_devices_rw = false;
#endif
      enable_ddci_init_check_dev_i2c_devices_rw = false;
   }
}


STATIC void
init_experimental_options(Parsed_Cmd* parsed_cmd) {
   suppress_se_post_read = parsed_cmd->flags2 & CMD_FLAG2_F1;
   ddc_never_uses_null_response_for_unsupported = parsed_cmd->flags2 & CMD_FLAG2_F3;
   // ddc_always_uses_null_response_for_unsupported = parsed_cmd->flags2 & CMD_FLAG2_F8;

   if (parsed_cmd->flags2 & CMD_FLAG2_F5)
      EDID_Read_Uses_I2C_Layer = !EDID_Read_Uses_I2C_Layer;
#ifdef WATCH_DISPLAYS
   if (parsed_cmd->flags2 & CMD_FLAG2_F6)
      use_drm_connector_states = true;
#endif
   if (parsed_cmd->flags2 & CMD_FLAG2_F7)
      detect_phantom_displays = false;
   if (parsed_cmd->flags2 & CMD_FLAG2_F9)
      msg_to_syslog_only = true;

   ddc_enable_displays_cache(parsed_cmd->flags & (CMD_FLAG_ENABLE_CACHED_DISPLAYS)); // was CMD_FLAG_ENABLE_CACHED_DISPLAYS
   if (parsed_cmd->flags2 & CMD_FLAG2_F10)
      null_msg_adjustment_enabled = true;
   if (parsed_cmd->flags2 & CMD_FLAG2_F11)
      monitor_state_tests = true;
   if (parsed_cmd->flags2 & CMD_FLAG2_F14)
      debug_flock = true;

#ifdef GET_EDID_USING_SYSFS
   if (parsed_cmd->flags2 & CMD_FLAG2_F15)
      verify_sysfs_edid = true;
#endif

   if (parsed_cmd->flags2 & CMD_FLAG2_F16)
      tag_output = true;
   if (parsed_cmd->flags2 & CMD_FLAG2_F17)
      force_failure_i2c_open = true;

#ifdef WATCH_DISPLAYS
   if (parsed_cmd->flags2 & CMD_FLAG2_F19)
      stabilize_added_buses_w_edid = true;
#endif
   if (parsed_cmd->flags2 & CMD_FLAG2_F23)
      primitive_sysfs = true;

#ifdef WATCH_DISPLAYS
   if (parsed_cmd->flags2 & CMD_FLAG2_F24)
      enable_write_detect_to_status = true;

   if (parsed_cmd->flags2 & CMD_FLAG2_F25)
      use_new_recheck_algorithm = false;
   if (parsed_cmd->flags2 & CMD_FLAG2_F27)
      enable_dw_start_check_dev_i2c_devices_rw = false;
#endif
   if (parsed_cmd->flags2 & CMD_FLAG2_F28)
      enable_ddci_init_check_dev_i2c_devices_rw = false;
#ifdef WATCH_DISPLAYS
   if (parsed_cmd->flags2 & CMD_FLAG2_F29)
      force_recheck = true;
#endif
   if (parsed_cmd->flags2 & CMD_FLAG2_F31)
      force_failure_i2c_all_relevant_i2c_buses_rw = true;
#ifdef WATCH_DISPLAYS
   if (parsed_cmd->flags2 & CMD_FLAG2_F32)
      use_eventfd = false;    // watch thread uses old time polling loops instead of blocking
   if (parsed_cmd->flags2 & CMD_FLAG2_F33)
      split_sleep_eventfd = false;    // dw_split_sleep() uses the old segmented sleeps instead of a single poll() wait
#endif
   if (parsed_cmd->flags2 & CMD_FLAG2_F35)
      edid_exists_checks_drm_status = false;    // always open device, do not consult DRM connector status first
#ifdef WATCH_DISPLAYS
   if (parsed_cmd->flags2 & CMD_FLAG2_F36)
      rescan_on_eacces = false;    // treat affected monitors as disconnected instead of rescanning while EACCES is seen
#endif
   if (parsed_cmd->flags2 & CMD_FLAG2_F37)
      force_no_sysfs_connector_directories = true; // sysfs_connector_directories_exist() returns false
   if (parsed_cmd->flags2 & CMD_FLAG2_F38)
      edid_exists_skips_unmapped_bus = false;   // open the device even when no DRM connector names the bus
   if (parsed_cmd->flags2 & CMD_FLAG2_F39)
      drm_connector_lookup_compare = true;         // run both connector lookups, log any disagreement

#ifdef MAINTAINED_CONNECTOR_ARRAY
   // The removal variants and the hotplug refresh, all belonging to the
   // persistent array.  See MAINTAINED_CONNECTOR_ARRAY.
   if (parsed_cmd->flags2 & CMD_FLAG2_F30)
      drm_connector_removal_delete_only = true;
   if (parsed_cmd->flags2 & CMD_FLAG2_F34)
      drm_connector_removal_rebuild_only = true;
   if (parsed_cmd->flags2 & CMD_FLAG2_F40)
      refresh_connectors_on_hotplug = false;
#endif

   if (parsed_cmd->flags2 & CMD_FLAG2_I2_SET)
        multi_part_null_adjustment_millis = parsed_cmd->i2;
   if (parsed_cmd->flags2 & CMD_FLAG2_I3_SET)
        flock_poll_millisec = parsed_cmd->i3;
   if (parsed_cmd->flags2 & CMD_FLAG2_I4_SET)
        flock_max_wait_millisec = parsed_cmd->i4;

#ifdef WATCH_DISPLAYS
   // Unlike --i9, which delays within dw_start_watch_displays() and so blocks
   // the client thread that called ddca_start_watch_displays(), this delays the
   // watch thread itself, before its first scan.  The udev monitor is created
   // by that thread, so events occurring during the delay are not queued.
   if (parsed_cmd->flags2 & CMD_FLAG2_I6_SET)
        display_watch_thread_initial_delay = parsed_cmd->i6;
   if (parsed_cmd->flags2 & CMD_FLAG2_I9_SET)
        dw_start_watch_delay_ms  = parsed_cmd->i9;
   if (parsed_cmd->flags2 & CMD_FLAG2_I10_SET)
      pause_after_resume_ms  = parsed_cmd->i10;
   if (parsed_cmd->flags2 & CMD_FLAG2_I11_SET)
      max_eacces_retry_ms  = parsed_cmd->i11;
   if (parsed_cmd->flags2 & CMD_FLAG2_I12_SET)
      max_eacces_retry_ct  = parsed_cmd->i12;
   if (parsed_cmd->flags2 & CMD_FLAG2_I13_SET)
      rate_limit_eacces_diagnostics_interval_sec = parsed_cmd->i13;
   // Separate from --i10 although the two default alike: this settles a device
   // node udev has just created, that one settles a resume from sleep.  They
   // are tuned from different evidence.
   if (parsed_cmd->flags2 & CMD_FLAG2_I14_SET)
      pause_after_add_ms = parsed_cmd->i14;
   if (parsed_cmd->i16 >= 0 && (parsed_cmd->flags2 & CMD_FLAG2_I16_SET))
      drain_pause_ms = parsed_cmd->i16;    // 0 = drain immediately, no coalescing
#endif

   if (parsed_cmd->flags2 & CMD_FLAG2_I17_SET)
        write_io_error_retry_max = parsed_cmd->i17;   // retries of a write that fails with -EIO

   // if (parsed_cmd->flags & CMD_FLAG_FL1_SET)
   //     dsa2_step_floor = dsa2_multiplier_to_step(parsed_cmd->fl1);
}


STATIC void init_busno_connector_table(
      Parsed_Cmd * parsed_cmd,
      GPtrArray * errinfo_accumulator)
{
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_NONE,"");

   if (parsed_cmd->bus_drm_connectors) {
      for (int ndx = 0; parsed_cmd->bus_drm_connectors[ndx]; ndx++) {
         char * entry = parsed_cmd->bus_drm_connectors[ndx];
         char busno_str[40];
         char connector_name[80];
         char excess[10];
         // reading a third token detects trailing garbage, e.g. "3 card1-DP-1 foo"
         if (sscanf(entry, "%39s %79s %9s", busno_str, connector_name, excess) != 2) {
            DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE,
                  "--bus-drm-connector: invalid argument: \"%s\"", entry);
            g_ptr_array_add(errinfo_accumulator,
                  ERRINFO_NEW(DDCRC_CONFIG_ERROR,
                        "--bus-drm-connector: invalid argument: \"%s\"", entry));
            continue;
         }
         int busno = -1;
         if (sscanf(busno_str, "/dev/i2c-%d", &busno) != 1 &&
             sscanf(busno_str, "i2c-%d", &busno) != 1 &&
             sscanf(busno_str, "%d", &busno) != 1)
         {
            DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE,
                  "--bus-drm-connector: invalid bus number \"%s\" in \"%s\"",
                  busno_str, entry);
            g_ptr_array_add(errinfo_accumulator,
                  ERRINFO_NEW(DDCRC_CONFIG_ERROR,
                        "--bus-drm-connector: invalid bus number \"%s\" in \"%s\"",
                        busno_str, entry));
            continue;
         }
         if (!i2c_device_exists(busno)) {
            DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE,
                  "--bus-drm-connector: bus /dev/i2c-%d does not exist (from \"%s\")",
                  busno, entry);
            g_ptr_array_add(errinfo_accumulator,
                  ERRINFO_NEW(DDCRC_CONFIG_ERROR,
                        "--bus-drm-connector: bus /dev/i2c-%d does not exist (from \"%s\")",
                        busno, entry));
            continue;
         }
         if (!is_valid_drm_connector_name(connector_name)) {
            DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE,
                  "--bus-drm-connector: invalid DRM connector name: %s (from \"%s\")",
                   connector_name, entry);
            g_ptr_array_add(errinfo_accumulator,
                  ERRINFO_NEW(DDCRC_CONFIG_ERROR,
                        "--bus-drm-connector: invalid DRM connector name: %s (from \"%s\")",
                        connector_name, entry));
            continue;
         }
         const char * existing_connector = user_drm_connector_for_busno(busno);
         if (existing_connector) {
            DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE,
                  "--bus-drm-connector: bus /dev/i2c-%d already associated with connector %s (from \"%s\")",
                  busno, existing_connector, entry);
            g_ptr_array_add(errinfo_accumulator,
                  ERRINFO_NEW(DDCRC_CONFIG_ERROR,
                        "--bus-drm-connector: bus /dev/i2c-%d already associated with connector %s (from \"%s\")",
                        busno, existing_connector, entry));
            continue;
         }
         DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "Adding busno=%d, connector=%s", busno, connector_name);
         add_busno_connector(busno, connector_name);
      }
   }
   if (IS_DBGTRC(debug, DDCA_TRC_NONE))
      dbgrpt_busno_connector_table(0);

   DBGTRC_DONE(debug, DDCA_TRC_NONE, "");
}


/** Initialization code common to the standalone program ddcutil and
 *  the shared library libddcutil. Called from both main.c and api.base.c.
 *
 *  @param  parsed_cmd   parsed command
 *  @return ok if initialization succeeded, false if not
 */
Error_Info *
submaster_initializer(Parsed_Cmd * parsed_cmd) {
   assert(tracing_initialized);  // Full tracing services now available
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_DDC, "parsed_cmd = %p", parsed_cmd);
   Error_Info * final_result = NULL;
   GPtrArray * errinfo_accumulator = g_ptr_array_new_with_free_func((GDestroyNotify) errinfo_free);

   install_fatal_signal_handlers();
   // DBGMSF(true, "forcing a segfault to test handler...");
   // *(volatile int *)0 = 1;

   redirect_reports_to_syslog = parsed_cmd->flags2 & CMD_FLAG2_F8;

   uid_t ruid, euid, suid;
   getresuid(&ruid, &euid, &suid);
   DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "ruid=%d, euid=%d", ruid, euid);
   if (euid == 0 && ruid != euid)
      running_as_root = true;

   init_failsim(parsed_cmd, errinfo_accumulator);
   init_ignored_display_models(parsed_cmd, errinfo_accumulator);
   init_busno_connector_table(parsed_cmd, errinfo_accumulator);

   edp_always_laptop = parsed_cmd->flags&CMD_FLAG_EDP_ALWAYS_LAPTOP;

   if (parsed_cmd->flags & CMD_FLAG_NULL_MSG_INDICATES_UNSUPPORTED_FEATURE) {
      DBGMSF(debug, "setting simulate_null_msg_means_unspported = true");
      simulate_null_msg_means_unsupported = true;
   }

   // global variable in dyn_dynamic_features:
   enable_dynamic_features = parsed_cmd->flags & CMD_FLAG_ENABLE_UDF;
   if (parsed_cmd->edid_read_size >= 0)
      EDID_Read_Size = parsed_cmd->edid_read_size;
   if (parsed_cmd->flags & CMD_FLAG_I2C_IO_FILEIO)
      i2c_set_io_strategy_by_id(I2C_IO_STRATEGY_FILEIO);
   if (parsed_cmd->flags & CMD_FLAG_I2C_IO_IOCTL)
      i2c_set_io_strategy_by_id(I2C_IO_STRATEGY_IOCTL);
   i2c_enable_cross_instance_locks(parsed_cmd->flags & CMD_FLAG_FLOCK);

   setvcp_verify_default = parsed_cmd->flags & CMD_FLAG_VERIFY;  // for new threads
   ddc_set_verify_setvcp(setvcp_verify_default);                 // set current thread
   set_output_level(parsed_cmd->output_level);  // current thread
   set_default_thread_output_level(parsed_cmd->output_level); // for future threads
   enable_report_ddc_errors( parsed_cmd->flags & CMD_FLAG_DDCDATA );
   // TMI:
   // if (show_recoverable_errors)
   //    parsed_cmd->stats = true;

   char * expected_architectures[] = {"x86_64", "i386", "i686", "armv7l", "aarch64", "ppc64",  NULL};
   char * architecture   = execute_shell_cmd_one_line_result("uname -m");
   // char * distributor_id = execute_shell_cmd_one_line_result("lsb_release -s -i");  // e.g. Ubuntu, Raspbian

   if (ntsa_find(expected_architectures, architecture) < 0)
      DUAL_MSGXV(debug, DDCA_SYSLOG_ERROR, DDCA_TRC_DDC, "Unexpected architecture %s.", architecture);

  // bool is_raspbian = distributor_id && streq(distributor_id, "Raspbian");
   bool is_arm      = architecture   &&
                        ( str_starts_with(architecture, "arm") ||
                          str_starts_with(architecture, "aarch")
                        );
   free(architecture);
   // free(distributor_id);

   if (is_arm)
      primitive_sysfs = true;


#ifdef USE_LIBDRM
   all_video_adapters_implement_drm = false;
   uint64_t t0;
   uint64_t t1;
   // For each video adapter node in sysfs, check that subdirectories drm/cardN/cardN-xxx exist
   t0 = cur_realtime_nanosec();
   all_video_adapters_implement_drm = check_all_video_adapters_implement_drm();  // in i2c_sysfs.c
   t1 = cur_realtime_nanosec();
   DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE,
         "check_all_video_adapters_implement_drm() returned %s in %"PRIu64" microsec",
         sbool(all_video_adapters_implement_drm), NANOS2MICROS(t1-t0));

#ifdef OUT
   // Fails if nvidia driver, adapter path not filled in
   // Gets a list of video adapter paths from the Sys_I2C_Info array and checks if each
   // supports DRM by checking that subdirectories drm/cardN/cardNxxx exist.
   bool result3 = all_sysfs_i2c_info_drm(/*rescan=*/false);  // in i2c_sysfs.c
   DBGTRC_NOPREFIX(true, DDCA_TRC_NONE, "all_sysfs_i2c_info_drm() returned %s", sbool(result3));
#endif

   if (parsed_cmd->flags2 & CMD_FLAG2_F12)
      all_video_adapters_implement_drm = false;
#endif

   // subinit_i2c_bus_core();

   // rpt_nl();
   // get_sys_drm_connectors(false);  // initializes global sys_drm_connectors

#ifdef NOT_HERE
  // adding or removing MST device can change whether all drm connectors have connector_id
  all_drm_connectors_have_connector_id = all_sys_drm_connectors_have_connector_id(false);
  bool all2 =                            all_sys_drm_connectors_have_connector_id_direct();
  assert(all2 == all_drm_connectors_have_connector_id);
  DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "all_drm_connectors_have_connector_id = %s",
        SBOOL(all_drm_connectors_have_connector_id));
  // all_drm_connectors_have_connector_id = all_drm_connectors_have_connector_id && (parsed_cmd->flags2 & CMD_FLAG2_F17);
#endif

   init_max_tries(parsed_cmd);
   // Validated by the parser, and defaulted to DEFAULT_MAX_SETVCP_VERIFY_TRIES in
   // new_parsed_cmd(), so it can be assigned unconditionally.
   max_setvcp_verify_tries = parsed_cmd->max_setvcp_and_verify_tries;
   enable_mock_data = parsed_cmd->flags & CMD_FLAG_MOCK;
   (void) ddc_enable_usb_display_detection( parsed_cmd->flags & CMD_FLAG_ENABLE_USB );

   if (parsed_cmd->flags & CMD_FLAG_DISCARD_CACHES) {
      i2c_discard_caches(parsed_cmd->discarded_cache_types);
   }

   i2c_forceable_slave_addr_flag = parsed_cmd->flags & CMD_FLAG_FORCE_SLAVE_ADDR;

   i2c_exclude_buses(parsed_cmd->ignored_i2c_buses);
   i2c_exclude_drivers(parsed_cmd->ignored_drivers);
   i2c_exclude_sysfs_drm_for_drivers(parsed_cmd->sysfs_drm_ignored_drivers);
#ifdef ENABLE_USB
   usb_ignore_hiddevs(parsed_cmd->ignored_hiddevs);
   Vid_Pid_Value * values = (parsed_cmd->ignored_usb_vid_pid_ct == 0) ? NULL : parsed_cmd->ignored_usb_vid_pids;
   usb_ignore_vid_pid_values(parsed_cmd->ignored_usb_vid_pid_ct, values);
#endif

   init_performance_options(parsed_cmd, errinfo_accumulator);
   enable_capabilities_cache(parsed_cmd->flags & CMD_FLAG_ENABLE_CACHED_CAPABILITIES);
   skip_ddc_checks = parsed_cmd->flags & CMD_FLAG_SKIP_DDC_CHECKS;
   skip_x37_detection = skip_ddc_checks;   // x37 detection is a DDC check
#ifdef BUILD_SHARED_LIB
   library_disabled = parsed_cmd->flags & CMD_FLAG_DISABLE_API;
#endif
   rpt_set_default_ornamentation_enabled(true); // applies to all new threads
   rpt_set_ornamentation_enabled(true);         // current thread
#ifdef WATCH_DISPLAYS
   init_display_watch_options(parsed_cmd);
#endif
   init_algorithm_options(parsed_cmd);
   init_experimental_options(parsed_cmd);

#ifdef WATCH_DISPLAYS
   // Must follow init_algorithm_options(), where --f6 sets
   // use_drm_connector_states.  This block used to sit above that call, so the
   // redetect never ran and the trace always reported the initial value.
   if (use_drm_connector_states)
      redetect_drm_connector_states();
   DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "use_drm_connector_states=%s, drm_enabled = %s",
         sbool(use_drm_connector_states), sbool(all_video_adapters_implement_drm));
#endif

   if (errinfo_accumulator->len > 0)
      final_result = errinfo_new_with_causes_gptr(
            DDCRC_CONFIG_ERROR, errinfo_accumulator, __func__, "Initialization errors:");
   g_ptr_array_free(errinfo_accumulator, true);

   DBGTRC_RET_ERRINFO(debug, DDCA_TRC_DDC, final_result, "");
   return final_result;
}


void init_ddc_common_init() {
   RTTI_ADD_FUNC(submaster_initializer);
   RTTI_ADD_FUNC(init_performance_options);
   RTTI_ADD_FUNC(init_busno_connector_table);
}

