/* cups-pdf.c -- CUPS Backend (version 3.1.0, 2026-12-13)
   08.02.2003, Volker C. Behr

   Copyright (C) 2003-2026 Volker C. Behr <volker@cups-pdf.de>
   SPDX-License-Identifier: GPL-2.0-or-later
   https://www.cups-pdf.de

   This code may be freely distributed as long as this header
   is preserved.

   This code is distributed under the GPL.
   (http://www.gnu.org/copyleft/gpl.html)

   ---------------------------------------------------------------------------

   This program is free software; you can redistribute it and/or
   modify it under the terms of the GNU General Public License
   as published by the Free Software Foundation; either version 2
   of the License, or (at your option) any later version.

   This program is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, write to the Free Software
   Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

   ---------------------------------------------------------------------------

   If you want to redistribute modified sources/binaries this header
   has to be preserved and all modifications should be clearly
   indicated.
   In case you want to include this code into your own programs
   I would appreciate your feedback via email.

   HISTORY: see ChangeLog in the parent directory of the source archive
*/

/*
 * CUPS-Guacamole, adapted by pingou2712 from CUPS-PDF 3.1.0, 2026-12-22.
 * Keep the PostScript print path and naming options. The user's XRDP drive
 * owns the destination. Never create it or change its permissions as root.
 */
#define _GNU_SOURCE
#include <cups/backend.h>
#include <cups/cups.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/openat2.h>
#include <pwd.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cups-guacamole.h"

static volatile sig_atomic_t cancelled;

static void cancel_job(int signal_number) {
  (void)signal_number;
  cancelled = 1;
}

static int error_result(int status, const char *reason) {
  fprintf(stderr, "ERROR: CUPS-Guacamole: %s\n", reason);
  return status;
}

static bool number(const char *text, int low, int high, int *out) {
  char *end;
  long n = strtol(text, &end, 10);
  if (end == text || *end || n < low || n > high)
    return false;
  *out = (int)n;
  return true;
}

/* Shared by configuration, PPD defaults and CUPS job options. */
static bool print_option(struct settings *s, const char *key, const char *value) {
  if (!strcasecmp(key, "PDFVer")) {
    if (strlen(value) != 3 || strncmp(value, "1.", 2) ||
        value[2] < '1' || value[2] > '6')
      return false;
    memcpy(s->pdf_version, value, 4);
  } else if (!strcasecmp(key, "Truncate"))
    return number(value, 8, 64, &s->truncate);
  else if (!strcasecmp(key, "Cut"))
    return number(value, -1, 16, &s->cut);
  else if (!strcasecmp(key, "TitlePref"))
    return number(value, 0, 1, &s->title_pref);
  else if (!strcasecmp(key, "Label"))
    return number(value, 0, 2, &s->label);
  else if (!strcasecmp(key, "LogType"))
    return number(value, 1, 7, &s->log_type);
  return true; /* Ignore unrelated CUPS options. */
}

static bool mount_name(const char *out, char *name) {
  const char prefix[] = "${HOME}/";
  if (strncmp(out, prefix, sizeof(prefix)-1))
    return false;
  const char *start = out + sizeof(prefix)-1;
  size_t len = strcspn(start, "/");
  if (!len || len > NAME_MAX || start[0] == '.' ||
      (strcmp(start + len, "/GUACFS/Download/") &&
       strcmp(start + len, "/GUACFS/Download")))
    return false;
  memcpy(name, start, len);
  name[len] = '\0';
  return true;
}

static bool read_config(FILE *file, struct settings *s) {
  char line[1024];
  while (fgets(line, sizeof(line), file)) {
    if (!strchr(line, '\n') && !feof(file))
      return false;
    char *key = strtok(line, " \t\r\n");
    if (!key || *key == '#')
      continue;
    char *value = strtok(NULL, " \t\r\n");
    if (!value || strtok(NULL, " \t\r\n"))
      return false;
    if (!strcasecmp(key, "AllowedUser")) {
      if (*s->user || strlen(value) >= sizeof(s->user))
        return false;
      strcpy(s->user, value);
    } else if (!strcasecmp(key, "Out")) {
      if (!mount_name(value, s->mount_name))
        return false;
    } else if (!print_option(s, key, value))
      return false;
  }
  return !ferror(file) && *s->user;
}

