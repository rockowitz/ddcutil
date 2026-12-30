/** \file file_util.c
 *  File utility functions
 */

// Copyright (C) 2014-2026 Sanford Rockowitz <rockowitz@minsoft.com>
// SPDX-License-Identifier: GPL-2.0-or-later

/** \cond */
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <glib-2.0/glib.h>
#include <linux/limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
/** \endcond */

#include "data_structures.h"
#include "debug_util.h"
#include "report_util.h"
#include "string_util.h"
#include "subprocess_util.h"

#include "file_util.h"


/** Reads the lines of a text file into a GPtrArray, returning a #Error_Info struct
 *  if an error occurs.
 *
 *  @param  fn          file name
 *  @param  lines       pointer to GPtrArray of strings where lines will be saved
 *
 *  @return NULL if success, newly allocated #Error_Info struct if error
 *
 *  The caller is responsible for freeing the lines added to line_array.
 *
 *  @todo
 *  Consider reimplementing with modified code of file_getlines(), to return more granular #Error_Info
 */
Error_Info *
file_getlines_errinfo(
      const char *  filename,
      GPtrArray *   lines)
{
   Error_Info * errs = NULL;

   int rc = file_getlines(filename,  lines, false);
   if (rc < 0) {
      char * detail = g_strdup_printf("Error reading file %s", filename);
      errs = errinfo_new(
            rc,
            __func__,
            detail);
      free(detail);
   }
   return errs;
}


/** Reads the last lines of a text file into a GPtrArray.
 *
 *  @param  fn          file name
 *  @param  line_array  pointer to GPtrArray of strings where lines will be saved
 *  @param  verbose     if true, write message to stderr if unable to open file or other error
 *
 *  @retval >=0:  number of lines added to line_array
 *  @retval <0    -errno
 *
 *  The caller is responsible for freeing the lines added to line_array.
 */
int
file_get_last_lines(
      const char * fn,
      int          maxlines,
      GPtrArray**  line_array_loc,
      bool         verbose)
{
   bool debug = false;
   DBGF(debug, "Starting. fn=%s, maxlines=%d\n", fn, maxlines );

   int rc = 0;
   FILE * fp = fopen(fn, "r");
   if (!fp) {
      rc = -errno;
      if (verbose)
         fprintf(stderr, "Error opening file %s: %s\n", fn, strerror(errno));
   }
   else {
      Circular_String_Buffer* csb = csb_new(maxlines);
      // line == NULL => getline() allocates buffer, caller must free
      char * line = NULL;
      size_t len = 0;
      int    linectr = 0;
      errno = 0;
      while (getline(&line, &len, fp) >= 0) {
         linectr++;
         rtrim_in_place(line);     // strip trailing newline
         csb_add(csb, line, /*copy=*/ true);
         // printf("(%s) Retrieved line of length %zu: %s\n", __func__, read, line);
         free(line);
         line = NULL;  // reset for next getline() call
      }
      int errsv = errno;
      free(line);
      if (errsv != 0)  {   // getline error?
         rc = -errsv;
         if (verbose)
            fprintf(stderr, "Error reading file %s: %s\n", fn, strerror(errsv));
         csb_free(csb, /* free_strings= */ true);
      }
      else {
         rc = linectr;
         DBGF(debug, "Read %d lines", linectr);
         if (rc > maxlines)
            rc = maxlines;
         *line_array_loc = csb_to_g_ptr_array(csb);
         csb_free(csb,false);
#ifdef OUT
         if (debug) {
            GPtrArray * la = *line_array_loc;
            printf("(%s) (*line_array_loc)->len=%d\n", __func__, la->len);
            if (la->len > 0)
               printf("(%s) Line 0: %s\n", __func__, (char*)g_ptr_array_index(la, 0));
            if (la->len > 1)
               printf("(%s) Line 1: %s\n", __func__, (char*)g_ptr_array_index(la, 1));
            if (la->len > 2) {
               printf("(%s) Line %d: %s\n", __func__, la->len-2, (char*)g_ptr_array_index(la, la->len-2));
               printf("(%s) Line %d: %s\n", __func__, la->len-1, (char*)g_ptr_array_index(la, la->len-1));
            }
         }
#endif
      }

      fclose(fp);
   }

   DBGF(debug, "Done. returning: %d\n", rc);
   return rc;
}


/** Reads the first line of a file.
 *
 *  @param  fn          file name
 *  @param  verbose     if true, write message to stderr if unable to open file
 *
 *  @retval non-NULL pointer to line read (caller responsible for freeing)
 *  @retval NULL     if error or no lines in file
 */
char *
file_get_first_line(
      const char * fn,
      bool         verbose)
{
   FILE * fp = fopen(fn, "r");
   char * single_line = NULL;
   if (!fp) {
      if (verbose)
         fprintf(stderr, "Error opening %s: %s\n", fn, strerror(errno));  // TODO: strerror() not thread safe
   }
   else {
      size_t len = 0;
      ssize_t read;
      // just one line:
      read = getline(&single_line, &len, fp);
      if (read == -1) {
         if (verbose)
           printf("Nothing to read from %s\n", fn);
      }
      else {
         size_t linelen = strlen(single_line);
         if (linelen > 0 && single_line[linelen-1] == '\n') {
            // drop the trailing \n, but not the last character of a final line without one
            single_line[linelen-1] = '\0';
            // printf("\n%s", single_line);     // single_line has trailing \n
         }
      }
      fclose(fp);
   }
   // printf("(%s) fn=|%s|, returning: %p -> |%s|\n", __func__, fn, single_line, single_line);
   return single_line;
}


