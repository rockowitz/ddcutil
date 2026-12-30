/** @file dynamic_features.c
 *
 *  Dynamic Feature Record definition, creation, destruction, and conversion
 */

// Copyright (C) 2018-2026 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

/** \cond */
#include <assert.h>
#include <ctype.h>
#include <glib-2.0/glib.h>
#include <stdio.h>
#include <string.h>
/** \endcond */

#include "ddcutil_status_codes.h"
#include "ddcutil_types.h"

#include "util/report_util.h"
#include "util/string_util.h"

#include "base/core.h"
#include "base/feature_metadata.h"
#include "base/monitor_model_key.h"
#include "base/rtti.h"
#include "base/vcp_version.h"

#include "dynamic_features.h"

//
// Trace control
//

static DDCA_Trace_Group TRACE_GROUP = DDCA_TRC_UDF;

// global variable
bool enable_dynamic_features = false;   // user defined features enabled

//
// Generic functions that probably belong elsewhere
//

// TODO: Consider moving to string_util
typedef struct {
   char * word;
   char * rest;
} Tokenized;

Tokenized
first_word(char * s) {
   // DBGMSG("Starting. s=|%s|", s);
   Tokenized result = {NULL,NULL};
   if (s) {
      while (isspace(*s))
            s++;
      if (*s) {
         char * end = s;
         while (*++end && !isspace(*end));
         int wordlen = end-s;
         result.word = malloc( wordlen+1);
         memcpy(result.word, s, wordlen);
         result.word[wordlen] = '\0';

         while (isspace(*end))
            end++;
         if (*end == '\0')
            end = NULL;
         result.rest = end;
      }
   }
   // DBGMSG("Returning: result.word=|%s|, result.rest=|%s|", result.word, result.rest);
   return result;
}

// End of generic functions


// Dynamic_Features_Rec


/** Create a string representation of the flags set in a #DFR_Flags value.
 *
 *  @param  value to interpret
 *  @return string representation
 *
 *  The returned value is valid until the next call to this function in
 *  the current thread.  Do not free.
 */
const char *
interpret_dfr_flags_symbolic_t(DFR_Flags flags) {
   bool debug = false;

   static GPrivate  buf_key = G_PRIVATE_INIT(g_free);
   char * buffer = get_thread_fixed_buffer(&buf_key, 100);

   if (flags == DFR_FLAGS_NONE)
      strcpy(buffer, "DFR_FLAGS_NONE");
   else {
      g_snprintf(buffer, 100, "%s%s",
         (flags & DFR_FLAGS_NOT_FOUND)       ? "DFR_FLAGS_NOT_FOUND|"    : "",
         (flags & DFR_FLAG_EXCLUDE_FROM_API) ? "DFR_FLAG_EXCLUDE_FROM_API|" : ""
      );
      // remove final comma and blank
      if (strlen(buffer) > 0)
         buffer[strlen(buffer)-1] = '\0';
   }

   DBGMSF(debug, "flags=0x%04x, returning %s", flags, buffer);

   return buffer;
}


/** Emits a debug report of a #Dynamic_Features_Rec.
 *
 *  @param  dfr value to report
 *  @param  depth logical indentation depth
 */
void
dbgrpt_dynamic_features_rec(
      Dynamic_Features_Rec*   dfr,
      int                     depth)
{
   assert(dfr && memcmp(dfr->marker, DYNAMIC_FEATURES_REC_MARKER, 4) == 0);
   int d1 = depth + 1;
   rpt_structure_loc("Dynamic_Features_Rec", dfr, depth);
   rpt_vstring(d1, "marker:         %4s", dfr->marker);
   rpt_vstring(d1, "mfg_id:         %s", dfr->mfg_id);
   rpt_vstring(d1, "model_name:     %s", dfr->model_name);
   rpt_vstring(d1, "product_code:   %u", dfr->product_code);
   rpt_vstring(d1, "filename:       %s", dfr->filename);
   rpt_vstring(d1, "MCCS vspec:     %d.%d", dfr->vspec.major, dfr->vspec.minor);
   rpt_vstring(d1, "flags:          0x%02x %s", dfr->flags, interpret_dfr_flags_symbolic_t(dfr->flags));
   if (dfr->features) {
      rpt_vstring(d1, "features count: %d", g_hash_table_size(dfr->features));
      for (int ndx = 1; ndx < 256; ndx++) {
         Dyn_Feature_Metadata * cur_feature = g_hash_table_lookup(dfr->features,
               GINT_TO_POINTER(ndx));
         if (cur_feature)
            dbgrpt_dyn_feature_metadata(cur_feature, d1);
      }
   }
}


