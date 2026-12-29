/** @file test_parse_capabilities.c
 *
 *  Standalone unit tests for src/vcp/parse_capabilities.c:
 *  parse_capabilities_string()/parse_capabilities() end-to-end parsing of a
 *  full capabilities string, and the query functions
 *  get_parsed_capabilities_feature_ids() and
 *  parsed_capabilities_supports_table_commands(), the parsing of a single
 *  vcp() feature by parse_capabilities_feature() and
 *  free_capabilities_feature_record(), and store_bytehex_list_lenient().
 *  Pure string parsing --
 *  no hardware or file I/O.  init_vcp_feature_codes() is called once at
 *  startup, as documented as required in vcp_feature_codes.h, before any
 *  lookup into the VCP feature table.
 *
 *  Prints one line per failing check and a summary; exit status is 0 if all
 *  checks pass, 1 otherwise.
 *
 *  This is a libvcp unit test: it links the internal libvcp/libbase/libutil
 *  convenience libraries directly.
 */

// Copyright (C) 2026 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <glib-2.0/glib.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/data_structures.h"

#include "vcp/parse_capabilities.h"
#include "vcp/vcp_feature_codes.h"

static int total = 0;
static int failed = 0;

#define CK(cond) do { \
   total++; \
   if (!(cond)) { failed++; printf("FAIL  line %-4d  %s\n", __LINE__, #cond); } \
} while(0)

#define CK_INT(expr, expected) do { \
   total++; \
   long _a = (long)(expr); long _e = (long)(expected); \
   if (_a != _e) { failed++; \
      printf("FAIL  line %-4d  %s -> %ld, expected %ld\n", __LINE__, #expr, _a, _e); } \
} while(0)

#define CK_STR(actual, expected) do { \
   total++; \
   const char * _a = (actual); const char * _e = (expected); \
   if (_a == NULL || strcmp(_a, _e) != 0) { failed++; \
      printf("FAIL  line %-4d  %s -> \"%s\", expected \"%s\"\n", __LINE__, #actual, \
             _a ? _a : "(null)", _e); } \
} while(0)


//
// store_bytehex_list_lenient()
//

static void ck_lenient(
      char *       hex,
      bool         allow_single_char_value,
      bool         expected_ok,
      const char * expected_values)
{
   Byte_Value_Array bva = bva_create();
   bool ok = store_bytehex_list_lenient(
         hex, strlen(hex), allow_single_char_value, bva, bva_appender);
   char * values = bva_as_string(bva, true, " ");
   total++;
   if (ok != expected_ok || strcmp(values, expected_values) != 0) {
      failed++;
      printf("FAIL  store_bytehex_list_lenient(\"%s\", %s) -> %s, \"%s\", expected %s, \"%s\"\n",
             hex, allow_single_char_value ? "true" : "false",
             ok ? "true" : "false", values,
             expected_ok ? "true" : "false", expected_values);
   }
   free(values);
   bva_free(bva);
}


static void test_store_bytehex_list_lenient(void) {
   // values separated by spaces
   ck_lenient("",                 true,  true,  "");
   ck_lenient("11 12 0F",         true,  true,  "11 12 0f");
   ck_lenient("1 4 5",            true,  true,  "01 04 05");   // single digit values

   // values not separated by spaces
   ck_lenient("11120F",           true,  true,  "11 12 0f");
   ck_lenient("010203070C4EF3E3", false, true,  "01 02 03 07 0c 4e f3 e3");
   ck_lenient("01 0203 4",        true,  true,  "01 02 03 04"); // mixed

   // invalid values are reported, valid values are kept
   ck_lenient("01 0203 4",        false, false, "01 02 03");    // single digit not allowed
   ck_lenient("ABC",              true,  false, "");            // odd length, ambiguous
   ck_lenient("01GG02",           true,  false, "01 02");
   ck_lenient("GG",               true,  false, "");
}


// Appender that tokenizes another string with strtok() while the caller is
// tokenizing its own.  If the caller used strtok() instead of strtok_r(),
// its next call would continue on this string.
static void tokenizing_appender(void * data_struct, Byte val) {
   bva_appender(data_struct, val);
   static char other[6];     // static: outlives the call if the caller used strtok()
   strcpy(other, "zz yy");
   for (char * tok = strtok(other, " "); tok; tok = strtok(NULL, " "))
      ;
}


static void test_store_bytehex_list_lenient_reentrant(void) {
   Byte_Value_Array bva = bva_create();
   char * hex = "01 0203 04";
   bool ok = store_bytehex_list_lenient(hex, strlen(hex), false, bva, tokenizing_appender);
   CK(ok);
   char * values = bva_as_string(bva, true, " ");
   CK_STR(values, "01 02 03 04");
   free(values);
   bva_free(bva);
}


//
// parse_capabilities_feature(), free_capabilities_feature_record()
//

static void test_no_values(void) {
   GPtrArray * errmsgs = g_ptr_array_new_with_free_func(g_free);
   Capabilities_Feature_Record * vfr = parse_capabilities_feature(0x10, NULL, 0, errmsgs);
   CK(vfr != NULL);
   if (vfr) {
      CK_INT(vfr->feature_id, 0x10);
      CK(vfr->value_string == NULL);
      CK(vfr->values == NULL);
      CK(vfr->valid_values);              // no value list is valid
      free_capabilities_feature_record(vfr);
   }
   CK_INT(errmsgs->len, 0);
   g_ptr_array_free(errmsgs, true);
}


static void test_valid_value_list(void) {
   GPtrArray * errmsgs = g_ptr_array_new_with_free_func(g_free);
   char * s = "01 02 0A";
   Capabilities_Feature_Record * vfr = parse_capabilities_feature(0x60, s, strlen(s), errmsgs);
   CK(vfr != NULL);
   if (vfr) {
      CK_INT(vfr->feature_id, 0x60);
      CK_STR(vfr->value_string, "01 02 0A");
      CK(vfr->valid_values);
      CK(vfr->values != NULL);
      if (vfr->values) {
         CK_INT(bva_length(vfr->values), 3);
         CK(bva_contains(vfr->values, 0x01));
         CK(bva_contains(vfr->values, 0x02));
         CK(bva_contains(vfr->values, 0x0a));
         CK(!bva_contains(vfr->values, 0x03));
      }
      free_capabilities_feature_record(vfr);
   }
   CK_INT(errmsgs->len, 0);
   g_ptr_array_free(errmsgs, true);
}


static void test_invalid_value_list(void) {
   GPtrArray * errmsgs = g_ptr_array_new_with_free_func(g_free);
   char * s = "zz";   // not valid hex
   Capabilities_Feature_Record * vfr = parse_capabilities_feature(0x60, s, strlen(s), errmsgs);
   CK(vfr != NULL);
   if (vfr) {
      CK(!vfr->valid_values);
      free_capabilities_feature_record(vfr);
   }
   CK(errmsgs->len > 0);
   g_ptr_array_free(errmsgs, true);
}


static void test_free_null_safe(void) {
   free_capabilities_feature_record(NULL);   // must not crash
   CK(true);
}


//
// parse_capabilities_string() and query functions
//

static void test_simple_valid_string(void) {
   Parsed_Capabilities * pcaps = parse_capabilities_string(
         "(prot(monitor)type(LCD)model(Test Monitor)cmds(01 02 03 0C)"
         "vcp(02 04 05 10 12 60(01 03 11) AC AE B6)mccs_ver(2.1))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_VALID);
      CK_STR(pcaps->model, "Test Monitor");
      CK_STR(pcaps->mccs_version_string, "2.1");
      CK_INT(pcaps->parsed_mccs_version.major, 2);
      CK_INT(pcaps->parsed_mccs_version.minor, 1);
      CK(pcaps->raw_cmds_segment_seen);
      CK(pcaps->raw_cmds_segment_valid);
      CK(pcaps->commands != NULL);
      if (pcaps->commands) {
         CK(bva_contains(pcaps->commands, 0x01));
         CK(bva_contains(pcaps->commands, 0x0c));
         CK(!bva_contains(pcaps->commands, 0xff));
      }
      CK(pcaps->raw_vcp_features_seen);
      CK(pcaps->vcp_features != NULL);
      CK_INT(pcaps->vcp_features->len, 9);   // 02 04 05 10 12 60 AC AE B6

      free_parsed_capabilities(pcaps);
   }
}


static void test_vcp_segment_feature_ids(void) {
   Parsed_Capabilities * pcaps = parse_capabilities_string(
         "(vcp(10 12 60(01 02))mccs_ver(2.1))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->vcp_features->len, 3);

      Bit_Set_256 ids = get_parsed_capabilities_feature_ids(pcaps, false);
      CK(bs256_contains(ids, 0x10));
      CK(bs256_contains(ids, 0x12));
      CK(bs256_contains(ids, 0x60));
      CK(!bs256_contains(ids, 0x11));
      CK_INT(bs256_count(ids), 3);

      free_parsed_capabilities(pcaps);
   }
}


static void test_feature_with_values(void) {
   Parsed_Capabilities * pcaps = parse_capabilities_string("(vcp(60(01 02 0f)))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->vcp_features->len, 1);
      if (pcaps->vcp_features->len == 1) {
         Capabilities_Feature_Record * vfr = g_ptr_array_index(pcaps->vcp_features, 0);
         CK_INT(vfr->feature_id, 0x60);
         CK(vfr->valid_values);
         CK(vfr->values != NULL);
         if (vfr->values) {
            CK_INT(bva_length(vfr->values), 3);
            CK(bva_contains(vfr->values, 0x01));
            CK(bva_contains(vfr->values, 0x0f));
         }
      }
      free_parsed_capabilities(pcaps);
   }
}


static Capabilities_Feature_Record *
find_feature(Parsed_Capabilities * pcaps, Byte feature_id) {
   Capabilities_Feature_Record * result = NULL;
   for (int ndx = 0; !result && ndx < pcaps->vcp_features->len; ndx++) {
      Capabilities_Feature_Record * vfr = g_ptr_array_index(pcaps->vcp_features, ndx);
      if (vfr->feature_id == feature_id)
         result = vfr;
   }
   return result;
}


static void ck_feature_values(
      Parsed_Capabilities * pcaps,
      Byte                  feature_id,
      const char *          expected)
{
   Capabilities_Feature_Record * vfr = find_feature(pcaps, feature_id);
   CK(vfr != NULL);
   if (vfr) {
      CK(vfr->valid_values);
      CK(vfr->values != NULL);
      if (vfr->values) {
         char * values = bva_as_string(vfr->values, true, " ");
         CK_STR(values, expected);
         free(values);
      }
   }
}


static void test_values_not_separated_by_spaces(void) {
   // Capabilities string reported by MSI G27C6.  Neither the feature codes, the
   // feature values, nor the commands are separated by spaces.
   Parsed_Capabilities * pcaps = parse_capabilities_string(
         "(prot(monitor)type(lcd)model(G27C6)cmds(010203070C4EF3E3)"
         "vcp(020405080B0C101214(0506080B)16181A6C6E70ACAEB6C0C6C8C9CA"
         "CC(0102030405060708090A0C0D0F18192325)D6(0104)DF60(11120F)FF)"
         "mswhql(1)mccs_ver(2.1)asset_eep(32)mpu_ver(01))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->messages->len, 0);
      CK_STR(pcaps->model, "G27C6");
      CK_STR(pcaps->mccs_version_string, "2.1");

      CK(pcaps->raw_cmds_segment_valid);
      CK(pcaps->commands != NULL);
      if (pcaps->commands) {
         char * commands = bva_as_string(pcaps->commands, true, " ");
         CK_STR(commands, "01 02 03 07 0c 4e f3 e3");
         free(commands);
      }

      CK_INT(pcaps->vcp_features->len, 28);
      ck_feature_values(pcaps, 0x14, "05 06 08 0b");
      ck_feature_values(pcaps, 0xcc, "01 02 03 04 05 06 07 08 09 0a 0c 0d 0f 18 19 23 25");
      ck_feature_values(pcaps, 0xd6, "01 04");
      ck_feature_values(pcaps, 0x60, "11 12 0f");

      free_parsed_capabilities(pcaps);
   }
}


static void test_invalid_values_not_separated_by_spaces(void) {
   Parsed_Capabilities * pcaps = parse_capabilities_string("(cmds(01020)vcp(60(11GG)))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->messages->len, 2);      // one for cmds(), one for feature x60
      CK(pcaps->commands == NULL);
      Capabilities_Feature_Record * vfr = find_feature(pcaps, 0x60);
      CK(vfr != NULL);
      if (vfr)
         CK(!vfr->valid_values);
      free_parsed_capabilities(pcaps);
   }
}


static void test_cmds_single_digit_value(void) {
   // Single digit values are not accepted in cmds()
   Parsed_Capabilities * pcaps = parse_capabilities_string("(cmds(01 2 03)vcp(10))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->messages->len, 1);      // cmds()
      CK(pcaps->raw_cmds_segment_seen);
      CK(!pcaps->raw_cmds_segment_valid);
      CK(pcaps->commands == NULL);
      free_parsed_capabilities(pcaps);
   }
}


//
// Sample capabilities strings, formerly in parse_capabilities.c (CAPABILITIES_TESTS)
//

static void ck_feature_no_values(Parsed_Capabilities * pcaps, Byte feature_id) {
   Capabilities_Feature_Record * vfr = find_feature(pcaps, feature_id);
   CK(vfr != NULL);
   if (vfr) {
      CK(vfr->value_string == NULL);
      CK(vfr->values == NULL);
      CK(vfr->valid_values);
   }
}


static void ck_feature_invalid_values(Parsed_Capabilities * pcaps, Byte feature_id) {
   Capabilities_Feature_Record * vfr = find_feature(pcaps, feature_id);
   CK(vfr != NULL);
   if (vfr) {
      CK(vfr->value_string != NULL);
      CK(!vfr->valid_values);
   }
}


static void test_sample_simple(void) {
   // Unknown segment alpha() is ignored
   Parsed_Capabilities * pcaps = parse_capabilities_string(
         "(alpha(adsf)vcp(10 20 30(31 32) ))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_VALID);
      CK_INT(pcaps->messages->len, 0);
      CK(pcaps->model == NULL);
      CK(pcaps->mccs_version_string == NULL);
      CK(!pcaps->raw_cmds_segment_seen);
      CK(pcaps->commands == NULL);
      CK(pcaps->raw_vcp_features_seen);
      CK_INT(pcaps->vcp_features->len, 3);
      ck_feature_no_values(pcaps, 0x10);
      ck_feature_no_values(pcaps, 0x20);
      ck_feature_values(pcaps, 0x30, "31 32");
      free_parsed_capabilities(pcaps);
   }
}


static void test_sample_lg_25um65(void) {
   // GSM LG Ultra HD.  Feature codes are not separated by spaces.
   // Command "E33" has odd length, so cmds() is invalid.
   Parsed_Capabilities * pcaps = parse_capabilities_string(
         "(prot(monitor)type(LED)model(25UM65)cmds(01 02 03 0C E33 F3)"
         "vcp(0203(10 00)0405080B0C101214(05 07 08 0B) 16181A5260(3033 04)6C6E70"
         "87ACAEB6C0C6C8C9D6(01 04)DFE4E5E6E7E8E9EAEBED(00 10 20 40)EE(00 01)"
         "FE(01 02 03)FF)mswhql(1)mccs_ver(2.1))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_USABLE);
      CK_INT(pcaps->messages->len, 1);       // cmds()
      CK_STR(pcaps->model, "25UM65");
      CK_STR(pcaps->mccs_version_string, "2.1");
      CK(pcaps->raw_cmds_segment_seen);
      CK(!pcaps->raw_cmds_segment_valid);
      CK(pcaps->commands == NULL);
      CK(pcaps->raw_vcp_features_seen);
      CK_INT(pcaps->vcp_features->len, 40);
      ck_feature_no_values(pcaps, 0x02);
      ck_feature_values(pcaps, 0x03, "10 00");
      ck_feature_values(pcaps, 0x14, "05 07 08 0b");
      ck_feature_values(pcaps, 0x60, "30 33 04");    // "3033 04"
      ck_feature_values(pcaps, 0xd6, "01 04");
      ck_feature_values(pcaps, 0xed, "00 10 20 40");
      ck_feature_values(pcaps, 0xfe, "01 02 03");
      ck_feature_no_values(pcaps, 0xff);
      free_parsed_capabilities(pcaps);
   }
}


static void test_sample_asus_pb287(void) {
   // Asus PB287.  "model LCDPB287" has no parenthesized value, which
   // makes the capabilities string unparsable.
   Parsed_Capabilities * pcaps = parse_capabilities_string(
         "(prot(monitor) type(LCD)model LCDPB287 cmds(01 02 03 07 0C F3) "
         "vcp(02 04 05 08 0B 0C 10 12 14(05 06 08 0B) 16 18 1A 60(11 12 0F) "
         "62 6C 6E 70 8D(01 02) A8 AC AE B6 C6 C8 C9 D6(01 04) DF) "
         "mccs_ver(2.1)asset_eep(32)mpu(01)mswhql(1))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_INVALID);
      CK_INT(pcaps->messages->len, 1);
      CK(pcaps->model == NULL);
      CK(!pcaps->raw_cmds_segment_seen);
      CK(!pcaps->raw_vcp_features_seen);
      CK_INT(pcaps->vcp_features->len, 0);
      free_parsed_capabilities(pcaps);
   }
}


static void test_sample_wacom_one_13(void) {
   // WAC-Wacom_One_13-4208
   Parsed_Capabilities * pcaps = parse_capabilities_string(
         "(prot(monitor)type(LCD)model(Wacom One 13)cmds(01 02 03 06 07 E3 F3)"
         "vcp(04 05 08 12 14(04 05 06 08 0B) 16 18 1A 6B AC AE B2 B6 C8 C9 "
         "CC(01 02 03 04 05 06 07 08 09 0A 0D 14 1E 26) D6(01 04 ) DA(00 01) DF"
         " E1(00 01 02) E4(04 05 06 08 0B) EF(00 01 02 03) F2)"
         "mswhql(1)asset_eep(40)mccs_ver(2.2))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_VALID);
      CK_INT(pcaps->messages->len, 0);
      CK_STR(pcaps->model, "Wacom One 13");
      CK_STR(pcaps->mccs_version_string, "2.2");
      CK_INT(pcaps->parsed_mccs_version.major, 2);
      CK_INT(pcaps->parsed_mccs_version.minor, 2);
      CK(pcaps->raw_cmds_segment_valid);
      CK(pcaps->commands != NULL);
      if (pcaps->commands) {
         char * commands = bva_as_string(pcaps->commands, true, " ");
         CK_STR(commands, "01 02 03 06 07 e3 f3");
         free(commands);
      }
      CK_INT(pcaps->vcp_features->len, 23);
      ck_feature_values(pcaps, 0xcc, "01 02 03 04 05 06 07 08 09 0a 0d 14 1e 26");
      ck_feature_values(pcaps, 0xd6, "01 04");      // "01 04 ", trailing space
      ck_feature_values(pcaps, 0xef, "00 01 02 03");
      ck_feature_no_values(pcaps, 0xf2);
      free_parsed_capabilities(pcaps);
   }
}


static void test_sample_lenovo_legion_27u_10(void) {
   // LEN-27U_10-26577.  Features F7, F8, FA have nested parenthesized
   // values, which are not supported.
   Parsed_Capabilities * pcaps = parse_capabilities_string(
         "(prot(monitor)type(LCD)model(Lenovo Legion 27U-10)cmds(01 02 03 07 0C E3 F3)"
         "vcp(02 04 05 08 10 12 14(01 05 06 08 0B 0F) 16 18 1A 52 60(11 12 0F FF 11 12 0F 31) "
         "72(05 78 FB 00 50 64 78 8C A0) 86(02 05) A5(00 01 02) AC AE B2 B6 "
         "C6(03 02 9F 00 E0 85 00 78 00 88 88 00 C8 00 74 00 00 00 00) C8 C9 CA "
         "CC(02 03 04 05 06 09 0A 0D) D6(01 05) DF E0(00 03 04 05 06) EA(00 01) "
         "EB(00 01 02) EC(00 01 FF 00 02 03) EF(00 01) F2(00 01) F4(00 01 02) "
         "F5(00 01 02 FF 00 01 04) F6(07) F7(01(01) 02 09(01 02(00 03 04 05 06) "
         "03(05 78 FB 50 64 78 8C A0)) 0A(01 02(00 03 04 05 06) "
         "03(05 78 FB 50 64 78 8C A0)) 0B(00 01) 0D(00 02) 15(00 01 02 03 04) "
         "1A(00 01) 1D(00 01 02 03 05 06 07) 21(00 01) 28(00 01) 29(00 01 02 03) "
         "2A(00 01)) F8(01(07) 02 09(01 03(05 78 FB 50 64 78 8C A0)) "
         "0A(01 03(05 78 FB 50 64 78 8C A0)) 0B(00 01) 0D(00 02) 15(00 01 02 03 04) "
         "1A(00 01) 1D(00 01 02 03 05 06 07) 21(00 01) 28(00 01) 29(00 01 02 03) "
         "2A(00 01)) F9(01 02 03 04 05 06 0A) FA(00 10 12 14 86 A5 E0 EA EF(00 01 07 08 09) "
         "F7(0B 13 15 21) F9) FB FC FD)mswhql(1)asset_eep(40)mccs_ver(2.2))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_USABLE);
      CK_INT(pcaps->messages->len, 3);       // features xf7, xf8, xfa
      CK_STR(pcaps->model, "Lenovo Legion 27U-10");
      CK_STR(pcaps->mccs_version_string, "2.2");
      CK(pcaps->raw_cmds_segment_valid);
      CK_INT(pcaps->vcp_features->len, 42);
      // values are kept in order, including duplicates
      ck_feature_values(pcaps, 0x60, "11 12 0f ff 11 12 0f 31");
      ck_feature_values(pcaps, 0x72, "05 78 fb 00 50 64 78 8c a0");   // gamma, unsorted
      ck_feature_values(pcaps, 0xc6, "03 02 9f 00 e0 85 00 78 00 88 88 00 c8 00 74 00 00 00 00");
      ck_feature_values(pcaps, 0xf6, "07");
      ck_feature_values(pcaps, 0xf9, "01 02 03 04 05 06 0a");
      ck_feature_invalid_values(pcaps, 0xf7);
      ck_feature_invalid_values(pcaps, 0xf8);
      ck_feature_invalid_values(pcaps, 0xfa);
      ck_feature_no_values(pcaps, 0xfd);
      free_parsed_capabilities(pcaps);
   }
}


static void test_missing_closing_paren(void) {
   Parsed_Capabilities * pcaps = parse_capabilities_string("(vcp(10 20)");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_INVALID);
      CK(pcaps->messages != NULL);
      CK(pcaps->messages->len > 0);
      free_parsed_capabilities(pcaps);
   }
}


