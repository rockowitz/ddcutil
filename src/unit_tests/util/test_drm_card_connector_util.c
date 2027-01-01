/** @file test_drm_card_connector_util.c
 *
 *  Standalone unit tests for the pure functions in
 *  src/util/drm_card_connector_util.c: parsing a sysfs DRM connector name into a
 *  Drm_Connector_Identifier, the identifier equality/compare operators, the
 *  connector-name comparison used for natural sorting, and the repr functions.
 *
 *  check_video_adapters_list_implements_drm() is exercised against mock video
 *  adapter directories created in a temporary directory.
 *
 *  The functions that scan /sys (get_sysfs_drm_card_numbers,
 *  check_all_video_adapters_implement_drm) depend on the host's hardware and are
 *  not exercised here.
 *
 *  Prints one line per failing check and a summary; exit status is 0 if all
 *  checks pass, 1 otherwise.
 *
 *  Not a libddcutil client -- it links the internal util convenience library
 *  directly, since these symbols are not exported from libddcutil.
 */

// Copyright (C) 2026 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <glib-2.0/glib.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/drm_card_connector_util.h"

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

static Drm_Connector_Identifier dci(int cardno, int connector_id,
                                    int connector_type, int connector_type_id) {
   Drm_Connector_Identifier d = { cardno, connector_id, connector_type, connector_type_id };
   return d;
}

static void test_dci_eq(void) {
   // a positive matching connector_id makes two identifiers equal regardless
   // of the other fields
   CK(dci_eq(dci(1, 5, 10, 2), dci(9, 5, 99, 99)) == true);

   // connector_id <= 0: equality requires cardno, type, and type_id to match
   CK(dci_eq(dci(1, 0, 10, 2), dci(1, 0, 10, 2)) == true);
   CK(dci_eq(dci(1, 0, 10, 2), dci(1, 0, 10, 3)) == false);   // type_id differs
   CK(dci_eq(dci(1, 0, 10, 2), dci(2, 0, 10, 2)) == false);   // cardno differs
   CK(dci_eq(dci(1, 0, 10, 2), dci(1, 0, 11, 2)) == false);   // type differs

   // connector_id of 0 does not trigger the id-match shortcut
   CK(dci_eq(dci(1, 0, 10, 2), dci(2, 0, 11, 3)) == false);
}

static void test_dci_cmp(void) {
   // ordered by cardno, then connector_type, then connector_type_id
   CK_INT(dci_cmp(dci(0, -1, 5, 2), dci(1, -1, 5, 2)), -1);
   CK_INT(dci_cmp(dci(1, -1, 5, 2), dci(0, -1, 5, 2)),  1);
   CK_INT(dci_cmp(dci(1, -1, 5, 2), dci(1, -1, 7, 2)), -1);   // type
   CK_INT(dci_cmp(dci(1, -1, 5, 2), dci(1, -1, 5, 9)), -1);   // type_id
   CK_INT(dci_cmp(dci(1, -1, 5, 2), dci(1, -1, 5, 2)),  0);   // equal
}

static void test_parse(void) {
   Drm_Connector_Identifier d = parse_sys_drm_connector_name("card0-DP-1");
   CK_INT(d.cardno, 0);
   CK_INT(d.connector_type_id, 1);
   CK_INT(d.connector_id, -1);            // not set by the name parse

   d = parse_sys_drm_connector_name("card1-HDMI-A-3");
   CK_INT(d.cardno, 1);
   CK_INT(d.connector_type_id, 3);

   // unparseable name yields the all-(-1) sentinel
   d = parse_sys_drm_connector_name("not-a-connector");
   CK_INT(d.cardno, -1);
   CK_INT(d.connector_type_id, -1);
}

static void test_name_cmp(void) {
   // NULL handling
   CK_INT(sys_drm_connector_name_cmp0(NULL, "card0-DP-1"), -1);
   CK_INT(sys_drm_connector_name_cmp0(NULL, NULL), 0);
   CK_INT(sys_drm_connector_name_cmp0("card0-DP-1", NULL), 1);

   // same card and type, ordered numerically by the trailing id
   CK(sys_drm_connector_name_cmp0("card0-DP-1", "card0-DP-2") < 0);
   CK(sys_drm_connector_name_cmp0("card1-DP-10", "card1-DP-2") > 0);   // 10 after 2
   CK_INT(sys_drm_connector_name_cmp0("card0-DP-1", "card0-DP-1"), 0);

   // lower card number sorts first
   CK(sys_drm_connector_name_cmp0("card0-DP-9", "card1-DP-1") < 0);
}

static void test_repr(void) {
   Drm_Connector_Identifier d = dci(2, -1, -1, 7);
   char * r = dci_repr(d);
   CK(strstr(r, "cardno=2") != NULL);
   CK(strstr(r, "connector_type_id=7") != NULL);

   // the thread-buffer variant yields the same text
   char * rt = dci_repr_t(d);
   CK(strcmp(r, rt) == 0);
   free(r);
}