/** Reads a binary file, returning it as a **GByteArray**.
 *
 *  \param  fn        file name
 *  \param  est_size  estimated size
 *  \param  verbose   if open fails, write message to stderr
 *  \return if file opened, a **GByteArray** of bytes (may be 0 lengh), caller is responsible for freeing
 *          if file cannot be opened, then NULL
 */
GByteArray *
read_binary_file(
      const char * fn,
      int          est_size,
      bool         verbose)
{
   assert(fn);

   bool debug = false;
   DBGF(debug, "Starting. fn=%s,est_size=%d", fn, est_size);

   Byte  buf[1];

   GByteArray * gbarray = NULL;

   FILE * fp;
   if (!(fp = fopen(fn, "r"))) {
      int errsv = errno;
      if (verbose){
         fprintf(stderr, "Error opening \"%s\", %s\n", fn, strerror(errsv));
      }
      goto bye;
   }

   if (est_size <= 0)
      gbarray = g_byte_array_new();
   else
      gbarray = g_byte_array_sized_new(est_size);

   // TODO: read bigger hunks
   size_t ct = 0;
   while ( (ct = fread(buf, /*size*/ 1, /*nmemb*/ 1, fp) ) > 0) {
      assert(ct == 1);
      g_byte_array_append(gbarray, buf, ct);
   }
   fclose(fp);

bye:
   if (debug) {
      if (gbarray)
         DBG("Done. Returning GByteArray at %p, gbarray->data=%p, gbarray->len=%d",
                (void*)gbarray, (void*)gbarray->data, gbarray->len);
      else
         DBG("Returning NULL");
   }
   return gbarray;
}


/** Reads an entire file as a single string.
 *  As a precaution, a trailing \0 is appended to the returned value.
 *  A file that is shorter than its reported size, such as a sysfs
 *  attribute, is read in full.
 *
 *  The caller is responsible for freeing the returned buffer.
 *
 *  @param  filename   file name
 *  @param  verbose    white error message to stderr if unable to read
 *  @return pointer to newly allocated buffer, NULL if file not read
 *
 *  @remark
 *  The file is read only as far as its reported size.  A file that reports
 *  a size of 0, such as a /proc file, is returned as an empty string.
 *  Use file_getlines() for such files.
 */
char *
read_file_single_string(const char * filename, bool verbose) {
   char * buffer = NULL;
   long length;
   FILE * fp = fopen (filename, "rb");
   if (!fp) {
      if (verbose)
         fprintf(stderr, "Error opening \"%s\", %s\n", filename, strerror(errno));
      goto bye;
   }

   // fopen() succeeds on a directory, but its reported size is not usable
   struct stat statbuf;
   if (fstat(fileno(fp), &statbuf) == 0 && S_ISDIR(statbuf.st_mode)) {
      if (verbose)
         fprintf(stderr, "Error reading \"%s\", %s\n", filename, strerror(EISDIR));
      fclose(fp);
      goto bye;
   }

   if (fp) {
     fseek (fp, 0, SEEK_END);
     length = ftell (fp);
     if (length < 0) {       // make coverity happy
        if (verbose) {
           fprintf(stderr, "ftell() error on file \"%s\", %s\n", filename, strerror(errno));
        }
        fclose(fp);
        goto bye;
     }
     fseek(fp, 0, SEEK_SET);
     buffer = malloc (length+1);
     assert(buffer);
     // len1 can be less than length, e.g. for a sysfs attribute, whose
     // reported size is a page
     size_t len1 = fread(buffer, 1, length, fp);
     if (len1 < length && ferror(fp)) {
        if (verbose)
           fprintf(stderr, "Error reading \"%s\"\n", filename);
        free(buffer);
        buffer = NULL;
     }
     else {
        buffer[len1] = '\0';    // ensure there's a trailing null
     }
     fclose (fp);
   }

bye:
   return buffer;
}



/** Checks if a file exists, without checking type
 *
 * @param fqfn fully qualified file name
 * @return     true/false
 */
bool
any_file_exists(const char * fqfn) {
   struct stat stat_buf;
   int rc = stat(fqfn, &stat_buf);
   return (rc == 0);
}


/** Checks if a regular file exists.
 *
 * @param fqfn fully qualified file name
 * @return     true/false
 */
bool
regular_file_exists(const char * fqfn) {
   bool result = false;
   struct stat stat_buf;
   int rc = stat(fqfn, &stat_buf);
   if (rc == 0) {
      result = S_ISREG(stat_buf.st_mode);
   }
   return result;
}


/** Checks if a directory exists.
 *
 * @param fqfn fully qualified directory name
 * @return     true/false
 */
bool
directory_exists(const char * fqfn) {
   bool result = false;
   struct stat stat_buf;
   int rc = stat(fqfn, &stat_buf);
   if (rc == 0) {
      result = S_ISDIR(stat_buf.st_mode);
   }
   return result;
}