static bool job_options(FILE *ppd, const char *options, struct settings *s) {
  char line[1024], key[64], value[64];
  if (ppd) {
    while (fgets(line, sizeof(line), ppd))
      if (sscanf(line, "*Default%63[^:]: %63s", key, value) == 2 &&
          !print_option(s, key, value))
        return false;
    if (ferror(ppd))
      return false;
  }
  cups_option_t *opts = NULL;
  int count = cupsParseOptions(options, 0, &opts);
  bool ok = true;
  for (int i = 0; i < count && ok; ++i)
    ok = print_option(s, opts[i].name, opts[i].value);
  cupsFreeOptions(count, opts);
  return ok;
}

static FILE *open_input(const char *path, bool admin_file) {
  int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY);
  if (fd < 0)
    return NULL;
  struct stat st;
  FILE *fp = NULL;
  if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
      (!admin_file || (st.st_uid == 0 && !(st.st_mode & 0022))))
    fp = fdopen(fd, "r");
  if (!fp)
    close(fd);
  return fp;
}

static bool drop_privileges(uid_t uid, gid_t gid) {
  if (uid == 0 || gid == 0 || setgroups(0, NULL) ||
      setresgid(gid, gid, gid) || setresuid(uid, uid, uid) ||
      prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))
    return false;
  uid_t r, e, saved;
  gid_t gr, ge, gs;
  return !getresuid(&r, &e, &saved) && r == uid && e == uid && saved == uid &&
         !getresgid(&gr, &ge, &gs) && gr == gid && ge == gid && gs == gid &&
         getgroups(0, NULL) == 0;
}

/* Check the mount ID of the open descriptor, not just a path or a directory
 * name. A leftover local directory is not a redirected drive. */
static bool xrdp_mount(FILE *info, unsigned long long id, uid_t user) {
  char *line = NULL;
  size_t capacity = 0;
  bool found = false;
  while (getline(&line, &capacity, info) != -1) {
    char *end;
    if (strtoull(line, &end, 10) != id || *end != ' ')
      continue;
    const char marker[] = " - fuse xrdp-chansrv ";
    char *opts = strstr(line, marker);
    if (!opts)
      break;
    opts += sizeof(marker)-1;
    char owner[48];
    snprintf(owner, sizeof(owner), "user_id=%u", (unsigned)user);
    for (char *opt = strtok(opts, ",\n"); opt; opt = strtok(NULL, ",\n"))
      if (!strcmp(opt, owner))
        found = true;
    break;
  }
  free(line);
  return found;
}

static int open_below(int parent, const char *path, int flags, unsigned mode,
                      unsigned resolve) {
  struct open_how how = {
    .flags = flags | O_CLOEXEC, .mode = mode,
    .resolve = resolve | RESOLVE_NO_SYMLINKS
  };
  return syscall(SYS_openat2, parent, path, &how, sizeof(how));
}

static int download_dir(const char *home, const char *mount) {
  const int dir_flags = O_PATH | O_DIRECTORY;
  if (home[0] != '/')
    return -1;
  int base = open_below(AT_FDCWD, home, dir_flags, 0, 0);
  if (base < 0)
    return -1;
  int drive = open_below(base, mount, dir_flags, 0, RESOLVE_BENEATH);
  close(base);
  if (drive < 0)
    return -1;
  int dir = -1;
  struct statx st;
  FILE *info = fopen("/proc/self/mountinfo", "re");
  if (info && !statx(drive, "", AT_EMPTY_PATH, STATX_MNT_ID, &st) &&
      (st.stx_mask & STATX_MNT_ID) && xrdp_mount(info, st.stx_mnt_id, getuid()))
    dir = open_below(drive, "GUACFS/Download", dir_flags, 0,
                     RESOLVE_BENEATH | RESOLVE_NO_XDEV);
  if (info)
    fclose(info);
  close(drive);
  return dir;
}

/* Open an existing regular file before truncating it. Never unlink a path,
 * follow a symlink, traverse a mount, or change permissions on GUACFS. */
static int open_pdf(int dir, const char *name) {
  if (!*name || strpbrk(name, "/\\"))
    return -1;
  const unsigned resolve = RESOLVE_BENEATH | RESOLVE_NO_XDEV;
  const int flags = O_WRONLY | O_NONBLOCK | O_NOCTTY;
  int fd = open_below(dir, name, flags | O_CREAT | O_EXCL, 0600, resolve);
  if (fd >= 0 || errno != EEXIST)
    return fd;
  struct stat st;
  fd = open_below(dir, name, flags, 0, resolve);
  if (fd < 0)
    return -1;
  if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 || ftruncate(fd, 0)) {
    close(fd);
    return -1;
  }
  return fd;
}