/** Thread safe function that returns a string representation of a #Dynamic_Features_Rec
 *  suitable for diagnostic messages. The returned value is valid until the
 *  next call to this function on the current thread.
 *
 *  @param  dfr  pointer to #Dynamic_Features_Rec
 *  @return string representation
 */
char *
dfr_repr_t(Dynamic_Features_Rec * dfr) {
   static GPrivate  dfr_repr_key = G_PRIVATE_INIT(g_free);
   char * buf = get_thread_fixed_buffer(&dfr_repr_key, 100);

   if (dfr)
      g_snprintf(buf, 100, "Dynamic_Features_Rec[%s,%s,%d]",
                           dfr->mfg_id, dfr->model_name, dfr->product_code);
   else
      g_snprintf(buf, 100, "NULL");
   return buf;
}


/** Gets a #Dyn_Feature_Metadata record from the features hash table
 *  of a #Dynamic_Features_Rec.
 *
 *  @param  dfr          pointer to dynamic feature record
 *  @param  feature_code feature code
 *  @return pointer to feature metadata, NULL if not found
 */
Dyn_Feature_Metadata *
dyn_get_dynamic_feature_metadata(
      Dynamic_Features_Rec * dfr,
      uint8_t                feature_code)
{
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "dfr=%s, feature_code=0x%02x", dfr_repr_t(dfr), feature_code);

   Dyn_Feature_Metadata * result = NULL;
   if (dfr && dfr->features)
      result = g_hash_table_lookup(dfr->features, GINT_TO_POINTER(feature_code));

   DBGTRC_RET_STRUCT(debug, TRACE_GROUP, Dyn_Feature_Metadata, dbgrpt_dyn_feature_metadata, result);
   return result;
}


/** Free a #Dyn_Feature_Metadata record.
 *
 *  @info data pointer to record
 *
 *  This function can be cast to GDestroyNotify.
 */
void
dyn_free_feature_metadata(
      Dyn_Feature_Metadata * info)    // i.e. Dyn_Feature_Metadata *
{
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "Starting. Dyn_Feature_Metadata * data = %p", info);

   assert(info && memcmp(info->marker, DDCA_FEATURE_METADATA_MARKER, 4) == 0);
   // compare vs ddca_free_metadata_contents()

   if (debug)
      dbgrpt_dyn_feature_metadata(info, 2);

   free(info->feature_desc);
   free(info->feature_name);
   if (info->sl_values) {
      DBGMSF(debug, "Freeing sl_values table at %p", info->sl_values);
      free_sl_value_table(info->sl_values);
   }
   // free latest_sl_values ?
   info->marker[3] = 'x';
   free(info);

   DBGTRC_DONE(debug, TRACE_GROUP, "");
}


/** Create a #Dynamic_Feature_Rec
 *
 *  @param   mfg_id
 *  @param   model_name
 *  @param   product_code
 *  @param   filename
 *  @return newly allocated #Dynamic_Features_Rec, caller must free
 */
Dynamic_Features_Rec *
dfr_new(
      const char * mfg_id,
      const char * model_name,
      uint16_t     product_code,
      const char * filename)
{
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "mfg_id -> %s, model_name -> %s, product_code=%d, filename -> %s",
         mfg_id, model_name, product_code, filename);

   assert(mfg_id);
   assert(model_name);

   Dynamic_Features_Rec * frec = calloc(1, sizeof(Dynamic_Features_Rec));
   memcpy(frec->marker, DYNAMIC_FEATURES_REC_MARKER, 4);

   frec->mfg_id       = g_strdup(mfg_id);
   frec->model_name   = g_strdup(model_name);
   frec->product_code = product_code;
   frec->vspec        = DDCA_VSPEC_UNKNOWN;   // redundant, since set by calloc(), but be explicit
   if (filename)
      frec->filename  = g_strdup(filename);

   DBGTRC_DONE(debug, TRACE_GROUP, "Returning %p", frec);
   return frec;
}


