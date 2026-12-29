/** @file vcp_version_base.c
 *
 * Functions to obtain the VCP (MCCS) version for a display.
 *
 * Reading the version from the display, using feature xDF or the USB VESA
 * version, needs DDC communication.  The functions that do it are registered
 * by the ddc layer with set_vcp_version_xdf_funcs().
 */

// Copyright (C) 2014-2026 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "config.h"

/** \cond */
#include <assert.h>
#include <stdbool.h>

#include "util/traced_function_stack.h"
/** \endcond */

#include "util/debug_util.h"

#include "base/core.h"
#include "base/displays.h"
#include "base/rtti.h"

#include "base/vcp_version_base.h"

static Vcp_Version_Xdf_By_Dh_Func   vcp_version_xdf_by_dh_func   = NULL;
static Vcp_Version_Xdf_By_Dref_Func vcp_version_xdf_by_dref_func = NULL;


/** Registers the functions that read the VCP version from the display.
 *
 *  @param  by_dh_func    reads the version using an open display handle
 *  @param  by_dref_func  opens the display, reads the version, closes the display
 */
void set_vcp_version_xdf_funcs(
      Vcp_Version_Xdf_By_Dh_Func    by_dh_func,
      Vcp_Version_Xdf_By_Dref_Func  by_dref_func)
{
   vcp_version_xdf_by_dh_func   = by_dh_func;
   vcp_version_xdf_by_dref_func = by_dref_func;
}


DDCA_MCCS_Version_Spec get_overriding_vcp_version(
      Display_Ref * dref)
{
   bool debug = false;
   // TMI
   if (debug) {
      DBGMSG("          dh->dref->vcp_version_cmdline = %s", format_vspec_verbose(dref->vcp_version_cmdline));
      if (dref->dfr)
         DBGMSG("          dh->dref->dfr->vspec = %s",          format_vspec_verbose(dref->dfr->vspec));
      else
         DBGMSG("          dh->dref->dfr == NULL");
   }

   DDCA_MCCS_Version_Spec result = DDCA_VSPEC_UNQUERIED;

   if (vcp_version_is_valid(dref->vcp_version_cmdline, false)) {
      result = dref->vcp_version_cmdline;
      DBGMSF(debug, "Using dref->vcp_version_cmdline = %s", format_vspec(result));
   }

   else if (dfr_if_enabled(dref) &&
            vcp_version_is_valid(dref->dfr->vspec, /* allow_unknown */ false)) {
      result = dref->dfr->vspec;
      DBGMSF(debug, "Using dref->dfr->vspec = %s", format_vspec_verbose(result));
   }

   return result;
}


DDCA_MCCS_Version_Spec get_saved_vcp_version(
      Display_Ref * dref)
{
   bool debug = false;

   DDCA_MCCS_Version_Spec result = DDCA_VSPEC_UNKNOWN;
   result = get_overriding_vcp_version(dref);
   if (vcp_version_eq(result, DDCA_VSPEC_UNQUERIED)) {
       result = dref->vcp_version_xdf;
       DBGMSF(debug, "Using dref->vcp_version_xdf = %s", format_vspec_verbose(result));
   }

    DBGMSF(debug, "dref=%s, Returning: %s", dref_repr_t(dref), format_vspec_verbose(result));
    return result;
 }


/** Gets the VCP version.
 *
 *  Because the VCP version is used repeatedly for interpreting other
 *  VCP feature values, it is cached.
 *
 *  \param  dh     display handle
 *  \return #Version_Spec struct containing version, contains 0.0 if version
 *          could not be retrieved (pre MCCS v2)
 */