/* Take the basename only. Bound UTF-8 by both code points and bytes,
 * reserving enough space for the optional job label and .pdf. */
static bool prepare_title(const char *text, const struct settings *s, char *out) {
  if (!text || !*text || !strcmp(text, "(stdin)") || !strcmp(text, "(atend)"))
    return false;
  for (const char *p = text; *p; ++p)
    if (*p == '/' || *p == '\\')
      text = p+1;
  while (*text == ' ' || *text == '.')
    ++text;
  size_t len = strlen(text);
  while (len && (text[len-1] == ' ' || text[len-1] == '.'))
    --len;
  const char *dot = strrchr(text, '.');
  if (dot && (size_t)(dot-text) < len) {
    size_t ext = len - (dot-text) - 1;
    if ((s->cut >= 0 && ext <= (size_t)s->cut) ||
        (ext == 3 && !strncasecmp(dot, ".pdf", 4)))
      len = dot-text;
  }
  size_t n = 0;
  for (int count = 0; n < len && count < s->truncate; ++count) {
    unsigned char c = text[n];
    if (c >= 0x80 && (c < 0xc2 || c > 0xf4))
      return false;
    size_t width = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
    if (n+width > len)
      return false;
    for (size_t i = 1; i < width; ++i)
      if ((text[n+i] & 0xc0) != 0x80)
        return false;
    if (width > 2) {
      unsigned char second = text[n+1];
      if ((c == 0xe0 && second < 0xa0) || (c == 0xed && second >= 0xa0) ||
          (c == 0xf0 && second < 0x90) || (c == 0xf4 && second >= 0x90))
        return false;
    }
    if (n+width > NAME_MAX-24)
      break;
    if (c < 32 || c == 127 || strchr(":*?\"<>|", c))
      out[n] = '_';
    else
      memcpy(out+n, text+n, width);
    n += width;
  }
  while (n && (out[n-1] == ' ' || out[n-1] == '.'))
    --n;
  out[n] = '\0';
  return n > 0;
}

static void filename(char *out, const struct settings *s, const char *job_title,
                     const char *ps_title, int id) {
  char title[NAME_MAX-23];
  const char *first = s->title_pref ? job_title : ps_title;
  const char *second = s->title_pref ? ps_title : job_title;
  if (!prepare_title(first, s, title) && !prepare_title(second, s, title))
    snprintf(out, NAME_MAX+1, "job_%d-untitled_document.pdf", id);
  else if (s->label == 1)
    snprintf(out, NAME_MAX+1, "job_%d-%s.pdf", id, title);
  else if (s->label == 2)
    snprintf(out, NAME_MAX+1, "%s-job_%d.pdf", title, id);
  else
    snprintf(out, NAME_MAX+1, "%s.pdf", title);
}

/* Stage only the input PostScript, after dropping privileges. Look for its
 * signature and title in a bounded prefix. Do not copy binary data as text. */
static bool spool_input(FILE *input, FILE *ps, char *title, size_t capacity) {
  char block[32768];
  size_t n = fread(block, 1, sizeof(block), input);
  char *start = memmem(block, n, "%!", 2);
  if (!start)
    return false;
  size_t size = n - (start-block);
  if (fwrite(start, 1, size, ps) != size)
    return false;
  const char marker[] = "\n%%Title:";
  char *line = memmem(start, size, marker, sizeof(marker)-1);
  if (line) {
    line += sizeof(marker)-1;
    while (line < block+n && (*line == ' ' || *line == '\t'))
      ++line;
    size_t len = 0;
    while (line+len < block+n && line[len] && line[len] != '\n' && line[len] != '\r')
      ++len;
    if (len >= 2 && *line == '(' && line[len-1] == ')') {
      ++line;
      len -= 2;
    }
    if (len < capacity) {
      memcpy(title, line, len);
      title[len] = '\0';
    }
  }
  while (!cancelled && (n = fread(block, 1, sizeof(block), input)) > 0)
    if (fwrite(block, 1, n, ps) != n)
      return false;
  return !cancelled && !ferror(input) && !fflush(ps) && !fseek(ps, 0, SEEK_SET);
}

