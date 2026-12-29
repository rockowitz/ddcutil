/** @file dyn_feature_files.c
 *
 *  Maintain user-defined (aka dynamic) feature definitions
 */

// Copyright (C) 2018-2026 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

/** \cond */
#include <ctype.h>

#include <assert.h>
#include <stddef.h>
#include <glib-2.0/glib.h>
#include <string.h>
#include <wordexp.h>
#include <unistd.h>

#include "public/ddcutil_types.h"
#include "public/ddcutil_status_codes.h"

#include "util/edid.h"
#include "util/error_info.h"
#include "util/file_util.h"
#include "util/glib_util.h"
#include "util/string_util.h"
#include "util/xdg_util.h"
/** \endcond */

#include "base/core.h"
#include "base/displays.h"
#include "base/dynamic_features.h"
#ifdef USE_YANL
#include "base/dynamic_features_yaml.h"
#endif
#include "base/monitor_model_key.h"
#include "base/rtti.h"

#include "dyn_feature_files.h"


// Default trace class for this file
static DDCA_Trace_Group TRACE_GROUP = DDCA_TRC_UDF;

// global variable
bool enable_dynamic_features = false;


// for now, just use an array of pointers to DDCA_Feature_Metadata

// static DDCA_Feature_Metadata * mfg_feature_info[32];


// array of features needs to be per-monitor

// for each detected monitor, look for files with name of form:
//   MFG_modelName_productCode.MCCS
//   spaces and other special characters converted to "_" in modelName

// search path:
//   local directory
//   XDG search path, use directory .local/share/ddcutil

// once we have a dref, can look for feature definition files

// functions:
//   find_feature_definition_file(char * mfg, char * model, uint16_t product_code)
//   load_feature_definition_file(char * fn)
//        creates an array of DDCA_Feature_Metadata
//   hang it off dref
//      dref needs additional flag DREF_LOCAL_FEATURES_SEARCHED
//
// vcp feature code lookup:
//   need function to add local tables
//      create VCP_Feature_Table_Entry from DDCA_Feature_Metadata
//   modify find_feature_by_hexid() to use local tables
//     problem: need to specify which monitor-specific list of local tables to use
//         function variant that takes aux table as argument?
//         perhaps put this function at ddc level?
//
//

#ifdef UNUSED
// Dynamic feature records are currently hung off the Display_Ref for a display,
// so there is no need to look them up in a central table.
// This might change if support for dynamically adding and removing displays is added,
// in which case some variant of this code might prove useful.

static GHashTable * dynamic_features_records;


// entries are only added, never deleted or replaced
static void
dfr_init() {
   if (!dynamic_features_records) {
      dynamic_features_records = g_hash_table_new(
                                   g_str_hash,
                                   g_str_equal);
   }
}


static void
dfr_save(
      Dynamic_Features_Rec * dfr)
{
   char * key = mmk_model_id_string(
                   dfr->mfg_id,
                   dfr->model_name,
                   dfr->product_code);
   if (!dynamic_features_records)
      dfr_init();
   g_hash_table_insert(dynamic_features_records, key, dfr);
}

Dynamic_Features_Rec *
dfr_lookup(
      char *   mfg_id,
      char *   model_name,
      uint16_t product_code)
{
   Dynamic_Features_Rec * result = NULL;
   if (dynamic_features_records) {
      char * key = mmk_model_id_string(mfg_id, model_name, product_code);
      result = g_hash_table_lookup(dynamic_features_records, key);
      assert(memcmp(result->marker, DYNAMIC_FEATURES_REC_MARKER, 4) == 0);
      // if (result->flags & DFR_FLAGS_NOT_FOUND)
      //    result = NULL;
      free(key);
   }
   return result;
}

Dynamic_Features_Rec *
dfr_get(
      char *   mfg_id,
      char *   model_name,
      uint16_t product_code)
{
   Dynamic_Features_Rec * result = NULL;
   Dynamic_Features_Rec * existing = NULL;

   existing = dfr_lookup(mfg_id, model_name, product_code);
   if (existing) {
      if (existing->flags & DFR_FLAGS_NOT_FOUND) {
         // we've already checked and it's not there
         result = NULL;
      }
      else
         result = existing;
   }
   else {
      // ??? what to do with errors from loading file?
   }
   return result;
}

/* static */ DDCA_Feature_Metadata *
get_feature_metadata(
      GHashTable * features,
      uint8_t      feature_code)
{
   DDCA_Feature_Metadata * result =
   g_hash_table_lookup(features, GINT_TO_POINTER(feature_code));
   if (result)
      assert( memcmp(result->marker, DDCA_FEATURE_METADATA_MARKER, 4) == 0);
   return result;
}
#endif


/** Look for feature definition file on the XDG_DATA_PATH
 *
 *  \param simple_fn  simple filename, without ".mccs" suffix
 *  \return fully qualified name of file found (caller must free), NULL if not found
 */