static void test_invalid_mccs_version(void) {
   Parsed_Capabilities * pcaps = parse_capabilities_string("(model(X)mccs_ver(9.9))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_USABLE);
      CK(pcaps->messages->len > 0);
      free_parsed_capabilities(pcaps);
   }
}


static void test_no_surrounding_parens(void) {
   // Apple Cinema Display violates the spec and omits the outer parens
   Parsed_Capabilities * pcaps = parse_capabilities_string("model(Apple Display)VCP(10 12)");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_STR(pcaps->model, "Apple Display");
      CK(pcaps->raw_vcp_features_seen);
      CK_INT(pcaps->vcp_features->len, 2);
      free_parsed_capabilities(pcaps);
   }
}


static void test_empty_string(void) {
   Parsed_Capabilities * pcaps = parse_capabilities_string("");
   CK(pcaps != NULL);
   if (pcaps) {
      // pathological case: no vcp segment seen at all
      CK(!pcaps->raw_vcp_features_seen);
      CK_INT(pcaps->vcp_features->len, 0);
      free_parsed_capabilities(pcaps);
   }
}


static void test_supports_table_commands(void) {
   Parsed_Capabilities * yes = parse_capabilities_string("(cmds(01 02 E2 E4)vcp(10))");
   CK(yes != NULL);
   if (yes) {
      CK(parsed_capabilities_supports_table_commands(yes));
      free_parsed_capabilities(yes);
   }

   Parsed_Capabilities * no = parse_capabilities_string("(cmds(01 02)vcp(10))");
   CK(no != NULL);
   if (no) {
      CK(!parsed_capabilities_supports_table_commands(no));
      free_parsed_capabilities(no);
   }

   CK(!parsed_capabilities_supports_table_commands(NULL));
}