/** Scans list of directories to obtain file names matching a criterion
 *
 *  @param dirnames     null terminated array of pointers to directory names
 *  @param filter_func  tests directory entry
 *
 *  @return  GPtrArray of fully qualified file names
 *
 *  A free function is set on the returned GPtrArray, so g_ptr_array_free() releases
 *  all the file names
 *
 * Adapted from usbmonctl
 */
GPtrArray *
get_filenames_by_filter(
      const char *  dirnames[],
      Dirent_Filter filter_func)
{
   // const char *hiddev_paths[] = { "/dev/", "/dev/usb/", NULL };
   bool debug = false;
   GPtrArray * devnames =  g_ptr_array_new();
   g_ptr_array_set_free_func(devnames, g_free);
   char path[PATH_MAX];

   for (int i = 0; dirnames[i] != NULL; i++) {
      struct dirent ** filelist;

      int count = scandir(dirnames[i], &filelist, filter_func, alphasort);
      if (count < 0) {
         assert(count == -1);
         fprintf(stderr, "(%s) scandir() error: %s\n", __func__, strerror(errno));
         continue;
      }
      for (int j = 0; j < count; j++) {
         snprintf(path, PATH_MAX, "%s%s", dirnames[i], filelist[j]->d_name);
         g_ptr_array_add(devnames, g_strdup(path));
         free(filelist[j]);
      }
      free(filelist);
   }

   if (debug) {
      DBG("Found %d file names:", devnames->len);
      for (int ndx = 0; ndx < devnames->len; ndx++)
         printf("   %s\n", (char *) g_ptr_array_index(devnames, ndx) );
   }
   return devnames;
}


/** Gets the file name for a file descriptor
 *
 * @param  fd            file descriptor
 * @param  filename_loc  where to return a pointer to the file name
 *                       The caller is responsible for freeing this memory
 *
 * @retval 0      success
 * @retval -errno if error (see readlink() doc for possible error numbers)
 */
int
filename_for_fd(int fd, char** filename_loc) {
   bool debug = false;
   DBGF(debug, "Starting. fd=%d, filname_loc=%p", fd, filename_loc);
   char * result = calloc(1, PATH_MAX+1);
   char workbuf[40];
   int rc = 0;
   snprintf(workbuf, 40, "/proc/self/fd/%d", fd);
   DBGF(debug, "workbuf = |%s|", workbuf);

   ssize_t ct = readlink(workbuf, result, PATH_MAX);
   if (debug) {
      char b0[100];
      snprintf(b0, 100, "ls -l %s", workbuf);
      execute_shell_cmd(b0);
   }
   if (ct < 0) {
      rc = -errno;
      free(result);
      *filename_loc = NULL;
   }
   else {
      assert(ct <= PATH_MAX);
      result[ct] = '\0';
      *filename_loc = result;
   }
   DBGF(debug, "fd=%d, ct=%zd, returning: %d, *filename_loc=%p -> |%s|",
          fd, ct, rc, *filename_loc, *filename_loc);
   return rc;
}


/** Gets the file name for a file descriptor.
 *
 *  The value returned is valid until the next call to this function
 *  in the current thread.
 *
 * @param  fd    file descriptor
 * @return       file name, NULL if error
 */
char *
filename_for_fd_t(int fd) {
   bool debug = false;
   DBGF(debug, "Starting. fd=%d", fd);

   static GPrivate  key = G_PRIVATE_INIT(g_free);
   char * fn_buf = get_thread_fixed_buffer(&key, PATH_MAX);
   char * result = NULL;  // value to return
   char * filename;
   int rc = filename_for_fd(fd, &filename);
   DBGF(debug, "filename_for_fd() returned rc=%d filename->|%s|", rc, filename);
   if (rc == 0) {
      int ct = g_strlcpy(fn_buf, filename, PATH_MAX);
      DBGF(debug, "ct=%d", ct);
      free(filename);
      result = fn_buf;
   }

   DBGF(debug, "Returning: |%s|", result);
   return result;
}


// combinds dIr_ordered_foreach_with_arg() dir_filtered_ordered_foreach()

/** Selects files from a directory using any combination of three filter
 *  functions, then iterates over the selected files in an ordered manner.
 *
 *  Combines #dir_ordered_foreach(), #dir_ordered_foreach_with_arg() and
 *  #dir_filtered_ordered_foreach().  A file is processed only if it passes
 *  every filter that is set.
 *
 *  \param   dirname      directory name
 *  \param   dir_filter   tests the directory name and the name of a file in it.
 *                        If NULL, this test is not performed.
 *  \param   fn_filter_noarg  tests the name of a file, without an argument.
 *                        If NULL, this test is not performed.
 *  \param   fn_filter    tests the name of a file, using fn_filter_argument.
 *                        If NULL, this test is not performed.
 *  \param   fn_filter_argument  passed unchanged to fn_filter, may be NULL
 *  \param   compare_func qsort style function to compare filenames. If NULL use indirect_strcmp().
 *  \param   func         function to be called for each file processed
 *  \param   accumulator  pointer to a data structure passed
 *  \param   depth        logical indentation depth
 *
 *  \remark
 *  If fn_filter_argument is NULL, fn_filter is still called, with a NULL
 *  argument; a filter that requires an argument must check for it.
 */
