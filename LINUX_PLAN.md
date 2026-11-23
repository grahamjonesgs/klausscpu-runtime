# Linux on KlaussCPU — plan

**Status (2026-11-10): milestones 0–5 are done.** Linux runs busybox
init and ash on the emulator and on the board (klaussCPU `mmu` d9cf6c2,
the stage 3 release; `tools/validate/linux.sh <out> busybox board`).
- **Kernel:**
  - ASIDs, LR/SC atomics, cmpxchg and futex ops;
  - GENERIC_BUG, stack traces with KALLSYMS, and the exception table
    sorted at build time;
  - `hvc0` console, the SD card as `mmcblk0` (vfat), LiteEth as `eth0`,
    and the TRNG as `hwrng`;
  - SD transfers ported from Zephyr: a multi-block command per request
    (CMD18/CMD25, up to 64 KiB) and pipelined byte loops; `sd_spi.c`
    carries the protocol, host-tested by `linux/tools/sd_spi_test/`;
  - the native 4-bit SD controller as an mmc host (`sd_native.c`) where
    the bitstream has it, with interrupt source 2 as an Ethernet+SD
    cascade. It passes on the klausscc SD model (`linux.sh <out>
    sd-native`, and `sd-spi` for SPI) and awaits an `mmu-sd` bitstream;
  - the QSPI flash as read-only MTD (`qspi_flash.c`): its opcode check
    allows READ and RDID only, and partitions aren't writable;
  - ext4 and loop devices, for the root file system on the SD card.
  - the VGA port as `/dev/fb0` (`klausscpu_fb.c`), with DOOM on it
    (`linux/userland/doom.sh`); emulator-tested with
    `klausscpu_fb.force=1`, awaiting a board check (see "VGA frame
    buffer and DOOM").
- **User space:**
  - musl 1.2.5 (`linux/musl/`), threads included;
  - busybox (init with `/etc/init.d/rcS` and mdev; ash);
  - Dropbear 2026.94 (`linux/userland/dropbear.sh`): an SSH login over
    loopback passes on the emulator (`linux.sh <out> ssh`). It presents
    Zephyr's `ssh_shell` host key, read from the QSPI keystore (`kskey`,
    `linux.sh <out> keystore`);
  - `/init` is `sdinit` (`linux/userland/sdinit.c`): it boots the SD
    card's read-only system image `/linux/rootfs.img`, with persistent
    data in `/linux/data.img` at `/data` (`/root`, `/home`, `/data/etc`),
    and falls back to the initramfs (`linux.sh <out> rootfs`, `sd-spi`,
    `sd-native`; see "The SD card: system image and data image");
- **Board-checked (2026-11-10, d9cf6c2):**
  - the richer busybox config is built (vi without regex search; built
    with `-DBB_GLOBAL_CONST=`, see below);
  - SD card: `mmcblk0` (60 GB card) mounts as vfat;
  - Ethernet: DHCP from the router (192.168.68.59/22, route, DNS); from
    the PC, ping, busybox httpd and an SSH login to Dropbear all work
    (`tools/validate/linux.sh <out> net board`).
- **Bugs found on the board:**
  - Console input was lost. The UART has no RX interrupt and a 16-byte
    FIFO, and HVC's khvcd polling backs off to 2 s when idle. The timer
    tick now drains the FIFO into a ring and kicks khvcd (`hvc_uart.c`).
  - busybox's `*const` global pointers: clang hoists the load of a const
    global above its assignment (httpd stored to NULL+0x18).
    `CONFIG_EXTRA_CFLAGS="-DBB_GLOBAL_CONST="`.
  - `allnoconfig` left `CONFIG_UDHCPC_DEFAULT_SCRIPT` empty, so leases
    were never applied. rcS now also waits for the carrier and checks
    the address it ends up with.
- **Emulator:** SD card, Ethernet and TRNG aren't modelled there, and
  each driver's probe finds nothing.

### Board checks (networking, SSH, SD card)

Build with the busybox profile, which picks up Dropbear when
`linux/userland/dropbear.sh` has built it:

```
linux/musl/build.sh && linux/userland/busybox.sh && linux/userland/dropbear.sh
INITRAMFS_PROFILE=busybox linux/build.sh defconfig vmlinux
klausscc -i linux-ws/build/vmlinux -s -m
```

On the console, rcS:
- prints `eth0`'s address: from DHCP, which reserves 192.168.68.59 for
  MAC 00:ab:cd:00:00:01, or else 192.168.68.59/24 statically with gateway
  .1;
- starts the SSH server on 22 (OpenSSH's `sshd` when the SD system image
  has it, with Dropbear beside it on 2222; Dropbear on 22 from the
  initramfs alone) and `httpd` on 80.

The dmesg lines to look for: `klausscpu-eth: ... LiteEth ..., PHY BMSR`,
`eth0: link up`, `klausscpu-sd: mmcblk0, N MiB`.

From the PC:
- `ping 192.168.68.59`
- `wget -O- http://192.168.68.59/` (the "Linux on KlaussCPU" page)
- `ssh root@192.168.68.59`, password `klausscpu`. The host key is
  generated on the first connection, which takes several seconds.

On the board:
- `ping -c 3 192.168.68.1`, `wget -O /tmp/x http://<PC>/file`
- `mount -t vfat /dev/mmcblk0p1 /mnt` (after `mkdir /mnt`), then `ls /mnt`
- `cat /proc/interrupts` (the `eth0` count rises with traffic)
- `dmesg | grep -i 'trng\|random'`

### Board checks: Zephyr's SSH host key (QSPI keystore)

Zephyr's `ssh_shell` keeps its ECDSA P-256 host key in NVS on the flash's
`storage` partition (0xF00000, 768 KiB), entry `ssh_host_key.bin` (SEC1
DER). Linux only reads the flash.
- `qspi_flash.c` refuses every opcode except READ (0x03) and RDID (0x9F).
- The MTD is `MTD_ROM`, and its partitions are registered without
  `MTD_WRITEABLE`.
- With no `qspi_ctrl` (the emulator, older bitstreams) the probe logs
  `klausscpu-qspi: no qspi_ctrl in this bitstream` and registers nothing.

`/etc/init.d/hostkey` picks the key for rcS's `dropbear`, in this order:
1. `kskey /dev/mtdN` (the `"storage"` line in `/proc/mtd`), converted
   with `dropbearconvert`;
2. else `/linux/dropbear_ed25519_host_key` on the SD card, generated once;
3. else `-R`.

`/etc/init.d/sshkeys` does the same for OpenSSH's `sshd`: the QSPI key as
PEM (`kskey` prints it), else the SD Dropbear key converted with
`dropbearconvert dropbear openssh`, else `ssh-keygen -t ed25519`, written
to `/run/ssh`. Both servers therefore show the same fingerprint.

### SSH servers: OpenSSH on 22, Dropbear on 2222 (2026-11-11)

With the SD system image, rcS starts OpenSSH 10.2's `sshd`
(`/etc/ssh/sshd_config`, privilege separation as user `sshd` in
`/var/empty`) on 22, and Dropbear on 2222 as a fallback. The validator
expects `rcS: ssh on port 22`; the next line names the server.

**Key-only logins (2026-11-12).** When `build-rootfs.sh` has root's public
keys, the system image takes key logins only on both ports:
- **Where the keys come from:** `ROOTFS_AUTHORIZED_KEYS`, defaulting to
  this PC's `~/.ssh/klausscpu_board_ed25519.pub` and `~/.ssh/id_ed25519.pub`.
  They become `/etc/ssh/authorized_keys`.
- **sshd** reads that file (`AuthorizedKeysFile`) with
  `PasswordAuthentication no` and `PermitRootLogin prohibit-password`.
- **rcS** copies the keys to `/root/.ssh` on /data for Dropbear on 2222 and
  starts Dropbear with `-s`, which refuses passwords.
- **Without keys** an image keeps password logins and the build says so;
  `ROOTFS_AUTHORIZED_KEYS=none` forces that.
- **The initramfs fallback** (no SD system) keeps Dropbear with the
  password, for recovery. So does the UART console.
- **The scripts** (`board-check.sh`, `linux.sh net`, the dynlink, libffi
  and tlb `board.sh`) log in with `BOARD_SSH_KEY` (default
  `~/.ssh/klausscpu_board_ed25519`). They pin the board's host key in
  `~/.cache/klausscpu-board-known_hosts`.
- **Checked on the board:** a password login is refused on 22 and on 2222
  ("Permission denied (publickey)"), both keys log in on both ports, and
  board-check.sh passes 16/16.

**Users (2026-11-12).** Users are managed on the board and last across
reboots and image updates:
- **Where they live:** the image's `/etc/passwd`, `group`, `shadow` and
  `gshadow` are links to `/data/etc`. rcS seeds those from the image's
  `/etc/users.default` at boot and adds any system account an image
  brings that is missing. busybox's update code follows the links, so it
  writes in /data/etc.
- **Tools:** busybox has `adduser`, `deluser`, `addgroup`, `delgroup` and
  `chpasswd`. The ID ranges are set explicitly: allnoconfig leaves them at
  0.
- **SSH keys are per user:** sshd reads `~/.ssh/authorized_keys` and
  `/etc/ssh/authorized_keys.d/%u` (root's, from the image). rcS adds root's
  image keys to `/root/.ssh/authorized_keys` for Dropbear. It adds them
  only, so keys added there by hand stay, and removing a key means editing
  that file too.
- **`adduser-ssh NAME 'KEY' [-G GROUP]`** (/usr/sbin) makes an SSH user:
  - `adduser -D` leaves the password field `!`, which OpenSSH takes as a
    locked account and refuses even for keys, so the helper sets `*`
    instead;
  - it installs the key with the modes sshd wants;
  - it syncs, because a reset soon after an unsynced write to /data loses
    it.
- **Checked on the board:**
  - the user logs in with its key on 22 and 2222;
  - root's key is refused for the user and the user's key for root;
  - the user can't read /etc/shadow;
  - the user survives a reboot;
  - `deluser --remove-home` removes everything.
- **Without data.img** /data is RAM, so users are lost at reboot (rcS
  warns).

**su, sudo and passwd for users (2026-11-12).**
- **`su` and `passwd`:** come from `/bin/bbsuid`, a second busybox built
  setuid root with only those two applets (`linux/userland/busybox-suid.config`;
  busybox.sh refuses a build with more). The main busybox is not setuid.
  allnoconfig's shell default (ash) had to be turned off explicitly. Users
  change their own passwords; hashes are SHA-512 (`$6$`, musl's crypt; the
  main busybox's default algorithm was empty).
- **`sudo`** is Buildroot's package. `/etc/sudoers` (in the image) lets root
  and the `wheel` group run anything with their own password, and includes
  `/data/etc/sudoers.d` for local rules (rcS makes it, 0750). `wheel`
  (gid 10) is one of the image's default groups.
  - Give a user sudo with `adduser-ssh NAME 'KEY' -G wheel` (or
    `addgroup NAME wheel`) and a password with `passwd NAME`.
  - Key-only users have no password (`*`), so sudo can't authenticate
    them until they get one.
- **Setuid bits:** build-rootfs.sh restores the bits Buildroot's
  permission table set (`sudo`, OpenSSH's `ssh-keysign`), which tar
  extracted as a normal user drops.
- **Checked on the board:**
  - a wheel user's sudo works with its password and fails with a wrong
    one, and a non-wheel user is refused;
  - `su` works with root's password and fails with a wrong one;
  - `passwd` as the user works.
- **`su` and root's password:** `su` uses root's password, which is the
  well-known default (`klausscpu`, in `linux/initramfs/etc/shadow`) until
  root changes it (`passwd` as root; it lasts, in /data/etc/shadow).
- **To lock root's password**, use `echo 'root:*' | chpasswd -e`, not
  `passwd -l`. busybox's `passwd -l` prefixes the hash with `!`, which
  OpenSSH takes as a locked account and so refuses root's keys on port 22
  (Dropbear on 2222 still lets them in), and with them board-check.sh,
  push.sh and install-rootfs. `*` matches no password (`su` to root is
  refused) and leaves key logins and sudo alone. Done on the board
  2026-11-13.

Measured on the board (perf-hw-a, both negotiating mlkem768x25519-sha256,
ecdsa-sha2-nistp256 and chacha20-poly1305, password login):

| | OpenSSH 10.2 | Dropbear 2026.94 |
|---|---|---|
| `ssh true`, mean of 5 | 4.58 s | 1.50 s |
| connect → server banner | 1.13 s | 0.08 s |
| KEXINIT → server's key exchange reply | 2.04 s | 0.81 s |
| password authentication | 0.99 s | 0.51 s |
| 8 MiB `scp` (sftp protocol), up / down | 18.1 / 18.0 s | 16.6 / 15.8 s |
| bulk rate after the login | ~0.62 MB/s | ~0.56 MB/s |

Bulk transfer is CPU-bound on ChaCha20-Poly1305 and about equal; OpenSSH
is 3 s slower per login. Per connection, `sshd` re-execs `sshd-session`
and then `sshd-auth` (static, 4 MB each), and each one re-parses the
config and the host key. `sshd -t` alone takes 1.1 s, nearly all of it
user-space CPU in OpenSSL's EC key load and check (a `.pub` file beside
the key didn't help). Open: an Ed25519 host key (OpenSSH's own code, no
EC check), which would change the fingerprint, and shared libraries
(DYNLINK_PLAN), which make the execs cheaper. Dropbear stays on 2222 until
OpenSSH is the only server.

OpenSSL's fast 64-bit C P-256 (`enable-ec_nistp_64_gcc_128`, in
klausscpu_defconfig since 2026-11-11; Buildroot's generic 64-bit target
otherwise uses the slow generic bignum code) on a5d20f2, the old and new
binaries side by side from /tmp with the same config and key:

| | generic P-256 | `ec_nistp_64_gcc_128` |
|---|---|---|
| `ssh true`, mean of 5 | 4.42 s | 3.12 s |
| `sshd -t` with the ECDSA host key | 1.00 s | 0.66 s |
| `sshd -t` with an Ed25519 key | 0.39 s | 0.39 s |

Dropbear: 1.49 s. No misaligned accesses emulated. The EC key now costs
about 0.27 s per process; the remaining ~0.39 s per process (three per
login) is not the key: user-space start-up of the static 4.7 MB binary
and OpenSSL's initialisation, not yet profiled. On the shared system
(the default since 2026-11-11) a login takes 3.67 s: libcrypto.so's
25 000 relocations per process (DYNLINK_PLAN "The default system").

**Where an OpenSSH process's start-up goes (2026-11-12).** Measured with
the emulator profiler (klausscc `KLAUSSCC_PROFILE`, `sshd -t` with an
ECDSA P-256 key, the second run). It is 21.6M instructions, about 0.86 s
on the board, and each login pays it three times (`sshd`, `sshd-session`,
`sshd-auth`):

| Share | What |
|---|---|
| 30% | OpenSSL 3 library start-up: providers, algorithm-name hash tables (`ossl_fnv1a_hash`, `OPENSSL_LH_*`, whose `%` costs 0.4M cycles of DIV), error strings, `_dopr` |
| 15% | P-256 key validation (nistp256) |
| 12% | musl's malloc/free |
| 12% | OpenSSH's private-key shielding: `sha512_block_data_order` 6.4% and `chacha_encrypt_bytes` 5.9% |
| 9% | the kernel |
| 6% | the dynamic loader's relocations (`do_relocs`) |
| the rest | libc string functions and sshd itself |

No single change removes it:
- Linking sshd statically saves the loader's part (0.66 s against 0.86 s
  per `sshd -t`).