static void test_capabilities_validity_name(void) {
   // capabilities_validity_name() wraps vnt_name(), which returns the
   // stringified enum constant (VN macro's #v), not a descriptive title.
   CK_STR(capabilities_validity_name(CAPABILITIES_VALID),   "CAPABILITIES_VALID");
   CK_STR(capabilities_validity_name(CAPABILITIES_USABLE),  "CAPABILITIES_USABLE");
   CK_STR(capabilities_validity_name(CAPABILITIES_INVALID), "CAPABILITIES_INVALID");
}


static void test_whitespace_before_closing_paren(void) {
   // Only whitespace remains after the last segment
   Parsed_Capabilities * pcaps = parse_capabilities_string(
         "(prot(monitor)vcp(10 12) )");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_VALID);
      CK_INT(pcaps->messages->len, 0);
      CK(pcaps->raw_vcp_features_seen);
      CK_INT(pcaps->vcp_features->len, 2);
      ck_feature_no_values(pcaps, 0x10);
      ck_feature_no_values(pcaps, 0x12);
      free_parsed_capabilities(pcaps);
   }

   // Nothing but whitespace inside the parens
   pcaps = parse_capabilities_string("(  )");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_VALID);
      CK_INT(pcaps->messages->len, 0);
      CK(!pcaps->raw_vcp_features_seen);
      CK_INT(pcaps->vcp_features->len, 0);
      free_parsed_capabilities(pcaps);
   }
}


