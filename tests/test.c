/* CUPS-Guacamole tests. No root, print queue or XRDP session required. */
#define main backend_main
#include "../cups-guacamole.c"
#undef main
#include <assert.h>

static FILE *stream(const char *text) {
  FILE *fp = fmemopen((void *)text, strlen(text), "r");
  assert(fp);
  return fp;
}

static int submit(int dir, const struct settings *s, const char *job, const char *text) {
  FILE *input = stream(text);
  int result = print_job(input, dir, s, 9, job);
  fclose(input);
  return result;
}

static void settings_test(const char *ppd_path) {
  struct settings s = DEFAULT_SETTINGS;
  FILE *conf = stream("AllowedUser alice\nOut ${HOME}/thinclient_drives/GUACFS/Download/\n");
  assert(read_config(conf, &s));
  fclose(conf);
  assert(!strcmp(s.user, "alice"));
  assert(!mount_name("${HOME}/../GUACFS/Download", s.mount_name));
  assert(!mount_name("${HOME}/fake/path/GUACFS/Download", s.mount_name));
  assert(!mount_name("/tmp", s.mount_name));
  assert(mount_name("${HOME}/redirect/GUACFS/Download", s.mount_name));
  FILE *no_user = stream("Out ${HOME}/redirect/GUACFS/Download/\n");
  struct settings empty = DEFAULT_SETTINGS;
  assert(!read_config(no_user, &empty));
  fclose(no_user);
  FILE *ppd = fopen(ppd_path, "r");
  assert(ppd);
  s.title_pref = 0;
  assert(job_options(ppd, "PDFVer=1.6 Out=/tmp AllowedUser=evil LogType=1 Label=0", &s));
  fclose(ppd);
  assert(s.title_pref == 1 && s.log_type == 1 && !strcmp(s.pdf_version, "1.6"));
  assert(!strcmp(s.user, "alice") && !strcmp(s.mount_name, "redirect"));
  assert(!job_options(NULL, "PDFVer=foo", &s));
  assert(!job_options(NULL, "Truncate=0", &s));
  assert(!job_options(NULL, "Label=3", &s));
  char name[NAME_MAX + 1];
  filename(name, &s, "../Mon dossier/Devis Noël.odt", "", 4);
  assert(!strcmp(name, "Devis Noël.pdf"));
  filename(name, &s, "(stdin)", "Essai", 4);
  assert(!strcmp(name, "Essai.pdf"));
  filename(name, &s, "", "", 4);
  assert(!strcmp(name, "job_4-untitled_document.pdf"));
  s.truncate = 8;
  filename(name, &s, "1234567éx", "", 4);
  assert(!strcmp(name, "1234567é.pdf"));
  puts("PASS: configuration, option precedence and UTF-8 filenames");
}

static void mount_test(void) {
  const char row[] = "78 20 0:32 / /home/alice/thinclient_drives rw - fuse xrdp-chansrv rw,user_id=1000,group_id=1000\n";
  FILE *f = stream(row);
  assert(xrdp_mount(f, 78, 1000));
  rewind(f);
  assert(!xrdp_mount(f, 79, 1000));
  rewind(f);
  assert(!xrdp_mount(f, 78, 100));
  fclose(f);
  f = stream("78 20 0:32 / /mnt rw - fuse other rw,user_id=1000\n");
  assert(!xrdp_mount(f, 78, 1000));
  fclose(f);
  char cwd[PATH_MAX];
  assert(getcwd(cwd, sizeof(cwd)));
  assert(download_dir(cwd, "thinclient_drives") < 0);
  assert(!mkdir("thinclient_drives", 0700));
  assert(!mkdir("thinclient_drives/GUACFS", 0700));
  assert(!mkdir("thinclient_drives/GUACFS/Download", 0700));
  assert(download_dir(cwd, "thinclient_drives") < 0);
  assert(!symlink("thinclient_drives", "link"));
  assert(download_dir(cwd, "link") < 0);
  assert(!drop_privileges(0, 0));
  assert(!drop_privileges(getuid(), getgid()));
  puts("PASS: absent, local, symlink, wrong mount and failed privilege drop");
}