DDCA_MCCS_Version_Spec get_vcp_version_by_dh(Display_Handle * dh) {
   assert(dh);
   bool debug = false;
   DBGTRC_STARTING(debug, DDCA_TRC_NONE, "dh=%s, dref=%s", dh_repr(dh), dref_repr_t(dh->dref));

   DDCA_MCCS_Version_Spec result = DDCA_VSPEC_UNKNOWN;
   result = get_saved_vcp_version(dh->dref);
   if (vcp_version_eq(result, DDCA_VSPEC_UNQUERIED)) {
      assert(vcp_version_xdf_by_dh_func);
      result = vcp_version_xdf_by_dh_func(dh);
      assert( !vcp_version_eq(dh->dref->vcp_version_xdf, DDCA_VSPEC_UNQUERIED) );
   }

   DBGTRC_DONE(debug, DDCA_TRC_NONE, "Returning: %s", format_vspec_verbose(result));
   return result;
}


/** Gets the VCP version.
 *
 *  Because the VCP version is used repeatedly for interpreting other
 *  VCP feature values, it is cached.
 *
 *  \param   dref     display reference
 *  \return  #Version_Spec struct containing version, contains 0.0 if version
 *           could not be retrieved (pre MCCS v2)
 *
 *   Precedence of VCP versions:
 *   - version specified on the command line
 *   - version in a dynamic feature record for the display
 *   - version returned by feature xDF
 */
DDCA_MCCS_Version_Spec get_vcp_version_by_dref(Display_Ref * dref) {
   assert(dref);
   bool debug = false;

   DBGTRC_STARTING(debug, DDCA_TRC_NONE,"dref=%s", dref_repr_t(dref));

   if (IS_DBGTRC(debug, DDCA_TRC_NONE)) {
      DBGTRC_NOPREFIX(true, DDCA_TRC_NONE,"dref->vcp_version_cmdline =  %s",
                        format_vspec_verbose(dref->vcp_version_cmdline));
      if (dref->dfr)
         DBGTRC_NOPREFIX(true, DDCA_TRC_NONE, "dref->dfr->vspec = %s",
                        format_vspec_verbose(dref->dfr->vspec));
      else
         DBGTRC_NOPREFIX(true, DDCA_TRC_NONE, "dref->dfr is null");

      DBGTRC_NOPREFIX(true, DDCA_TRC_NONE, "dref->vcp_version_xdf = %s",
                        format_vspec_verbose (dref->vcp_version_xdf));

      if (!(dref->flags & DREF_DDC_COMMUNICATION_WORKING)) {
         DBGTRC_NOPREFIX(debug, DDCA_TRC_NONE, "flags: %s", interpret_dref_flags_t(dref->flags) );
      }
   }

   DDCA_MCCS_Version_Spec result = get_saved_vcp_version(dref);
   if (vcp_version_eq(result, DDCA_VSPEC_UNQUERIED)) {
      if (!(dref->flags & DREF_DDC_COMMUNICATION_WORKING)) {
         DBGMSG( "DREF_DDC_COMMUNICATION_WORKING not set. dref=%s", dref_repr_t(dref));
         dbgrpt_display_ref(dref,  true,  2);
         dbgrpt_current_traced_function_stack(/*reverse*/ true, true, 0);
         DECORATED_SYSLOG(DDCA_SYSLOG_ERROR,
               "DREF_DDC_COMMUNICATION_WORKING not set. dref=%s", dref_repr_t(dref));
         TRACED_FUNCTION_STACK_TO_SYSLOG(DDCA_SYSLOG_ERROR, TFS_MOST_RECENT_FIRST);
         // backtrace_to_syslog(LOG_ERR, 0);

         // ASSERT_WITH_BACKTRACE(false);
         // ASSERT_WITH_BACKTRACE(dref->flags & DREF_DDC_COMMUNICATION_WORKING) ;
         result = DDCA_VSPEC_UNKNOWN;
      }
      else {
         assert(vcp_version_xdf_by_dref_func);
         result = vcp_version_xdf_by_dref_func(dref);
      }
   }

   assert( !vcp_version_eq(result, DDCA_VSPEC_UNQUERIED) );
   DBGTRC_DONE(debug, DDCA_TRC_NONE, "dref=%s, Returning: %s", dref_repr_t(dref), format_vspec_verbose(result));
   return result;
}


void init_vcp_version_base() {
   RTTI_ADD_FUNC(get_vcp_version_by_dref);
   RTTI_ADD_FUNC(get_vcp_version_by_dh);
}