static void test_spaces_before_value_list(void) {
   // one space, several spaces, no space, and a feature without values
   Parsed_Capabilities * pcaps = parse_capabilities_string(
         "(vcp(10 (01 02) 12   (03)14(05) 16))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_VALID);
      CK_INT(pcaps->messages->len, 0);
      CK_INT(pcaps->vcp_features->len, 4);
      ck_feature_values(pcaps, 0x10, "01 02");
      ck_feature_values(pcaps, 0x12, "03");
      ck_feature_values(pcaps, 0x14, "05");
      ck_feature_no_values(pcaps, 0x16);
      free_parsed_capabilities(pcaps);
   }

   // only feature in the segment
   pcaps = parse_capabilities_string("(vcp(60 (01 02)))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_VALID);
      CK_INT(pcaps->messages->len, 0);
      CK_INT(pcaps->vcp_features->len, 1);
      ck_feature_values(pcaps, 0x60, "01 02");
      free_parsed_capabilities(pcaps);
   }
}


static void test_duplicate_segments(void) {
   // Later cmds, model, mccs_ver segments replace earlier ones
   Parsed_Capabilities * pcaps = parse_capabilities_string(
         "(model(First)cmds(01 02)mccs_ver(2.0)vcp(10)"
         "model(Second)cmds(03 0C)mccs_ver(2.1))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_USABLE);
      CK_INT(pcaps->messages->len, 3);
      CK_STR(g_ptr_array_index(pcaps->messages, 0), "Duplicate model segment");
      CK_STR(g_ptr_array_index(pcaps->messages, 1), "Duplicate cmds segment");
      CK_STR(g_ptr_array_index(pcaps->messages, 2), "Duplicate mccs_ver segment");
      CK_STR(pcaps->model, "Second");
      CK_STR(pcaps->mccs_version_string, "2.1");
      CK_INT(pcaps->parsed_mccs_version.major, 2);
      CK_INT(pcaps->parsed_mccs_version.minor, 1);
      CK(pcaps->raw_cmds_segment_valid);
      CK(pcaps->commands != NULL);
      if (pcaps->commands) {
         char * commands = bva_as_string(pcaps->commands, true, " ");
         CK_STR(commands, "03 0c");
         free(commands);
      }
      CK_INT(pcaps->vcp_features->len, 1);
      free_parsed_capabilities(pcaps);
   }

   // Duplicate of an invalid cmds segment: earlier commands is NULL
   pcaps = parse_capabilities_string("(cmds(01 2)vcp(10)cmds(03))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_USABLE);
      CK_INT(pcaps->messages->len, 2);    // invalid cmds, duplicate cmds
      CK(pcaps->commands != NULL);
      if (pcaps->commands) {
         char * commands = bva_as_string(pcaps->commands, true, " ");
         CK_STR(commands, "03");
         free(commands);
      }
      free_parsed_capabilities(pcaps);
   }

   // Later vcp segment replaces earlier one
   pcaps = parse_capabilities_string("(vcp(10 12)model(M)vcp(12 14(01 02)))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_USABLE);
      CK_INT(pcaps->messages->len, 1);
      CK_STR(g_ptr_array_index(pcaps->messages, 0), "Duplicate vcp segment");
      CK(pcaps->raw_vcp_features_seen);
      CK_INT(pcaps->vcp_features->len, 2);
      CK(find_feature(pcaps, 0x10) == NULL);
      ck_feature_no_values(pcaps, 0x12);
      ck_feature_values(pcaps, 0x14, "01 02");
      CK_STR(pcaps->model, "M");
      free_parsed_capabilities(pcaps);
   }
}