void
dir_general_foreach(
        const char *          dirname,
        Dir_Filter_Func       dir_filter,
        Filename_Filter_Func  fn_filter_noarg,
        Filename_Filter_Func_With_Arg
                              fn_filter,
        const char *          fn_filter_argument,
        GCompareFunc          compare_func,
        Dir_Foreach_Func      func,
        void *                accumulator,
        int                   depth)
{
   bool debug = false;
   DBGF(debug, "Starting. dirname=%s, fn_filter_argument=%s%s%s",
         dirname,
         (fn_filter_argument) ? "|" : "",
         (fn_filter_argument) ? fn_filter_argument : "NULL",
         (fn_filter_argument) ? "|" : "");
   GPtrArray * simple_filenames = g_ptr_array_new_with_free_func(g_free);

   struct dirent *dent;
   DIR           *d;
   d = opendir(dirname);
   if (!d) {
      rpt_vstring(depth,"Unable to open directory %s: %s", dirname, strerror(errno));
   }
   else {
      while ((dent = readdir(d)) != NULL) {
         if (!streq(dent->d_name, ".") && !streq(dent->d_name, "..") ) {
            if ( (!dir_filter || dir_filter(dirname, dent->d_name)) &&
                 (!fn_filter_noarg || fn_filter_noarg(dent->d_name))   &&
                 (!fn_filter  || fn_filter(dent->d_name, fn_filter_argument)) )
            {
               DBGF(debug, "Adding simple filename |%s|", dent->d_name);
               g_ptr_array_add(simple_filenames, g_strdup(dent->d_name));
            }
         }
      }
      closedir(d);

      if (compare_func)
         g_ptr_array_sort(simple_filenames, compare_func);
      else
         g_ptr_array_sort(simple_filenames, indirect_strcmp);

      for (int ndx = 0; ndx < simple_filenames->len; ndx++) {
         char * fn = g_ptr_array_index(simple_filenames, ndx);
         DBGF(debug, "Calling Dir_Foreach_Func, dirname=%s, fn=%s", dirname, fn);
         func(dirname, fn, accumulator, depth);
      }
   }
   g_ptr_array_free(simple_filenames, true);

   DBGF(debug, "Done.");
}


/** Handles the boilerplate of iterating over a directory.
 *  Implemented using #dir_general_foreach().
 *
 *  \param   dirname     directory name
 *  \param   fn_filter   tests the name of a file in a directory to see if should
 *                       be processed.  If NULL, all files are processed.
 *  \param   func        function to be called for each filename in the directory
 *  \param   accumulator pointer to a data structure passed
 *  \param   depth       logical indentation depth
 *
 *  \remark
 *  Files are processed in indirect_strcmp() order.  The previous implementation
 *  processed them in the order readdir() returned them.
 */
void
dir_foreach(
      const char *         dirname,
      Filename_Filter_Func fn_filter,
      Dir_Foreach_Func     func,
      void *               accumulator,
      int                  depth)
{
   dir_general_foreach(dirname, NULL, fn_filter, NULL, NULL, NULL, func, accumulator, depth);
}


/** Iterates over a directory in an ordered manner.
 *  Implemented using #dir_general_foreach().
 *
 *  \param   dirname      directory name
 *  \param   fn_filter    tests the name of a file in a directory to see if should
 *                        be processed.  If NULL, all files are processed.
 *  \param   compare_func qsort style function to compare filenames. If NULL use indirect_strcmp().
 *  \param   func         function to be called for each filename in the directory
 *  \param   accumulator  pointer to a data structure passed
 *  \param   depth        logical indentation depth
 */
void
dir_ordered_foreach(
        const char *          dirname,
        Filename_Filter_Func  fn_filter,
        GCompareFunc          compare_func,
        Dir_Foreach_Func      func,
        void *                accumulator,
        int                   depth)
{
   dir_general_foreach(dirname, NULL, fn_filter, NULL, NULL, compare_func, func, accumulator, depth);
}


/** Iterates over a directory in an ordered manner, using a filter function
 *  that takes an argument.  Implemented using #dir_general_foreach().
 *
 *  \param   dirname      directory name
 *  \param   fn_filter    tests the name of a file, using fn_filter_argument.
 *                        If NULL, all files are processed.
 *  \param   fn_filter_argument  passed unchanged to fn_filter, may be NULL
 *  \param   compare_func qsort style function to compare filenames. If NULL use indirect_strcmp().
 *  \param   func         function to be called for each filename in the directory
 *  \param   accumulator  pointer to a data structure passed
 *  \param   depth        logical indentation depth
 */
void
dir_ordered_foreach_with_arg(
        const char *          dirname,
        Filename_Filter_Func_With_Arg
                              fn_filter,
        const char *          fn_filter_argument,
        GCompareFunc          compare_func,
        Dir_Foreach_Func      func,
        void *                accumulator,
        int                   depth)
{
   dir_general_foreach(dirname, NULL, NULL, fn_filter, fn_filter_argument, compare_func,
                       func, accumulator, depth);
}


