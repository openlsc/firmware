# Install OpenLSC on the LSC Smart Indoor 1080p

This guide is for the owner of an **LSC Smart Indoor 1080p** (article number **3215672.3** or **3215672.2**, on the box
and on the label under the camera) who has never used a terminal. You type a handful of commands on your computer and
press a few buttons on a web page; the camera does the rest. It is written for a **Mac** first; where Linux or Windows
differ, a box says so.

> **Status, honestly.** OpenLSC has no official release yet. The backup card and the install card of this guide have
> worked on a 3215672.3 (December 2026: backup, install, video in VLC). The setup Wi-Fi has also worked on a stock
> 3215672.2, but OpenLSC has never run on a 3215672.2 (the build asks you to accept that risk). The restore card of this
> guide lets the camera's own boot loader write the original firmware back. That has worked twice on that 3215672.3, the second time with the card exactly as this guide makes it. It
> has not been tried on a 3215672.2 (its boot loader may not support it), and not yet on a camera whose firmware is
> broken.

## What this does and does not do

It **does**:

- copy the camera's whole memory (its "flash") to a microSD card, so that you keep the original firmware;
- build OpenLSC on your computer from that copy (OpenLSC never ships the vendor's files: it reuses your own);
- put OpenLSC on the camera, with your Wi-Fi and the settings you choose;
- give you a way back to the original firmware: the **restore card**, which needs no screwdriver and no cables.

It **does not**:

- connect the camera to any cloud or app. After the install the camera only talks to your own network: a video stream
  (RTSP) for VLC, Home Assistant, Frigate and similar, and optional MQTT for Home Assistant;
- record to the microSD card, or offer a web page to change settings later (planned, not built yet);
- work on other cameras (the solar camera has its own procedure).

**What can go wrong.** Writing a camera's flash always carries a small risk. The card checks every write by reading it
back. If the new firmware does not check out, the card writes the original firmware back by itself. But if the power is
cut while the camera writes, or if the new firmware does not start at all, the first thing to try is the restore card:
the camera's boot loader writes the original firmware back from it, and the boot loader is never touched by OpenLSC.
The boot loader looks for that card before it starts anything from the flash, so it works even when the firmware is
broken; on a camera with broken firmware it was seen looking for the card, but a full repair has not been done on one
yet. If it does not work, the camera needs a repair through its serial port
(UART), which means opening it and holding or clipping wires to it. Keep the camera powered while it writes, and keep
your backup safe.

**Time:** about an hour the first time, most of it waiting: setting up the computer, the first build (it downloads the
build tools) and three card runs of a few minutes each.

## What you need

- The camera, with its USB power supply, still running its **original firmware** (as it came out of the box, or after
  pairing with the vendor app: both are fine).
- A **microSD card**. Everything on it is erased. Each card image is 256 MiB (one FAT32 partition of 255 MiB), so any card
  of 1 GB or more holds it; the rest of a larger card stays unused. Prefer a card of 32 GB or less: larger
  cards were not tested in this camera. One card is enough (you write it three times), two make it easier.
- A **card reader** for your computer (many Macs have an SD slot: use a microSD-to-SD adapter).
- A **computer**: a Mac (Apple chip or Intel), a Linux PC, or a Windows PC. About 10 GB of free disk space.
- A **phone or laptop with Wi-Fi**, to open the camera's setup page.
- **Internet** on the computer for the first build.
- Your home Wi-Fi name and password. The camera only uses **2.4 GHz** Wi-Fi.

## One-time setup

### 1. Install the programs

1. **Podman Desktop** from https://podman-desktop.io (or **Docker Desktop** from https://www.docker.com, if you
   already have it). Open it once and follow its first-start steps; Podman Desktop asks to create and start a "Podman
   machine": say yes. It runs the build in a sealed box (a "container"), so nothing else is installed on your Mac.
2. **Raspberry Pi Imager** from https://www.raspberrypi.com/software/ (or **balenaEtcher** from https://etcher.balena.io).
   It writes the card images onto the microSD card.
