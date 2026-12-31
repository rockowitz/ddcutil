/** @file test_coredefs.c
 *
 *  Standalone unit tests for the definitions in src/util/coredefs.h and
 *  src/util/coredefs_base.h: Byte, ARRAY_SIZE(), ASSERT_IFF(), G_STRLCPY(),
 *  SETCLR_BIT(), FREE(), EBUSY, and the I2C and SYS name constants.
 *
 *  Prints one line per failing check and a summary; exit status is 0 if all
 *  checks pass, 1 otherwise.
 *
 *  The definitions are all macros and types, so nothing is linked from the
 *  util convenience library; glib supplies g_strlcpy().
 */

// Copyright (C) 2026 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#include <errno.h>
#include <glib-2.0/glib.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "util/coredefs.h"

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


// Counts evaluations of a macro argument.
static int eval_ct = 0;
static bool counted(bool v) { eval_ct++; return v; }


#ifndef NDEBUG
// Runs ASSERT_IFF(c1, c2) in a child process.  Returns true if the child
// was terminated by SIGABRT, i.e. the assertion failed.
static bool assert_iff_aborts(bool c1, bool c2) {
   fflush(stdout);
   pid_t pid = fork();
   if (pid == 0) {
      // keep the expected assertion message out of the test log
      if (!freopen("/dev/null", "w", stderr)) { /* ignore */ }
      ASSERT_IFF(c1, c2);
      _exit(0);
   }
   int status = 0;
   waitpid(pid, &status, 0);
   return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
}
#endif


static void test_byte_and_array_size(void) {
   CK_INT(sizeof(Byte), 1);
   Byte b = 0xff;
   CK(b > 0);                    // unsigned
   CK_INT(b + 1, 256);

   int ints[7];
   CK_INT(ARRAY_SIZE(ints), 7);
   struct { char c; double d; } recs[3];
   CK_INT(ARRAY_SIZE(recs), 3);
   char s[] = "abc";
   CK_INT(ARRAY_SIZE(s), 4);     // includes the trailing NUL
   (void) ints; (void) recs;
}


static void test_assert_iff(void) {
   // the passing cases simply return
   ASSERT_IFF(true,  true);
   ASSERT_IFF(false, false);
   ASSERT_IFF(1 + 1 == 2, 3);    // any nonzero value counts as true
   ASSERT_IFF(NULL, 0);
   CK(true);
#ifndef NDEBUG
   CK(!assert_iff_aborts(true,  true));
   CK(!assert_iff_aborts(false, false));
   CK( assert_iff_aborts(true,  false));
   CK( assert_iff_aborts(false, true));
#endif
}


static void test_g_strlcpy_macro(void) {
   char buf[6];

   // short source: copied whole
   memset(buf, 'x', sizeof(buf));
   G_STRLCPY(buf, "abc", sizeof(buf));
   CK_STR(buf, "abc");

   // exact fit: size-1 characters plus NUL
   memset(buf, 'x', sizeof(buf));
   G_STRLCPY(buf, "abcde", sizeof(buf));
   CK_STR(buf, "abcde");

   // long source: truncated to size-1, always terminated
   memset(buf, 'x', sizeof(buf));
   G_STRLCPY(buf, "abcdefghij", sizeof(buf));
   CK_STR(buf, "abcde");
   CK_INT(buf[5], '\0');

   // size 1: empty string
   memset(buf, 'x', sizeof(buf));
   G_STRLCPY(buf, "abc", 1);
   CK_STR(buf, "");
   CK_INT(buf[1], 'x');          // nothing past the terminator is written

   // empty source
   memset(buf, 'x', sizeof(buf));
   G_STRLCPY(buf, "", sizeof(buf));
   CK_STR(buf, "");
}


static void test_setclr_bit(void) {
   unsigned f = 0x00;
   SETCLR_BIT(f, 0x04, true);
   CK_INT(f, 0x04);
   SETCLR_BIT(f, 0x04, true);    // already set
   CK_INT(f, 0x04);
   SETCLR_BIT(f, 0x04, false);
   CK_INT(f, 0x00);
   SETCLR_BIT(f, 0x04, false);   // already clear
   CK_INT(f, 0x00);

   // compound bit values set and clear every bit
   f = 0xff;
   SETCLR_BIT(f, 0x01 | 0x02, false);
   CK_INT(f, 0xfc);
   SETCLR_BIT(f, 0x01 | 0x02, true);
   CK_INT(f, 0xff);

   // other bits are left alone
   f = 0xa5;
   SETCLR_BIT(f, 0x80, false);
   CK_INT(f, 0x25);
   SETCLR_BIT(f, 0x02, true);
   CK_INT(f, 0x27);

   // the flag variable may be a member or a dereferenced pointer
   struct { uint16_t flags; } s = { 0 };
   SETCLR_BIT(s.flags, 0x8000, true);
   CK_INT(s.flags, 0x8000);
   uint16_t * p = &s.flags;
   SETCLR_BIT(*p, 0x8000, false);
   CK_INT(s.flags, 0);

   // any nonzero _onoff sets; _onoff is evaluated once
   f = 0;
   SETCLR_BIT(f, 0x10, 42);
   CK_INT(f, 0x10);
   eval_ct = 0;
   SETCLR_BIT(f, 0x10, counted(false));
   CK_INT(f, 0);
   CK_INT(eval_ct, 1);

   // usable as the body of an unbraced if/else
   f = 0;
   if (f == 0)
      SETCLR_BIT(f, 0x01, true);
   else
      SETCLR_BIT(f, 0x02, true);
   CK_INT(f, 0x01);
}


static void test_free(void) {
   char * p = NULL;
   FREE(p);                      // NULL is a no-op
   CK(p == NULL);

   p = malloc(16);
   CK(p != NULL);
   FREE(p);
   CK(p == NULL);                // pointer is cleared
   FREE(p);                      // so a second FREE is harmless
   CK(p == NULL);

   // usable as the body of an unbraced if/else
   char * q = strdup("x");
   if (q)
      FREE(q);
   else
      CK(false);
   CK(q == NULL);
}


static void test_constants(void) {
   CK_INT(EBUSY, 16);
   CK(strerror(EBUSY) != NULL);
#ifdef TARGET_BSD
   CK_STR(I2C, "iic");
   CK_STR(SYS, "/compat/linux/sys");
#else
   CK_STR(I2C, "i2c");
   CK_STR(SYS, "/sys");
   // the constants concatenate with string literals
   CK_STR(SYS "/bus/" I2C "/devices", "/sys/bus/i2c/devices");
#endif

   // coredefs.h makes glib's MIN() available
   CK_INT(MIN(3, 5), 3);
}


int main(int argc, char ** argv) {
   setvbuf(stdout, NULL, _IONBF, 0);   // so output survives a crash

   test_byte_and_array_size();
   test_assert_iff();
   test_g_strlcpy_macro();
   test_setclr_bit();
   test_free();
   test_constants();

   printf("\n%s: %d checks, %d passed, %d failed\n",
          (failed == 0) ? "PASS" : "FAIL", total, total - failed, failed);
   return (failed == 0) ? 0 : 1;
}