/** Selects files from a directory using a filter function,
 *  then Iterates over the selected files in an ordered manner.
 *  Implemented using #dir_general_foreach().
 *
 *  \param   dirname      directory name
 *  \param   dir_filter   tests the directory name and the name of a file in it.
 *                        If NULL, all files are processed.
 *  \param   compare_func qsort style function to compare filenames. If NULL use indirect_strcmp().
 *  \param   func         function to be called for each file processed
 *  \param   accumulator  pointer to a data structure passed
 *  \param   depth        logical indentation depth
 */
void
dir_filtered_ordered_foreach(
        const char *          dirname,
        Dir_Filter_Func       dir_filter,
        GCompareFunc          compare_func,
        Dir_Foreach_Func      func,
        void *                accumulator,
        int                   depth)
{
   dir_general_foreach(dirname, dir_filter, NULL, NULL, NULL, compare_func, func, accumulator, depth);
}





/** Handles the boilerplate of iterating over a directory, with the possiblity
 *  of early.
 *
 *  \param   dirname     directory name
 *  \param   fn_filter   tests the name of a file in a directory to see if should
 *                       be processed.  If NULL, all files are processed.
 *  \param   func        function to be called for each filename in the directory
 *                       Iteration terminates if the function returns true.
 *  \param   accumulator pointer to a data structure passed
 *  \param   depth       logical indentation depth
 */
void
dir_foreach_terminatable(
      const char *                  dirname,
      Filename_Filter_Func          fn_filter,
      Terminating_Dir_Foreach_Func  func,
      void *                        accumulator,
      int                           depth)
{
   struct dirent *dent;
   DIR           *d;
   d = opendir(dirname);
   if (!d) {
      rpt_vstring(depth,"Unable to open directory %s: %s", dirname, strerror(errno));
   }
   else {
      while ((dent = readdir(d)) != NULL) {
         // DBGMSG("%s", dent->d_name);
         if (!streq(dent->d_name, ".") && !streq(dent->d_name, "..") ) {
            if (!fn_filter || fn_filter(dent->d_name)) {
               bool halt = func(dirname, dent->d_name, accumulator, depth);
               if (halt)
                  break;
            }
         }
      }
      closedir(d);
   }
}

#ifdef OLD
/** Handles the boilerplate of iterating over a directory.
 *
 *  \param   dirname     directory name
 *  \param   fn_filter   tests the name of a file in a directory to see if should
 *                       be processed.  If NULL, all files are processed.
 *  \param   func        function to be called for each filename in the directory
 *  \param   accumulator pointer to a data structure passed
 *  \param   depth       logical indentation depth
 */
void
dir_foreach(
      const char *         dirname,
      Filename_Filter_Func fn_filter,
      Dir_Foreach_Func     func,
      void *               accumulator,
      int                  depth)
{
   // bool debug = true;
   // DBGF(debug, "Starting. accumulator=%p", accumulator);

   struct dirent *dent;
   DIR           *d;
   d = opendir(dirname);
   if (!d) {
      rpt_vstring(depth,"Unable to open directory %s: %s", dirname, strerror(errno));
   }
   else {
      while ((dent = readdir(d)) != NULL) {
         // DBGMSG("%s", dent->d_name);
         if (!streq(dent->d_name, ".") && !streq(dent->d_name, "..") ) {
            if (!fn_filter || fn_filter(dent->d_name)) {
               func(dirname, dent->d_name, accumulator, depth);
            }
         }
      }
      closedir(d);
   }

   // DBGF(debug, "Done.  accumlator=%p", accumulator);
}


/** Iterates over a directory in an ordered manner.
 *
 *  \param   dirname      directory name
 *  \param   fn_filter    tests the name of a file in a directory to see if should
 *                        be processed.  If NULL, all files are processed.
 *  \param   compare_func qsort style function to compare filenames.
 *                        If NULL, perform strcmp comparison using #indirect_strcasecmp()
 *  \param   func         function to be called for each filename in the directory
 *  \param   accumulator  pointer to a data structure passed
 *  \param   depth        logical indentation depth
 */
void
dir_ordered_foreach(
        const char *          dirname,
        Filename_Filter_Func  fn_filter,
        GCompareFunc          compare_func,
        Dir_Foreach_Func      func,
        void *                accumulator,
        int                   depth)
{
   GPtrArray * simple_filenames = g_ptr_array_new_with_free_func(g_free);

   struct dirent *dent;
   DIR           *d;
   d = opendir(dirname);
   if (!d) {
      rpt_vstring(depth,"Unable to open directory %s: %s", dirname, strerror(errno));
   }
   else {
      while ((dent = readdir(d)) != NULL) {
         // DBGMSG("%s", dent->d_name);
         if (!streq(dent->d_name, ".") && !streq(dent->d_name, "..") ) {
            if (!fn_filter || fn_filter(dent->d_name)) {
               g_ptr_array_add(simple_filenames, g_strdup(dent->d_name));
            }
         }
      }
      closedir(d);

      if (compare_func)
         g_ptr_array_sort(simple_filenames, compare_func);
      else
         g_ptr_array_sort(simple_filenames, indirect_strcmp);

      for (int ndx = 0; ndx < simple_filenames->len; ndx++) {
         char * fn = g_ptr_array_index(simple_filenames, ndx);
         func(dirname, fn, accumulator, depth);
      }
   }
   g_ptr_array_free(simple_filenames, true);
}