static void destination_test(int dir) {
  assert(open_pdf(dir, "../escape.pdf") < 0);
  assert(open_pdf(dir, "abc\\file.pdf") < 0);
  int fd = open_pdf(dir, "keep.pdf");
  assert(fd >= 0);
  assert(write_all(fd, "keep", 4));
  close(fd);
  assert(symlink("keep.pdf", "symlink.pdf") == 0);
  assert(open_pdf(dir, "symlink.pdf") < 0);
  assert(link("keep.pdf", "hardlink.pdf") == 0);
  assert(open_pdf(dir, "hardlink.pdf") < 0);
  assert(mkfifo("pipe.pdf", 0600) == 0);
  assert(open_pdf(dir, "pipe.pdf") < 0);
  struct stat st;
  assert(!stat("keep.pdf", &st) && st.st_size == 4);
  puts("PASS: directory traversal, symbolic links, hard links and FIFO refused");
}

static void conversion_test(int dir) {
  struct settings s = DEFAULT_SETTINGS;
  const char *title = "Facture été.pdf";
  const char ps[] = "%!PS-Adobe-3.0\n%%Title: (Example)\n"
                    "(No PDF contamination\\n) print\n"
                    "/Courier findfont 14 scalefont setfont 50 700 moveto (New content) show showpage\n";
  const char big[] = "%!PS\n/Courier findfont 14 scalefont setfont\n"
                     "150 {50 700 moveto (Old content) show showpage} repeat\n";
  struct stat before, after;
  assert(submit(dir, &s, title, big) == CUPS_BACKEND_OK);
  assert(!stat(title, &before) && before.st_size > 32768);
  assert(submit(dir, &s, title, ps) == CUPS_BACKEND_OK);
  assert(!stat(title, &after) && before.st_size > after.st_size);
  assert(before.st_ino == after.st_ino);
  assert(access("Facture été_1.pdf", F_OK) < 0);
  assert(submit(dir, &s, title, "%!PS\nundefinedTestOperator\n") == CUPS_BACKEND_CANCEL);
  assert(!stat(title, &before) && before.st_size == after.st_size);
  assert(submit(dir, &s, "bad job", "%!PS\nundefinedTestOperator\n") == CUPS_BACKEND_CANCEL);
  assert(access("bad job.pdf", F_OK) < 0);
  assert(submit(dir, &s, "broken", "not PostScript") == CUPS_BACKEND_CANCEL);
  assert(submit(dir, &s, "symlink.pdf", ps) == CUPS_BACKEND_HOLD);
  assert(submit(dir, &s, "A $(touch PWNED) 100%.pdf", ps) == CUPS_BACKEND_OK);
  assert(!access("A $(touch PWNED) 100%.pdf", F_OK) && access("PWNED", F_OK) < 0);
  s.title_pref = 0;
  assert(submit(dir, &s, "unused", ps) == CUPS_BACKEND_OK);
  assert(!access("Example.pdf", F_OK));
  s.title_pref = 1;
  cancelled = 1;
  assert(submit(dir, &s, "cancelled", ps) == CUPS_BACKEND_CANCEL);
  cancelled = 0;
  assert(access("cancelled.pdf", F_OK) < 0);
  puts("PASS: Ghostscript, streaming, overwrite, failure handling and literal titles");
}

int main(int argc, char **argv) {
  if (argc != 2 || !getuid() || !geteuid())
    return 1;
  umask(0077);
  settings_test(argv[1]);
  mount_test();
  int dir = open(".", O_PATH | O_DIRECTORY | O_CLOEXEC);
  assert(dir >= 0);
  destination_test(dir);
  conversion_test(dir);
  close(dir);
  return 0;
}