static void test_empty_segments(void) {
   // Empty segments do not stop parsing; later segments are still processed
   Parsed_Capabilities * pcaps = parse_capabilities_string(
         "(prot(monitor)model()cmds()mswhql()vcp(10 12))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_USABLE);
      CK_INT(pcaps->messages->len, 3);
      CK_STR(g_ptr_array_index(pcaps->messages, 0), "Empty model segment");
      CK_STR(g_ptr_array_index(pcaps->messages, 1), "Empty cmds segment");
      CK_STR(g_ptr_array_index(pcaps->messages, 2), "Empty mswhql segment");
      CK_STR(pcaps->model, "");
      CK(pcaps->raw_cmds_segment_seen);
      CK(pcaps->commands != NULL);
      if (pcaps->commands)
         CK_INT(bva_length(pcaps->commands), 0);
      CK_INT(pcaps->vcp_features->len, 2);
      ck_feature_no_values(pcaps, 0x10);
      ck_feature_no_values(pcaps, 0x12);
      free_parsed_capabilities(pcaps);
   }

   // Empty vcp segment
   pcaps = parse_capabilities_string("(model(M)vcp())");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_USABLE);
      CK_INT(pcaps->messages->len, 1);
      CK_STR(g_ptr_array_index(pcaps->messages, 0), "Empty vcp segment");
      CK(pcaps->raw_vcp_features_seen);
      CK_INT(pcaps->vcp_features->len, 0);
      CK_STR(pcaps->model, "M");
      free_parsed_capabilities(pcaps);
   }

   // Empty mccs_ver segment: only the empty segment message
   pcaps = parse_capabilities_string("(mccs_ver()vcp(10))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_USABLE);
      CK_INT(pcaps->messages->len, 1);
      CK_STR(g_ptr_array_index(pcaps->messages, 0), "Empty mccs_ver segment");
      CK_STR(pcaps->mccs_version_string, "");
      CK_INT(pcaps->vcp_features->len, 1);
      free_parsed_capabilities(pcaps);
   }
}