static _Noreturn void ghostscript(int input, int output, const struct settings *s) {
  char compatibility[48];
  snprintf(compatibility, sizeof(compatibility), "-dCompatibilityLevel=%s", s->pdf_version);
  char *const args[] = {
    GS_PATH, "-q", "-dNOPAUSE", "-dBATCH", "-dSAFER", "-sDEVICE=pdfwrite",
    "-sOutputFile=-", "-sstdout=%stderr", "-dPDFSETTINGS=/prepress",
    compatibility, "-dAutoRotatePages=/PageByPage", "-dAutoFilterColorImages=false",
    "-dColorImageFilter=/FlateEncode", "-f", "-", NULL
  };
  char *const env[] = { "PATH=/usr/bin:/bin", "LANG=C.UTF-8", NULL };

  /* Never expose arbitrary PostScript messages as CUPS control messages. */
  int nullfd = open("/dev/null", O_WRONLY);
  if (nullfd < 0 || dup2(input, STDIN_FILENO) < 0 ||
      dup2(output, STDOUT_FILENO) < 0 || dup2(nullfd, STDERR_FILENO) < 0 ||
      close_range(3, UINT_MAX, 0))
    _exit(126);
  execve(GS_PATH, args, env);
  _exit(127);
}

static bool write_all(int fd, const char *data, size_t len) {
  while (len && !cancelled) {
    ssize_t n = write(fd, data, len);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return false;
    data += n;
    len -= n;
  }
  return !cancelled;
}

/* Stream into one GUACFS file. Delay opening it for small jobs until we
 * know the converter succeeded. A large failed job may be partially sent. */
static int convert(FILE *ps, int dir, const char *name, const struct settings *s) {
  int pipefd[2];
  if (pipe2(pipefd, O_CLOEXEC))
    return error_result(CUPS_BACKEND_HOLD, "Cannot open the converter pipe.");
  pid_t pid = fork();
  if (pid == 0)
    ghostscript(fileno(ps), pipefd[1], s);
  close(pipefd[1]);
  if (pid < 0) {
    close(pipefd[0]);
    return error_result(CUPS_BACKEND_HOLD, "Cannot start Ghostscript.");
  }

  char buf[32768];
  size_t used = 0;
  bool io_error = false, invalid = false;
  int fd = -1;
  while (!cancelled) {
    ssize_t n = read(pipefd[0], buf+used, sizeof(buf)-used);
    if (n == 0)
      break;
    if (n < 0) {
      if (errno == EINTR)
        continue;
      io_error = true;
      break;
    }
    used += n;
    if (fd < 0 && used >= 5 && memcmp(buf, "%PDF-", 5)) {
      invalid = true;
      break;
    }
    if (used == sizeof(buf)) {
      if (fd < 0)
        fd = open_pdf(dir, name);
      if (fd < 0 || !write_all(fd, buf, used)) {
        io_error = true;
        break;
      }
      used = 0;
    }
  }
  close(pipefd[0]);
  int status;
  pid_t done;
  do {
    if (io_error || invalid || cancelled)
      kill(pid, SIGKILL);
    done = waitpid(pid, &status, 0);
  } while (done < 0 && errno == EINTR);
  bool ok = done == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0 &&
            !invalid && (fd >= 0 || used >= 5);
  if (ok && !cancelled && !io_error) {
    if (fd < 0)
      fd = open_pdf(dir, name);
    if (fd < 0 || !write_all(fd, buf, used))
      io_error = true;
  }
  if (fd >= 0 && close(fd))
    io_error = true;
  if (cancelled)
    return CUPS_BACKEND_CANCEL;
  if (io_error)
    return error_result(CUPS_BACKEND_HOLD, "PDF transfer failed. Check the XRDP drive before resuming.");
  if (!ok) {
    if (done == pid && WIFEXITED(status))
      fprintf(stderr, "ERROR: Ghostscript exit status %d\n", WEXITSTATUS(status));
    return error_result(CUPS_BACKEND_CANCEL, "Conversion failed or did not produce PDF data.");
  }
  if (s->log_type & 2)
    fputs("INFO: PDF written to the Guacamole Download folder.\n", stderr);
  return CUPS_BACKEND_OK;
}

