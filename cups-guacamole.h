/* cups-pdf.h -- CUPS Backend Header File (version 3.1.0, 2026-12-13)
   16.05.2003, Volker C. Behr

   Copyright (C) 2003-2026 Volker C. Behr <volker@cups-pdf.de>
   SPDX-License-Identifier: GPL-2.0-or-later
   https://www.cups-pdf.de

   This code may be freely distributed as long as this header
   is preserved. Changes to the code should be clearly indicated.

   This code is distributed under the GPL.
   (http://www.gnu.org/copyleft/gpl.html)

   For more detailed licensing information see cups-pdf.c in the
   corresponding version number.			             */

/* CUPS-Guacamole, adapted by pingou2712 from CUPS-PDF 3.1.0, 2026-12-22.
 * Only the administrator selects the local account and the XRDP mount. */
#ifndef CUPS_GUACAMOLE_H
#define CUPS_GUACAMOLE_H

#include <limits.h>

#define CONFIG_FILE "/etc/cups/cups-guacamole.conf"
#define GS_PATH "/usr/bin/gs"

struct settings {
  char user[256];
  char mount_name[NAME_MAX + 1];
  char pdf_version[4];
  int truncate, cut, label, title_pref, log_type;
};

#define DEFAULT_SETTINGS { .mount_name = "thinclient_drives", .pdf_version = "1.4", \
                           .truncate = 64, .cut = 3, .title_pref = 1, .log_type = 3 }

#endif
