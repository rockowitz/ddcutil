/** @file parse_capabilities.h
 *  Parse the capabilities string returned by DDC, query the parsed data structure.
 */

// Copyright (C) 2014-2026 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef PARSE_CAPABILITIES_H_
#define PARSE_CAPABILITIES_H_

/** \cond */
#include <glib-2.0/glib.h>

#include "util/data_structures.h"
/** \endcond */

#include "base/core.h"
#include "base/feature_set_ref.h"
#include "base/vcp_version.h"

#include "vcp/vcp_feature_codes.h"


// define both for testing
#define CFR_BVA     // Use Byte_Value_Array for values
#undef  CFR_BBF     // Use Byte_Bit_Flags for values

#define CAPABILITIES_FEATURE_MARKER "VCPF"
/** Parsed description of a VCP Feature in a capabilities string. */
typedef struct {
     char              marker[4];     ///<  always "VCPF"
     Byte              feature_id;    ///<  VCP feature code
     Byte_Value_Array  values;        ///<  need unsorted values for feature x72 gamma
#ifdef CFR_BBF
     Byte_Bit_Flags    bbflags;       //    alternative, but sorts values, screws up x72 gamma
#endif
     char *            value_string;  ///<  value substring from capabilities string
     bool              valid_values;  ///<  string is valid
} Capabilities_Feature_Record;

Capabilities_Feature_Record * parse_capabilities_feature(
      Byte   feature_id,
      char * value_string_start,
      int    value_string_len,
      GPtrArray* error_messages);

void free_capabilities_feature_record(
      Capabilities_Feature_Record * vfr);

void dbgrpt_capabilities_feature_record(
      Capabilities_Feature_Record * vfr, int depth);

bool store_bytehex_list_lenient(
      char *        start,
      int           len,
      bool          allow_single_char_value,
      void *        data_struct,
      Byte_Appender appender);


typedef enum {
   CAPABILITIES_VALID,
   CAPABILITIES_USABLE,
   CAPABILITIES_INVALID
} Parsed_Capabilities_Validity;


#define PARSED_CAPABILITIES_MARKER "CAPA"
/** Contains parsed capabilities information */
typedef struct {
   char                    marker[4];             // always "CAPA"
   char *                  raw_value;
   bool                    raw_value_synthesized;
   char *                  model;
   char *                  mccs_version_string;
   DDCA_MCCS_Version_Spec  parsed_mccs_version;  // parsed mccs_version_string, DDCA_VSPEC_UNKNOWN if parsing fails
   bool                    raw_cmds_segment_seen;
   bool                    raw_cmds_segment_valid;
   Byte_Value_Array        commands;             // each stored byte is command id
   bool                    raw_vcp_features_seen;
   GPtrArray *             vcp_features;         // entries are Capabilities_Feature_Record *
   Parsed_Capabilities_Validity caps_validity;
   GPtrArray *             messages;
} Parsed_Capabilities;


Parsed_Capabilities* parse_capabilities_string(const char * capabilities);
void                 free_parsed_capabilities(Parsed_Capabilities * pcaps);
Bit_Set_256          get_parsed_capabilities_feature_ids(Parsed_Capabilities * pcaps, bool readable_only);
bool                 parsed_capabilities_supports_table_commands(Parsed_Capabilities * pcaps);
char *               capabilities_validity_name(Parsed_Capabilities_Validity validity);
// char *            parsed_capabilities_validity_name(Parsed_Capabilities_Validity validity); // unimplemented
void                 dbgrpt_parsed_capabilities(Parsed_Capabilities * pcaps, int depth);
void                 init_parse_capabilities();


// Tests
// void test_segments();
// void test_parse_caps();

#endif /* PARSE_CAPABILITIES_H_ */