static int print_job(FILE *input, int dir, const struct settings *s, int id,
                     const char *job_title) {
  char ps_title[4096] = "", name[NAME_MAX + 1];
  FILE *ps = tmpfile();
  if (!ps)
    return error_result(CUPS_BACKEND_HOLD, "Cannot create private PostScript spool.");
  if (!spool_input(input, ps, ps_title, sizeof(ps_title))) {
    fclose(ps);
    return error_result(CUPS_BACKEND_CANCEL, "Cannot read or spool the PostScript job.");
  }
  filename(name, s, job_title, ps_title, id);
  if (s->log_type & 4)
    fprintf(stderr, "DEBUG: Starting Ghostscript for job %d, PDF %s.\n", id, s->pdf_version);
  int result = convert(ps, dir, name, s);
  fclose(ps);
  return result;
}

int main(int argc, char **argv) {
  if (argc == 1) {
    puts("file cups-guacamole:/ \"Virtual PDF Printer\" \"CUPS-Guacamole\" "
         "\"MFG:Generic;MDL:CUPS-Guacamole Printer;DES:Generic CUPS-Guacamole Printer;CLS:PRINTER;CMD:POSTSCRIPT;\"");
    return CUPS_BACKEND_OK;
  }
  int id;
  if ((argc != 6 && argc != 7) || !number(argv[1], 1, INT_MAX, &id))
    return error_result(CUPS_BACKEND_CANCEL, "Expected job-id user title copies options [file].");
  if (getuid() != 0 || geteuid() != 0)
    return error_result(CUPS_BACKEND_FAILED, "The CUPS backend must start as root.");
  umask(0077);
  struct sigaction action = { .sa_handler = cancel_job };
  sigemptyset(&action.sa_mask);
  if (sigaction(SIGTERM, &action, NULL))
    return error_result(CUPS_BACKEND_FAILED, "Cannot handle job cancellation.");

  struct settings s = DEFAULT_SETTINGS;
  FILE *conf = open_input(CONFIG_FILE, true);
  if (!conf)
    return error_result(CUPS_BACKEND_HOLD, "Cannot open a trusted " CONFIG_FILE ".");
  bool valid = read_config(conf, &s);
  fclose(conf);
  if (!valid)
    return error_result(CUPS_BACKEND_HOLD, "Check " CONFIG_FILE " and its AllowedUser setting.");
  if (strcmp(s.user, argv[2]))
    return error_result(CUPS_BACKEND_CANCEL, "Job owner is not authorized.");
  struct passwd *pw = getpwnam(s.user);
  if (!pw || !pw->pw_uid || !pw->pw_gid || pw->pw_uid == 65534 ||
      strcmp(pw->pw_name, s.user) || !pw->pw_dir || pw->pw_dir[0] != '/')
    return error_result(CUPS_BACKEND_CANCEL, "A named, unprivileged local account is required.");
  char home[PATH_MAX];
  if (strlen(pw->pw_dir) >= sizeof(home))
    return error_result(CUPS_BACKEND_CANCEL, "User home directory path is too long.");
  strcpy(home, pw->pw_dir);

  /* Only CUPS-provided inputs may need elevated access. Drop all privileges
   * before parsing the job or looking up any file in the user's home. */
  const char *path = getenv("PPD");
  FILE *ppd = path ? open_input(path, true) : NULL;
  FILE *input = argc == 7 ? open_input(argv[6], false) : stdin;
  int result;
  if ((path && !ppd) || !input)
    result = error_result(CUPS_BACKEND_HOLD, "Cannot open the CUPS job or printer description.");
  else if (!drop_privileges(pw->pw_uid, pw->pw_gid))
    result = error_result(CUPS_BACKEND_FAILED, "Cannot drop privileges. Conversion aborted.");
  else if (!job_options(ppd, argv[5], &s))
    result = error_result(CUPS_BACKEND_CANCEL, "Invalid PDF settings.");
  else {
    int dir = download_dir(home, s.mount_name);
    if (dir < 0)
      result = error_result(CUPS_BACKEND_HOLD, "Connect the XRDP Guacamole drive, then resume this job.");
    else {
      result = print_job(input, dir, &s, id, argv[3]);
      close(dir);
    }
  }
  if (ppd)
    fclose(ppd);
  if (input)
    fclose(input);
  return cancelled ? CUPS_BACKEND_CANCEL : result;
}