char *
dfr_find_feature_def_file(
      const char * simple_fn)
{
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "simple_fn=|%s|", simple_fn);
   char buf[PATH_MAX];
   g_snprintf(buf, PATH_MAX, "%s.mccs", simple_fn);
   char * result = find_xdg_data_file("ddcutil", buf);
   DBGTRC_DONE(debug, TRACE_GROUP, "Returning: %s", result);
   return result;
}


/** Search the file system for a feature definition file specified by
 *  a #DDCA_Monitor_Model_Key, and create a #Dynamic_Features_Rec for
 *  the result.
 *
 *  @param  mmk         monitor specifier
 *  @param  dfr_loc     where to return the created #Dynamic_Features_Rec
 *  @return #Error_Info struct describing errors.
 *
 *  @remark
 *  If a #Error_Info struct is returned, it has status code DDCRC_BAD_DATA,
 *  DDCRC_NOT_FOUND, DDCRC_INVALID_OPERATION or an error reading the file.
 *
 *  @remark
 *  If an #Error_Info struct is returned, then a dummy #Dynamic_Features_Rec is
 *  created and returned, with flag DFR_FLAGS_NOT_FOUND set.  This record can then
 *  be saved along with with valid #Dynamic_Features_Rec instances to avoid
 *  repeatedly scanning for non-existent or invalid feature definition files.
 *  @remark
 *  Caller is responsible for freeing the #Dynamic_Features_Rec returned in dfr_loc.
 */
Error_Info *
dfr_load_by_mmk(
      Monitor_Model_Key  mmk,
      Dynamic_Features_Rec ** dfr_loc)
{
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "mmk = %s", mmk_string(&mmk));

   Error_Info *           errs = NULL;
   Dynamic_Features_Rec * dfr  = NULL;

   if (enable_dynamic_features) {
      char * simple_fn = mmk_model_id_string(mmk.mfg_id, mmk.model_name,mmk.product_code);
      char * fqfn = dfr_find_feature_def_file(simple_fn);
      if (fqfn) {
         GPtrArray * lines = g_ptr_array_new_with_free_func(g_free);
         errs = file_getlines_errinfo(fqfn, lines); // read file into lines
         // if (get_output_level() >= DDCA_OL_VERBOSE) {
         //    fprintf(fout(), "Using feature definition file: %s\n", fqfn);
         // }
         if (!errs) {
#ifdef USE_YAML_LOAD
            errs = create_monitor_dynamic_features_yaml(
                mmk.mfg_id,
                mmk.model_name,
                mmk.product_code,
                fqfn,
                &dfr);
#else
            errs = create_dynamic_features_rec(   // DDCRC_BAD_DATA
                mmk.mfg_id,
                mmk.model_name,
                mmk.product_code,
                lines,
                fqfn,
                &dfr);
     //        }
#endif
            g_ptr_array_free(lines, true);
            assert( (errs && !dfr) || (!errs && dfr));
         }
         free(fqfn);
      }
      else {
         errs = errinfo_new(DDCRC_NOT_FOUND, __func__,
                             "Feature definition file not found: %s.mccs", simple_fn);
      }
      free(simple_fn);
   }
   else {
      errs = ERRINFO_NEW(DDCRC_INVALID_OPERATION, "User defined features disabled");
   }
   assert( (errs && !dfr) || (!errs && dfr));   // avoid clang warning

   if (errs) {
      // DBGMSG("errs set, create dummy entry");
      // save a dummy entry so we don't issue error messages again for same record
      dfr = dfr_new(mmk.mfg_id, mmk.model_name, mmk.product_code, NULL);
      dfr->flags |= DFR_FLAGS_NOT_FOUND;
   }

   *dfr_loc = dfr;
   
#ifdef UNUSED
   dfr_save(dfr);
#endif

   ASSERT_IFF(errs, (*dfr_loc)->flags & DFR_FLAGS_NOT_FOUND);
   DBGTRC_RET_ERRINFO(debug, TRACE_GROUP, errs, "*dfr_loc=%p", *dfr_loc);
   return errs;
}


#ifdef UNUSED
/** Search the file system for a feature definition file indicated by an EDID,
 *  and create a #Dynamic_Features_Rec for the result.
 *
 *  @param  mmk  monitor specifier
 *  @param  dfr_loc where to return the created #Dynamic_Features_Rec
 *  @return #Error_Info struct describing errors.
 *
 *  @remark
 *  If a #Error_Info struct is returned, then a dummy #Dynamic_Features_Rec is
 *  created and returned, with flag DFR_FLAGS_NOT_FOUND set.  This record can then
 *  be saved along with with valid #Dynamic_Features_Rec instances to avoid
 *  repeatedly scanning for non-existent or invalid feature definition files.
 */