/** Free a #Dynamic_Features_Rec
 *
 *  @param frec pointer to record to free, if NULL no operation is performed
 */
void
dfr_free(
      Dynamic_Features_Rec * frec)
{
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "frec=%p", frec);

   if (frec) {
      assert(memcmp(frec->marker, DYNAMIC_FEATURES_REC_MARKER, 4) == 0);

      if (debug)
         dbgrpt_dynamic_features_rec(frec, 2);

      free(frec->mfg_id);
      free(frec->model_name);
      free(frec->filename);
      if (frec->features) {
         DBGMSF(debug, "Calling g_hash_table_destroy() for %p", frec->features);
         g_hash_table_destroy(frec->features); // n. destroy function for values set at creation
      }
      free(frec);
   }

   DBGTRC_DONE(debug, TRACE_GROUP, "");
}


//
// Functions private to create_monitor_dynamic_features()
//

/** Creates a #Error_Info using the error location (line number) and
 *  detail, and appends it to array **errors**..
 *
 *  @param errors   GPtrArray of #Error_Info
 *  @param filename name of file whose lines are being processed
 *  @param linectr  line number of error
 *  @param caller   function creating the error message
 *  @param fmt      message format string
 *  @param ..       substitution values
 *  @return newly allocated #Error_Info struct, with status code DDCRC_CONFIG_ERROR
 */
static void
add_error(
      GPtrArray *  errors,      // array of Error_Info
      const char * filename,
      int          linectr,
      const char * caller,
      char *       fmt, ...)
{
      char detail[200];
      char xdetail[300];
      char * final_detail;
      va_list args;
      va_start(args, fmt);
      vsnprintf(detail, 200, fmt, args);
      if (filename) {
         if (linectr > 0) {
            snprintf(xdetail, sizeof(xdetail), "%s at line %d", detail, linectr);
            // snprintf(xdetail, sizeof(xdetail), "%s at line %d of file %s", detail, linectr, filename);
         }
         else
            snprintf(xdetail, sizeof(xdetail), "%s in file %s", detail, filename);
         final_detail = xdetail;
      }
      else {
         final_detail = detail;
      }
      Error_Info *  err = errinfo_new(DDCRC_CONFIG_ERROR, caller, final_detail);
      g_ptr_array_add(errors, err);
      va_end(args);
}