- An Ed25519 host key would save the P-256 part but changes the
  fingerprint.
- The rest is OpenSSL's and OpenSSH's design.
- Dropbear (1.5 s per login) stays the fast server.

Host tests: `linux/userland/keystore/test_kskey.sh` (synthetic NVS images:
newest-wins, torn write, sector rollover, wrap, deleted, bad CRC; plus an
`ssh-keygen` fingerprint round trip).

On the board:
- dmesg shows `klausscpu-qspi: S25FL128S 16 MiB, read-only`, and
  `cat /proc/mtd` lists `bitstream`, `storage` and `scratch` (mtd0–2).
- rcS prints `hostkey: Zephyr's key from the QSPI keystore (mtd1)`.
- `kskey /dev/mtd1 | head -1` prints `-----BEGIN EC PRIVATE KEY-----`.

From the PC, the fingerprint must match Zephyr's
(`SHA256:DYRxGyaKM2ZNhrjasuYI3VHyznQ7oWfC9LxA2KwsIYI`, ECDSA 256):

```
ssh-keyscan -t ecdsa 192.168.68.59 2>/dev/null | ssh-keygen -lf -
```

`ssh root@192.168.68.59` then logs in without a host-key warning, because
`known_hosts` already holds Zephyr's key.

### Faster updates: the overlay root and push.sh (2026-11-13)

A new program used to mean three slow steps:
1. Rebuild Buildroot's output and the system image.
2. Write all 256 MiB to the card with `install-rootfs`: 391 s measured.
3. Reload the kernel over the UART and reboot: about 6 min with the quick
   check.

Now the root can be changed in place.

- **The overlay root.** `sdinit` mounts the image read-only at `/rofs`
  and puts an overlayfs over it as `/`, with the writable layer in
  `/data/overlay/upper` (data.img). Writes to `/` last across reboots.
  - **When:** an image that has `/rofs` and a data.img.
  - **Kernel:** needs `CONFIG_OVERLAY_FS` (in the defconfig; the board
    kernel `linux-ws/build-board` is build-perf's config plus overlayfs).
  - **New images start clean:** when sdinit swaps in a staged
    `rootfs.img.next`, the old changes move to `/data/overlay/upper.old`,
    so they never shadow a newer image.
  - **`overlay` on the board:** `status`, `files`, `reset` (move the
    changes to upper.old at the next boot), `off`/`on`.
  - **Recovery:** `/linux/overlay.off` on the card, or any failure to
    mount the overlay, gives the plain read-only root as before.
  - **`install-rootfs`** knows the overlay root as "the image in use" and
    stages the new image as before.
- **`linux/buildroot/push.sh [-n] [-p] PKG...`** adds or updates
  Buildroot packages on the running board:
  - it switches the package on in br-output-dyn's .config if needed, and
    puts the .config back if the build fails;
  - it builds the package, then takes the files it and its dependencies
    installed (`build/<pkg>/.files-list.txt`), filtered as build-rootfs.sh
    merges them;
  - it leaves out files identical to the image's (`linux-ws/rootfs-staging`)
    and applies the packages' permission entries (setuid);
  - it streams the rest with tar (busybox tar, added for this) into `/`;
  - `-n` lists, `-p` also adds the package to klausscpu_defconfig for the
    next image.
- **Our own files** (scripts, tests) are just copied: `scp FILE
  root@board:/usr/sbin/` lands in the overlay.
- **Measured on the board:**

  | Step | Time |
  |---|---|
  | `push.sh pv` | 26 s |
  | `push.sh sslh` (with PCRE2, a library the image lacks; 9 files) | 32 s |
  | a whole image | about 13 min (391 s to write it, then a reboot) |

  A push needs no reboot; most of its time is Buildroot's `make`.
  Survived: a reboot, `overlay reset`, and a new image moving the changes
  aside.
- **Caveats:**
  - Buildroot never removes a deselected package's files from
    br-output-dyn/target, so a package tried and dropped stays in the next
    image unless it is cleaned out (`make PKG-dirclean` plus its files).
  - Meson-built packages: their configure failed because meson's probes
    add `-Werror=unused-command-line-argument` and the wrapper passed
    link-only options (Buildroot's `-z relro`/`-z now`, `-pie`, its own
    `-L`) to compile-only runs. The wrapper now drops them with
    -c/-S/-E, as gcc ignores them. zlib, htop and sqlite rebuilt
    byte-identical after strip, and meson's `sizeof(int)` is 4 again.
    glib2 then stopped in `gatomic.c`: clang's KlaussCPU target said
    atomics are lock-free (`__CLANG_ATOMIC_*_LOCK_FREE 2`) but didn't
    define gcc's `__GCC_HAVE_SYNC_COMPARE_AND_SWAP_1/2/4/8`. It does since
    klausscpu-llvm 220ef830 (the `__sync_*_N` calls behind them are
    lock-free: LR/SC in musl). glib 2.86.5 and mc 4.8.33 now build. On the
    board, glib's atomics from 4 threads add up exactly (200k g_atomic_*
    operations, compare-and-exchange loops, refcounts, a GThreadPool), and
    `mc --version` runs. Neither is in the image; `push.sh mc` would add
    it (glib2, PCRE2 and wide ncurses come with it).

### The SD card: system image and data image

The card keeps its single FAT partition and its files. Linux uses only
the `/linux/` folder:

| File | What | Written by |
|---|---|---|
| `rootfs.img` | the **system**: ext4, no journal, mounted **read-only** at `/` | `install-rootfs`, replaced whole |
| `data.img` | the **data**: ext4 with a journal, mounted read-write at `/data` | `install-data`, once |
| `swap.img` | optional **swap** (2026-11-11), turned on by rcS | `install-swap [MiB]` (default 256), `install-swap off` |
| `rootfs-static.img` | the static system image the shared one replaced on 2026-11-11 (DYNLINK_PLAN "The default system"), kept for going back | copied by hand |
| `rootfs.img.new`, `data.img.new` | an install in progress | renamed when complete |
| `rootfs.img.next`, `data.img.next` | an install staged while the old image was in use; `sdinit` swaps it in at the next boot | `install-rootfs`; `install-data --force` |
| `dropbear_ed25519_host_key` | the SSH host key, only when the QSPI key isn't found | `hostkey` |

Run-time layout of the system image:
- `/root` → `/data/root` and `/home` → `/data/home` (symlinks).
- `/data/etc` holds local settings. Examples are in
  `/data/etc/*.example`.
  - `network` holds variable assignments: `HOSTNAME`, and `IP`, `NETMASK`,
    `GATEWAY`, `DNS` for a static address instead of DHCP. rcS reads it
    in a subshell that hands back only those variables. A broken file
    gets `rcS: WARNING: /data/etc/network failed to load; using the
    defaults`, and the boot goes on. A static address that `ifconfig`
    rejects falls back to DHCP.
  - `rc.local` is run at the end of rcS, in its own shell, in the
    background, so it can't stop or hang the boot.
- The system `/etc` stays as built, so `passwd` doesn't work there.
- `/tmp` and `/run` are tmpfs.
- `/var/{run,log,lock}` → `/run/...`, and `/var/tmp` → `/tmp`.
- `/etc/resolv.conf` → `/run/resolv.conf`, `/etc/dropbear` →
  `/run/dropbear` (the QSPI host key is converted there at each boot), and
  `/etc/mtab` → `/proc/mounts`.

`data.img`'s cluster chain on FAT never changes after the install, so
writes inside it don't touch the FAT. The ext4 journal protects it across
resets. Errors remount it read-only.