void
dir_ordered_foreach_with_arg(
        const char *          dirname,
        Filename_Filter_Func_With_Arg
                              fn_filter,
        const char *          fn_filter_argument,
        GCompareFunc          compare_func,
        Dir_Foreach_Func      func,
        void *                accumulator,
        int                   depth)
{
   bool debug = false;
   DBGF(debug, "Starting. dirname=%s, fn_filter_argument=|%s|", dirname, fn_filter_argument);
   GPtrArray * simple_filenames = g_ptr_array_new_with_free_func(g_free);

   struct dirent *dent;
   DIR           *d;
   d = opendir(dirname);
   if (!d) {
      rpt_vstring(depth,"Unable to open directory %s: %s", dirname, strerror(errno));
   }
   else {
      while ((dent = readdir(d)) != NULL) {
         DBGF(debug, "%s", dent->d_name);
         if (!streq(dent->d_name, ".") && !streq(dent->d_name, "..") ) {
            if (!fn_filter || fn_filter(dent->d_name, fn_filter_argument)) {
               DBGF(debug, "Adding simple filename |%s|", dent->d_name);
               g_ptr_array_add(simple_filenames, g_strdup(dent->d_name));
            }
         }
      }
      closedir(d);

      if (compare_func)
         g_ptr_array_sort(simple_filenames, compare_func);
      else
         g_ptr_array_sort(simple_filenames, indirect_strcmp);

      for (int ndx = 0; ndx < simple_filenames->len; ndx++) {
         char * fn = g_ptr_array_index(simple_filenames, ndx);
         DBGF(debug, "Calling Dir_Foreach_Func, dirname=%s, fn=%s", dirname, fn);
         func(dirname, fn, accumulator, depth);
      }
   }
   g_ptr_array_free(simple_filenames, true);

   DBGF(debug, "Done.");
}


/** Selects files from a directory using a filter function,
 *  then Iterates over the selected files in an ordered manner.
 *
 *  \param   dirname      directory name
 *  \param   dir_filter   tests the name of a file in a directory to see if should
 *                        be processed.  If NULL, all files are processed.
 *  \param   compare_func qsort style function to compare filenames. If NULL use indirect_strcmp().
 *  \param   func         function to be called for each file processed
 *  \param   accumulator  pointer to a data structure passed
 *  \param   depth        logical indentation depth
 */
void
dir_filtered_ordered_foreach(
        const char *          dirname,
        Dir_Filter_Func       dir_filter,
        GCompareFunc          compare_func,
        Dir_Foreach_Func      func,
        void *                accumulator,
        int                   depth)
{
   GPtrArray * simple_filenames = g_ptr_array_new();
   g_ptr_array_set_free_func(simple_filenames, free);

   struct dirent *dent;
   DIR           *d;
   d = opendir(dirname);
   if (!d) {
      rpt_vstring(depth,"Unable to open directory %s: %s", dirname, strerror(errno));
   }
   else {
      while ((dent = readdir(d)) != NULL) {
         // DBGMSG("%s", dent->d_name);
         if (!streq(dent->d_name, ".") && !streq(dent->d_name, "..") ) {
            if (!dir_filter || dir_filter(dirname, dent->d_name)) {
               g_ptr_array_add(simple_filenames, g_strdup(dent->d_name));
            }
         }
      }
      closedir(d);

      if (compare_func)
         g_ptr_array_sort(simple_filenames, compare_func);
      else
         g_ptr_array_sort(simple_filenames, indirect_strcmp);

      for (int ndx = 0; ndx < simple_filenames->len; ndx++) {
         char * fn = g_ptr_array_index(simple_filenames, ndx);
         func(dirname, fn, accumulator, depth);
      }
   }
   g_ptr_array_free(simple_filenames, true);
}
#endif


/** Reads the contents of a file into a #GPtrArray of lines, optionally keeping only
 *  those lines containing at least one in a list of terms.  After filtering, the set
 *  of returned lines may be further reduced to either the first or last N number of
 *  lines.
 *
 *  \param  line_array    #GPtrArray in which to return the lines read
 *  \param  fn            file name
 *  \param  filter_terms  #Null_Terminated_String_Away of filter terms
 *  \param  ignore_case   ignore case when testing filter terms
 *  \param  limit if 0, return all lines that pass filter terms
 *                if > 0, return at most the first #limit lines that satisfy the filter terms
 *                if < 0, return at most the last  #limit lines that satisfy the filter terms
 *  \return if >= 0, number of lines before filtering and limit applied
 *          if < 0,  -errno, from file_getlines(), i.e. fopen(), getline()
 *
 *   **line_array** is emptied at start of function execution.
 *  Lines read are appended to existing lines in line_array
 *  \remark
 *  This function was created because using grep in conjunction with pipes was
 *  producing obscure shell errors.
 *  \remark
 *  Returning the count of unfiltered lines is a bit odd, but the caller can
 *  get the filtered count from line_array->len
 *  \remark
 *  **free_strings** is ignored.  This function sets g_free() as the free function
 *  of **line_array**, so lines removed by filtering are always freed.  Freeing
 *  them again here as well would free each one twice.
 */
