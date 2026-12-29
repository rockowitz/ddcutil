/** @file api_base_internal.h
 *
 *  For use only by other api_... files
 */

// Copyright (C) 2015-2026 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef API_BASE_INTERNAL_H_
#define API_BASE_INTERNAL_H_

#include "config.h"

#include <assert.h>
#include <stdbool.h>
#include <syslog.h>
// #include <threads.h>  // requires glibc 2.28, header file apparently not used

#include "public/ddcutil_status_codes.h"
#include "public/ddcutil_c_api.h"

#include "base/per_thread_data.h"
#include "libmain/api_error_info_internal.h"


extern bool library_initialized;
extern bool library_initialization_failed;


#define DDCI_PRECOND_STDERR 0x01
#define DDCI_PRECOND_RETURN 0x02


typedef enum {
   DDCI_PRECOND_STDERR_ABORT  = DDCI_PRECOND_STDERR,
   DDCI_PRECOND_STDERR_RETURN = DDCI_PRECOND_STDERR | DDCI_PRECOND_RETURN,
   DDCI_PRECOND_RETURN_ONLY   = DDCI_PRECOND_RETURN
} DDCI_Api_Precondition_Failure_Mode;

extern DDCI_Api_Precondition_Failure_Mode api_failure_mode;

DDCA_Status
ddci_init(const char *      libopts,
          DDCA_Syslog_Level syslog_level_arg,
          DDCA_Init_Options opts,
          char***           infomsg_loc);