3. **git** comes with Apple's command line tools. You install them in step 3 below, when the Mac asks.

> **Linux:** install Podman and git from your distribution (`sudo apt install podman git` on Debian and Ubuntu,
> `sudo dnf install podman git` on Fedora), and Raspberry Pi Imager or balenaEtcher.
>
> **Windows:** OpenLSC builds inside **WSL2**, Windows' built-in Linux. Open "Windows PowerShell" as administrator, type
> `wsl --install`, restart when asked, and finish the Ubuntu setup (it asks for a user name and password). Then, in the
> **Ubuntu** window: `sudo apt update && sudo apt install -y podman git`. Install Raspberry Pi Imager or balenaEtcher
> on Windows itself. Every command of this guide is typed in the Ubuntu window.

### 2. Open the Terminal

On the Mac: press **Command + Space**, type **Terminal**, press **Enter**. A window with a text prompt opens. To run a
command from this guide, copy it (select the grey line, **Command + C**), click into the Terminal window, paste
(**Command + V**) and press **Enter**. Wait until the prompt comes back before the next command.

### 3. Download OpenLSC

Paste these two lines, one at a time:

    git clone https://github.com/openlsc/firmware.git
    cd firmware

The first time, the Mac may say that **git** needs the command line developer tools: click **Install**, wait until it
is done, then paste the first line again. You should now have a folder **firmware** in your home folder. Each time you
open a new Terminal window later, type `cd firmware` first.

## Step 1: the backup card

1. Make the backup card. Paste:

       installer/make-card.sh backup

   The first run downloads and builds for a while (several minutes; the first time can take much longer). It ends with:

       Done. The card image is ready:
         file:        installer/out/openlsc-backup-card.img.xz
         SHA-256:     ...
         setup Wi-Fi: camera-setup-xxxx
         passphrase:  xxxxxxxxxxxx

   Write down the **setup Wi-Fi** name and **passphrase** (they are also in the file `SETUP.txt` on the card).

2. Write it to the microSD card. Insert the card into the computer. In **Raspberry Pi Imager**: *Choose Device*: any;
   *Choose OS*: scroll to the bottom, **Use custom**, and pick `openlsc-backup-card.img.xz` in the folder
   `firmware/installer/out` of your home folder; *Choose Storage*: your microSD card; *Next*; when it asks about
   "OS customisation", choose **No**; confirm. In **balenaEtcher**: **Flash from file**, the same file, **Select
   target**: your card, **Flash!**. The program erases the card, writes it and checks it. Take the card out.

   > **Windows:** the file is inside Ubuntu. Copy it to your Windows Downloads folder first, in the Ubuntu window:
   > `cp installer/out/openlsc-backup-card.img.xz /mnt/c/Users/YOUR-WINDOWS-NAME/Downloads/`.

3. **Power the camera off** (unplug it). Insert the card into the camera. Power it on.

4. Wait **1 to 2 minutes**. The camera starts as usual, then opens its own Wi-Fi network.

5. On your phone (or laptop), open the Wi-Fi settings and join the network **camera-setup-xxxx** with the passphrase.
   You should now be connected; the phone may say "no internet": that is expected, stay connected. Tip: turn off mobile
   data on the phone for these steps, otherwise it may try the internet instead of the camera.

6. Open the browser and type exactly **http://172.14.10.1/** (with `http://`, not `https://`). You should now see a
   page titled **Back up LSC 3215672**, with the camera's MAC address and "firmware: stock (LSC 3215672.3 ...)". Write
   down the MAC address; you need its last four letters and digits (without the colons) later.

7. Tick **Copy the flash to the card** and press **Back up**. The page shows the progress, one line per partition
   (`backup mtd0 UBOOT ok` ... `backup mtd7 APP ok`). It takes less than a minute. Nothing is written to the
   camera. You should now see **Backup done — power the camera off and take the card out**.