int
read_file_with_filter(
      GPtrArray *  line_array,
      const char * fn,
      char **      filter_terms,
      bool         ignore_case,
      int          limit,
      bool         free_strings)
{
   bool debug = false;
   if (debug) {
      DBG("line_array=%p, fn=%s, ct(filter_terms)=%d, ignore_case=%s, limit=%d",
             (void*)line_array, fn, ntsa_length(filter_terms), sbool(ignore_case), limit);
      if (ntsa_length(filter_terms) > 0) {
         DBG("filter_terms:");
         for (char ** term_ptr = filter_terms; *term_ptr; term_ptr++)
            DBG("    |%s|", *term_ptr);
      }
   }

   g_ptr_array_set_free_func(line_array, g_free);    // in case not already set
   g_ptr_array_remove_range(line_array, 0, line_array->len);

   int rc = file_getlines(fn, line_array, /*verbose*/ false);
   DBGF(debug, "file_getlines() returned %d", rc);

   if (rc > 0) {
      filter_and_limit_g_ptr_array(
         line_array,
         filter_terms,
         ignore_case,
         limit,
         false);     // line_array has free function set, which frees removed lines
   }
   else { // rc == 0
      DBGF(debug, "Empty file");
   }

   DBGF(debug, "Done. Returning: %d",rc);
   return rc;
}


/** Deletes lines from a #GPtrArray of text lines. If filter terms
 *  are specified, lines not satisfying any of the search terms are
 *  deleted.  Then, if **limit** is specified, at most the limit
 *  number of lines are left.
 *
 *  \param line_array   GPtrArray of null-terminated strings
 *  \param filter_terms null-terminated string array of terms
 *  \param ignore_case  if true, ignore case when testing filter terms
 *  \param limit  if 0,   return all lines that pass filter terms
 *                if > 0, return at most the first #limit lines that satisfy the filter terms
 *                if < 0, return at most the last  #limit lines that satisfy the filter terms
 *  \param free_strings free strings removed from the array
 *  \remark
 *  Consider allowing filter_terms to be regular expressions.
 *
 *  1/2024: rare segfault seen
 */
void
filter_and_limit_g_ptr_array(
      GPtrArray * line_array,
      char **     filter_terms,
      bool        ignore_case,
      int         limit,
      bool        free_strings)
{
//   bool debug = false;
//   if (debug) {
//      DBGMSG("line_array=%p, line_array->len=%d, ct(filter_terms)=%d, ignore_case=%s, limit=%d",
//            line_array, line_array->len, ntsa_length(filter_terms), sbool(ignore_case), limit);
//      // (const char **) cast to conform to strjoin() signature
//      char * s = strjoin( (const char **) filter_terms, -1, ", ");
//      DBGMSG("Filter terms: %s", s);
//      free(s);
//   };
#ifdef TOO_MUCH
   if (debug) {
      if (filter_terms) {
         printf("(%s) filter_terms:\n", __func__);
         ntsa_show(filter_terms);
      }
   }
#endif
   // inefficient, just make it work for now
   for (int ndx = (line_array->len)-1 ; ndx >= 0; ndx--) {
      char * s = g_ptr_array_index(line_array, ndx);
      assert(s);
      // printf("s=|%s|\n", s);
      bool keep = true;
      if (filter_terms)
         keep = apply_filter_terms(s, filter_terms, ignore_case);
      if (!keep) {
         g_ptr_array_remove_index(line_array, ndx);
         if (free_strings)
            free(s);
      }
   }
   gaux_ptr_array_truncate(line_array, limit);

   // DBGMSF(debug, "Done. line_array->len=%d", line_array->len);
}


/** Filters the lines in a GPtrArray, then limits the number of lines kept.
 *  The array is modified in place.
 *
 *  \param line_array    GPtrArray of null-terminated strings
 *  \param filter_terms  null-terminated string array of terms, if NULL keep all lines
 *  \param ignore_case   ignore case when testing filter terms
 *  \param limit         if 0, keep all lines that pass the filter
 *                       if > 0, keep the first **limit** lines
 *                       if < 0, keep the last **-limit** lines
 *
 *  \remark
 *  The strings are owned by the array.  Those not kept are freed by this
 *  function, whether or not the array has a free function set.
 */