// Creates a mock /sys video adapter directory.
//   pci_class   contents of the class attribute, e.g. "0x030000"
//   card        name of the drm/cardN subdirectory, NULL if the driver created none
//   connector   name of a card connector subdirectory of drm/cardN, NULL if none
// Returns the adapter directory name, caller must free.
static char * make_adapter(const char * root,
                           const char * name,
                           const char * pci_class,
                           const char * card,
                           const char * connector)
{
   char * adapter_dir = g_build_filename(root, name, NULL);
   g_mkdir_with_parents(adapter_dir, 0700);

   char * class_fn  = g_build_filename(adapter_dir, "class", NULL);
   char * class_val = g_strdup_printf("%s\n", pci_class);
   g_file_set_contents(class_fn, class_val, -1, NULL);
   g_free(class_val);
   g_free(class_fn);

   if (card) {
      char * dir = (connector)
                      ? g_build_filename(adapter_dir, "drm", card, connector, NULL)
                      : g_build_filename(adapter_dir, "drm", card, NULL);
      g_mkdir_with_parents(dir, 0700);
      g_free(dir);
   }
   return adapter_dir;
}

static bool check_adapters(const char * dir1, const char * dir2) {
   GPtrArray * adapters = g_ptr_array_new();
   if (dir1)
      g_ptr_array_add(adapters, (char*) dir1);
   if (dir2)
      g_ptr_array_add(adapters, (char*) dir2);
   bool result = check_video_adapters_list_implements_drm(adapters);
   g_ptr_array_free(adapters, true);
   return result;
}

static void test_check_video_adapters_list(void) {
   char * root = g_dir_make_tmp("ddcutil_test_adapters_XXXXXX", NULL);
   CK(root != NULL);
   if (!root)
      return;

   // VGA controller with a connector, e.g. an integrated GPU
   char * vga       = make_adapter(root, "vga",       "0x030000", "card1", "card1-DP-1");
   // VGA controller whose driver creates no connectors, i.e. does not implement drm
   char * vga_bare  = make_adapter(root, "vga_bare",  "0x030000", "card2", NULL);
   // VGA controller with no drm directory at all
   char * vga_nodrm = make_adapter(root, "vga_nodrm", "0x030000", NULL,    NULL);
   // 3D controller with a drm card but no connectors, e.g. a render offload only GPU
   char * gpu3d     = make_adapter(root, "gpu3d",     "0x030200", "card0", NULL);
   // 3D controller with no drm directory, e.g. no driver bound
   char * gpu3d_nodrm = make_adapter(root, "gpu3d_nodrm", "0x030200", NULL, NULL);
   // 3D controller that does have a connector
   char * gpu3d_conn = make_adapter(root, "gpu3d_conn", "0x030200", "card3", "card3-HDMI-A-1");

   CK(check_adapters(vga, NULL) == true);
   CK(check_adapters(vga_bare, NULL) == false);
   CK(check_adapters(vga_nodrm, NULL) == false);
   CK(check_adapters(vga, vga_bare) == false);
   CK(check_adapters(vga_bare, vga) == false);
   CK(check_adapters(gpu3d_conn, NULL) == true);

   // a 3D controller without connectors is ignored, in either order ...
   CK(check_adapters(gpu3d, vga) == true);
   CK(check_adapters(vga, gpu3d) == true);
   CK(check_adapters(gpu3d_nodrm, vga) == true);
   CK(check_adapters(gpu3d, gpu3d_conn) == true);

   // ... but only if some other adapter has connectors
   CK(check_adapters(gpu3d, NULL) == false);
   CK(check_adapters(gpu3d, gpu3d_nodrm) == false);
   CK(check_adapters(gpu3d, vga_bare) == false);
   CK(check_adapters(vga_bare, gpu3d) == false);

   char * cmd = g_strdup_printf("rm -rf '%s'", root);
   if (system(cmd) != 0)
      printf("Unable to remove %s\n", root);
   g_free(cmd);
   g_free(vga);
   g_free(vga_bare);
   g_free(vga_nodrm);
   g_free(gpu3d);
   g_free(gpu3d_nodrm);
   g_free(gpu3d_conn);
   g_free(root);
}

int main(int argc, char ** argv) {
   setvbuf(stdout, NULL, _IONBF, 0);   // so output survives a crash

   test_dci_eq();
   test_dci_cmp();
   test_parse();
   test_name_cmp();
   test_repr();
   test_check_video_adapters_list();

   printf("\n%s: %d checks, %d passed, %d failed\n",
          (failed == 0) ? "PASS" : "FAIL", total, total - failed, failed);
   return (failed == 0) ? 0 : 1;
}