static void test_invalid_feature_code_token(void) {
   // A token longer than 2 characters is split after 2 characters whether or
   // not they are valid, each invalid part getting a message.  The value list
   // of the last part, an invalid code, is skipped.
   Parsed_Capabilities * pcaps = parse_capabilities_string("(vcp(GGG(01) 10))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_USABLE);
      CK_INT(pcaps->messages->len, 2);
      CK_STR(g_ptr_array_index(pcaps->messages, 0), "Feature GG (Invalid code)");
      CK_STR(g_ptr_array_index(pcaps->messages, 1), "Feature G (Invalid code)");
      CK_INT(pcaps->vcp_features->len, 1);
      ck_feature_no_values(pcaps, 0x10);
      free_parsed_capabilities(pcaps);
   }

   // A valid feature run together after an invalid code is still parsed,
   // with its value list
   pcaps = parse_capabilities_string("(vcp(0G14(05 06) 16))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_USABLE);
      CK_INT(pcaps->messages->len, 1);
      CK_STR(g_ptr_array_index(pcaps->messages, 0), "Feature 0G (Invalid code)");
      CK_INT(pcaps->vcp_features->len, 2);
      ck_feature_values(pcaps, 0x14, "05 06");
      ck_feature_no_values(pcaps, 0x16);
      free_parsed_capabilities(pcaps);
   }

   // Valid codes run together are still split
   pcaps = parse_capabilities_string("(vcp(1020 1G0 30))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_USABLE);
      CK_INT(pcaps->messages->len, 2);
      CK_STR(g_ptr_array_index(pcaps->messages, 0), "Feature 1G (Invalid code)");
      CK_STR(g_ptr_array_index(pcaps->messages, 1), "Feature 0 (Invalid code)");
      CK_INT(pcaps->vcp_features->len, 3);
      ck_feature_no_values(pcaps, 0x10);
      ck_feature_no_values(pcaps, 0x20);
      ck_feature_no_values(pcaps, 0x30);
      free_parsed_capabilities(pcaps);
   }
}


