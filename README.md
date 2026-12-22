# CUPS-Guacamole

Print a document on a remote Linux desktop and download it as a PDF in your
browser. In any application with a print dialog, choose **DownloadAsPdf**.
For example, a print job titled `Invoice.odt` becomes `Invoice.pdf`.

CUPS-Guacamole is a [CUPS-PDF](https://www.cups-pdf.de/) fork for desktops
accessed through [Apache Guacamole](https://guacamole.apache.org/) and xrdp.
It uses **RDP drive redirection** and works independently of Guacamole's
printer redirection. You can keep a separate `PDF` printer for saving files
on the desktop.

## How it works

1. For PDF input, CUPS uses `pdftocairo` to generate PostScript for the
   `cups-guacamole` backend. This helps keep text selectable and searchable
   in documents that would otherwise be converted to full-page images.
2. Ghostscript converts it to PDF. The backend streams the result directly to
   `~/thinclient_drives/GUACFS/Download/` in the user's xrdp session.
3. Guacamole detects the file in its [special Download folder](https://guacamole.apache.org/doc/gug/using-guacamole.html)
   and starts a browser download.

The backend temporarily stores the PostScript input in a private file.
It writes the PDF directly to the drive in a single pass.

**Same filename?** The backend overwrites an existing file in `Download`
without adding a counter. It refuses symbolic links, hard-linked files and
non-regular files. Your browser handles duplicate names on your own computer.

## Set up the redirected drive

On the **Guacamole gateway**, configure the [RDP connection](https://guacamole.apache.org/doc/gug/configuring-guacamole.html)
with `enable-drive` set to `true` and `disable-download` set to `false`.
Set `drive-path` to a private directory on the gateway that `guacd` can read
and write. You can leave `enable-printing` off.

On the **Linux desktop**, sign in through Guacamole and run these checks as
the user who will print. This guide uses `alice` as the example account.

```sh
download="$HOME/thinclient_drives/GUACFS/Download"
findmnt -T "$download" -o TARGET,SOURCE,FSTYPE,OPTIONS
test -d "$download" && test -w "$download" && echo "Download is writable"
```

The mount must show `xrdp-chansrv` as its source, `fuse` as its type and
`user_id=` matching `id -u`. If it is missing, check drive redirection and
reconnect. The backend rejects ordinary local directories.

## Build and test on Debian 13

On the **Linux desktop**, run these commands from the repository root.
The backend uses CUPS 2 with PPD support. You can build and test it without
an active xrdp session or the `printer-driver-cups-pdf` package.

```sh
sudo apt install cups cups-client cups-filters ghostscript build-essential libcups2-dev poppler-utils
make
make test
```

Run `make test` as a regular user. It checks the printer description (PPD),
filenames, mount detection and PDF conversion in a temporary directory.
The [browser test](#3-check-the-browser-download) below checks the full path
through CUPS and Guacamole. Run `make clean` after installation to remove the
compiled binary from the source directory.

## Install the printer

These commands are for a new installation. **Upgrading an older fork?** Save
your existing backend, configuration and queue PPD first. Use the new
[configuration template](cups-guacamole.conf) and set `AllowedUser` explicitly.
All queues using `cups-guacamole:/` share the same backend and configuration.

### 1. Install the backend and select the account

```sh
sudo install -o root -g root -m 0700 cups-guacamole /usr/lib/cups/backend/cups-guacamole
if ! sudo test -e /etc/cups/cups-guacamole.conf; then
    sudo install -o root -g root -m 0644 cups-guacamole.conf /etc/cups/cups-guacamole.conf
fi
sudoedit /etc/cups/cups-guacamole.conf
```

Uncomment `AllowedUser` and replace `alice` with the local Linux account that
owns the session. The minimal configuration looks like this.

```text
AllowedUser alice
Out ${HOME}/thinclient_drives/GUACFS/Download/
```

Keep `${HOME}` literal. The backend looks up the account's home directory.
Only `thinclient_drives` may change to match xrdp's `FuseMountName`.
The final `GUACFS/Download` path is case-sensitive.

The backend accepts **one non-root account**. Keep the configuration and
queue PPD owned by root and writable only by root. Mode `0700` tells
[CUPS](https://manpages.debian.org/trixie/cups-daemon/backend.7.en.html)
to start the backend as root. It opens the print inputs, then drops privileges
before processing the document or accessing the user's home directory.

### 2. Configure the local queue

Replace `alice` here too. Check that `/etc/cups/cupsd.conf` defines the
[`authenticated` policy](https://openprinting.github.io/cups/doc/policies.html)
and requires authentication for job submission. The queue's user list and
`AllowedUser` check the job owner's name. CUPS must verify that identity.

```sh
sudo lpadmin -p DownloadAsPdf -v cups-guacamole:/ \
    -P "$PWD/CUPS-GUACAMOLE_opt.ppd" \
    -o printer-is-shared=false \
    -o printer-op-policy=authenticated \
    -o pdftops-renderer-default=pdftocairo \
    -u allow:alice -E
```

[`lpadmin`](https://manpages.debian.org/trixie/cups-client/lpadmin.8.en.html)
installs the PPD and enables this queue without changing the default printer.
The [renderer setting](https://github.com/OpenPrinting/cups-filters#postscript-printing-renderer-and-resolution-selection)
applies only to `DownloadAsPdf`. Debian provides `pdftocairo` in `poppler-utils`.

**Already using this backend?** To change just the renderer on an existing
queue, run the following command.

```sh
sudo lpadmin -p DownloadAsPdf -o pdftops-renderer-default=pdftocairo
```

### 3. Check the browser download

In the Guacamole session, print a one-page document or run this command as
the configured user.

```sh
printf 'Hello from Guacamole!\n' | lp -d DownloadAsPdf -t 'First print'
```

Open `First print.pdf` in your browser's downloads. Select the text and
paste it into a text editor. You should get `Hello from Guacamole!`.
CUPS reports success once the backend writes to the drive. Check the browser
for delivery, especially after a disconnect that may have left a partial PDF.

## Optional AppArmor profile for Debian 13

With Debian's default CUPS profile, this backend runs under the generic
`third_party` rules. The [dedicated profile](apparmor/cups-guacamole)
confines the backend and its Ghostscript process. It allows PDF output
in the job owner's redirected `GUACFS/Download` folder, permits temporary
work files and denies IPv4 and IPv6 sockets. The other CUPS filters and
printers keep their existing rules.

Use this on the Linux desktop with AppArmor enabled and the Debian
`/usr/sbin/cupsd` profile in enforce mode. The rules assume a local account,
a queue named `DownloadAsPdf` and the default `thinclient_drives` mount.
If you changed the queue name or mount, adjust the PPD or output path in
the profile first. Save any local edits before replacing a previous version.

Run the following from the repository root. Debian includes the local
settings inside the CUPS profile. Keep the packaged profile intact.

```sh
sudo sh -eu <<'EOF'
localdir=/etc/apparmor.d/local
parent=/etc/apparmor.d/usr.sbin.cupsd
line='#include <local/cups-guacamole>'
grep -Fq '<local/usr.sbin.cupsd>' "$parent"
install -o root -g root -m 0644 apparmor/cups-guacamole "$localdir/cups-guacamole"
if ! grep -Fxq "$line" "$localdir/usr.sbin.cupsd"; then
    printf '\n%s\n' "$line" >> "$localdir/usr.sbin.cupsd"
fi
apparmor_parser -Q -K "$parent"
apparmor_parser -r -T -W "$parent"
grep -Fx '/usr/sbin/cupsd//cups_guacamole (enforce)' /sys/kernel/security/apparmor/profiles
EOF
```

Repeat the [browser test](#3-check-the-browser-download). If an operation
is denied, check `sudo journalctl -k -g cups_guacamole` for the path and
requested access. To revert, remove only the added `#include <local/cups-guacamole>`
line from `/etc/apparmor.d/local/usr.sbin.cupsd` and reload the parent with
`sudo apparmor_parser -r -T -W /etc/apparmor.d/usr.sbin.cupsd`.

## Filenames and print options

Untitled jobs get a name such as `job_42-untitled_document.pdf`. To distinguish
prints with the same title, set `Label` in the print dialog.

- `Label=0` keeps the title (default). `Label=1` gives `job_42-Invoice.pdf` and
  `Label=2` gives `Invoice-job_42.pdf`.
- `TitlePref=1` uses the CUPS title first (default). `TitlePref=0` tries the
  PostScript title first.
- `Truncate` limits the title to 8, 16, 32 or 64 characters in the print dialog.
  The default is 64, subject to the filesystem's byte limit.
- `PDFVer` selects PDF 1.1 through 1.6. The default is 1.4.
- `LogType` selects errors (`1`), errors and status (`3`, default) or both
  plus debug output (`7`).

Job options override [PPD defaults](CUPS-GUACAMOLE_opt.ppd), which override
the corresponding configuration settings. In the configuration file, `Cut 3`
strips extensions up to three characters long. `Cut -1` keeps extensions other
than `.pdf`. Only the administrator can set `AllowedUser` and `Out`.

## Troubleshooting

**Text cannot be selected.** If the original PDF has selectable text, check
the effective renderer in the desktop session.

```sh
lpoptions -p DownloadAsPdf | tr ' ' '\n' | grep '^pdftops-renderer='
```

Expect `pdftops-renderer=pdftocairo`. If it is missing, apply the
[existing queue setting](#2-configure-the-local-queue) and print again.
Scanned pages without a text layer still need optical character recognition.

**Job on hold.** Check the configuration and the redirected drive. Reconnect
if needed, then [resume the held job](https://manpages.debian.org/trixie/cups-client/lp.1.en.html)
using the ID shown by `lpstat` in place of `DownloadAsPdf-42`.

```sh
lpstat -o DownloadAsPdf
lp -i DownloadAsPdf-42 -H resume
```

**Job cancelled.** Check that the job owner matches `AllowedUser` and that
Ghostscript can convert the document. Look for `CUPS-Guacamole` in
`/var/log/cups/error_log`. Correct the problem and print again.

**Job completed but no download.** Check the browser's download history,
Guacamole's download permissions and the gateway's `drive-path`. The backend
never falls back to a local PDF folder.

## Credits and license

Based on CUPS-PDF 3.1.0 by Volker C. Behr. See the upstream [ChangeLog](ChangeLog).
Guacamole integration by Vincent L. ([@pingou2712](https://github.com/pingou2712)).

Licensed under [GPL-2.0-or-later](COPYING).