void
filter_and_limit_g_ptr_array2(
      GPtrArray * line_array,
      char **     filter_terms,
      bool        ignore_case,
      int         limit)
{
   bool debug = false;
   if (debug) {
     DBG("line_array=%p, line_array->len=%d, ct(filter_terms)=%d, ignore_case=%s, limit=%d",
              line_array, line_array->len, ntsa_length(filter_terms), sbool(ignore_case), limit);
     // (const char **) cast to conform to strjoin() signature
     char * s = strjoin( (const char **) filter_terms, -1, ", ");
     DBG("Filter terms: %s", s);
     free(s);
   }

   // Compact the lines that pass the filter to the front of the array
   guint keepct = 0;
   for (guint ndx = 0; ndx < line_array->len; ndx++) {
      char * s = g_ptr_array_index(line_array, ndx);
      assert(s);
      DBGF(debug, "s=|%s|", s);
      bool keep = true;
      if (filter_terms)
         keep = apply_filter_terms(s, filter_terms, ignore_case);
      if (keep)
         line_array->pdata[keepct++] = s;
      else
         free(s);
   }

   // Apply the limit to the lines that passed the filter
   guint first = 0;
   guint newct = keepct;
   if (limit > 0 && keepct > (guint) limit) {
      newct = limit;
   }
   else if (limit < 0 && keepct > (guint) -limit) {
      newct = -limit;
      first = keepct - newct;
   }
   for (guint ndx = 0; ndx < first; ndx++)
      free(line_array->pdata[ndx]);
   for (guint ndx = first+newct; ndx < keepct; ndx++)
      free(line_array->pdata[ndx]);
   if (first > 0)
      memmove(line_array->pdata, line_array->pdata+first, newct * sizeof(gpointer));

   // Clear the vacated slots so that if the array has a free function,
   // g_ptr_array_set_size() does not free strings again.
   for (guint ndx = newct; ndx < line_array->len; ndx++)
      line_array->pdata[ndx] = NULL;
   g_ptr_array_set_size(line_array, newct);

   DBGF(debug, "Done. line_array->len=%d", line_array->len);
}


/** Given a directory, if the directory does not already exist,
 *  creates the directory along with any required parent directories.
 *
 *  \param  path
 *  \ferr   if non-null, destination for error messages
 *  \return 0 if success, -errno if error
 *
 *  \remark
 *  Based on answer by Jens Harms to
 *  https://stackoverflow.com/questions/7430248/creating-a-new-directory-in-c
 */
int
rek_mkdir(
      const char *path,
      FILE *      ferr)
{
   bool debug = false;
   DBGF(debug, "Starting, path=%s", path);

   char * path0 = strdup(path);  // for building on glib 2.43
   int result = 0;
   if (!directory_exists(path0)) {
      char *sep = strrchr(path0, '/');
      if (sep) {
         *sep = 0;
         result = rek_mkdir(path0, ferr);  // create parent dir
         *sep = '/';
      }
      if (result == 0) {
         DBGF(debug, "Creating path %s", path0);
         if ( mkdir(path0, 0777) < 0) {
            int errsv = errno;
            // EEXIST: created concurrently, or path has a trailing '/'
            if ( !(errsv == EEXIST && directory_exists(path0)) ) {
               result = -errsv;
               if (ferr)
                  f0printf(ferr, "Unable to create '%s', %s\n", path0, strerror(errsv));
            }
         }
      }
   }
   free(path0);

   DBGF(debug, "Done. returning %d", result);
   return result;
}


/** Opens a file for writing, creating parent directories if necessary.
 *
 *  \param  path
 *  \param  mode
 *  \param  ferr   if non-null, destination for error messages
 *  \param  fp_loc address at which a pointer to the open file is returned
 *  \return 0 if successful, -errno if error
 */
int
fopen_mkdir(
      const char *path,
      const char *mode,
      FILE       *ferr,
      FILE      **fp_loc)
{
   bool debug = false;
   DBGF(debug, "Starting. path=%s, mode=%s, fp_loc=%p", path, mode, (void*)fp_loc);

   int rc = 0;
   *fp_loc = NULL;
   char *path0 = g_strdup(path);
   char *sep = strrchr(path0, '/');
   if (sep) {
      path0[ sep - path0 ] = 0;
      rc = rek_mkdir(path0, ferr);
   }
   g_free(path0);
   if (!rc) {
      *fp_loc = fopen(path,mode);
      if (!*fp_loc) {
         rc = -errno;
         if (ferr)
            f0printf(ferr, "Unable to open %s with mode %s: %s\n", path, mode, strerror(errno));
      }
   }
   assert( (rc == 0 && *fp_loc) || (rc != 0 && !*fp_loc ) );

   DBGF(debug, "Done. returning %d", rc);
   return rc;
}


/** Returns the inode number of a file.
 *
 *  @param  fqfn  file name
 *  @return inode number, 0 if the file cannot be stat'd
 *
 *  @remark
 *  For printing type ino_t, cast the value to uintmax_t and use printf() format "%ju".
 */
ino_t
get_inode_by_fn(const char * fqfn) {
   ino_t result = 0;
   if (fqfn) {
      struct stat stat_buf;
      int rc = stat(fqfn, &stat_buf);
      if (rc == 0) {
         result = stat_buf.st_ino;
      }
   }
   return result;
}


/** Returns the inode number of an open file.
 *
 *  @param  fd    file descriptor
 *  @return inode number, 0 if the file cannot be stat'd
 *
 *  @remark
 *  For printing type ino_t, cast the value to uintmax_t and use printf() format "%ju".
 */
ino_t
get_inode_by_fd(int fd) {
   ino_t result = 0;
   struct stat stat_buf;
   int rc = fstat(fd, &stat_buf);
   if (rc == 0) {
      result = stat_buf.st_ino;
   }
   return result;
}


#ifdef UNUSED
void set_fd_blocking(int fd) {
   int flags = fcntl(fd, F_GETFL, /* ignored for F_GETFL */ 0);
   assert (flags != -1);
   flags &= ~O_NONBLOCK;
   (void) fcntl(fd, F_SETFL, flags);
   assert(rc != -1);
}
#endif