static void test_missing_feature_code(void) {
   // Value list following another value list: (02) has no feature code
   Parsed_Capabilities * pcaps = parse_capabilities_string("(vcp(60(01)(02) 10))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_USABLE);
      CK_INT(pcaps->messages->len, 1);
      CK_STR(g_ptr_array_index(pcaps->messages, 0), "Missing feature code before value list");
      CK_INT(pcaps->vcp_features->len, 2);
      ck_feature_values(pcaps, 0x60, "01");
      ck_feature_no_values(pcaps, 0x10);
      free_parsed_capabilities(pcaps);
   }

   // Value list at the start of the vcp segment
   pcaps = parse_capabilities_string("(vcp((01) 10))");
   CK(pcaps != NULL);
   if (pcaps) {
      CK_INT(pcaps->caps_validity, CAPABILITIES_USABLE);
      CK_INT(pcaps->messages->len, 1);
      CK_STR(g_ptr_array_index(pcaps->messages, 0), "Missing feature code before value list");
      CK_INT(pcaps->vcp_features->len, 1);
      ck_feature_no_values(pcaps, 0x10);
      free_parsed_capabilities(pcaps);
   }
}


int main(int argc, char ** argv) {
   setvbuf(stdout, NULL, _IONBF, 0);   // so output survives a crash

   init_vcp_feature_codes();

   test_store_bytehex_list_lenient();
   test_store_bytehex_list_lenient_reentrant();

   test_no_values();
   test_valid_value_list();
   test_invalid_value_list();
   test_free_null_safe();

   test_simple_valid_string();
   test_vcp_segment_feature_ids();
   test_feature_with_values();
   test_values_not_separated_by_spaces();
   test_invalid_values_not_separated_by_spaces();
   test_cmds_single_digit_value();
   test_sample_simple();
   test_sample_lg_25um65();
   test_sample_asus_pb287();
   test_sample_wacom_one_13();
   test_sample_lenovo_legion_27u_10();
   test_missing_closing_paren();
   test_invalid_mccs_version();
   test_no_surrounding_parens();
   test_empty_string();
   test_whitespace_before_closing_paren();
   test_spaces_before_value_list();
   test_duplicate_segments();
   test_empty_segments();
   test_missing_feature_code();
   test_invalid_feature_code_token();
   test_supports_table_commands();
   test_capabilities_validity_name();

   printf("\n%s: %d checks, %d passed, %d failed\n",
          (failed == 0) ? "PASS" : "FAIL", total, total - failed, failed);
   return (failed == 0) ? 0 : 1;
}
