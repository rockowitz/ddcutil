/** @file linux_basic_util.c
 *
 *  Basic Linux user/group/thread utilities
 */

// Copyright (C) 2026 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

#include "config.h"

/** \cond */
#include <errno.h>
#include <glib-2.0/glib.h>
#include <grp.h>
#include <inttypes.h>
#include <pwd.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#ifdef TARGET_BSD
#include <pthread_np.h>
#else
#include <sys/syscall.h>
#include <sys/types.h>
#endif
#include <unistd.h>
/** \endcond */

#include "common_inlines.h"
#include "debug_util.h"
#include "string_util.h"

#include "linux_basic_util.h"


/** Gets the id number of the current thread
 *
 *  \return  thread number
 */
intmax_t get_thread_id() {
   bool debug = false;
   DBGF(debug, "Starting.");

#ifdef TARGET_BSD
   int tid = pthread_getthreadid_np();
#else
   pid_t tid = syscall(SYS_gettid);
#endif
   DBGF(debug, "Done.    Returning %jd", (intmax_t) tid);
   return tid;
}


/** Gets the id number of the current process
 *
 *  \return  process number
 */
intmax_t get_process_id()
{
   pid_t pid = syscall(SYS_getpid);
   return pid;
}


/** Checks that a thread or process id is valid.
 *
 *  @param  id  thread or process id
 *  @return true if valid, false if not
 */
bool is_valid_thread_or_process(pid_t id) {
   bool debug = false;
   struct stat buf;
   char procfn[20];
   snprintf(procfn, 20, "/proc/%d", id);
   int rc = stat(procfn, &buf);
   bool result = (rc == 0);
   DBGF(debug, "File: %s, returning %s", procfn, sbool(result));
   if (!result)
      DBG("!!! Returning: %s", sbool(result));
   return result;
}


/** Returns the name for a user id
 *
 *  @param uid  user id
 *  @return name of user, or "unknown" if unrecognized
 *
 *  The returned string should not be freed.  It is an interned string,
 *  valid for the life of the process, so the results of multiple calls,
 *  e.g. for uid and euid, can be used together.  Thread safe.
 */
char * uid_name(int uid) {
   char * result = "unknown";
   struct passwd   pwd;
   struct passwd * pw = NULL;
   long   bufsz = sysconf(_SC_GETPW_R_SIZE_MAX);
   if (bufsz <= 0)
      bufsz = 1024;
   char * buf = g_malloc(bufsz);
   int rc;
   while ( (rc = getpwuid_r(uid, &pwd, buf, bufsz, &pw)) == ERANGE) {
      bufsz *= 2;
      buf = g_realloc(buf, bufsz);
   }
   if (rc == 0 && pw)
      result = (char *) g_intern_string(pw->pw_name);
   g_free(buf);
   return result;
}


/** Returns the name for a group id
 *
 *  @param gid  group id
 *  @return name of group, or "unknown" if unrecognized
 *
 *  The returned string should not be freed.  It is an interned string,
 *  valid for the life of the process, so the results of multiple calls,
 *  e.g. for gid and egid, can be used together.  Thread safe.
 */
char * gid_name(int gid) {
   char * result = "unknown";
   struct group   grp;
   struct group * gr = NULL;
   long   bufsz = sysconf(_SC_GETGR_R_SIZE_MAX);
   if (bufsz <= 0)
      bufsz = 1024;
   char * buf = g_malloc(bufsz);
   int rc;
   while ( (rc = getgrgid_r(gid, &grp, buf, bufsz, &gr)) == ERANGE) {
      bufsz *= 2;
      buf = g_realloc(buf, bufsz);
   }
   if (rc == 0 && gr)
      result = (char *) g_intern_string(gr->gr_name);
   g_free(buf);
   return result;
}


bool group_i2c_exists() {
   bool debug  = false;
   bool result = false;

   struct group * pgi2c = getgrnam("i2c");
   if (pgi2c) {
      result = true;
   }
   DBGF(debug, "Returning %s", sbool(result));
   return result;
}


/** Checks whether a user is configured as a member of a group, either as
 *  a member listed in the group database or by having the group as primary
 *  group.  The group database lists only members for whom the group is
 *  a supplementary group.
 *
 *  @param uname  user name
 *  @param uid    user id
 *  @param grp    group database entry
 *  @return true if the user is a member of the group
 */
static bool user_configured_in_group(const char * uname, int uid, struct group * grp) {
   bool result = false;
   for (int ndx = 0; grp->gr_mem[ndx] && !result; ndx++) {
      char * curname = grp->gr_mem[ndx];
      rtrim_in_place(curname);
      if (streq(curname, uname))
         result = true;
   }
   if (!result) {
      struct passwd * pw = getpwuid(uid);
      if (pw && pw->pw_gid == grp->gr_gid)
         result = true;
   }
   return result;
}


/** Checks whether the current process has a group, as its real or
 *  effective group id or as a supplementary group.
 *
 *  Unlike the group database, this reflects only the group memberships
 *  in effect when the login session started.
 *
 *  @param gid  group id
 *  @return true if the process has the group
 */
static bool process_has_group(gid_t gid) {
   bool result = (getgid() == gid || getegid() == gid);
   if (!result) {
      int ct = getgroups(0, NULL);
      if (ct > 0) {
         gid_t * groups = g_new(gid_t, ct);
         ct = getgroups(ct, groups);
         for (int ndx = 0; ndx < ct && !result; ndx++) {
            if (groups[ndx] == gid)
               result = true;
         }
         g_free(groups);
      }
   }
   return result;
}