Error_Info *
dfr_load_by_edid(
      Parsed_Edid *           edid,
      Dynamic_Features_Rec ** dfr_loc)
{
   Monitor_Model_Key mmk = monitor_model_key_value(
         edid->mfg_id, edid->model_name, edid->product_code);
   return dfr_load_by_mmk(mmk, dfr_loc);
}
#endif


/** Loads the feature definition file for a display into its #Display_Ref,
 *  unless that has already been done.
 *
 *  @param  dref  display reference
 *  @return #Error_Info struct describing errors loading the file,
 *          NULL if no errors, user defined features are disabled,
 *          or the check was already performed
 *
 *  @remark
 *  The #Dynamic_Features_Rec is saved in dref->dfr and flag
 *  DREF_DYNAMIC_FEATURES_CHECKED is set, so the check is performed at most
 *  once.  If an #Error_Info struct is returned, dref->dfr is a dummy record
 *  with flag DFR_FLAGS_NOT_FOUND set.  See #dfr_load_by_mmk().
 *  @remark
 *  If global variable enable_dynamic_features is false, no file is looked
 *  for.  dref->dfr is set to a dummy record if not already set, for callers
 *  that require one, but DREF_DYNAMIC_FEATURES_CHECKED is not set, so the
 *  file is looked for once user defined features are enabled.
 *  @remark
 *  Caller is responsible for freeing the returned #Error_Info.
 */
Error_Info *
dfr_check_by_dref(
      Display_Ref * dref)
{
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "dref=%s, enable_dynamic_features=%s",
                 dref_repr_t(dref), sbool(enable_dynamic_features));
   // dref->dfr can be set without the flag: a dummy record cached while
   // user defined features were disabled
   assert( !(dref->flags&DREF_DYNAMIC_FEATURES_CHECKED) || dref->dfr);

   Error_Info * errs = NULL;
   if ( !(dref->flags & DREF_DYNAMIC_FEATURES_CHECKED) ) {
      DBGTRC_NOPREFIX(debug, TRACE_GROUP, "DREF_DYNAMIC_FEATURES_CHECKED not yet set");
      Monitor_Model_Key mmk = mmk_value_from_edid(dref->pedid);
      if (enable_dynamic_features) {
         if (dref->dfr) {    // dummy record cached while disabled
            dfr_free(dref->dfr);
            dref->dfr = NULL;
         }
         errs = dfr_load_by_mmk(mmk, &dref->dfr);  // will be a dummy record if errors
         dref->flags |= DREF_DYNAMIC_FEATURES_CHECKED;
      }
      else if (!dref->dfr) {
         // DDCRC_INVALID_OPERATION, with a dummy record
         Error_Info * disabled_err = dfr_load_by_mmk(mmk, &dref->dfr);
         errinfo_free(disabled_err);
      }
   }

   DBGTRC_RET_ERRINFO(debug, TRACE_GROUP, errs, "dref->drf=%p", dref->dfr);
   return errs;
}


/** Returns the user defined feature record cached for a display, if user
 *  defined features are enabled.
 *
 *  A record loaded while they were enabled stays in dref->dfr after they
 *  are disabled, and must then not be used.
 *
 *  @param  dref  display reference
 *  @return dref->dfr if global variable enable_dynamic_features is true,
 *          NULL otherwise
 */
Dynamic_Features_Rec * dfr_if_enabled(Display_Ref * dref) {
   return (enable_dynamic_features) ? dref->dfr : NULL;
}


Error_Info *
dfr_check_by_dh(
      Display_Handle * dh)
{
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "dh=%s, enable_dynamic_features=%s",
                 dh_repr_p(dh), sbool(enable_dynamic_features));

   Display_Ref * dref = dh->dref;
   Error_Info * errs = dfr_check_by_dref(dref);

   DBGTRC_RET_ERRINFO(debug, TRACE_GROUP, errs, "dh->dref->drf=%p", dh->dref->dfr);
   return errs;
}


#ifdef UNUSED
Error_Info *
dfr_check_by_mmk(
      Monitor_Model_Key mmk)
{
   bool debug = false;
   DBGTRC(debug, TRACE_GROUP, "Starting. dref=%s", mmk_repr(mmk));

   Error_Info * errs = NULL;
   Dynamic_Features_Rec * dfr = NULL;
   if (enable_dynamic_features)    // global variable
   {
      errs = dfr_load_by_mmk(mmk, &dfr);
   }

   if (debug || IS_TRACING_GROUP(DDCA_TRC_UDF) ) {
      if (errs) {
         DBGMSG("Done.  Returning errs: ");
         errinfo_report(errs, 1);
      }
      else
         DBGMSG("Done.  dfr=%p", dfr);
   }
   return errs;
}
#endif


void init_dyn_feature_files() {
   RTTI_ADD_FUNC(dfr_check_by_dref);
   RTTI_ADD_FUNC(dfr_load_by_mmk);
   RTTI_ADD_FUNC(dfr_find_feature_def_file);
}