#define API_PRECOND(expr) \
   do { \
      if (!(expr)) { \
         DECORATED_SYSLOG(DDCA_SYSLOG_ERROR, "Precondition failed: \"%s\" in file %s at line %d",  \
                         #expr, __FILE__,  __LINE__);   \
         if (api_failure_mode & DDCI_PRECOND_STDERR) {  \
            DBGTRC_NOPREFIX(true, DDCA_TRC_ALL, \
                         "Precondition failure (%s) in function %s at line %d of file %s", \
                         #expr, __func__, __LINE__, __FILE__); \
            fprintf(stderr, "Precondition failure (%s) in function %s at line %d of file %s\n", \
                             #expr, __func__, __LINE__, __FILE__); \
         } \
         if (api_failure_mode & DDCI_PRECOND_RETURN)  \
            return DDCRC_ARG;  \
         /* __assert_fail(#expr, __FILE__, __LINE__, __func__); */ \
         abort();  \
      } \
   } while (0)


// The return value must be contained in variable result instead of
// being passed as a constant to DBGTRC_RET_DDCRC() because,
// if failure simulation is enabled, the fsim_int_injector()
// function in macro DBGTRC_RET_DDCRC() assigns a (possibly new)
// value to variable holding the return value.
//
// respect_quiesced must match the value passed to API_PROLOGX() by the
// function, so that the active API call count the prolog incremented is
// decremented on the precondition failure return.

#define API_PRECOND_W_EPILOG(respect_quiesced, expr) \
   do { \
      if (!(expr)) { \
         DECORATED_SYSLOG(DDCA_SYSLOG_ERROR, "Precondition failed: \"%s\" in file %s at line %d",  \
                         #expr, __FILE__,  __LINE__);   \
         if (api_failure_mode & DDCI_PRECOND_STDERR) {  \
            DBGTRC_NOPREFIX(true, DDCA_TRC_ALL, \
                         "Precondition failure (%s) in function %s at line %d of file %s", \
                         #expr, __func__, __LINE__, __FILE__); \
            fprintf(stderr, "Precondition failure (%s) in function %s at line %d of file %s\n", \
                             #expr, __func__, __LINE__, __FILE__); \
         } \
         if (!(api_failure_mode & DDCI_PRECOND_RETURN))  \
            abort();  \
         trace_api_call_depth--; \
         int result = DDCRC_ARG; \
         DBGTRC_RET_DDCRC(true, DDCA_TRC_ALL, result, "Precondition failure: %s=NULL", #expr); \
         if (ptd_api_profiling_enabled) ptd_profile_function_end(__func__); \
         if (respect_quiesced) decrement_active_api_calls(__func__); \
         return result;  \
      } \
   } while (0)


#define API_PRECOND_RVALUE(expr) \
   ( { DDCA_Status ddcrc = 0; \
       if (!(expr)) { \
          DECORATED_SYSLOG(DDCA_SYSLOG_ERROR, "Precondition failed: \"%s\" in file %s at line %d", \
                          #expr, __FILE__,  __LINE__);   \
          if (api_failure_mode & DDCI_PRECOND_STDERR) {  \
             DBGTRC_NOPREFIX(true, DDCA_TRC_ALL, \
                          "Precondition failure (%s) in function %s at line %d of file %s", \
                          #expr, __func__, __LINE__, __FILE__); \
             fprintf(stderr, "Precondition failure (%s) in function %s at line %d of file %s\n", \
                             #expr, __func__, __LINE__, __FILE__); \
          } \
          if (!(api_failure_mode & DDCI_PRECOND_RETURN))  \
             abort(); \
          ddcrc = DDCRC_ARG;  \
       } \
       ddcrc; \
    } )

#define API_PRECOND_RVALUE_EREC(expr) \
   ( { Error_Info * erec = NULL; \
       if (!(expr)) { \
          DECORATED_SYSLOG(DDCA_SYSLOG_ERROR, "Precondition failed: \"%s\" in file %s at line %d", \
                          #expr, __FILE__,  __LINE__);   \
          erec = ERRINFO_NEW(DDCRC_ARG, "Precondition failed: \"%s\" in file %s at line %d",  \
                #expr, __FILE__,  __LINE__);   \
          if (api_failure_mode & DDCI_PRECOND_STDERR) {  \
             DBGTRC_NOPREFIX(true, DDCA_TRC_ALL, \
                          "Precondition failure (%s) in function %s at line %d of file %s", \
                          #expr, __func__, __LINE__, __FILE__); \
             fprintf(stderr, "Precondition failure (%s) in function %s at line %d of file %s\n", \
                             #expr, __func__, __LINE__, __FILE__); \
          } \
          if (!(api_failure_mode & DDCI_PRECOND_RETURN))  \
             abort(); \
       } \
       erec; \
    } )


#ifdef UNUSED
#define API_PRECOND_NORC(expr) \
   do { \
      if (!(expr)) { \
         SYSLOG(LOG_ERR, "Precondition failed: \"%s\" in file %s at line %d",  \
                            #expr, __FILE__,  __LINE__);   \
         if (api_failure_mode & DDCI_PRECOND_STDERR) \
             fprintf(stderr, "Precondition failure (%s) in function %s at line %d of file %s\n", \
                             #expr, __func__, __LINE__, __FILE__); \
         if (api_failure_mode & DDCI_PRECOND_RETURN)  \
            return;  \
         abort(); \
      } \
   } while (0)
#endif


//
// Precondition Failure Mode
//

#ifdef OUT
DDCA_Api_Precondition_Failure_Mode
ddci_set_precondition_failure_mode(
      DDCA_Api_Precondition_Failure_Mode failure_mode);

DDCA_Api_Precondition_Failure_Mode
ddci_get_precondition_failure_mode();
#endif


#ifdef UNUSED
#define ENSURE_LIBRARY_INITIALIZED() \
      do { \
         if (!library_initialized)  { \
            ddca_init(DDCA_INIT_OPTIONS_DISABLE_CONFIG_FILE); \
         } \
      } while (0)
#endif


//
// API Quiesce Management
//

bool increment_active_api_calls(const char * funcname);
void decrement_active_api_calls(const char * funcname);
void quiesce_api();
void unquiesce_api();
#define RESPECT_QUIESCE true
#define NORESPECT_QUIESCE false


//
// Function prologs and epilogs
//
// Each prolog asserts that it is the outermost frame on the thread rather than testing
// for it: an API entry point is, by definition, since no ddca_ function calls another.
// A nonzero trace_api_call_depth or a non-empty traced function stack on entry is the
// residue of an earlier missed epilog, and the prolog is the one place that can clear it.
//

/** API function prolog for functions that don't return a status code.
 *
 *  Similar to API_PROLOGX(), except that there is no test if explicit
 *  library initialization failed.
 */
#define API_PROLOG(debug_flag, format, ...) \
   do { \
      if (!library_initialized)  { \
         syslog(LOG_WARNING, "%s called before ddca_init2() or ddca_init()", __func__); \
         ddci_init(NULL, DEFAULT_LIBDDCUTIL_SYSLOG_LEVEL, DDCA_INIT_OPTIONS_DISABLE_CONFIG_FILE, NULL); \
      } \
      if (traced_function_stack_enabled) { \
         reset_current_traced_function_stack(); \
         push_traced_function(__func__); \
      } \
      trace_api_call_depth = 0; \
      if (trace_api_call_depth > 0 || is_traced_api_call(__func__) ) \
         trace_api_call_depth++; \
      dbgtrc( (debug_flag) ? DDCA_TRC_ALL : DDCA_TRC_API, DBGTRC_OPTIONS_STARTING, \
            __func__, __LINE__, __FILE__, "Starting  "format, ##__VA_ARGS__); \
      if (ptd_api_profiling_enabled) ptd_profile_function_start(__func__); \
  } while(0)


/** Standard API function prolog
 *
 *  @param debug_flag  if true, always perform function tracing
 *                     if false, only trace if API tracing is enabled
 *  @param format      trace message format string
 *  @param ...         trace message arguments
 *
 *  If explicit library initialization failed, write a message to the system log,
 *  save an explanation in the thread error detail, and return from the function
 *  immediately with status DDCRC_INITIALIZED.
 *
 *  If the library is uninitialized, but ddca_init2() or ddca_init() was not called,
 *  write a message to the system log and perform implicit library initialization.
 *
 *  If this API function is being traced, or it was called by another API function
 *  that is being traced, increment thread local variable trace_api_call_depth.
 *
 *  Call dbgtrc() to perform function tracing, if enabled for this function.
 *
 *  If profiling is enabled for this thread, start profiling for this function.
 */
#define API_PROLOGX(debug_flag, respect_quiesced, format, ...) \
   do { \
      if (library_initialization_failed) { \
         syslog(LOG_CRIT, "%s called after ddca_init2() or ddca_init() failure", __func__); \
         save_thread_error_detail( \
               new_ddca_error_detail(DDCRC_UNINITIALIZED, \
                                     "%s called after ddca_init2() or ddca_init() failure", __func__)); \
         return DDCRC_UNINITIALIZED; \
      } \
      if (!library_initialized)  { \
         syslog(LOG_WARNING, "%s called before ddca_init2() or ddca_init(). Performing default initialization", __func__); \
         ddci_init(NULL, DEFAULT_LIBDDCUTIL_SYSLOG_LEVEL, DDCA_INIT_OPTIONS_DISABLE_CONFIG_FILE, NULL); \
      } \
      if (respect_quiesced) { \
         if (!increment_active_api_calls(__func__)) { \
            syslog(LOG_ERR, "library quiesced, %s temporarily unavailable", __func__); \
            save_thread_error_detail( \
                  new_ddca_error_detail(DDCRC_QUIESCED, \
                                     "library quiesced, %s temporarily unavailable", __func__)); \
            return DDCRC_QUIESCED; \
         } \
      } \
      if (traced_function_stack_enabled) { \
         reset_current_traced_function_stack(); \
         push_traced_function(__func__); \
      } \
      trace_api_call_depth = 0; \
      if (trace_api_call_depth > 0 || is_traced_api_call(__func__) ) \
         trace_api_call_depth++; \
      dbgtrc( (debug_flag) ? DDCA_TRC_ALL : DDCA_TRC_API, DBGTRC_OPTIONS_STARTING, \
            __func__, __LINE__, __FILE__, "Starting  "format, ##__VA_ARGS__); \
      if (ptd_api_profiling_enabled) ptd_profile_function_start(__func__); \
  } while(0)


#define API_PROLOG_NO_DISPLAY_IO(debug_flag, format, ...) \
   do { \
      if (traced_function_stack_enabled) { \
         reset_current_traced_function_stack(); \
         push_traced_function(__func__); \
      } \
      trace_api_call_depth = 0; \
      if (trace_api_call_depth > 0 || is_traced_api_call(__func__) ) \
         trace_api_call_depth++; \
      dbgtrc( (debug_flag) ? DDCA_TRC_ALL : DDCA_TRC_API, DBGTRC_OPTIONS_STARTING, \
            __func__, __LINE__, __FILE__, "Starting  "format, ##__VA_ARGS__); \
      if (ptd_api_profiling_enabled) ptd_profile_function_start(__func__); \
  } while(0)


// Function epilog variants


/** For functions that return a DDCA_Status.  Perform the function return in
 *  the macro.
 */
#define API_EPILOG_RET_DDCRC(_debug_flag, _respect_quiesced, _rc, _format, ...) \
   do { \
        dbgtrc_ret_ddcrc( \
          (_debug_flag) ? DDCA_TRC_ALL : DDCA_TRC_API, DBGTRC_OPTIONS_DONE, \
          __func__, __LINE__, __FILE__, _rc, _format, ##__VA_ARGS__); \
        if (trace_api_call_depth > 0) \
           trace_api_call_depth--; \
        if (ptd_api_profiling_enabled) ptd_profile_function_end(__func__); \
        if (_respect_quiesced) decrement_active_api_calls(__func__); \
        pop_traced_function(__func__); \
        return _rc; \
   } while(0)


/** For functions that return a boolean.  Perform the return in the macro.
 */
#define API_EPILOG_RET_BOOL(_debug_flag, _respect_quiesced,  _result, _format, ...) \
   do { \
      dbgtrc_returning_string( \
          (_debug_flag) ? DDCA_TRC_ALL : DDCA_TRC_API, DBGTRC_OPTIONS_DONE, \
          __func__, __LINE__, __FILE__, sbool(_result), _format, ##__VA_ARGS__); \
        if (trace_api_call_depth > 0) \
           trace_api_call_depth--; \
        if (ptd_api_profiling_enabled) ptd_profile_function_end(__func__); \
        if (_respect_quiesced) decrement_active_api_calls(__func__); \
        pop_traced_function(__func__); \
        return _result; \
   } while(0)


/** For functions that return a DDCA_Status.  This variant reports the status code
 *  being returned, but leaves it to the caller to actually execute the return,
 */
#define API_EPILOG_BEFORE_RETURN(_debug_flag, _respect_quiesced, _rc, _format, ...) \
   do { \
        dbgtrc_ret_ddcrc( \
          (_debug_flag) ? DDCA_TRC_ALL : DDCA_TRC_API, DBGTRC_OPTIONS_DONE, \
          __func__, __LINE__, __FILE__, _rc, _format, ##__VA_ARGS__); \
        if (trace_api_call_depth > 0) \
           trace_api_call_depth--; \
        if (ptd_api_profiling_enabled) ptd_profile_function_end(__func__); \
        if (_respect_quiesced) decrement_active_api_calls(__func__); \
        pop_traced_function(__func__); \
   } while(0)


/** Like API_EPILOG_BEFORE_RETURN() but takes an Error_Info * arg instead of status
 *  code.  It extracts the status code from Error_Info and, if _erec is non-null,
 *  calls #save_thread_error_detail() and #errinfo_free().
 */
#define API_EPILOG_EREC_BEFORE_RETURN(_debug_flag, _respect_quiesced, _erec, _format, ...) \
   do { \
        dbgtrc_ret_ddcrc( \
          (_debug_flag) ? DDCA_TRC_ALL : DDCA_TRC_API, DBGTRC_OPTIONS_DONE, \
          __func__, __LINE__, __FILE__, ERRINFO_STATUS(_erec), _format, ##__VA_ARGS__); \
        if (_erec) { \
           save_thread_error_detail(error_info_to_ddca_detail(_erec)); \
           errinfo_free(_erec); \
        } \
        if (trace_api_call_depth > 0) \
           trace_api_call_depth--; \
        if (ptd_api_profiling_enabled) ptd_profile_function_end(__func__); \
        if (_respect_quiesced) decrement_active_api_calls(__func__); \
        pop_traced_function(__func__); \
   } while(0)


/** Emits a trace message that contains no return status information, and leaves
 *  it to the caller for execute the return.
 */
#define API_EPILOG_NO_RETURN(_debug_flag, _respect_quiesced, _format, ...) \
   do { \
        dbgtrc( \
          (_debug_flag) ? DDCA_TRC_ALL : DDCA_TRC_API, DBGTRC_OPTIONS_DONE, \
          __func__, __LINE__, __FILE__, _format, ##__VA_ARGS__); \
        if (trace_api_call_depth > 0) \
           trace_api_call_depth--; \
        if (ptd_api_profiling_enabled) ptd_profile_function_end(__func__); \
        if (_respect_quiesced) decrement_active_api_calls(__func__); \
        pop_traced_function(__func__); \
   } while(0)


#ifdef UNUSED
#define API_EPILOGX(_debug_flag, _trace_groups, _rc, _format, ...) \
   do { \
        dbgtrc_ret_ddcrc( \
          (_debug_flag) ? DDCA_TRC_ALL : _trace_groups, DBGTRC_OPTIONS_NONE, \
          __func__, __LINE__, __FILE__, _rc, _format, ##__VA_ARGS__); \
        trace_api_call_depth--; \
        return rc; \
   } while(0)
#endif


#ifdef UNUSED
#define ENABLE_API_CALL_TRACING() \
   do { if (is_traced_api_call(__func__)) {\
         tracing_cur_api_call = true; \
         trace_api_call_depth++; \
         /* printf("(%s) Setting tracing_cur_api_call = %s\n", __func__,  sbool(tracing_cur_api_call) ); */ \
      } \
   } while(0)
#endif

#ifdef OLD
#define DISABLE_API_CALL_TRACING() \
   do { \
      if (tracing_cur_api_call) { \
          printf("(%s) Setting tracing_cur_api_call = false\n", __func__);  \
          tracing_cur_api_call = false; \
      } \
      trace_api_call_depth--; \
   } while(0)
#endif

#define DISABLE_API_CALL_TRACING() \
   do { \
      if (trace_api_call_depth > 0) \
         trace_api_call_depth--; \
   } while(0)



//
// Unpublished
//

#ifdef UNNEEDED
/** Turn on call stack tracing for a specific API function.
 *
 *  @param[in]  funcname   function name
 *  @return true if function is traceable, false if not
 *
 *  @remark
 *  The function must include trace calls.
 */
bool
ddca_add_traced_api_call(
      const char * funcname);
#endif


#ifdef REMOVED
   /***
   I2C is an inherently unreliable protocol.  The application is responsible for
   retry management.
   The maximum number of retries can be tuned.
   There are 3 retry contexts:
   - An I2C write followed by a read.  Most DDC operations are of this form.
   - An I2C write without a subsequent read.  DDC operations to set a VCP feature
     value are in this category.
   - Some DDC operations, such as reading the capabilities string, reading table
     feature and writing table features require multiple write/read exchanges.
     These multi-part exchanges have a separate retry count for the entire operation.
   */
   ///@{
   /** Gets the upper limit on a max tries value that can be set.
    *
    * @return maximum max tries value allowed on set_max_tries()
    */
   int
   ddca_max_max_tries(void);

   /** Gets the maximum number of I2C tries for the specified operation type.
    * @param[in]  retry_type   I2C operation type
    * @return maximum number of tries
    *
    * @remark
    * This setting is global, not thread-specific.
    */
   int
   ddca_get_max_tries(
       DDCA_Retry_Type retry_type);

   /** Sets the maximum number of I2C retries for the specified operation type
    * @param[in] retry_type    I2C operation type
    * @param[in] max_tries     maximum count to set
    * @retval    DDCRC_ARG     max_tries < 1 or > #ddca_get_max_tries()
    *
    * @remark
    * This setting is global, not thread-specific.
    */
   DDCA_Status
   ddca_set_max_tries(
       DDCA_Retry_Type retry_type,
       int             max_tries);
   ///@}
#endif


#ifdef REMOVED

   //
   // Performance Options
   //


   /** Sets the sleep multiplier factor to be used for newly detected displays.
    *
    *  @param[in]  multiplier, must be >= 0 and <= 10
    *  @return     old multiplier, -1.0f if invalid multiplier specified
    *
    *  The semantics of this function has changed.  Prior to release 1.5,
    *  this function set the sleep multiplier for new threads.
    *  As of release 1.5, the sleep multiplier is maintained per
    *  display, not per thread.  This function sets the sleep multiplier
    *  for newly detected displays.
    *  @remark
    *  This function is intended for use only during program initialization,
    *  typically from a value passed on the command line.
    *  Consequently there are no associated lock/unlock functions for the value.
    */
   double
   ddca_set_default_sleep_multiplier(double multiplier);

   /** Gets the sleep multiplier factor used for newly detected displays.
    *
    *  The semantics of this function has changed.
    *  See #ddca_set_default_sleep_multiplier().
    *
    * @return multiplier
    */
   double
   ddca_get_default_sleep_multiplier();

   /** @deprecated use #ddca_set_default_sleep_multiplier()
    */
   __attribute__ ((deprecated ("use ddca_set_default_sleep_multiplier")))
   void
   ddca_set_global_sleep_multiplier(double multiplier);

   /** @deprecated use #ddca_get_default_sleep_multiplier()
    */
   __attribute__ ((deprecated ("use ddca_get_default_sleep_multiplier")))
   double
   ddca_get_global_sleep_multiplier();


#endif

#ifdef RESERVED
   // Deprecated, has no effect
   __attribute__ ((deprecated ("has no effect")))
   bool
   ddca_enable_sleep_suppression(bool newval);

   __attribute__ ((deprecated ("always returns false")))
   bool
   ddca_is_sleep_suppression_enabled();
#endif

#ifdef RESERVED
   //
   // Tracing
   //

   /** Turn on tracing for a specific function.
    *
    *  @param[in]  funcname   function name
    *  @return true if function is traceable, false if not
    *
    *  @remark
    *
    *  The function must include trace calls.
    */
   bool
   ddca_add_traced_function(
         const char * funcname);

   /** Turn on all tracing in a specific source file.
    *
    *  @param[in] filename  simple file name, with or without the ".c" extension,
    *                        e.g. vcp_feature_set.c, vcp_feature_set
    */
   void
   ddca_add_traced_file(
         const char * filename);

   /** Replaces the groups being traced
    *
    *  @param[in] trace_flags  bitfield indicating groups to trace
    */
   void
   ddca_set_trace_groups(
         DDCA_Trace_Group trace_flags);

   /** Adds to the groups being traced
    *
    *  @param[in] trace_flags  bitfield indicating groups to trace
    *
    *  @since 1.2.0
    */
   void
   ddca_add_trace_groups(
         DDCA_Trace_Group trace_flags);


   /** Given a trace group name, returns its identifier.
    *  Case is ignored.
    *
    *  @param[in] name trace group name
    *  @return    trace group identifier
    *  @retval    TRC_NEVER unrecognized name
    */
   DDCA_Trace_Group
   ddca_trace_group_name_to_value(char * name);

   /** Sets tracing options
    *
    *  @param[in] options  enum that can be used as bit flags
    */
   void
   ddca_set_trace_options(DDCA_Trace_Options  options);

#endif

#ifdef REMOVED
typedef enum {
   DDCA_TRCOPT_TIMESTAMP = 0x01,
   DDCA_TRCOPT_THREAD_ID = 0x02,
   DDCA_TRCOPT_WALLTIME  = 0x04
} DDCA_Trace_Options;
#endif


#ifdef REMOVED
/** Assigns a description to the the current thread.
 *
 *  @param[in] description
 */
void
ddca_set_thread_description(const char * description);

/** Appends text to the current thread description.
 *
 *  @param[in] description
 */
void
ddca_append_thread_description(const char * description);

const char * ddca_get_thread_descripton();
#endif

#ifdef REMOVED

/** Controls whether USB devices are checked during display detection
 *
 *  Must be called before any API call that triggers display detection.
 *
 *  @param[in] onoff
 *  @retval    DDCRC_OK                success
 *  @retval    DDCRC_INVALID_OPERATION display detection has already occurred
 *  @retval    DDCRC_UNIMPLEMENTED     ddcutil not built with USB monitor support
 *
 *  @remark
 *  The default is to check USB devices.
 *
 *  This setting is global to all threads.
 */
DDCA_Status
ddca_enable_usb_display_detection(bool onoff);

/** Reports whether USB devices are checked as part of display detection
 *
 *  @retval true  USB devices are checked
 *  @retval false USB devices are not checked
 */
bool
ddca_ddca_is_usb_display_detection_enabled();
#endif



#endif /* API_BASE_INTERNAL_H_ */