#define ADD_ERROR(_linectr, _fmt, ...) \
   add_error(errors, filename, _linectr, __func__, _fmt, ##__VA_ARGS__)


static bool
attr_keyword(
      Dyn_Feature_Metadata * cur_feature_metadata,
      char *                 keyword)
{
   bool debug = false;
   DBGMSF(debug, "keyword=|%s|", keyword);
   bool ok = true;
   Internal_Feature_Flags * pflags = &cur_feature_metadata->version_feature_flags;
   if (streq(keyword, "RW"))
      *pflags |= DDCA_RW;
   else if (streq(keyword, "RO"))
      *pflags |= DDCA_RO;
   else if (streq(keyword, "WO"))
      *pflags |= DDCA_WO;

   else if (streq(keyword, "C"))
      *pflags |= DDCA_STD_CONT;
   else if (streq(keyword, "CCONT"))
      *pflags |= DDCA_COMPLEX_CONT;
   else if (streq(keyword, "NC"))
      *pflags |= DDCA_SIMPLE_NC;
   else if (streq(keyword, "SNC"))
      *pflags |= DDCA_SIMPLE_NC;
   else if (streq(keyword, "XNC"))
      *pflags |= DDCA_EXTENDED_NC;
   else if (streq(keyword, "T"))
      *pflags |= DDCA_NORMAL_TABLE;
#ifdef ATTR_NOVERIFY
   else if (streq(keyword, "NOVERIFY"))
      *pflags |= DDCA_NOVERIFY;
#endif
   else
      ok = false;

   DBGMSF(debug, "Returning %s", SBOOL(ok));
   return ok;
}


static void
switch_bits(
      Internal_Feature_Flags * pflags,
      Internal_Feature_Flags   old_bit,
      Internal_Feature_Flags   new_bit)
{
   *pflags &= ~old_bit;
   *pflags |= new_bit;
}


static void
finalize_feature(
      Dynamic_Features_Rec *  frec,
      Dyn_Feature_Metadata * cur_feature_metadata,
      GArray *                cur_feature_values,
      const char *            filename,
      GPtrArray *             errors)
{
   // DDCA_Feature_Flags * pflags = &cur_feature_metadata->feature_flags;

   if (cur_feature_values) {
      // add terminating entry
      DDCA_Feature_Value_Entry last_entry;
      last_entry.value_code = 0x00;
      last_entry.value_name = NULL;
      g_array_append_val(cur_feature_values, last_entry);
      cur_feature_metadata->sl_values = (DDCA_Feature_Value_Entry*) cur_feature_values->data;
   }

   if ( !(cur_feature_metadata->version_feature_flags & (DDCA_RW | DDCA_RO | DDCA_WO)) )
      cur_feature_metadata->version_feature_flags |= DDCA_RW;

   if (cur_feature_metadata->sl_values) {
      if (cur_feature_metadata->version_feature_flags & DDCA_COMPLEX_NC) {
         if ( cur_feature_metadata->version_feature_flags & DDCA_WO)
            switch_bits(&cur_feature_metadata->version_feature_flags, DDCA_COMPLEX_NC, DDCA_WO_NC);
         else
            switch_bits(&cur_feature_metadata->version_feature_flags, DDCA_COMPLEX_NC, DDCA_SIMPLE_NC);
      }

      else if ( cur_feature_metadata->version_feature_flags & (DDCA_COMPLEX_CONT | DDCA_STD_CONT | DDCA_TABLE))
          ADD_ERROR(-1,  "Feature values specified for Continuous or Table feature");
   }

   if ( (cur_feature_metadata->version_feature_flags & DDCA_SIMPLE_NC) &&
        (cur_feature_metadata->version_feature_flags & DDCA_WO) )
      switch_bits(&cur_feature_metadata->version_feature_flags, DDCA_SIMPLE_NC, DDCA_WO_NC);

   if ( (cur_feature_metadata->version_feature_flags & DDCA_NORMAL_TABLE) &&
        (cur_feature_metadata->version_feature_flags & DDCA_WO) )
      switch_bits(&cur_feature_metadata->version_feature_flags, DDCA_NORMAL_TABLE, DDCA_WO_TABLE);

   // For now, to revisit
  //  cur_feature_metadata->vspec = frec->vspec;

   g_hash_table_replace(
         frec->features,
         GINT_TO_POINTER(cur_feature_metadata->feature_code),
         cur_feature_metadata);
}


/** Parse a set of lines describing a dynamic feature record, returning a
 *  newly created #Dynamic_Feature_Rec if successful.
 *
 *  @param  mfg_id        3 character manufacturer identifier
 *  @param  model_name    model name
 *  @param  product_code  product code, as integer
 *  @param  lines         array of input lines
 *  @param  filename      source file name, for diagnostic messages, may be NULL
 *  @param  dynamic_features_loc where to return pointer to newly allocated #Dynamic_Features_Rec,
 *                               NULL if an #Error_Info struct is returned
 *  @return pointer to #Error_Info, NULL if no error
 *          The #Error_Info, and all of its causes, have status code DDCRC_CONFIG_ERROR
 */
Error_Info *
create_dynamic_features_rec(
      const char * mfg_id,
      const char * model_name,
      uint16_t     product_code,
      GPtrArray *  lines,
      const char * filename,     // may be NULL
      Dynamic_Features_Rec ** dynamic_features_loc)
{
   bool debug = false;
   DBGTRC_STARTING(debug, TRACE_GROUP, "filename=%s", filename);

   Error_Info * master_err = NULL;
   GPtrArray * errors = g_ptr_array_new();
   Dynamic_Features_Rec * frec = dfr_new(mfg_id, model_name, product_code, filename);
   bool mfg_id_seen       = false;
   bool model_name_seen   = false;
   bool product_code_seen = false;
   frec->features = g_hash_table_new_full(
                              g_direct_hash,
                              g_direct_equal,
                              NULL,                                     // key_destroy_func
                              (GDestroyNotify) dyn_free_feature_metadata);  // value_destroy_func

   Dyn_Feature_Metadata * cur_feature_metadata = NULL;
   GArray * cur_feature_values = NULL;

   int     linectr = 0;
   while ( linectr < lines->len ) {
      char *  line = g_ptr_array_index(lines,linectr);     // 0  based
      linectr++;                     // line numbers in error msgs are 1 based

      Tokenized t1 = first_word(line);
      if (t1.word && *t1.word != '*' && *t1.word != '#') {
         Tokenized t2 = first_word(t1.rest);
         if (!t2.word) {
            ADD_ERROR(linectr, "Invalid data \"%s\"", line);
         }
         else {
            if (streq(t1.word, "PRODUCT_CODE")) {
               product_code_seen = true;
               int ival;
               bool ok = str_to_int(t2.word, &ival, 10);
               if (!ok) {
                   ADD_ERROR(linectr, "Invalid product_code \"%s\"", t2.word);
               }
               else if (ival != product_code) {
                  ADD_ERROR(linectr, "Unexpected product_code %d, expected %d", ival, product_code);
               }
            }
            else if (streq(t1.word, "MFG_ID")) {
               mfg_id_seen = true;
               if ( !streq(t2.word, mfg_id) ) {
                  ADD_ERROR(linectr, "Unexpected manufacturer id \"%s\", expected \"%s\"", t2.word, mfg_id);
               }
            }
            else if (streq(t1.word, "MODEL")) {
               model_name_seen = true;
               char * s = strdup(t1.rest);
               FIXUP_MODEL_NAME(s);
               if ( !streq(s, model_name) ) {
                  ADD_ERROR(linectr, "Unexpected model name \"%s\", expected \"%s\"", t1.rest, model_name);
               }
               free(s);
            }
            else if (streq(t1.word, "MCCS_VERSION") || streq(t1.word, "VCP_VERSION") ) {
               // mccs_version_seen = true;   // not required for now
               // default as set by calloc() is 0.0, which is DDCA_VSPEC_UNKNOWN
               // returns DDCA_VSPEC_UKNOWN if invalid
               DDCA_MCCS_Version_Spec  vspec = parse_vspec(t1.rest);
               if (!vcp_version_is_valid(vspec, /*allow DDCA_VSPEC_UNKNOWN */ false))
                  ADD_ERROR(linectr, "Invalid MCCS version: \"%s\"", t1.rest);
               else
                  frec->vspec = vspec;
            }
            else if (streq(t1.word, "ATTRS")) {
               if (!cur_feature_metadata) {
                  ADD_ERROR(linectr, "ATTRS before FEATURE_CODE");
               }
               else {
                  Tokenized t = first_word(t1.rest);
                  while (t.word) {
                     // set values in cur_feature_metadata->feature_flags
                     bool ok = attr_keyword(cur_feature_metadata, t.word);
                     if (!ok) {
                        ADD_ERROR(linectr, "Invalid attribute \"%s\"", t.word);
                     }
                     free(t.word);
                     t = first_word(t.rest);
                  }
               }
            }
            else if (streq(t1.word, "FEATURE_CODE")) {
               // n. cur_feature_metadata saved in frec
               if (cur_feature_metadata) {
                  finalize_feature(
                        frec,
                        cur_feature_metadata,
                        cur_feature_values,
                        filename,
                        errors);
                  if (cur_feature_values) {
                     g_array_free(cur_feature_values, false);
                     cur_feature_values = NULL;
                  }
               }

               cur_feature_metadata = calloc(1, sizeof(Dyn_Feature_Metadata));
               memcpy(cur_feature_metadata->marker, DDCA_FEATURE_METADATA_MARKER, 4);
               cur_feature_metadata->global_feature_flags = DDCA_USER_DEFINED | DDCA_PERSISTENT_METADATA;

               char * feature_code = t2.word;
               char * feature_name = t2.rest;

               if (!feature_name) {
                  ADD_ERROR(linectr, "Invalid VCP data \"%s\"", line);
               }
               else {   // found feature id and value
                  // Byte feature_id;
                  int feature_id;
                  // todo: handle xnn as well as nn ?
                  //bool ok = hhs_to_byte_in_buf(feature_code, &feature_id);
                  char * can = canonicalize_possible_hex_value(feature_code);
                  bool ok = str_to_int(can, &feature_id, 16);
                  free(can);
                  if (!ok || feature_id < 0 || feature_id > 255) {
                     ADD_ERROR(linectr, "Invalid feature code \"%s\"", feature_code);
                  }
                  else {     // valid opcode
                     cur_feature_metadata->feature_code = feature_id;
                     cur_feature_metadata->feature_name = g_strdup(feature_name);
                     cur_feature_metadata->feature_desc = NULL;   // ignore for now
                  }
               }
            }
            else if (streq(t1.word, "VALUE")) {
               if (!cur_feature_metadata) {
                  ADD_ERROR(linectr, "VALUE before FEATURE_CODE");
               }
               else if (!t2.rest) {
                  ADD_ERROR(linectr, "Missing feature value data \"%s\"", line);
               }
               else {   // found value code and name
                  int feature_value;
                   // Byte feature_value;
                  char * canonical = canonicalize_possible_hex_value(t2.word);
                  bool ok = str_to_int(canonical, &feature_value, 0);
                  free(canonical);
                  if (!ok || feature_value < 0 || feature_value > 255) {
                     ADD_ERROR(linectr, "Invalid feature value \"%s\"", t2.word);
                  }
                  else {     // valid feature value
                     if (!cur_feature_values)
                        cur_feature_values = g_array_new(false, false, sizeof(DDCA_Feature_Value_Entry));
                     DDCA_Feature_Value_Entry entry;
                     entry.value_code = feature_value;
                     entry.value_name = g_strdup(t2.rest);
                     g_array_append_val(cur_feature_values, entry);
                  }
               }
            }
            else {
               ADD_ERROR(linectr, "Unexpected field \"%s\"", t1.word);
            }
         }    // more than 1 field on line
         if (t2.word)
            free(t2.word);
      }       // non-comment line
      if (t1.word)
         free(t1.word);
   }          // one line of file

   if (cur_feature_metadata) {
      finalize_feature(
            frec,
            cur_feature_metadata,
            cur_feature_values,
            filename,
            errors);
      if (cur_feature_values) {
         g_array_free(cur_feature_values, false);
         cur_feature_values = NULL;
      }
   }

   if (g_hash_table_size(frec->features) == 0)
      ADD_ERROR(-1, "No feature codes defined");

   if (!mfg_id_seen)
      ADD_ERROR(-1, "Missing MFG_ID");

   if (!model_name_seen)
      ADD_ERROR(-1, "Missing MODEL");

   if (!product_code_seen)
      ADD_ERROR(-1, "Missing PRODUCT_CODE");

   if (errors->len > 0) {
      char * detail = g_strdup_printf("Error(s) processing monitor definition file: %s", filename);
      master_err = errinfo_new_with_causes(
                            DDCRC_CONFIG_ERROR,
                            (Error_Info**) errors->pdata,
                            errors->len,
                            __func__,
                            detail);
      free(detail);
      g_ptr_array_free(errors, true);   // frees only the array, the causes were added to master_err
      dfr_free(frec);
      *dynamic_features_loc = NULL;
   }
   else {
      g_ptr_array_free(errors, true);
      *dynamic_features_loc = frec;
   }

   ASSERT_IFF(master_err, !*dynamic_features_loc);
   DBGTRC_RET_ERRINFO_STRUCT(debug, TRACE_GROUP, master_err, dynamic_features_loc, dbgrpt_dynamic_features_rec);

#ifdef OLD
   DBGTRC_RET_ERRINFO(debug, TRACE_GROUP, master_err,
                      "*dynamic_features_loc=%p", *dynamic_features_loc);
   if ( (debug || IS_TRACING()) && *dynamic_features_loc )
      dbgrpt_dynamic_features_rec(*dynamic_features_loc, 1);
#endif

   return master_err;
}


void init_base_dynamic_features() {
   RTTI_ADD_FUNC(dyn_get_dynamic_feature_metadata);
   RTTI_ADD_FUNC(create_dynamic_features_rec);
   RTTI_ADD_FUNC(dyn_free_feature_metadata);
   RTTI_ADD_FUNC(dfr_new);
   RTTI_ADD_FUNC(dfr_free);
}