The boot path (`sdinit`, the initramfs's `/init`):
- It mounts `mmcblk0p1` (vfat), swaps in any staged `.next` image, and
  loop-mounts `rootfs.img` read-only. An older image whose journal needs
  recovery mounts with `noload`.
- It loop-mounts `data.img` read-write on `/data`; the ext4 journal
  replays at mount, and nothing ever runs fsck on it.
- It switches root; the card stays at `/mnt`.
- **No `data.img`, or it doesn't mount:** `/data` becomes a tmpfs with
  `root/`, `home/` and `etc/`. `sdinit` says why
  (`sdinit: WARNING: no /mnt/sd/linux/data.img`, or `... does not mount
  as ext4 (left as it is)`), and rcS warns `/data is in RAM`.
- **The system image fails** (no card, no image, a mount error, or no
  `/sbin/init`): it falls back to the initramfs's busybox, as before.

First-time setup (PC, then board):

```
# On the PC: build both images
linux/rootfs/build-rootfs.sh linux-ws/rootfs.img 96
linux/rootfs/build-data.sh linux-ws/data.img 256     # size in MiB
# Board booted from the initramfs or an older SD root, network up:
gzip -1c linux-ws/data.img   | ssh root@192.168.68.59 install-data -z -
gzip -1c linux-ws/rootfs.img | ssh root@192.168.68.59 install-rootfs -z -
# reload the kernel: klausscc -i linux-ws/build/vmlinux -s -m
```

`install-data` refuses to replace an existing `data.img`
(`exists and holds user data: not replaced`), and reads stdin only with
`-z`, so a cut transfer fails gunzip's check.

`--force` replaces `data.img`. While a loop device holds it, the
replacement is staged as `data.img.next`. `sdinit` then keeps the old
image as `data.img.old` (delete it once the new one is right). If the new
one doesn't mount, `sdinit` restores the old one and keeps the new one as
`data.img.bad`.

Both install scripts `sync` before renaming the new file into place.

Roll back the kernel and both images together. An older `sdinit` mounts
the new journal-less system image read-write and doesn't mount `/data`.
A newer `sdinit` mounts an older system image read-only, which has no
`/data` or `/run` links.

Rebuild and update the system:

```
gzip -1c linux-ws/rootfs.img | ssh root@192.168.68.59 install-rootfs -z -
```

From the running SD root, it is staged as `rootfs.img.next` and swapped in
at the next boot. `install-rootfs` never touches `data.img`. Without SSH,
`install-rootfs [-z] http://<PC>:8000/rootfs.img [sha256]` downloads it,
but Graham's PC firewall blocks that.

`-z` makes the install scripts unpack the image themselves, so gunzip's
CRC-32 and length check covers the whole transfer; a damaged or truncated
stream fails and keeps the old image. Times on the board for the 96 MiB
system image (1.1 MB gzipped):

| Path | Time |
|---|---|
| SPI, raw | 22 min |
| SPI, gzip + SHA-256 | 7 min 20 s |
| native SD, gzip + SHA-256 | 4 min |
| native SD, `-z` | 78 s |

Board checks:
- The console shows `sdinit: data.img mounted read-write at /data` and
  `sdinit: switching to the SD card's root file system (read-only)`.
- `grep -E ' / | /data ' /proc/mounts` shows `/dev/loop0 / ext4 ro` and
  `/dev/loop1 /data ext4 rw`.
- `touch /usr/x` fails (read-only file system), and `ls -l / | grep -E
  'root|home'` shows the links.
- `cat /etc/klausscpu-rootfs` prints the build date and runtime commit.
- **Persistence across a system update:**
  1. `echo x > /root/t; sync`;
  2. push a rebuilt `rootfs.img` with `install-rootfs -z -`;
  3. reload the kernel;
  4. the new `/etc/klausscpu-rootfs` is there, and `cat /root/t` gives `x`.
- **Settings:**
  1. `echo HOSTNAME=klaustest > /data/etc/network`, reload;
  2. rcS prints `settings from /data/etc/network`, and `hostname` is
     `klaustest`;
  3. remove the file again.
- **A static address:** set `IP=`, `NETMASK=`, `GATEWAY=` and `DNS=` there;
  rcS then prints `static address ...` instead of running DHCP.
- `install-data -z - < /dev/null` refuses (data.img exists).
- Run `sync` before resetting the board. The data image's journal covers
  a reset, but anything not yet synced is lost.

Emulator: `linux.sh sd-spi` and `linux.sh sd-native` run this whole cycle
on the klausscc SD model:
- install both images;
- show the second `install-data` refusing;
- show `/` read-only and `/data` read-write;
- write `/root/t`, install a newer system image B, reboot, and find
  `/root/t` and the `/data/etc` settings still there;
- boot with a broken `/data/etc/network` (warning, defaults, boot goes
  on);
- boot once without `data.img`.

Boot 3 also shows the journal at work: boot 2 ended without an unmount,
as a board reset does, and boot 3 logs `EXT4-fs (loop1): recovery
complete` when it mounts `data.img`.

### Ported programs

Each program has a script in `linux/userland/<pkg>.sh`. The script
fetches a pinned upstream release into `linux-ws/<pkg>`, checks its hash,
and builds a static musl binary in `linux-ws/<pkg>-build`.
`build-rootfs.sh` installs whatever has been built. The self-tests go to
`/usr/share/klausscpu/tests`, so they can be run on the board too.

`tools/validate/linux.sh <out> ports` builds any port that is missing.
It boots a 24 MiB system image and an 8 MiB data image through `sdinit`
from the initramfs, so `/data` is real ext4. It runs one boot per port.
`LINUX_PORTS="lua sqlite bench"` picks some of them.

| Port | Version | Installed | Self-test (emulator result) |
|---|---|---|---|
| Lua | 5.4.9 | `lua`, `luac` | `tests/lua-tests.sh`: 19 of Lua's own test files plus `lua-selftest.lua` (also as luac bytecode): 19/19, PASS |
| SQLite | 3.54.1 amalgamation | `sqlite3` | `tests/sqlite-test.sh`: a 64-line known-answer test on `/data/sqlite-test.db`, reopened by a second process: PASS at -O2, and also at -O3 and -Os |
| CoreMark | eembc 1f483d5 | `coremark` | in `tests/bench.sh quick`: the CRCs for the performance seeds |
| lmbench 3 (subset) | intel/lmbench 27b43ae | `/usr/libexec/lmbench/`: `lat_syscall`, `lat_proc`, `lat_ctx`, `lat_pagefault`, `bw_mem`, `lat_mem_rd`, `tlb` | `tests/bench.sh quick`: each prints a result |
| tlbmiss | ours (`linux/userland/tlbmiss.c`) | `tlbmiss` | ns per access through N pages, one page (64 KiB) apart |
| perfstat | ours (`linux/userland/perfstat.c`) | `perfstat` | the board's performance counters around a command (`/proc/klausscpu_perf`) |
| sysloop | ours (`linux/userland/sysloop.c`) | `sysloop` | kernel-entry microbenchmarks: syscalls, TLB refill, page fault, fork, exec |
| iperf3 | 3.22 | `iperf3` | `tests/iperf3-test.sh`: a TCP and a UDP run over loopback against one-shot servers: PASS |
| curl + mbedTLS | curl 8.23.0, mbedTLS 3.6.7 LTS | `curl`; `/etc/ssl/certs/ca-certificates.crt` (curl.se's Mozilla bundle, 2026-11-05); `/usr/libexec/mbedtls-selftest` | `tests/curl-test.sh`: file://, HTTP on loopback against busybox httpd (a page, HEAD, a 1 MiB download checked by SHA-256, a 404), the CA bundle, and mbedTLS's own self-test: 7/7 |

Notes:
- **SQLite and branch range.** It needs `-ffunction-sections`.
  `sqlite3.o`'s `.text` alone is beyond KlaussCPU's branch range, and lld
  places range-extension thunks only between input sections. Without the
  flag the link fails with `InputSection too large for range extension
  thunk`. Any very large single-file program will hit the same limit.
- **musl and locales.** musl's `setlocale` accepts any locale name, but
  keeps the C number format. `lua-tests.sh` therefore refuses non-C
  locales, as a C library without them does; otherwise `literals.lua`'s
  pt_BR block fails.
- **CoreMark's 10 s rule.** CoreMark counts any run shorter than 10 s as
  an error. The emulator's 20-iteration run is checked by its CRCs
  instead.
- **iperf3 and curl configure.** Both use autoconf, whose `config.sub`
  doesn't know `klausscpu`. They are configured with
  `--host=riscv64-unknown-linux-musl`, which only puts configure in cross
  mode: every test compiles with our clang. curl's `CURL_OS` is then
  corrected, so `curl --version` says `klausscpu-unknown-linux-musl`.
- **curl's TLS library.** curl 8.15 dropped BearSSL, so it uses mbedTLS.
  It has HTTP(S), FTP and FILE, and the synchronous resolver.
- **TLB on the emulator.** `tlbmiss` jumps between 8 and 16 pages, and
  `tlb` reports 15 pages: the 16-entry TLB, less the entries the code and
  stack use.

On the board, after `install-rootfs` with an image that has them:

```
/usr/share/klausscpu/tests/lua-tests.sh
/usr/share/klausscpu/tests/sqlite-test.sh            # uses /data
/usr/share/klausscpu/tests/bench.sh | tee /data/bench-$(date +%F).txt
/usr/share/klausscpu/tests/iperf3-test.sh     # loopback
/usr/share/klausscpu/tests/curl-test.sh
iperf3 -s                       # then on the PC: iperf3 -c 192.168.68.59 [-R]
curl -sS https://example.com/ | head    # https with the CA bundle
```

`bench.sh` without `quick`:
- CoreMark sizes its own run to at least 10 s. The score is the
  `Iterations/Sec` line, and `Correct operation validated` means it is a
  valid result.
- lmbench runs with its default repetitions: `bw_mem` 8 MB,
  `lat_mem_rd` up to 32 MB at stride 64, `lat_ctx` with 2–16
  processes.
- `tlbmiss` runs up to 64 pages.

### Buildroot packages

Packages are a Buildroot config switch rather than a hand port each.
Buildroot builds only the packages. `linux/build.sh` still builds the
kernel, and our initramfs, `sdinit`, `rcS` and layout stay.

**Files:**

| File | What |
|---|---|
| `linux/buildroot/fetch.sh` | Buildroot 2026.02.3 (LTS, SHA-256 pinned) into `linux-ws/buildroot`, with `linux/buildroot/patches/*` applied |
| `patches/0001-gnuconfig-klausscpu.patch` | `support/gnuconfig/config.sub` knows `klausscpu`. Buildroot copies it into every autotools package, so they configure as `--host=klausscpu-buildroot-linux-musl` |
| `patches/0002-arch-klausscpu.patch` | `BR2_klausscpu`: 64-bit little-endian, MMU, soft float, readelf name `KlaussCPU` (EM 0x4B43) |
| `patches/0003-htop-static.patch` | htop with `BR2_STATIC_LIBS`: htop's own `--enable-static`, without its dlopen() features |
| `patches/0004-strace-bundled-headers.patch` | strace on KlaussCPU uses its bundled uapi headers (our 7.3 headers are newer than strace 6.19 expects) |
| `linux/buildroot/toolchain.sh` | `linux-ws/br-toolchain`: gcc-named wrappers around our clang and the LLVM tools, and a usr/-layout copy of the musl sysroot with the 7.3 headers |
| `linux/buildroot/external/` | the BR2_EXTERNAL tree: `configs/klausscpu_defconfig` and `patches/strace/0001-klausscpu.patch` (strace's KlaussCPU port) |
| `linux/buildroot/build.sh [targets]` | build into `linux-ws/br-output-dyn`, shared libraries and Python (the default since 2026-11-11, DYNLINK_PLAN M7), or with `BR_SHARED=0` the static build into `linux-ws/br-output` (downloads in `linux-ws/br-dl`); the result is `images/rootfs.tar` |

**The toolchain wrapper.** `klausscpu-linux-musl-gcc` runs clang
`--target=klausscpu-unknown-linux-musl`:
- It answers `-dumpversion` with 14.2.0, since the defconfig selects
  GCC 14.
- It drops `-msoft-float`.
- It links statically, with `-ffunction-sections` by default.
- For Buildroot's `--sysroot=<staging>` it adds `usr/include` with
  `-idirafter` and `usr/lib` last, after the package's own directories,
  as gcc's sysroot directories come. Both orders mattered:
  - with the sysroot `-L` first, ncurses linked staging's older
    `libncurses.a`;
  - with the sysroot includes first, strace saw the sysroot's
    `io_uring.h` instead of its bundled one.

**The defconfig:**
- external custom toolchain, musl, static libs;
- headers 6.19, Buildroot's latest, which makes the 7.3 check loose;
- no SSP, no init, no `/bin/sh`, no busybox;
- `rootfs.tar`;
- `BR2_GLOBAL_PATCH_DIR` pointing at the external `patches/`.

**Into the system image:**

```
linux/buildroot/build.sh                       # all packages
ROOTFS_BUILDROOT=1 linux/rootfs/build-rootfs.sh linux-ws/rootfs.img 256
```

This merges `bin`, `sbin` and `usr` from `rootfs.tar`:
- A package's program replaces busybox's applet of that name in every
  bin directory (`/bin/less` would otherwise shadow `/usr/bin/less`).
- It never replaces one of our own files.
- Buildroot's `/etc`, headers and static libraries stay out.

**Emulator check.** `tools/validate/linux.sh <out> buildroot` booted that
image from the initramfs, as the ports mode does, and ran
`tests/buildroot-test.sh` (10/10 with the first packages). With the
development tools the image holds ~160 MiB, more than the emulated
machine's 128 MiB of RAM, so the mode now stops and says so; the check is
`buildroot-test.sh` on the board (40/40). Putting the image on an emulated
SD card instead needs a FAT writer (mtools) on the PC. `LINUX_BUILDROOT_PREBUILT=1` reuses `br-output-dyn` (`br-output` with `BR_SHARED=0`), and
`LINUX_BUILDROOT_EXPECT=N` requires at least N packages.

**Installed programs win in the shell (2026-11-11).** busybox was built
with `FEATURE_SH_STANDALONE` and `FEATURE_PREFER_APPLETS`, and in ash it
is SH_STANDALONE that runs an applet before searching PATH: typing `less`,
`ps` or `vi` ran busybox's even with the package installed. Both are off
now, so ash finds commands on PATH. The initramfs, which had only
`/bin/busybox` and three links, gets a link per applet from
`busybox.links`, as the system image already had (its fallback shell and
rcS need them). `buildroot-test.sh` still calls each package by its real
path.
- Turning the standalone shell off showed that the links in `/usr/bin` and
  `/usr/sbin` had always been broken: their targets came from `realpath` on
  the PC, where `/bin` is a symlink to `/usr/bin`, so `/usr/bin/wc` pointed
  at `busybox` (itself) instead of `../../bin/busybox`. ash's standalone
  mode had hidden it. Both images now use `realpath -s`.

| Package | Version | Check |
|---|---|---|
| zlib | 1.3.2 | `file -z` on a gzip stream |
| ncurses | 6.6 | `infocmp vt100` (cols#80), `tput clear` |
| nano | 8.7 | `--version` |
| file | 5.46 | `file` on an ELF and a script |
| less | 692 | the real less (not busybox's), `-F` on a pipe |
| tree | 2.2.1 | a small tree's summary |
| jq | 1.8.1 | `.a\|map(.*2)` |
| htop | 3.4.1 | `--version` |
| tmux | 3.6a (libevent 2.1.12) | a detached session, `ls`, `kill-server` |
| strace | 6.19 | see below |

**Development and test tools (2026-11-11).** All checked by
`buildroot-test.sh` on the board, each with a small real use:

| Area | Packages (check) |
|---|---|
| shell, scripting, editing | bash 5.2 (arrays, arithmetic), bc (`4*a(1)`), gawk 5.3, diffutils 3.12 (`diff -u`, `cmp`), make 4.4 (a rule runs), vim 9.1 (ex mode writes a file), ncdu, dos2unix |
| archives | xz 5.8, bzip2, zstd 1.5.7 (round trips) |
| files and disks | rsync 3.4 (`-a` with a symlink), e2fsprogs (mke2fs, e2fsck, debugfs on an image), dosfstools (mkfs.fat, fsck.fat), util-linux 2.41 (lsblk, findmnt, lscpu, dmesg, fdisk...) |
| processes | procps-ng (ps, free, vmstat, top), psmisc (pstree, killall), lsof, sysstat (iostat, mpstat) |
| network | iproute2 (`ip`, `ss`), tcpdump 4.99 (ICMP on lo), socat (a TCP echo), ethtool, OpenSSH 10 (ssh, scp, sftp, ssh-keygen, and **sftp-server**, which Dropbear runs for SFTP: modern `scp` needs it), git 2.x with HTTPS (libcurl + OpenSSL) |
| testing | stress-ng 0.20 (cpu and vm stressors), fio 3.41 (hand-built, `linux/userland/fio.sh`: Buildroot's needs shared libraries; random read/write with crc32c verify), memtester, dhrystone (180 505/s, ~103 DMIPS), whetstone |

What it took:
- **Thread-local storage.** libpcap and procps-ng use `__thread`. klausscpu-llvm
  gained TLS for `klausscpu-*-linux-*` (local-exec: `mfsr rT, tp` plus a
  `%tprel` offset, `R_KLAUSSCPU_TPREL32`, variant II like x86-64 to match
  musl's layout; llvm 84822afa). musl needed a fix too:
  `src/env/__init_tls.c` chose `Elf64_Phdr` from `ULONG_MAX`, but KlaussCPU
  binaries are ELF32 with a 64-bit `long`, so it misread the program headers.
  That was harmless until a binary had a `PT_TLS` segment: the TLS size came
  out at ~1e15 and startup crashed. `linux/musl/src/env/klausscpu/__init_tls.c`
  uses `Elf32_Phdr`.
- **gnulib's stack direction** (`external.mk`): gnulib's sigsegv/c-stack
  code (diffutils, gawk, ...) can't run a test when cross-compiling and knows
  the direction only for listed CPUs, so the cache variables say it grows
  down.
- **An empty `libatomic.a`** (`toolchain.sh`): stress-ng links `-latomic`;
  KlaussCPU's atomics are inline or musl's `__sync_*`.
- **git** installs every built-in as its own copy of the 3.9 MB binary (550 MB
  in all): `SKIP_DASHED_BUILT_INS` in `external.mk`. For HTTPS, git's
  configure and its link of `git-remote-http` need libcurl's static
  dependencies spelled out (`-lcurl -lssl -lcrypto -lzstd -lz`), or it
  quietly builds without curl.
- Checked by hand on the board: `scp` and `sftp` from the PC (both servers run
  OpenSSH's `sftp-server`; a 300 KB file round trip is identical), and
  `git clone https://github.com/octocat/Hello-World.git` (also `--depth 1`).
  A bigger repository (libexpat) fails: `index-pack` needs over 60 MB and
  the OOM killer stops it (128 MiB of RAM, no swap: the kernel has
  `CONFIG_SWAP` off). Once, an earlier git build also died on a misaligned
  store (`git[576]: misaligned store at pc 003aa16c eaddr 2ab00007`),
  which didn't recur; Linux doesn't emulate misaligned accesses here, so
  code that stores through unaligned pointers gets SIGBUS.
- The system image is now 256 MiB (about 160 MiB used; static binaries).
- Not packaged: rt-tests (Buildroot excludes musl; cyclictest), Python 3 and
  MicroPython (shared libraries only: Python 3 is in the shared-library
  build, DYNLINK_PLAN M7, with ctypes since libffi was ported), Perl, gdb (no KlaussCPU target in gdb), and anything in
  C++ (no C++ runtime).

**strace.**
- The kernel gained `PTRACE_GETREGSET`/`SETREGSET` (`NT_PRSTATUS`) and
  `PTRACE_PEEKUSR`/`POKEUSR`, over r0–r15, sp, pc and flags
  (`arch/klausscpu/kernel/ptrace.c`, `HAVE_ARCH_TRACEHOOK`).
- The uapi register struct is now `struct user_pt_regs`, as on arm64.
  It was `user_regs_struct`, which is the C library's name
  (`<sys/user.h>`) and clashed in programs that include both. The layout
  is unchanged.
- strace reads the syscall number and arguments with
  `PTRACE_GET_SYSCALL_INFO`, and changes them with `PTRACE_SET_SYSCALL_INFO`.
  At entry r12 already reads -ENOSYS, as on arm64.
- strace's `linux/klausscpu/` port uses the generic 64-bit syscall table,
  arguments r0–r5, and the result in r12.
- Checks:
  - `strace -f /bin/true` and `strace ls /`;
  - an ENOENT `openat`;
  - `-e inject=uname:error=EPERM` (`(INJECTED)`).
- strace 6.19 also needed:
  - an `arch_sigreturn` decoder, which prints the rt_sigframe's mask;
    with clang's -Wunused-function, strace's `-Werror` build fails on
    the generic empty one;
  - its bundled uapi headers (patch 0004).
- On the emulator, `strace /bin/echo hi` shows `execve`,
  `set_tid_address`, `brk`, `mmap(... MAP_PRIVATE|MAP_ANONYMOUS ...)`,
  `write(1, "hi\n", 3) = 3` and `exit_group(0)`.

**ptrace: hardware single step and watchpoints (2026-11-23).** For
lldb-server. The CPU's user single step and two data watchpoints
(klaussCPU `MMU_PLAN.md` §13, `CPU_ARCHITECTURE.md` §13.5; in the release
bitstream ustep_release_60bcc36, modelled by klausscc c4ba827 unless
`--no-ustep`). The uapi, with the semantics, is
`arch/klausscpu/include/uapi/asm/klausscpu-debug.h` (included by
`<asm/ptrace.h>`); the code is `kernel/ptrace.c`.
- **Probing:** `CPU_FEATURES[28]` (step) makes `arch_has_single_step()`
  true; without it `PTRACE_SINGLESTEP` fails with EIO as before.
  `[29]` (watchpoints) enables the regset; without it the regset reads 0
  slots and enabling a slot fails with ENODEV. The kernel never touches the
  watchpoint SRs (ILLEGAL on older bitstreams) unless a slot is enabled.
- **Dispatch:** ECAUSE is 13 bits; the cause is `[7:0]` (`ECAUSE_CAUSE_MASK`).
  STEP (14) and WATCH (15) go to `klausscpu_do_udbg`. From kernel mode
  either is impossible (SS arms only on an IRET to user mode; ptrace's
  watchpoints are U = 1), so it WARNs once and disarms.
- **Single step** is frame bit 45 (SS) of the tracee's user frame.
  `user_enable_single_step` sets it, `TIF_SINGLESTEP` and
  `SYSCALL_EXIT_TRAP`; every other resume, fork and detach clears them.
  STEP reports SIGTRAP / TRAP_TRACE, si_addr = the instruction that ran
  (EADDR), PC = its successor. SETREGSET, POKEUSR and rt_sigreturn write
  only the PC and flags of the frame, so user space can't set SS.
- **A stepped SYSCALL** takes no STEP (the hardware delivers it with SS = 1
  in the SYSCALL frame). The generic entry code's syscall-exit report
  (`SYSCALL_EXIT_TRAP` → `user_single_step_report`) stops the tracee with
  SIGTRAP / TRAP_TRACE after the call returns, PC = the next instruction,
  si_addr = the SYSCALL (`klausscpu_do_syscall` now puts its address in
  `regs->eaddr`, which the hardware leaves 0). A stepped fault (page
  fault, TLB miss) is retried with SS set and still counts as one step; a
  misaligned access the kernel emulates reports the step itself
  (`klausscpu_emulated_step`).
- **Signals while stepping** follow x86 and arm64: after the signal frame is
  built the tracee stops (`signal_setup_done(..., stepping)` →
  `ptrace_notify(SIGTRAP)`) at the handler's first instruction before it
  runs, and SS is cleared there, so the tracer's next request decides:
  PTRACE_SINGLESTEP runs that one instruction, PTRACE_CONT the handler.
  This is what lldb expects from Linux on those targets (a step never
  silently runs a whole handler, and never skips its first instruction).
- **Watchpoints:** per thread in `thread_struct` (2 × addr/ctrl, `watch_on`,
  `watch_hit`), through the regset `NT_KLAUSSCPU_HW_WATCH` (0xb00: a free
  note range, 0xb00–0xbff, taken for KlaussCPU): `struct
  klausscpu_hw_watch` = `u32 info` (read-only: slots, 2 or 0), `u32 hit`
  (read-only: the last hit's WP0/WP1/WRITE/STEP bits) and 2 ×
  `{u64 addr, u32 ctrl, u32 pad}`, as arm64's `user_hwdebug_state`.
  SETREGSET checks the whole write first: only ctrl bits [10:0], and an
  enabled slot (R or W) needs a nonzero byte mask and an 8-byte-aligned
  user address; U is forced on. No perf hw_breakpoint layer: two fixed
  slots, set only by ptrace, didn't need it.
- **Context switch:** the SRs hold current's watchpoints or none.
  `switch_to` reloads them only when prev or next has one enabled, so other
  switches pay two loads. A thread's watchpoints change only while it is
  stopped for its tracer (regset, detach: its SRs aren't loaded then) or
  in execve (flush_thread clears them and the SRs, preemption off). Not
  inherited by fork or clone; cleared by execve and PTRACE_DETACH.
- **A hit** reports SIGTRAP / TRAP_HWBKPT, si_addr = the access address,
  PC = the next instruction (the access completed), and the regset's `hit`
  says which slot. A watched instruction that was also the stepped one is
  one TRAP_HWBKPT stop with `hit` bit STEP; SS stays, so stepping goes on.
  With U = 1 no kernel access hits (`copy_to_user`, `read()` into the
  watched buffer), and neither does a misaligned access the kernel emulates.
- **Console:** a TRAP (software breakpoint) in a traced task no longer
  prints the "trap at pc" line, so a debugger's breakpoints don't fill the
  log; other faults print as before.
- **Tracer identity:** `thread_struct.udbg_owner` holds a `struct pid`
  reference to the tracer that armed SS or the watchpoints (set by
  `user_enable_single_step` and the watch SETREGSET; dropped by detach and
  `exit_thread`, `HAVE_EXIT_THREAD`; never copied by fork). A tracer that
  dies without detaching leaves its state behind, so a STEP or WATCH is
  delivered only if `ptrace_parent(current)` is the owner; otherwise (no
  tracer, or a different one) SS and the watchpoints are dropped quietly,
  without SIGTRAP. A new tracer also never sees the old state: its first
  regset access, or its first arm, clears whatever a different owner left.
  A WATCH with `watch_on == 0` WARNs once, zeroes both CTRL SRs and doesn't
  signal.
- **LR/SC:** every exception clears the reservation, so a stepped SC always
  fails and an LR … SC loop stepped one instruction at a time never ends;
  a watchpoint hit inside the loop livelocks it the same way. The debugger
  must step over the whole sequence (lldb's RISC-V atomic-sequence
  handling is the model). Documented in the uapi header; nothing for the
  kernel to do.
- **Test:** `linux/userland/tests/ptrace-step` (`run.sh` builds it, static),
  in `linux.sh busybox`: steps a hand-written block (each PC and si_addr,
  a taken branch, CALL, RET), PTRACE_CONT after stepping (2000
  instructions, no stop), a stepped getpid, a step into a SIGUSR1 handler,
  a grandchild forked by a stepped clone (auto-attached by TRACEFORK: it
  must exit normally with no SIGTRAP and no watchpoints), SETREGSET/POKEUSR
  and a forged rt_sigreturn not setting SS (a step, then CONT with no
  TRAP_TRACE), the regset's checks, write and read watchpoints (si_addr,
  PC, `hit`), the byte mask, clearing, and `read()` into a watched buffer
  (no hit, regset unchanged). `linux.sh` fails on a kernel `WARNING: ...
  CPU#n`. `LINUX_USTEP=0 linux.sh <out> busybox` runs the emulator with
  `--no-ustep`: the test says "single step not supported" and
  "watchpoints not supported" and passes.

### Board results (release bitstream from QSPI)

Measured on the board (klaussCPU master 2743116, mmu-sd 5648f75 LEAN,
100 MHz) under Linux from the SD root, with the ported programs and
`tests/bench.sh`. "First" is the first port (2026-11-10); "tuned" is
after the performance work below (2026-11-11, `-O2` kernel).

| What | First | Tuned |
|---|---|---|
| Lua 5.4 self-tests, SQLite known-answer test, Buildroot 10/10, curl 7/7 | PASS | PASS |
| CoreMark (-O2, user code only) | 171.7 it/s | 174.1 it/s |
| null syscall / read / write | 4.7 / 10.9 / 9.3 us | 3.9 / 9.3 / 7.8 us |
| stat / open+close | 122 / 131 us | 62 / 92 us |
| fork+exit / fork+execve / fork+sh -c | 42.6 / 78.4 / 143 ms | 13.7 / 25.5 / 50.0 ms |
| context switch, 2 / 16 processes | 101 / 203 us | 75 / 168 us |
| page fault (file) | 77 us | 60 us |
| anonymous page fault + munmap (`sysloop fault`) | 13.8 ms | 3.5 ms |
| memory bandwidth read / write / copy (8 MiB) | 47 / 37 / 21 MB/s | 48 / 37 / 21 MB/s |
| load latency: D-cache / DDR (lat_mem_rd, stride 64) | 42 / 617 ns | 42 / 614 ns |
| TLB miss + refill (tlbmiss, 64 KiB stride) | 1.39 us | 1.20 us |
| SD read, raw, 64 KiB requests (native 4-bit) | 3.1 MB/s | 10.7 MB/s (direct I/O 11 MB/s; bare metal 12.1) |
| SD write through vfat, 64 KiB requests | 1.96 MB/s | 3.7 MB/s |
| cold read of a 10 MB file from the SD root | 5.1 s | 1.7 s |
| boot to `eth0: link up` | 14.8 s | 9.1 s |
| iperf3 board -> PC / PC -> board | 13.8 / 10.9 Mbit/s (PC -> board: 1360 retransmits, 94 RX drops) | not remeasured |
| curl https://example.com/ (mbedTLS, CA bundle) | 200, verified, 4.0 s | 200, verified |
| VGA vsync / DOOM timedemo demo1 | 59.52 Hz / 33.2 fps | not remeasured |

(The first port's TLB figure was recorded as ~2.9 us; remeasured on that
kernel it is 1.39 us.)

### Performance tuning (2026-11-11)

**Tools.** `/proc/klausscpu_perf` (`arch/klausscpu/kernel/perf.c`) reads
the board's performance counters (klaussCPU MMIO_MAP.md: cycles,
instructions, the instruction mix, stall buckets, I-cache and D-cache
misses) plus the refill handler's `tlb_refills`; a write clears them.
`perfstat [-d N] command` (in `/usr/bin`) clears, runs the command and
prints them, divided by N for a loop of N iterations. The counters are
global, so run it on a quiet system. `sysloop MODE N` holds the
microbenchmarks: `loop` (baseline), `enosys`, `getppid`, `tlb` (a chase
through 32 pages), `fault`, `fork`, `exec`.

**What the counters showed, and what changed:**
- **The kernel's memset/memcpy/memmove were a byte at a time**
  (lib/string.c), and `clear_page`/`copy_page` use them on 64 KiB pages:
  140 000 stores per page fault. `arch/klausscpu/lib/string.c` goes a
  doubleword at a time (a misaligned source is shifted into place), and
  the user copies (`lib/uaccess.S`) move doublewords when the two sides
  share alignment. Page fault 12.5 -> 5.4 ms, fork+exit 42.6 -> 19.4 ms.
  KUnit `memcpy` (overlaps included), `string` and `usercopy` pass.
- **Page tables were whole 64 KiB pages**, zeroed for every new process
  (two or three per process, ~1.5 ms each, since the DDR moves about
  40 MB/s). They are now 8 KiB fragments ("Pages and page tables").
  fork+exit 19.3 -> 14.0 ms.
- **System calls** skip the general exception dispatcher (a fast path in
  `klausscpu_exc_vector`), and the save path stores `orig_r0` without a
  reload: null syscall 4.7 -> 3.9 us.
- **The TLB refill handler** keeps the pgd in `SCRATCH1` and drops two
  loads; 1.39 -> 1.20 us. The rest is the hardware's (exception entry,
  `TLBWI` serializing and discarding the fetch side, `IRET`), and real
  programs rarely miss, so it was left there.
- **The native SD driver** moved its FIFO words with
  `put_unaligned_le64`, which is eight byte stores here (no unaligned
  64-bit accesses). A whole aligned block now moves as doublewords. And
  `sdinit` attaches the system and data images with loop direct I/O, so
  their blocks aren't cached (and copied) a second time by vfat.
- **`-O2` instead of `-Os`** for the kernel: same board, same tests,
  stat 81 -> 61 us, read 10.9 -> 9.3 us, context switches 11% faster,
  nothing slower; the text grows 0.6 MB.

**What is left is mostly memory.** fork and exec are 60% memory-port
waits: D-cache misses (a write miss fetches the line first; the DDR
latency is ~610 ns) and I-cache misses (8 KiB, direct-mapped, against
the kernel's fork/exec paths). A 64 KiB copy-on-write copy after fork is
~1.5 ms of DDR traffic. Buffered reads of big blocks are bounded by
copying at ~17 MB/s. Software can't change those much; candidates for
the hardware: a write-allocate without fetch for whole-line stores, a
non-blocking or prefetching D-cache, a larger I-cache, more LiteEth RX
slots. vfat writes cost ~2300 instructions per 512-byte sector in the
buffer-head layer.

**bench.sh.** `lat_mem_rd` runs once per size on the board (its ~110
sizes at lmbench's default 11 repetitions took far longer than the
600 s limit), and the limit now also kills lmbench's measuring child
(`pkill -P`), which had kept running after its parent was killed.

### Hardware assists (klaussCPU perf-hw, HW_PERF_PLAN.md, 2026-11-11)

Estimated first (board counters plus the klausscc cache model,
`KLAUSSCC_CACHESIM=1`), then built with the klaussCPU session:

| Item | Estimate | Kernel side |
|---|---|---|
| DCBZ: zero a 32-byte D-cache line, no fetch (CPU_FEATURES[22]) | 97% of fork's write misses are lines then written whole; fork and exec about -24%, fault -36% | `lib/string.c`: memset, memcpy and non-overlapping memmove zero each whole destination line with DCBZ first (RAM only: `memset_io` can reach memset with MMIO; never an overlapping copy). `nodcbz` turns it off. `/proc/klausscpu_perf` `dc_zero_lines` |
| 16 KiB I-cache (was 8 KiB) | misses -13 to -20%, time -4 to -6% (32 B lines gain nothing once fills come through the D-cache) | none |
| LiteEth 8 RX slots, opt-in `ETH_RX_SLOTS` (CPU_FEATURES[24]) | retransmits about 0, receive +10-20% (receive is CPU-bound) | `liteeth.c` asks for every slot before RX is enabled; RX_ERRORS is `rx_missed_errors` |
| STATUS.MAL64: misaligned 64-bit accesses trap (CPU_FEATURES[23]) | correctness | the misaligned emulation (above) sets it |

On the emulator (klausscc implements DCBZ and MAL64), with the fork / exec
/ fault loops: DCBZ removes 94% / 87% / 98% of the write-miss fetches,
for +10% / +6% / -3% instructions. KUnit `memcpy` (6/6, overlaps
included), `string` and `usercopy` pass with it. On the release bitstream
the same kernel leaves all three off (no feature bits).

**Board, perf-hw-a 88acc21** (`CPU_FEATURES 01f0100d`), the same kernel
with and without `nodcbz`:

| | DCBZ off | DCBZ on | | estimate |
|---|---|---|---|---|
| `sysloop fork` | 12.66 ms | 9.92 ms | -21.6% | -24% |
| `sysloop exec` | 29.46 ms | 21.83 ms | -25.9% | -24% |
| `sysloop fault` | 3.51 ms | 1.92 ms | -45.4% | -36% |
| lmbench fork+exit / fork+execve / fork+sh -c | 13.90 / 25.95 / 50.4 ms | 10.62 / 20.00 / 37.8 ms | -24% / -23% / -25% | |

musl's memset/memcpy use DCBZ too (KlaussCPU versions in
`linux/musl/src/string/klausscpu`, the line size from `AT_DCACHEBSIZE`):
`strtest -b` over 4 MiB, the same binary with and without `nodcbz`:
memset 33.8 -> 76.1 MB/s, memcpy 18.5 -> 28.2 MB/s. Relinking all userland
against this musl also removed the startup misaligned loads (0 emulated
accesses after boot and the suites, from two per program start).  On the board a DCBZ costs ~3 cycles a line with a clean
victim and ~16 with a dirty one, against ~40/53 for four stores to a
missing line (klaussCPU's measurement).

**16 KiB I-cache, perf-hw c1874cf** against 88acc21 (8 KiB), loaded in
turn into the same board with the same kernel (DCBZ on) and system image,
two runs each, averages (per iteration; the counters are global):

| | 88acc21 | c1874cf | |
|---|---|---|---|
| I-cache misses: fork / exec / fault | 16.7k / 41.0k / 4.64k | 14.4k / 35.6k / 3.91k | -14% / -13% / -16% |
| `sysloop fork` / `exec` / `fault` | 9.82 / 22.04 / 1.93 ms | 9.46 / 21.48 / 1.80 ms | -3.6% / -2.5% / -7.1% |
| lmbench fork+exit / fork+execve / fork+sh -c | 10.68 / 20.00 / 37.56 ms | 10.41 / 19.59 / 36.39 ms | -2.5% / -2.0% / -3.1% |
| lmbench page fault (vim) | 64.7 us | 58.9 us | -9.1% |

Misses fall as estimated (-13 to -20%), time less than estimated (-4 to
-6%) except for page faults: I-fill cycles fall only 6-9%, because the
misses that remain cost more each (fork: 20.8 -> 22.5 fill cycles per
miss), and D-cache stalls are still over half of every cycle. Run-to-run
spread is about 2-3% on fork. The first 16 KiB bitstream (be78350)
panicked Linux in early boot: a CALL whose return-address push the new
I-cache tag guard refused skipped the callee (klaussCPU c1874cf);
`baremetal` `test_icall` is its regression test.

LiteEth, the same kernel with `liteeth.rx_slots=2` and without (8):

| iperf3, 15 s | 2 slots | 8 slots (two runs) |
|---|---|---|
| PC -> board | 10.4 Mbit/s, 1948 retransmits, 1980 frames dropped by the MAC | 16.4 / 16.4 Mbit/s, 865 / 839 retransmits, 886 / 845 dropped |
| board -> PC | 22.6 Mbit/s; 12390 incoming ACKs dropped | 20.9 / 20.0 Mbit/s; 3555 / 197 dropped |

Receive is CPU-bound (the board is 96% busy), so some bursts still
overflow eight slots. `liteeth.rx_slots=N` caps the count for such A/Bs;
`ip -s link` shows the MAC's drops as "missed".

MAL64 on the board: `unaligntest` passes all 395 checks (64-bit included),
and Buildroot 40/40, Lua, SQLite, curl and musltest pass with it on. It
found that almost every static program does two misaligned 64-bit loads at
startup: musl's `__init_tls` before the Elf32_Phdr fix (the binaries on the
card predate it), which the hardware used to answer with the wrong
doubleword. Relinking them against the fixed musl removes that.

### TLB size and refill: the estimate (2026-11-11)

For the klaussCPU session's TLB plan. Board: perf-hw a5d20f2, 100 MHz.
Model: klausscc `KLAUSSCC_TLBSIM=1` (branch `tlbsim`), which simulates
other TLB shapes beside the real one, windowed by perfstat. Its 16-entry
round-robin case equals the kernel's `tlb_refills` in every window.
Tools in `linux/userland/tests/tlb/`: `model/run.sh` runs the workloads
in the emulator under the model, and `model/analyze.py` prints the tables.
`board.sh` runs the refill microbenchmarks (`dchase`, `dchase2`, `ichase`
from `gen.py`) and the workloads (`wl.sh`) on the board.

- **Refill cost:**
  - 110 cycles on the data side and 115-117 on the instruction side, with
    the handler's data hot. The handler is 32 instructions; the rest is
    exception entry, `TLBWI` and `IRET`.
  - 373-391 cycles with everything the handler touches cold in the
    D-cache (about 5.5 extra misses per refill).
- **Share of cycles in refills:**

  | Workload | Share |
  |---|---|
  | `python3 -S -c pass` | 43% (1.40M refills, 16 per 1000 instructions) |
  | the `s+=i*i` loop | 65% (8.34M refills) |
  | sqlite3 on the Buildroot test | 3.4% |
  | lua | 1.2% |
  | fork, exec, fault | under 0.5% |

  Fork, exec and fault misses are all compulsory, so no TLB shape helps
  them.
- **Misses by TLB shape:**

  | TLB | python `-c pass` | the loop | sqlite |
  |---|---|---|---|
  | 16 entries, round-robin (today) | 1.39M | 8.33M | 0.94M |
  | 32 entries, round-robin | 346K | 339K | 12K |
  | 64 entries, round-robin | 16K | 16K | 7.8K |
  | 128 entries, 4-way, LRU | 2.5K | 2.6K | 7.8K |
  | compulsory | 2.2K | 2.3K | 7.8K |

  2-way at 64 entries is poor (3.4M misses on the loop). Random
  replacement is 15-90% worse than LRU. The 1-entry micro-ITLB misses
  78-125 times per 1000 user fetches in Python.
- **Estimated time change:**

  | Option | python `-c pass` | the loop |
  |---|---|---|
  | 32 entries, software refill | -32% | -63% |
  | 64 entries, software refill | -42% | -65% |
  | 16 entries + a 15-30-cycle walker | -31 to -37% | -48 to -57% |
  | 32 entries + a walker | -40 to -42% | -65% |
  | no refills at all (the ceiling) | -43% | -65% |

  sqlite gains 3.4% from any of them.
- **The cheapest step:** 32 entries, +470 LUTs per the klaussCPU session.
  It needs no kernel change: `tlbex.S` already masks the index with 31.
- **Built: 32 entries** (Graham's choice, no walker; klaussCPU `tlb32`
  a92ce08, `CPU_FEATURES` 0x01F0_200D; released 2026-11-12: klaussCPU
  master 166885e, in the QSPI flash). The emulator follows (klausscc
  master 40ed372: 32 by default, `--tlb-entries 16` for older bitstreams;
  the model is klausscc 6e964f8).
  On the board, medians of 3:

  | Workload | Before (cycles) | After (cycles) | Change | Refills | Predicted change |
  |---|---|---|---|---|---|
  | python `-c pass` | 359.3M | 238.8M | -33.5% | 1.40M -> 349K | -32% (349.9K) |
  | the loop | 1402.8M | 493.1M | -64.8% | 8.34M -> 340K | -63% (339.7K) |
  | sqlite | 921.7M | 884.6M | -4.0% | 288K -> 8.9K | -3.4% |
  | lua | 56.4M | 55.5M | -1.6% | | |

  fork, exec and fault are unchanged, as predicted. The refill cost is
  unchanged: 110.6 cycles on the data side, 116 on the instruction side.
  The 1-entry micro-ITLB (3 cycles per miss) is now about 3-4% of
  Python start-up and 7-10% of the loop (an upper bound): a later
  candidate.

### Where Python's time goes after the 32-entry TLB (2026-11-12)

Board: perfstat with exclusive stall attribution. Model: klausscc's
windowed `KLAUSSCC_CACHESIM` plus `KLAUSSCC_PROFILE` (branch `cacheprof`):
per-PC instructions, I-cache misses and divides, symbolized against the
maps of the same run. The model is validated against the board's
counters.

| | `python3 -S -c pass` | the loop | sqlite3 |
|---|---|---|---|
| cycles per instruction | 4.65 | 3.37 | 3.32 |
| fetch waits (`if_miss`) | 28% | 24% | 28% |
| memory-port waits (`mem_wait`) | 26% | 16% | 13% |
| `stall_muldiv` | 10% | 14.5% | 14% |
| TLB refills | 17% | 8% | 0.1% |

- **`stall_muldiv` is mostly not multiply or divide.** It is `ex_busy`,
  which includes `ex_mpu_hold` (pipeline_core.sv): with translation on,
  every load and store holds EX for one check cycle (two across a page).
  The model's loads plus stores match the counter within 1-3%. Real DIV
  and MUL are 1-5% of it, so translated memory accesses cost 10-14% of
  all cycles.
- **`ic_miss` overstates I-cache misses 2-5x.** It also counts about 2.5
  cycles per refill of the 1-entry micro-ITLB (fitted, within 4% on all
  three workloads). True misses are 51 / 38 / 71 per 1000 instructions,
  and a fill costs 11-21 cycles (through the D-cache).
- **I-cache shapes, cycles saved (python `-c pass` / the loop / sqlite):**

  | Shape | Saved |
  |---|---|
  | 16K 2-way | 5.7 / 4.9 / 9.2% |
  | 16K 4-way | 8.8 / 10.1 / 13.0% |
  | 32K 2-way | 12.7 / 11.7 / 16.5% |
  | 64K 2-way | 17.2 / 13.2 / 19.9% |

  The loop's misses are conflicts.
- **A 4-entry micro-ITLB:** 2-3%.
- **Software:**
  - libpython calls itself through its PLT (5.6M stub instructions in the
    loop) and range-extension thunks; `-fno-semantic-interposition` would
    remove most of that.
  - sqlite's 64-bit multiply-overflow check is a 66-cycle DIVU (4.5% of
    sqlite).
- Sent to the klaussCPU session (the check cycle, the I-cache, the
  micro-ITLB).

### Swap

The kernel has `CONFIG_SWAP`. `install-swap [MiB]` writes
`/linux/swap.img` (default 256 MiB, 75 s on the board) on the card's FAT
partition, runs mkswap and swapon, and rcS turns it on at every boot;
`install-swap off` removes it.
- It is a swap *file on vfat*, not inside `data.img`: the kernel maps its
  blocks once at swapon (vfat's bmap) and then reads and writes the card
  directly, so swapping never goes through the loop driver or the page
  cache. Written in one go it is one extent (`dmesg`: `extents:1`).
- FAT has no permissions, so mkswap and swapon warn that the file is
  0755; install-swap shows their output only when they fail.
- Why: with 128 MiB of RAM, `git clone --depth 1` of libexpat was killed
  by the OOM killer in `index-pack` (60+ MB). With swap it completes
  (5 min 44 s, a 139 MB checkout into `/data`, peaking at ~32 MiB of
  swap). `/tmp` is RAM (tmpfs): clone and build in `/data`.
- Swapping is slow (the card writes at ~4 MB/s) and wears the card.

### Board checks: SD card speed

The driver (`sdcard.c` over `sd_spi.c`) sends each request, up to 64 KiB,
as one multi-block command:
- reads: CMD18, then CMD12;
- writes: ACMD23 and CMD25, with 0xFC block tokens and the 0xFD stop
  token, waiting for busy after each block.

The data loops are pipelined, as in Zephyr's driver: a read starts byte
i+1 before reading byte i. The clock stays at 25 MHz, and the init
sequence is unchanged.

A read that may have lost a byte is detected and redone with the plain
loop. A multi-block command that keeps failing is redone with one command
per sector, and logs `klausscpu-sd: multi-block ... retrying per block`.

Both switches are on by default, for A/B comparisons, and there are
counters beside them:

```
/sys/module/klausscpu_sd/parameters/{multiblock,pipeline}
/sys/module/klausscpu_sd/parameters/{late_reads,multi_retries,multi_fallbacks,retries}
```

Write 0 to a switch to turn it off. On the kernel command line, the
switches are `klausscpu_sd.multiblock=0` and `klausscpu_sd.pipeline=0`.
The boot line shows both:
`klausscpu-sd: mmcblk0, N MiB (SDHC/SDXC), multiblock 1, pipeline 1`.

Host test, no board needed:

```
linux/tools/sd_spi_test/run.sh [ops] [seed]
```

It runs `sd_spi.c` against a model of the controller and a card. The
model has a latched DATA register, stalls, CMD12, busy periods, and a
stop token that is ignored while busy. It injects faults: rejected
commands, error tokens, rejected writes.

The test checks every read against the expected data. After each
operation it also checks that the card's contents match, so no write
lands outside the request. Three deliberately broken versions of
`sd_spi.c` each fail it:
- no late check;
- no busy wait before the stop token;
- no CMD12.

The benchmark needs a busybox with `dd`: busybox.config now has it, so
rebuild with `linux/userland/busybox.sh`.

The benchmark reads only, except for one 16 MiB test file,
`/linux/bench`, which it writes through vfat and then deletes. Run it
from the SD root file system, where the card's partition is at `/mnt`.
From the initramfs, first run `mkdir -p /mnt; mount -t vfat
/dev/mmcblk0p1 /mnt`.

```
P=/sys/module/klausscpu_sd/parameters
bench() {
	echo "multiblock $(cat $P/multiblock) pipeline $(cat $P/pipeline)"
	sync; echo 3 > /proc/sys/vm/drop_caches
	time dd if=/dev/mmcblk0 of=/dev/null bs=64k count=256
	time sh -c 'dd if=/dev/zero of=/mnt/linux/bench bs=64k count=256 && sync'
	rm /mnt/linux/bench; sync
}
bench
echo 0 > $P/pipeline; bench
echo 0 > $P/multiblock; bench
echo 1 > $P/pipeline; bench
echo 1 > $P/multiblock
cat $P/late_reads $P/multi_fallbacks $P/retries
```

How to read the results:
- The read test reads raw blocks (16 MiB from the start of the card).
  `drop_caches` makes each run go to the card.
- For writes, `time` includes the `sync`. dd's own rate stops at the page
  cache.
- `late_reads` above zero means the pipelined read loop sometimes reads
  late. Each such block costs one plain retry.

### Native 4-bit SD controller (klaussCPU `mmu-sd`)

`sd_native.c` drives the controller in klaussCPU SD_NATIVE_PLAN.md
(register map v1, 951c62c) as an mmc host. The mmc core runs the card
protocol, and mmc_block names the card `mmcblk0`. That is the name the
SPI driver uses too, so `sdinit`, `install-rootfs` and `hostkey` work
with either driver.

Which driver runs:

| Bitstream | Driver |
|---|---|
| `CPU_FEATURES[21]` set and `SDM_CAPS` ≠ 0 | native; the SPI driver logs `the native SD controller has the card` and registers nothing |
| otherwise (older bitstreams, the emulator for now) | SPI, unchanged; the native driver finds nothing |

`klausscpu_sd.native=0` keeps SPI on a native bitstream for A/B
comparisons. The loader passes no command line, so add it to
`CONFIG_CMDLINE` and rebuild.

The interrupt cascade:
- On a native bitstream, interrupt source 2 is a chained irqchip with two
  children, masked through `INT2_EN` (0xF00F_0050). Child 0 is LiteEth,
  child 1 is SD.
- Boot logs `klausscpu-intc: source 2 cascades Ethernet and SD`, and
  `/proc/interrupts` lists both children under `klausscpu-int2`.
- Elsewhere, `INT2_*` read 0, so source 2 stays Ethernet's own line, as
  before.

The driver:
- **Power and clock.** At probe it selects SD mode with the slot powered
  off. `set_ios(POWER_UP)` waits until the slot has been off 20 ms
  (≥ 10 ms is needed; to be measured), then powers it.
  `set_ios(POWER_ON)` sets `CLK_ON`, so the clock runs freely during the
  core's `power_delay_ms` (≥ 74 clocks). The first request clears it.
- **Clock rates.** The clock runs at 400 kHz during identification, then
  25 MHz. High speed (50 MHz) waits for phase 3.
- **Bus.** 4-bit when `SDM_CAPS[8]` is set. It handles SD cards only
  (no SDIO or MMC probing).
- **Requests.** A threaded IRQ handler runs each request: CMD23 when the
  card supports it, then the command and its data, then CMD12.
  - CMD12 is always sent as R1b with `SDM_CMD[13]` set.
  - Data moves by PIO, one block per FIFO_THRESH, through `sg_miter`.
  - Errors map to -ETIMEDOUT (timeouts, no CRC token) and -EILSEQ
    (CRC, end bit, index, write CRC token).
  - `bytes_xfered` = `SDM_BLKDONE` × block size, after the good blocks of a
    failed read have been drained.
  - A watchdog fails a request that never completes, instead of hanging
    the mmc core.
- **Block sizes.** Any multiple of 4 from 4 to 2048 bytes (plan §4.3,
  57a5a8c). A block takes ceil(size/8) FIFO words; a 4-mod-8 block's last
  word carries its 4 bytes in [31:0]. The 4-byte case is ACMD22, which the
  core sends after a write error to learn how many blocks reached the
  card. Other sizes are refused with -EINVAL.
- **Test path.** `linux/userland/sdcmd.c` sends ACMD51 (8 bytes), ACMD13
  (64 bytes) and, after an 8-sector O_DIRECT write, ACMD22 (4 bytes)
  through mmc_block's `MMC_IOC_CMD`. `linux.sh sd-native` runs it.
  Its `wtest` writes raw sectors, so it ships only in that test's
  initramfs.
- **Card changes.** The driver doesn't poll for card changes: insert the
  card before boot.
- **Boot wait.** The mmc core finds the card asynchronously. When an mmc
  host exists, `sdinit` waits up to 3 s for `/dev/mmcblk0p1`.

The SPI driver now powers the slot off for 20 ms, in SPI mode
(`SD_CTRL[18]` = 0), before its first CMD0. This follows plan §4.1: a
load after native mode resets the controller, but only that power cycle
reliably resets a card left in any state.

Status:
- It builds W=1 clean. On bitstreams without the controller the probe
  finds nothing, and the `busybox`, `rootfs` and `ssh` modes pass.
- It runs on the klausscc SD model (5e73d28: `--sd-image FILE`, plus
  `--sd-native` for this controller): `tools/validate/linux.sh <out>
  sd-native`, and `sd-spi` for the SPI driver on the same card. The
  emulator must be the build with the SD model; set
  `KLAUSSCC=~/.cache/klausscc-mmu-bin/klausscc`.
- Each SD mode makes a 64 MiB card image in `<out>/card.img`: an MBR,
  with one FAT32 partition from sector 2048. It then boots twice.

  Boot 1 starts from the initramfs, since there is no image on the card
  yet:
  - `install-rootfs -` writes the 16 MiB rootfs image to `/linux/`
    through vfat;
  - after `drop_caches`, its SHA-256 matches;
  - in `sd-spi`, it also matches with multiblock and pipeline off, and a
    256 KiB file written with the switches off reads back the same;
  - after `umount`, the hash of the first 8 MiB of raw `/dev/mmcblk0`
    equals the image file's;
  - `fsck.fat -n` is clean.

  Boot 2: sdinit loop-mounts the card's `/linux/rootfs.img` as `/`. A
  file written there is synced, and musltest passes.
- Boot 1 takes 4.0 G emulated instructions with the native driver and
  6.1 G over SPI. The emulator doesn't model bus speed, so the board
  numbers are what count.

Fault injection (klausscc 293be13 `--sd-fault`, transient faults): both
SD modes then boot once per fault on a fresh card. Each boot writes a
2 MiB file through vfat and reads it back after `drop_caches`, then
checks:
- that the fault was injected;
- the file's SHA-256;
- `fsck.fat`;
- that a counter shows the error path was taken.

Both modes pass every case:

| Fault | SPI driver | Native driver and mmc core |
|---|---|---|
| `wcrc@1000`: a block mid-CMD25 rejected | the multi-block write is retried (`multi_retries` 1) | e.g. `CMD25 …: data error -84 … after 929 of 2048 blocks`; the core asks ACMD22 for the count, and the rest is requeued |
| `wbusy@1000`: write busy never ends | 750 ms busy timeout, then a retry | `data error -110` (BUSY_TIMEOUT), CMD12, then ACMD22 and requeue |
| `wbusy@1`: busy on a single-block write (vfat's dirty flag) | retried (`retries` 1); before the fix this lost the write (`I/O error … lost sync page write`) | `CMD24 …: data error -110 … after 0 of 1 blocks`; the core recovers |
| `rerr@3000`: a bad block mid-CMD18 | the multi-block read is retried | `CMD18 …: data error -84 … after 15 of 256 blocks`; the core retries |
| `cmdto:18@8`: no response to CMD18 | retried | command error -110; the core retries (`native_cmd_errors` 1) |
| `cmdto:13@5`: no response to CMD13 (native only) | — | the core's status poll retries |

What Linux logs: the mmc core says nothing when its recovery works (it
prints only `recovery failed!`).
- The native driver adds a rate-limited `data error` line, and counts
  errors in `native_cmd_errors`, `native_data_errors` and
  `native_timeouts`.
- The SPI driver logs only when a request falls back to one command per
  sector, or fails. Its retries show in `multi_retries` and `retries`.
- In none of these cases did the watchdog fire, or a request fall back
  or fail.

An independent review of the driver against the plan found:
- ACMD22's 4-byte block (refused at first; supported since the
  controller gained 4-byte blocks);
- commands that could start while the engine was busy (now refused);
- a `jiffies` race in the power-up wait;
- a missing `MMC_BLOCK` dependency.

All four are fixed.

Board check, on a native bitstream:
- dmesg: `klausscpu-sdnative ...: native SD controller v1, 8-block FIFO,
  4-bit, IRQ N`, `mmc0: new SDHC card at address ...`, then
  `mmcblk0: mmc0:... p1`.
- `cat /sys/class/mmc_host/mmc0/mmc0:*/type` (SD) and
  `cat /sys/kernel/debug/mmc0/ios`, if debugfs is mounted: the clock and
  the 4-bit bus.
- The SD speed benchmark above. It reads `/dev/mmcblk0` and writes only
  `/linux/bench`; the `klausscpu_sd` switches apply to SPI only.
- Compare with SPI on the same bitstream: rebuild with
  `klausscpu_sd.native=0` in `CONFIG_CMDLINE`.

### VGA frame buffer and DOOM

`arch/klausscpu/kernel/klausscpu_fb.c` (`CONFIG_KLAUSSCPU_FB`, on with
`CONFIG_FB`) drives the VGA port as `/dev/fb0`. The controller is in every
`mmu` bitstream since the vga-output merge (8e9a477), so d9cf6c2 has it.

The hardware (klaussCPU MMIO_MAP.md, VGA_PLAN.md):
- a fixed 640x480 @ 59.5 Hz picture, scanned out of DDR: HEIGHT lines of
  640 pixels, or of 320 shown twice each way, STRIDE bytes apart from
  FB_BASE (32-byte aligned), starting at display line VSTART;
- RGB565 (the display uses the top 4 bits of each channel), or 8-bit
  indices into a 256-entry RGB444 palette;
- FB_BASE and the geometry latch at the start of vblank, so a pan is a
  tear-free flip. The palette changes at once;
- vsync is interrupt source 3;
- the scan-out reads DDR, past the CPU's write-back D-cache. The only
  flush is the whole cache (`CACHE_CTRL` FLUSH, a walk of a few thousand
  cycles).

The driver:
- **Memory.** 1200 KiB of ordinary kernel memory (two 640x480 RGB565
  pages), allocated at boot and mapped into user space by PFN. The
  display has no fixed address, so nothing is reserved.
- **Modes** (`FBIOPUT_VSCREENINFO`): xres 640, or 320 (doubled); 8 or
  16 bpp; any yres up to 480 (240 doubled), centred; `yres_virtual` as far
  as the buffer allows, for page flips with `FBIOPAN_DISPLAY`. The default
  is 640x480 RGB565. 8 bpp is `PSEUDOCOLOR`, and the palette is loaded
  with `FBIOPUTCMAP`.
- **Coherency.**
  - While `/dev/fb0` is open or mapped, the vsync interrupt flushes the
    cache at the start of each vblank, so what a program draws through
    the mapping shows within a frame.
  - `write()`, a pan, `FBIO_WAITFORVSYNC` and the last close or unmap
    also flush.
  - With nobody using it, the interrupt is off and nothing is flushed.
- **No controller** (the emulator, older bitstreams): BORDER doesn't
  read back, and the driver logs `klausscpu-fb: no VGA controller in this
  bitstream`. `klausscpu_fb.force=1` registers `/dev/fb0` anyway,
  without touching the display, to test programs on the emulator.
- `/sys/module/klausscpu_fb/parameters/status` shows the live frame
  counter, raster line, underflow count, vsync interrupts, flushes and
  users.

Programs:
- `fbtest` (`linux/userland/fbtest.c`, in the system image):
  - `check` sets every mode, writes through the mapping, reads it back
    with `read()`, pans, and waits for vsync;
  - `bars [WxHxB]` draws colour bars;
  - `shot` writes the visible page, and the palette, for
    `linux/tools/fb2png.py`;
  - also `info`, `fill`, `cmap` and `vsync [n]`.
- `linux/tools/fbshot.sh [root@IP] [out.png]` takes a screenshot over
  SSH. It writes the image at its own resolution, and `out-screen.png`, the
  640x480 picture as the monitor shows it.
- `doom`: doomgeneric (pinned e257a09, the Zephyr port's commit, with its
  64-bit timer patch) with an fbdev backend,
  `linux/userland/doom/doomgeneric_klausscpu.c`. `linux/userland/doom.sh`
  builds it (static, -O2, 570 KB). `build-rootfs.sh` installs it when it
  has been built.
  - It sets 320x200 at 8 bpp with three pages. Doom renders straight into
    a page that isn't on screen, then flips to it with a pan, and loads
    the palette when it changes.
  - Other frame buffers get converted 16 or 32 bpp frames.
  - On exit, or on Ctrl-C, it restores the mode.
  - The WAD: `-iwad FILE`, else `/mnt/DOOM1.WAD`, the SD card's root.
    None ships in the image.
  - Keys from the terminal (the UART or SSH): arrows, `z` or `,` to fire,
    space to open, Enter/Esc for menus, Tab for the map, 1-7 for weapons.
    A terminal sends no key releases, so a key counts as released when it
    hasn't repeated for 100-180 ms. Without a terminal, Doom plays its
    demos.
  - `DOOM_FPS=1` prints the frame rate every 10 s.

Emulator (no VGA model, `klausscpu_fb.force=1` in `CONFIG_CMDLINE`):
- `fbtest check` passes.
- `doom` runs the attract loop, and `doom -timedemo demo1` finishes (5026
  gametics).
- A mid-demo `fbtest shot`, converted by `fb2png.py`, is a correct Doom
  frame.
- Without `/dev/fb0`, `doom` exits 1 with `no frame buffer`. Without a
  WAD it says so and exits 1.

Board check (d9cf6c2 or later; the kernel's defconfig has `CONFIG_FB`):

```
linux/userland/doom.sh
INITRAMFS_PROFILE=busybox linux/build.sh defconfig vmlinux
linux/rootfs/build-rootfs.sh linux-ws/rootfs.img 96
gzip -1c linux-ws/rootfs.img | ssh root@192.168.68.59 install-rootfs -z -
klausscc -i linux-ws/build/vmlinux -s -m
```

On the board:
1. dmesg shows `fb0: klausscpu-vga 640x480 RGB565, 1200 KiB at ...,
   vsync IRQ`, and the monitor goes black.
2. `fbtest vsync 60` prints about 59.5 Hz, and `grep vga
   /proc/interrupts` shows the count.
3. `fbtest check` prints `fbtest: PASS`.
4. `cat /sys/module/klausscpu_fb/parameters/status` shows the frame count
   rising and `underflows 0`.
5. `fbtest bars` shows colour bars over a grey ramp. `fbtest bars
   320x200x8` shows the same bars doubled, centred, from the palette.
6. From the PC, `linux/tools/fbshot.sh root@192.168.68.59 bars.png`;
   compare it with the monitor.
7. `DOOM_FPS=1 doom` plays the demos; from an SSH terminal, the keys
   play. While it runs, `fbshot.sh` from a second SSH session catches a
   frame.
8. `doom -timedemo demo1` prints `timed 5026 gametics in N realtics (F
   fps)`. Zephyr's VGA build reached 24.7 fps in gameplay.
9. After Doom exits, `fbtest info` is back at 640x480, 16 bpp.

Goal: mainline Linux (`ARCH=klausscpu`) on the stage 3 release bitstream,
klaussCPU `mmu` 52bece8 LEAN:
- `CPU_FEATURES` = 0x0010_100D: exceptions and user mode, a 16-entry TLB
  with 64 KiB pages, LR/SC and the TRNG;
- no MPU, and no crypto blocks other than the TRNG.

It boots on the klausscc emulator first, then on the board, from an
initramfs, to a busybox shell on the UART.

## Facts the port is built on

| | |
|---|---|
| Core | 64-bit registers r0–r15, 32-bit addresses (EA[31:0]), little-endian, in order, 100 MHz. LP64: 64-bit pointers and `long`. |
| ABI (klausscpu-llvm) | Arguments in R0–R3, then the stack. Result in R12 (R11:R12 for 128-bit). Callee-saved R4–R7 and R15 (P, the frame pointer). SP is a separate register (`getsp`/`setsp`). |
| Modes | UM (user) and supervisor. `SP_ALT` is the inactive SP; it's SR `USP` in supervisor mode (MMU_PLAN §3.1). |
| Entry | Interrupts and exceptions alike (§3.3): from user mode, swap to the kernel SP, then push one 64-bit frame. The frame is PC [31:0], flags [38:32], INT_MASK [42:39], DI [43] and PM [44] (§3.2). An exception writes ECAUSE/EADDR, **sets DI** and jumps to `EVEC`. An interrupt clears its own `INT_MASK[n]`, leaves DI alone and jumps to `INT_VECn`. IRET restores everything, including `UM = PM` and the SP swap (§3.4). |
| SRs | STATUS, EVEC, ECAUSE, EADDR, USP, SCRATCH0/1 (the kernel's), TP (user TLS, context-switched), CYCLE (64-bit, user-readable), TLB_HI/LO/INDEX, ASID, TLBVEC (§6.1, §11.3). |
| TLB | 16 entries, fully associative, software refill. 64 KiB pages. 8-bit ASID plus a G bit. `TLBWI`/`TLBR`/`TLBP`/`TLBINV`. TLB_HI is auto-loaded on a miss, and misses go to `TLBVEC` if it's set (§11.3). |
| Address map (TE = 1, §11.2) | useg `0x0000_0000–0x7FFF_FFFF` (TLB). kseg `0x8000_0000–0x87FF_FFFF` (direct, PA = VA − 0x8000_0000, supervisor). `0x8800_0000–0xBFFF_FFFF` faults. kmap `0xC000_0000–0xEFFF_FFFF` (TLB, supervisor). MMIO `0xF000_0000+` (identity, supervisor). |
| Rules (§11.3) | Exception vectors, the refill handler, page tables and kernel stacks must be in kseg, because frame pushes aren't translated. A push outside kseg with TE = 1 is a double fault. TLB R/W/X are checked in supervisor mode too. |
| Memory | 128 MiB DDR at PA 0, all of it in kseg. D-cache 64 KiB 2-way, I-cache 8 KiB direct-mapped. The I-cache snoops CPU stores by line, but code that arrives by DMA, or is written through one mapping and run through another (kseg vs useg, as `test_tlb` T5 does), needs `ICACHE_INV`. |
| Devices | UART (polled, no RX interrupt), interval timer and 64-bit ms clock, interrupt controller (4 sources: timer, blitter, Ethernet, VGA; per-source vectors), LiteEth, SD card, QSPI flash, TRNG. |

## Workspace

- `linux-ws/` (gitignored) holds the upstream checkout, `linux-ws/linux`, a
  shallow clone of stable **v7.3.3**, and the build tree `linux-ws/build`
  (`O=`). Both are recreated by `linux/fetch.sh`.
- `linux/` (tracked) holds the port:
  - `linux/arch/klausscpu/` is the architecture. `fetch.sh` symlinks it into
    the checkout.
  - `linux/patches/NNNN-*.patch` are changes to generic code, applied in order.
  - `linux/tools/prebuilt-parser.py` stands in for bison/flex, which aren't
    installed. It emits kconfig's parser and lexer from the generated files
    in `/usr/src/linux-headers-*/scripts/kconfig`, with 7.3.3's action-code
    differences applied (the grammar is the same).
  - `linux/build.sh` is the `make` wrapper (`ARCH=klausscpu LLVM=<bin>/`,
    `HOSTCC=gcc`, `O=`).
  - `linux/toolchain-tests/` is the compiler, assembler and linker survey.

## Design

Model: **OpenRISC** for overall shape. It's a small arch with a software-
refilled TLB and leans on asm-generic. **MIPS64** is the model for a kernel
in a 32-bit direct-mapped segment (CKSEG0), the refill handler and the
`pgd_current` approach. **LoongArch** shows a 64-bit software-TLB port with
direct-mapped windows. RISC-V shows the generic syscall table and
`GENERIC_ENTRY`.

### Memory layout

- `CONFIG_64BIT`, with 32-bit hardware addresses. Kernel pointers are
  zero-extended kseg/kmap addresses.
  - `PAGE_OFFSET` = `0x8000_0000` and `PHYS_OFFSET` = 0, so `__pa(x)` = x − 0x8000_0000.
  - All 128 MiB is lowmem: no HIGHMEM, `FLATMEM`, no `SPARSEMEM_VMEMMAP`.
- `TASK_SIZE` = `0x8000_0000` (useg). `access_ok()` rejects anything at or
  above it, including pointers with bits [63:32] set, which the hardware
  would otherwise truncate.
- kmap `0xC000_0000–0xEFFF_FFFF` holds vmalloc, modules and fixmap/kmap
  (TLB-mapped, global entries).
- MMIO is identity-mapped at `0xF000_0000+` with no TLB entry needed, so
  `ioremap()` of an MMIO range can return the address itself.
- `THREAD_SIZE` = 16 KiB from the slab, in kseg. No `VMAP_STACK`, since
  kernel stacks must be in kseg.

### Pages and page tables

- `PAGE_SIZE` = 64 KiB (`HAVE_PAGE_SIZE_64KB`), the only TLB page size.
- PTEs are 8 bytes. A PTE table is 1024 of them (8 KiB), mapping 64 MiB.
- **Two levels**: pgd → pte (`asm-generic/pgtable-nopmd.h`).
  `PGDIR_SHIFT` = 26, so the pgd has 64 entries (512 bytes, kmalloc)
  covering 4 GiB.
  - 32 entries are user space and 12 are kmap.
  - `pgd_alloc` copies the kernel (kmap) entries from `swapper_pg_dir`
    (only for show: the refill handler walks `swapper_pg_dir` for kmap).
- **PTE tables are fragments**: eight 8 KiB tables share a 64 KiB page,
  handed out per mm (`mm/pgalloc.c`, after powerpc's
  `pgtable-frag.c`), so `pgtable_t` is the table's address. The page is
  not allocated zeroed; each table is zeroed as it is handed out.
  - Why: with whole-page tables (8192 entries, 512 MiB each, the first
    version) every new process zeroed two or three 64 KiB pages, about
    1.5 ms each at the DDR's write speed. fork+exit fell from 19.3 to
    14.0 ms, fork+execve from 35.0 to 26.2 ms, and all page tables on a
    running system take about 0.7 MiB.
  - Freed tables go back to their page at once, not after the
    mmu_gather's flush. `free_pte_range` clears the pgd entry first, the
    only walker is this CPU's refill handler (no SMP), and the TLB caches
    no table pointers. SMP, THP or RCU table freeing would need the
    deferred path (and `pte_free_defer`).
- PTE low 32 bits = `TLB_LO` format: PFN [26:16], X [3], W [2], R [1], V [0].
  `MTSR tlb_lo` keeps only those bits, so the refill handler writes the PTE
  unmasked. Software bits are in [63:32]: PRESENT, DIRTY, YOUNG, SPECIAL,
  PROTNONE, and the swap encoding.
- Hardware W is set only when the PTE is both writable and DIRTY (the MIPS
  scheme). The first store faults, `handle_mm_fault` marks the page dirty,
  and `update_mmu_cache` rewrites the TLB entry.
- YOUNG: at first every present PTE counts as young; MIPS-style V-bit
  ageing can come later.

### TLB refill and faults

- **`TLBVEC` refill handler** (kseg, assembly):
  - A miss is always taken on a kseg kernel stack: from user mode the entry
    has already switched to it, and in supervisor mode SP is a kernel stack.
    So the handler may push.
  - It picks the pgd by VA: `swapper_pg_dir` for kmap (≥ 0xC000_0000),
    otherwise the current mm's, which `switch_mm` (and `head.S`) keep in
    `SCRATCH1`, so finding it needs no memory load.
  - pte = pgd[VA >> 26] → [(VA >> 16) & 1023]. If PRESENT: `MTSR tlb_lo`,
    then `TLBWI` at a round-robin index (no wired entries), then `IRET`.
    The index is a counter masked with 31: `TLB_INDEX` ignores the bits
    above log2 N, so that serves every TLB size. The counter is never
    masked in memory, so it also counts refills (`/proc/klausscpu_perf`
    `tlb_refills`).
  - Cost on the board: about 120 cycles per miss (1.20 us per access in
    `sysloop tlb`, against 1.39 us before the tuning). Most of it is the
    hardware's: the exception entry, `TLBWI` serializing and discarding the
    fetch window, NLB and BTIC (about 35 cycles of fetch bubbles), and
    `IRET`. Real programs rarely miss: CoreMark takes 32 refills in 1.8 s,
    a 200 000-element Lua table 514 in 2 s, `ls -lR /usr` 37.
  - Otherwise it branches to the general exception path, which becomes
    `do_page_fault`.
  - TLB_HI already holds {VPN, ASID}; G is set for kmap.
- **ASIDs** (8-bit) use a MIPS/arm64-style generation allocator, with a
  `TLBINV` on rollover. The first version just flushes on every
  `switch_mm`. `flush_tlb_page` uses `TLBP` plus an invalidating `TLBWI`.
- **Faults.** TLB_MISS_* with no PTE, and ACCESS_* (a permission or
  W-not-dirty fault), go to `do_page_fault` → `handle_mm_fault`. A kernel
  fault on a user address goes through the exception table (uaccess fixups).

### Exceptions, interrupts and system calls

- **One kseg entry stub** for EVEC and every INT_VEC. It saves r0–r15 and
  USP, the hardware frame, ECAUSE/EADDR, and `orig_r0`/`syscallno` in a
  `struct pt_regs` on the kernel stack. `GENERIC_ENTRY` handles the rest:
  `irqentry_enter/exit`, `syscall_enter_from_user_mode`, signals on return.
- **Interrupt entry.** The stub does `DI` first, because hardware entry
  doesn't. It records which source was taken, so each `INT_VECn` has its
  own short prologue. The handler unmasks the source when done, since
  entry auto-masked it.
- **System calls** use the asm-generic syscall table (`unistd.h`, as
  RISC-V/LoongArch/OpenRISC do). After saving the registers,
  `klausscpu_exc_vector` sends a SYSCALL from user mode straight to
  `klausscpu_do_syscall`; everything else goes through
  `klausscpu_do_exception`'s switch.
  - **ABI:** `SYSCALL` with the number in **r12**, arguments in **r0–r5**,
    result in **r12**.
  - The frame PC already points past `SYSCALL`, so restarting rewinds by 4.
  - `orig_r0` and `syscallno` are kept for restart and ptrace.
- **`current`** lives in `SCRATCH0` (`mfsr`, one instruction), so no
  `-ffixed` register is needed (klausscpu-llvm doesn't support that).
  `SCRATCH1` holds the current pgd for the refill handler. With no MPU,
  the entry stub doesn't need scratch registers for a guard-safe path.
- **Context switch.** `__switch_to` saves and restores R4–R7, R15, SP and
  the return address in `thread_struct`, plus `TP` (user TLS) and
  `SCRATCH0` (`current`). USP lives in each thread's `pt_regs`.
- **Signals.** `rt_sigframe` on the user stack, with `rt_sigreturn` through
  a trampoline in a vDSO page; at first in a fixed "sigpage" mapped into
  every process (no executable stack).
- **uaccess.** The kernel touches user memory directly through useg (TLB
  R/W/X apply to supervisor too), with an `__ex_table` fixup on each
  accessing instruction. Faults inside them are restartable and precise
  (§4.1). The copies (`lib/uaccess.S`) move doublewords when both sides
  share their alignment; a fault inside a doubleword group redoes that
  group a byte at a time, so the count of bytes not copied is exact.
- **memset, memcpy, memmove** (`lib/string.c`) go a doubleword at a time,
  shifting a misaligned source into place. lib/string.c's are a byte at
  a time, and `clear_page`/`copy_page` (64 KiB) use these: switching cut
  a page fault from 12.5 to 5.4 ms and fork+exit from 42.6 to 19.4 ms.

### Misaligned accesses (user mode)

The CPU raises MISALIGNED_LOAD/STORE (cause 5/6, EADDR = the effective
address, frame PC = the instruction, nothing done) for a 16-bit access at
an odd address and a 32-bit one not 4-aligned, except the unaligned-tolerant
`MEMGET32` (arch §8.3). With `STATUS.MAL64` it does the same for every
64-bit load/store not 8-aligned (A=0 and A=1; klaussCPU HW_PERF_PLAN §4)
instead of silently using the aligned-down doubleword. `trap_init` sets
MAL64 when `CPU_FEATURES[23]` says it exists (boot log "misaligned 64-bit
accesses trap (STATUS.MAL64)"). Exception entry and IRET leave STATUS[10]
alone, and nothing else writes STATUS after boot.

`arch/klausscpu/kernel/unaligned.c` emulates these for **user mode**, so
code written for x86/ARM (stores through misaligned pointers) works,
slowly:

- **What.** It reads the instruction with `get_user` and decodes every
  class 6/7 form: 16/32/64-bit, signed and unsigned loads, stores, in every
  mode: `[rs1]`, the short `rs1 + simm8 << SIZE`, `rs1 + imm32`, `[imm32]`
  and `rs1 + rs2`. The EA it computes must equal EADDR. It does the access
  a byte at a time with `get_user`/`put_user`, writes rd sign- or
  zero-extended, and steps the PC past the instruction (1 or 2 words).
  There are no SP-relative loads or stores; the stack operations never
  raise MISALIGNED.
- **Not emulated (SIGBUS, as before):** LR/SC, anything else it can't
  decode, a misaligned fetch, a 64-bit access when MAL64 is off, and every
  kernel-mode misaligned access (exception fixup or panic, as before).
  With MAL64 on, a kernel `get_user`/`put_user` of 8 bytes at a misaligned
  user address now fails with -EFAULT instead of using the aligned-down
  doubleword.
- **Faults.** A fault on the user data during the emulated access is
  SIGSEGV with `si_addr` = the faulting byte (SEGV_MAPERR / SEGV_ACCERR).
  A store that straddles into an unwritable page may have written its
  first bytes by then.
- **Log.** A rate-limited `comm[pid]: emulated misaligned 32-bit store at
  pc 0002380c eaddr 0004d085`.
- **Counter.** `misaligned_emulated N` in `/proc/klausscpu_perf`, since the
  last clear like `tlb_refills` (so `perfstat` shows it per command). It
  also counts as a `PERF_COUNT_SW_ALIGNMENT_FAULTS` event.
- **Opt-out.** `prctl(PR_SET_UNALIGN, PR_UNALIGN_SIGBUS)` gets SIGBUS
  instead; `PR_UNALIGN_NOPRINT` keeps the emulation without the log line.
  `PR_GET_UNALIGN` reads it. Inherited across fork, as on other arches.
- **Cost** (emulator, `/proc/klausscpu_perf` deltas over 2000 accesses,
  less the same aligned): about 255 instructions / 500 cycles for a 16-bit
  load, 280 / 560 for a 32-bit store, 340 / 680 for a 64-bit load, so about
  5–7 µs each at 100 MHz, against one cycle for an aligned access.
- **Test.** `linux/userland/unaligntest.c` (in minish's initramfs, run by
  `tools/validate/linux.sh shell`) runs every form, as raw instruction
  words, at offsets 0–7 and checks rd's 64 bits or the surrounding bytes,
  plus C stores through a misaligned `uint32_t *`, the counter, SIGSEGV
  inside an emulated access, SIGBUS for LR/SC and with
  `PR_UNALIGN_SIGBUS`, and prints the cost (without `-q`).

### Time, interrupts, console

- **clocksource and `sched_clock`:** `CYCLE` (100 MHz, 64-bit,
  user-readable, so a vDSO `clock_gettime` is possible later).
- **clockevent:** the interval timer (`TIMER_PER`, periodic, source 0). Its
  frequency comes from Kconfig or a built-in constant.
- **irqchip:** a linear domain with 4 hwirqs over `INT_MASK`/`INT_PEND`
  (`GENERIC_IRQ_MULTI_HANDLER`).
- **Console:** earlycon/bootconsole on the polled UART, then a tty driver
  that polls RX from an hrtimer, since there's no RX interrupt. This works
  with `--uart-in` scripted input on the emulator.
- **No device tree at first:** memory is `memblock_add(0, 128 MiB)` and
  devices are platform devices registered in arch code. DT (built-in DTB)
  can come later if drivers need it; LiteEth in mainline uses DT.

### Atomics, SMP, caches

- `!SMP`. At first, atomics are the asm-generic UP versions, which disable
  interrupts. Then `atomic*`/`cmpxchg` move to LR/SC
  (`lr64`/`sc64`, `lr32`/`sc32`).
- Futexes use LR/SC on user addresses, with exception-table fixups.
- **Caches:**
  - DMA is coherent.
  - `flush_icache_range` (module load, `ptrace` pokes, signal trampolines,
    `exec` through the page cache) does an `ICACHE_INV`.
  - The D-cache is PIPT, so 64 KiB pages leave no alias problems (§11.1).

### Boot

- **Loading.** klausscc loads the `vmlinux` ELF by LMA. The kernel is
  linked at kseg VMAs (`0x8010_0000`), with `AT()` LMA = VMA − 0x8000_0000.
  The initramfs is built in (`INITRAMFS_SOURCE`). The board load path will
  need checking for a multi-MiB image: UART upload speed, or the netboot
  loader.
- **`head.S`** starts physical, with TE = 0:
  1. Wire one global identity TLB entry for its own 64 KiB page (§11.2:
     the next fetch after TE goes on is translated).
  2. Point `EVEC`/`TLBVEC` at kseg.
  3. Set TE, then jump to the kseg alias.
  4. Drop the wired entry.
  5. Clear BSS, set the init stack and `SCRATCH0` = `&init_task`, then
     call `start_kernel`.
- Probe `CPU_FEATURES` and refuse to boot without bits 0, 2 and 3.
- The command line is built in (`CMDLINE`).

### User space

- A **musl** port (`arch/klausscpu`):
  - `syscall_arch.h` uses register variables r0–r5 and r12, plus
    `syscall`.
  - `atomic_arch.h` uses LR/SC; `__set_thread_area` writes TP.
  - Also `crt_arch.h`, `setjmp`, `clone`, `syscall_cp`, `sigsetjmp`, the
    signal context, `reloc.h`, and the `bits/` headers.
  - Static linking first.
- **Compiler.** The `klausscpu-*-linux-*` triple compiles but doesn't
  define `__linux__`/`__unix__`, and the driver has no Linux toolchain
  (sysroot, crt files, `-static` link). That's a klausscpu-llvm change
  needed before musl and busybox.
- **busybox**, static, with a minimal config: sh, coreutils, mount, init.

## Toolchain status

See `linux/toolchain-tests/RESULTS.md` (`run.sh` regenerates it). As of
2026-11-09 the kernel-relevant surface mostly passes:
- passes: asm goto with and without outputs; `%c`/`%n`; `"i"(&sym)`;
  `X`/`m`; naked; the attributes the kernel uses; the builtins; jump
  tables; computed goto; macros and `.altmacro`; push/popsection; kernel
  linker-script features; `ld -r`; thin archives; and the binutils
  equivalents.
- Gaps:
  1. `.word`/`.hword` are unknown directives. Generic and ported `.S`
     code use them; `.long`/`.short` work.
  2. `-fpatchable-function-entry` is unsupported, so no ftrace for now.
  3. `-ffixed-<reg>` is unsupported; `current` lives in SCRATCH0 instead.
  4. `__thread` (TLS) is unsupported. The kernel doesn't need it; user
     space (musl) does, with TP-relative access.
  5. The Linux triple doesn't define `__linux__` and has no Linux driver
     toolchain (user space only).

## Findings while porting

- **ECAUSE numbering:** ILLEGAL 1, PRIVILEGED 2, TRAP 3, SYSCALL 4,
  MISALIGNED_LOAD/STORE 5/6, ACCESS_LOAD/STORE/FETCH 7/8/9,
  MISALIGNED_FETCH 10, TLB_MISS 11–13. `asm/klausscpu.h` uses these.
- **`bextr` only reaches bits below 32.** The compiler never uses it for
  higher bits, so the entry code tests frame[44] PM with `shrv`/`andi`.
- **`setr` sign-extends a 32-bit immediate; `setru` zero-extends.**
  Kernel addresses (0x8000_0000+) must use `setru`, as the compiler does
  for symbols.
- **klausscc loads by VMA, relative to the first segment**, at PA 0x20,
  and ignores `p_paddr`. So the kernel links at kseg `0x8000_0020`.
- **User binaries are ELF32**; `ELF_CLASS` = ELFCLASS32 with an LP64 ABI.
  `EM_KLAUSSCPU` = 0x4B43.
- **The fused branch conditions** (`fbr`/`fbri`) are EQ 0, LT 1, LE 2,
  ULT 3, ULE 4, and +8 inverts them (NE 8, GE 9, GT 10, UGE 11, UGT 12).
- **ELF32 files with an LP64 ABI:** the user stack's argc/argv/envp/auxv
  must be longs. Patch 0002 lets the arch set `elf_addr_t` (ARCH_ELF_ADDR_T
  = `unsigned long`); with 32-bit words, musl read argv[0] as NULL.
- **EI takes effect at WB, about 3 cycles later, on the stage 3 bitstream**
  (98fe470). An `ei; di` window never takes a pending interrupt, so the
  idle loop is `ei; wait`.
- **`fbr`/`fbri` can't branch to a global symbol** (no relocation for
  them), so asm uses a local label.
- **busybox's standalone shell runs applets through `/proc/self/exe`**, so
  rcS mounts `/proc` with `/bin/busybox mount` first.
- **`__clone` in musl is variadic**, so with this ABI its stack arguments
  start after the 32-byte home area (+40).
- **`WARN()` in `__exit` code puts `__bug_table` entries in
  `.exit.text`**, so the linker script keeps `.exit.text` and `.exit.data`.
- **klausscpu-llvm's clang 23 snapshot can't build with
  WARN_CONTEXT_ANALYSIS**: it rejects capability attributes on
  function-pointer parameters (blkdev.h). The option is off.
- **`INT_MASK` stays 0xF**, and a source is enabled by setting its
  `INT_VECn` (as in the Zephyr port). That way IRET never restores a
  stale mask from an old frame.

## Milestones

0. **Groundwork.** *(done)*
   - Workspace, patches and kconfig without bison/flex.
   - `make ARCH=klausscpu defconfig` succeeds.
   - Arch skeleton; record how far the build gets.
1. **Banner.** *(done)*
   - `head.S`, `setup_arch` (memblock, `paging_init`) and earlycon on the
     emulator.
   - Checkpoint: `Linux version 7.3.3 ... klausscpu` printed by the
     klausscc emulator.
2. **`start_kernel` completes.** *(done)*
   - Traps, IRQs, timer, scheduler, idle, slab, VFS and the initramfs
     unpacked.
   - Checkpoint: `Kernel panic - not syncing: No working init found` (or
     `Run /init`), with timer ticks advancing jiffies.
3. **First user process.** *(done on the emulator)*
   - User mode, SYSCALL, TLB refill, page faults, ELF exec.
   - A static libc-less `/init` in the initramfs (`write`, `getpid`,
     `fork`, `wait4`, `exit`) prints and loops.
   - Checkpoint: its output, and `fork` working.
4. **busybox.** *(done: musl, busybox init and ash, Dropbear)*
   - musl and the clang Linux toolchain.
   - Checkpoint: a busybox shell on the emulator, scripted with `--uart-in`.
5. **Board.** *(busybox, networking, SD card on d9cf6c2 done; QSPI host key and SD root file system need board checks; SD speed needs measuring)*
   - Same image on 52bece8; tune load speed and timer frequency.
   - Checkpoint: an interactive shell over the UART.
6. **Later.**
   - ASIDs and LR/SC atomics if milestones 2–4 didn't need them.
   - vDSO, LiteEth and networking, SD card, ftrace (once the compiler has
     patchable entries), modules.

## Risks

- **Emulator ≠ board** (no cache or cycle model). xv6 milestone 3 finds
  the first of these.
- **Kernel size versus load time.** `vmlinux` plus initramfs will be
  several MiB; UART upload may need the netboot path.
- **16 TLB entries with 64 KiB pages:** 1 MiB reach. The kernel uses kseg
  (no TLB) for nearly everything, so only user space and vmalloc compete.
  Watch the miss rate.
- **Compiler maturity.** The kernel is far larger than anything compiled so
  far. Expect codegen bugs; each gets a reduced test and a klausscpu-llvm
  fix, coordinated with the session that owns it.