8. Power the camera off. Take the card out and put it into the computer. On the card (it is called **CAMSETUP**) there is
   a folder **backup** with a folder named `indoor-` followed by twelve letters and digits (the camera's MAC). Copy that
   folder into your home folder, for example into **Documents/openlsc-backup**, and keep a **second copy** somewhere else
   (a USB stick). **Never share or upload it**: it holds your Wi-Fi password and the camera's own keys.

   > **Windows:** copy the folder with the Explorer to `C:\Users\YOUR-WINDOWS-NAME\Documents\openlsc-backup`. In
   > the Ubuntu window that folder is `/mnt/c/Users/YOUR-WINDOWS-NAME/Documents/openlsc-backup`.
   >
   > **Linux:** copy it into your home folder.

The camera still runs its original firmware and works as before.

## Step 2: build the install card

1. Paste the command below, then a space, then **drag the `indoor-...` folder** from the Finder into the Terminal window
   (that types its path), and press **Enter**:

       installer/make-card.sh install

   The whole line looks like `installer/make-card.sh install /Users/you/Documents/openlsc-backup/indoor-0200005e10aa`.
   The command first checks the backup (complete, from the indoor camera, original firmware), then builds OpenLSC from
   it and the card. The first time it downloads the build tools. It ends like step 1, with
   `installer/out/openlsc-install-card.img.xz` and a **new** setup Wi-Fi name and passphrase: write them down.

   > **Windows:** dragging gives a Windows path that Ubuntu does not understand. Type the path instead, for example
   > `installer/make-card.sh install /mnt/c/Users/YOUR-WINDOWS-NAME/Documents/openlsc-backup/indoor-0200005e10aa`
   > (your folder name is on the card).

   > On a **3215672.2**, the command stops and explains that OpenLSC has not been tested on that model. If you accept
   > the risk, run the same line again with ` --i-understand-untested` at the end.

2. Write `openlsc-install-card.img.xz` to the microSD card as in step 1. This image holds a firmware built from your
   camera's own files: do not share it.

## Step 3: install

1. Power the camera off, insert the install card, power it on. Wait 1 to 2 minutes.
2. Join the new setup Wi-Fi from your phone and open **http://172.14.10.1/**. You should now see **Set up LSC 3215672**
   and a form.
3. Fill in the form:
   - **Wi-Fi to join**: your home Wi-Fi name and password, exactly as written (capital letters count). 2.4 GHz only. The
     name has 1 to 32 characters, the password 8 to 63 (or empty for an open network); plain letters, digits and
     symbols only, and **no `"` and no `\`** in either (the install stops on them).
   - **Name** (optional): the camera's network name, as your router will list it. Letters, digits and `-`, up to 32,
     starting and ending with a letter or digit, not only digits. Empty: `openlsc-` and the last four letters and
     digits of the MAC address, for example `openlsc-10aa`.
   - **MQTT broker** (optional): only for Home Assistant. Host (an IP address or a name your router knows; names ending
     in `.local` do not work), port (empty means 1883), user and password of your broker. Fill in host and user
     together, or leave the whole section empty.
   - **Time servers** (optional, up to 3): for example `pool.ntp.org` or your router's address. The camera has no
     clock battery and sets no time unless you give a server here.
   - **Stream login** (required): a user name (up to 32: letters, digits, `. _ @ + -`) and a password (8 to 128
     characters). Every viewer (VLC, Home Assistant, a recorder) must give them; the page does not install without
     them, so the camera never shows its picture to anyone on your network who asks. Write them down.
   - **Detection**: motion detection on the camera, on by default. (The indoor camera has a neural-network chip that
     can recognise people, but OpenLSC does not use it on this camera yet, so the form offers motion only.)
4. Tick **Back up the flash and install the new firmware** and press **Install**. The page shows six steps:
   checking the card; backing up the whole flash to the card again (read twice); writing the settings; **writing the
   firmware (do not unplug)**; disarming the card; restarting. It takes a few minutes. **Keep the camera powered.**
5. You should now see **Done — the camera restarts now**. The setup Wi-Fi disappears: your phone goes back to your home
   Wi-Fi. The camera restarts and joins your Wi-Fi.
6. Once the camera runs, power it off, take the card out and power it on again. The card is disarmed (its start
   files are renamed to `*.done`), so it would do nothing more in the camera anyway. The card now also holds a second
   backup in `backup/`: copy it next to the first one.

If the page shows **Stopped** instead, read the last lines. If it stopped before the firmware step, the firmware was
not touched (the settings may have been written). If the new firmware did not check out, the card wrote the original
back by itself and says so. The camera does not restart after a stop: power it off and on.

## Step 4: use it

- **Find the camera's address.** Open your router's list of devices: the camera appears under the name you chose, or
  `openlsc-` with the last four letters and digits of its MAC address (the Wi-Fi chip's maker shows as AltoBeam). Give
  it a fixed address in the router if you can.
- **Watch it in VLC.** *File* (Mac) or *Media* (Windows, Linux) → **Open Network** / **Open Network Stream**, and enter
  `rtsp://USER:PASSWORD@CAMERA-ADDRESS:554/` with the stream login from step 3, for example
  `rtsp://viewer:YOUR-PASSWORD@192.0.2.50:554/`. The camera serves one viewer at a time.
- **Home Assistant:** see [MQTT and Home Assistant](../mqtt.md). For everything else: [using OpenLSC](../using_openlsc.md).

Never forward the camera's ports to the internet.

## Going back to the original firmware

The restore card puts the original firmware back onto **the camera the backup came from**. There is no page to press:
the camera's boot loader (the small program that runs first at power-on) finds the card and writes the original
firmware from it, before anything else starts. It writes one of the camera's eight flash parts: the firmware (APP).

**Your settings are not restored.** The card does not carry them. After the restore, set the camera up again in its
original app, as you did when it was new.

> **The card writes any indoor camera it is put in**, at power-on, without asking. Use it only in the camera the
> backup came from, and take it out when you are done.

1. Make the card, with the same backup folder as in step 2 (drag it in after the space):

       installer/make-card.sh restore

   It needs the backup folder exactly as the backup or install card wrote it (`MD5SUMS` in it, the folder name or
   `INFO.txt` naming the camera). With a backup made over UART, make the card by hand instead
   ([two files](../manual/flash-and-restore.md#card-recovery-by-the-boot-loader)).
2. Write `openlsc-restore-card.img.xz` to the microSD card. The card holds the camera's original firmware and
   nothing personal (no Wi-Fi password, no keys). It is the vendor's firmware: do not publish the image.
3. Power the camera off (unplug it). Insert the card. Power the camera on.
4. Wait, and **keep it powered**. After about a minute the camera starts with its original firmware (you hear its
   start-up chime).
5. Optional check: after another 1 to 2 minutes the camera opens the setup Wi-Fi. Join it and open
   **http://172.14.10.1/**. You should now see **Restore LSC 3215672** and **The original firmware is back**: the page
   read the firmware from the camera and it matches your backup. The page has no button; it only reports.
6. Power the camera off and take the card out. Set the camera up in its original app. If the app does not find it,
   reset the camera with its button first.

The card works **once**: after the run its recovery file is gone from the card. For another try, write the image to the
card again (or run `installer/make-card.sh restore` again).

If the page says **The boot loader did not write the original firmware**, the camera still runs OpenLSC. Write the
card again and power the camera off and on with it. If the result is the same,
this camera's boot loader cannot do this (possible on a 3215672.2, where it was never tried): the way back is then the
[serial port (UART)](../manual/flash-and-restore.md#recovery-when-the-app-is-bad-no-network-no-shell).

## Troubleshooting

**The setup Wi-Fi does not appear.** Wait 3 minutes after power-on (it usually appears after 1 to 2), then look again (and refresh the phone's Wi-Fi
list). Check that the card was written completely (write it again) and sits fully in the slot. Power the camera off and
on with the card in. The card leaves its log in the folder `installer/log` on the card: look at `indoor.log` on the
computer. After a successful install the card is disarmed on purpose: build a new card for a new run.

**The page does not open.** Use `http://172.14.10.1/`, not `https`; turn off mobile data; stay connected to the
setup Wi-Fi even when the phone says "no internet"; try another browser, or a laptop.

**The backup stops.** Nothing was written to the camera. Power it off and on and try again; try another microSD card.
The log on the page and `installer/log/indoor.log` on the card say which partition failed.

**The build fails.** The command prints the last lines of the log and where the whole log is
(`installer/out/logs/`). Usual causes:

- "no container engine found" or "installed but not running": open Podman Desktop (or Docker Desktop) and start it
  (Podman: start the Podman machine), then run the command again.
- "the backup folder ... was not found", "incomplete", "damaged": give the `indoor-...` folder itself, copied completely
  from the card.
- No internet, or the disk is full: the first build downloads its tools; keep 10 GB free.

**The camera does not come back after the install.**

1. Wait 5 minutes; power it off and on once.
2. Check the router's device list (the name may be new: `openlsc-xxxx`), and check the Wi-Fi name and password you typed.
3. If it got no Wi-Fi (a wrong password): OpenLSC runs the card's setup when the card carries its maintenance file, as
   every card of this guide does. Write the install card image again, insert it, power on: the page offers **Save
   settings** (button **Save and restart**) instead of Install, and you can correct the Wi-Fi there. (This settings-only
   run worked on a 3215672.3 whose home Wi-Fi was working; not yet tried with a wrong Wi-Fi password.)
4. To give up on OpenLSC: use the restore card (section above).
5. If the camera shows no sign of life at all: see [the camera is bricked](#the-camera-is-bricked).

**The restore card did nothing.** The camera starts as before (OpenLSC) and the page says the boot loader did not write
the original firmware. Write the card image again (the card works once) and unplug the camera before you power it on
with the card. See the end of [going back](#going-back-to-the-original-firmware).

### The camera is bricked

No chime, no setup Wi-Fi even with a card in, nothing on the network, for several minutes after power-on: the
firmware (the APP part of the flash) does not start, for example after the power was cut during a write. It can be
repaired **without opening the camera**:

1. On the computer, make the restore card from your backup (the folder the backup or install card saved), exactly as
   in [going back to the original firmware](#going-back-to-the-original-firmware), steps 1 and 2.
2. Unplug the camera, insert the card, plug it in. **Keep it powered** for at least 5 minutes.
3. The camera's boot loader (the first program on the chip, which OpenLSC never changes) finds the card before it
   tries the broken firmware and writes your original firmware over it. You hear the start-up chime when it is done
   (about a minute on the test camera).
4. If nothing happens: unplug it, write the card image to the card again, and repeat once.

Then the camera runs its original firmware; install OpenLSC again with a new install card if you like.

How sure is this? The card has brought a camera back to its original firmware twice, from OpenLSC. On the test
camera, while its firmware was really broken, the boot loader was seen looking for the card's file (its boot log:
`ht_recover_fw.conf not found`), so that check runs without a working firmware. A full repair of a broken camera with
the card has not been done yet. If it does not work, the repair through the serial port (UART) is next: the boot loader can still write the original firmware from
your backup, but you type the commands yourself
([recovery when the APP is bad](../manual/flash-and-restore.md#recovery-when-the-app-is-bad-no-network-no-shell)). It
needs a 3.3 V USB-serial adapter and opening the camera, but no soldering: the contacts only have to hold for a few
seconds per command.

You need your backup for all of this. Keep it on your computer (and a second copy elsewhere) for as long as the
camera runs OpenLSC.

More: [troubleshooting](../troubleshooting.md), [the installer card in detail](../../installer/README.md).