/** Reports whether group i2c exists, whether the current user is a
 *  member of the group, and whether the current process has the group.
 *
 *  Membership is taken from the group and password databases, and includes
 *  having i2c as primary group.  A user added to group i2c does not have the
 *  group until starting a new login session, so the result is whether the
 *  current process has the group, which is what determines access.
 *
 *  @param collector  GPtrArray to which report lines are appended
 *  @return true if group i2c exists and the current process has it
 */
bool check_group_i2c_collect(GPtrArray* collector) {
   bool debug = false;
   bool result = false;
   bool cur_user_in_group_i2c = false;
   bool cur_euser_in_group_i2c = false;

   g_ptr_array_add(collector, strdup("Checking for group i2c..."));

   int uid  = (int) getuid();
   int euid = (int) geteuid();
   char * cur_uname  = uid_name(uid);
   char * cur_euname = uid_name(euid);

   struct group * pgi2c = getgrnam("i2c");
   if (pgi2c) {
      g_ptr_array_add(collector, strdup("Group i2c exists"));
      cur_user_in_group_i2c = user_configured_in_group(cur_uname, uid, pgi2c);
      if (euid != uid)
         cur_euser_in_group_i2c = user_configured_in_group(cur_euname, euid, pgi2c);
      result = process_has_group(pgi2c->gr_gid);
      bool in_group_i2c = false;
      if (cur_user_in_group_i2c) {
         in_group_i2c = true;
         char * s = g_strdup_printf("Current user %s is a member of group i2c", cur_uname);
         g_ptr_array_add(collector, s);
      }
      else if (uid != euid && cur_euser_in_group_i2c) {
         in_group_i2c = true;
         char * s = g_strdup_printf("Current euser %s is a member of group i2c", cur_euname);
         g_ptr_array_add(collector, s);
      }
      if (!in_group_i2c) {
         if (streq(cur_uname, "root")) {
            g_ptr_array_add(collector, strdup("Current user is root, membership in group i2c not needed"));
         }
         else {
            char * s = g_strdup_printf("WARNING: Current user %s is NOT a member of group i2c", cur_uname);
            g_ptr_array_add(collector, s);
            if (uid != euid) {
               char * s1 = g_strdup_printf("WARNING: Current euser %s is NOT a member of group i2c", cur_euname);
               g_ptr_array_add(collector, s1);
            }
         }
      }
      if (in_group_i2c && !result) {
         g_ptr_array_add(collector, strdup(
               "WARNING: The current process does not have group i2c. "
               "Log out and back in for the group membership to take effect."));
      }
      else if (!in_group_i2c && result) {
         g_ptr_array_add(collector, strdup("The current process has group i2c"));
      }
   }
   else {
      g_ptr_array_add(collector, strdup("Group i2c does not exist"));
   }
   DBGF(debug, "Returning: %s", sbool(result));
   return result;
}


/** Checks whether the current process has group i2c.
 *  See check_group_i2c_collect().
 *
 *  @return true if group i2c exists and the current process has it
 */
bool cur_user_in_group_i2c() {
   bool debug  = false;
   GPtrArray * collector = g_ptr_array_new_with_free_func(g_free);
   bool result = check_group_i2c_collect(collector);
   if (debug) {
      for (int ndx = 0; ndx < collector->len; ndx++) {
         DBG("%s", g_ptr_array_index(collector, ndx));
      }
   }
   g_ptr_array_free(collector, true);
   return result;
}


/** Gets the owner and group ids for a file.
 *
 *  @param fqfn     name of file to check
 *  @param uid_loc  where to return owner id
 *  @param gid_loc  where to return group id
 *  @return false if stat() failed, true otherwise
 */
bool get_file_owner_group_ids(const char * fqfn, uid_t* uid_loc, gid_t* gid_loc) {
   *uid_loc = -1;
   *gid_loc = -1;

   struct stat st;
   bool ok = true;

   if (stat(fqfn, &st) == -1) {
      perror("stat");
      ok = false;
   }
   else {
      *uid_loc = st.st_uid;
      *gid_loc = st.st_gid;
   }
   return ok;
}


/** Checks that a file has group permission bits RW set.
 *
 *  @param  fqfn      name of file to check
 *  @return true if bits are set, false if not
 *
 *  @remark
 *  Note that this function checks the bits recorded in the inode. which do not
 *  account for an ACL granting access beyond them, as udev does for
 *  /dev/i2c devices.  See is_cur_user_acl_rw() in acl_util.c.
 */
bool is_file_group_perm_rw(const char * fqfn) {
   bool debug = false;

   bool result = false;
   struct stat st;
   if (stat(fqfn, &st) == 0) {
      bool group_read  = (st.st_mode & S_IRGRP) != 0;
      bool group_write = (st.st_mode & S_IWGRP) != 0;
      if (group_read && group_write)
         result = true;
   }

   DBGF(debug, "File %s, returning %s", fqfn, sbool(result));
   return result;
}


bool is_file_group_i2c(const char * fqfn) {
   bool result = false;
   uid_t uid;
   gid_t gid;

   bool ok = get_file_owner_group_ids(fqfn, &uid, &gid);
   if (ok) {
      if (streq(gid_name(gid), "i2c"))
         result = true;
   }
   return result;
}
