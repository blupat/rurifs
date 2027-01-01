# rurifs

English | [日本語](README.ja.md)

<p align="center">
  <img src="assets/ruri/rurifs_title.png" alt="rurifs - Keeping the art of disc writing alive." width="640">
</p>

rurifs mounts Blu-ray discs on Linux so that you can read and write them like ordinary disks.
Commands such as `cp` and `rsync` work as they are.
It uses FUSE, so you do not need root privileges to mount a disc.

| Disc | Read | Write |
|------|------|-------|
| BD-ROM | Yes | - |
| BD-R | Yes | Yes (deleting files does not free space) |
| BD-RE | Yes | Yes |

## Quick start

1. Install the required packages and join the `cdrom` group (log out and back in afterwards).

       sudo apt-get update
       sudo apt-get install -y git cmake ninja-build libfuse3-dev fuse3 wget
       wget https://apt.llvm.org/llvm.sh
       chmod +x llvm.sh
       sudo ./llvm.sh 20
       sudo usermod -aG cdrom $USER

2. Build and install rurifs as described in "Build and install".

3. Format a new BD-R or BD-RE once before you use it.
   Skip this step for discs that are already in use.

       rurifs-format /dev/sr0

4. Mount the disc.

       mkdir -p ~/bd
       rurifs /dev/sr0 ~/bd

   The command waits until the disc is readable (up to 90 seconds) and returns when the disc is mounted.
   If the disc cannot be mounted, the reason is shown.
   If your desktop environment has already mounted the disc, see "Turn off automounting".

5. Read and write files.

       ls ~/bd
       cp -a ~/Pictures ~/bd/

6. Unmount the disc when you are done.

       rurifs-umount ~/bd

   The command returns after everything has been recorded on the disc.
   Do not disconnect the drive or turn off the PC until it returns.
   If the disc cannot be unmounted, or if recording fails, the reason is shown.

Run `rurifs --help` to see all options.

## Requirements

| Item | Requirement |
|------|-------------|
| OS | Linux. Tested on Ubuntu 24.04 LTS (x86_64) |
| Drive | A Blu-ray drive, used through a block device node such as `/dev/sr0`. To write, the drive must be able to record BD-R / BD-RE |
| Permissions | Membership in the group that owns the drive's device node (`cdrom` on Ubuntu) |
| Packages needed to run | `fuse3` |
| Packages needed to build | `git`, `cmake` (3.24 or later), `ninja-build`, Clang 20 or later (such as `clang-20`), `libfuse3-dev` |
| Disc format | UDF 2.50 / 2.60, recorded with a Metadata Partition |

Discs in any other format (such as UDF without a Metadata Partition, or formats other than UDF)
cannot be mounted, and the reason is shown.

To join the `cdrom` group, run the following command, then log out and back in.

    sudo usermod -aG cdrom $USER

Clang 20 or later (such as `clang-20`) is available from the LLVM apt repository (https://apt.llvm.org/).

## Build and install

    git clone https://github.com/blupat/rurifs.git
    cd rurifs
    CXX=clang++-20 cmake --preset release
    cmake --build --preset release
    sudo cmake --install build-release

The first time you run `cmake --preset release`, choose the Clang to use with `CXX`. Any version from 20 on
works, for example `clang++-21`. Later runs keep using the first choice, so you can omit it.
To change to another version, delete `build-release/` and choose again.
If Clang 20 or later is not found, `cmake --preset release` shows the reason and fails.

`cmake --install` puts `rurifs`, `rurifs-format`, and `rurifs-umount` in `/usr/local/bin/`.
Writing there requires `sudo`. To install under your home directory instead, you do not need `sudo`.

    cmake --install build-release --prefix "$HOME/.local"

This installs to `$HOME/.local/bin`. If `$HOME/.local/bin` did not exist before, log out and back in
so that you can run `rurifs` by name.

## Uninstall

Run the following command with the build directory you installed from. It requires `sudo` if you installed to `/usr/local`.

    sudo cmake --build build-release --target uninstall

If you installed with `--prefix`, run the same command without `sudo`.

Uninstalling removes the files listed in the record that `cmake --install` left in the build directory
(`build-release/install_manifest.txt`). If you have deleted the build directory, build again in the same way,
install to the same location, and then uninstall.

## Writing to a disc

### Formatting

Format a new disc with `rurifs-format`.
It may finish in about a minute, but it can take tens of minutes depending on the drive and the disc.
To prevent accidental erasure, a disc that is not blank is refused unless you add `--force`.

| Disc | With `--force` |
|------|----------------|
| BD-RE | **Discards everything on the disc** and formats it again |
| BD-R that has only been physically formatted | Creates the file system |
| Recorded BD-R | Cannot be formatted again |

### Read-write and read-only mounts

rurifs mounts a disc read-write if it can record on it, and read-only if it cannot.
To avoid writing to a disc, add `-o ro`.

### When data is recorded

What you write is first kept in memory and recorded on the disc later in batches.
**Even if `close(2)` or `fsync(2)` succeeds, the data may not have been recorded on the disc yet.**
Everything has been recorded on the disc when `rurifs-umount` returns successfully.
You can also unmount with `fusermount3 -u`, but it returns without waiting for the recording to finish.

- Recording also starts about 5 minutes after a write, even before you unmount. You can change the interval with `-o flush_interval=<seconds>`
- If recording fails, an ERROR is left in the system log. You can check it with `journalctl -t rurifs`

File contents are recorded without the drive's verification after writing.
To verify while recording, add `-o verify_data`. Recording then takes longer.

## Capacity consumption on BD-R

A location on a BD-R cannot be used again once it has been recorded. The following operations therefore
do not give space back, and some of them use more.

- When you rewrite a file, the space used by the old contents is not freed
- Deleting a file, shortening it, or punching a hole with `fallocate(2)` does not free space
- Data is recorded in units of 64 KiB, and any unused part of a unit cannot be used later
- When a fragmented file is rewritten to bring its parts together, the original space is not freed

BD-R also differs from BD-RE in the following ways.

- `fallocate(2)` only checks the free space at that moment and does not reserve any. Even if it succeeds, a later write can run out of space
- Writing into a hole created by extending a file uses new space

**The contents of deleted files, and the previous contents of files you have changed, remain on the disc.** They can be read by examining the disc directly,
so physically destroy a BD-R that holds confidential data before you dispose of it.

## Journal for abnormal termination

If the PC loses power or rurifs stops abnormally before you unmount, anything not yet recorded on the disc is lost from memory.
To prepare for this, rurifs also writes your changes to the PC's storage (the journal) and restores them the next time you mount the same disc.
`fsync(2)` waits until this journal has been written.

| Option | Meaning | Default |
|--------|---------|---------|
| `-o journal_dir=<path>` | Where the journal is kept | `$XDG_STATE_HOME/rurifs`, or `~/.local/state/rurifs` if it is not set |
| `-o journal_limit=<size>` | Limit on the total size of that directory | 2G |
| `-o recovery=partial` | When changes cannot be restored and the mount fails, restores only what can be restored and mounts the disc | Off |

- **The journal contains file contents without encryption.** Only the user who mounted the disc and root can read it. It is deleted when you unmount normally
- After an abnormal termination, mount the disc with rurifs on the same PC before you write to it on another PC or OS.
  If the disc has been changed elsewhere, rurifs refuses to mount it instead of applying the journal. However, some changes cannot be detected, such as rewriting an area in use in place. In that case, the journal may overwrite what was written elsewhere
- A bit-for-bit copy of a disc cannot be told apart from the original

## Turn off automounting

Desktop environments such as GNOME mount a disc automatically when you insert it.
If the desktop environment mounts the disc first, rurifs fails to mount it with the following message.

    rurifs: device_busy: cannot open device: /dev/sr0
    rurifs: the device is held by another process; try 'findmnt' or 'lsof' on the device, or check for an automount unit

On GNOME, you can turn off automounting with the following command.

    gsettings set org.gnome.desktop.media-handling automount false

If the disc is already mounted, find the mount point with `findmnt /dev/sr0`, unmount it,
and then mount it with rurifs.

## Giving other users access

By default, only the user who mounted the disc can use its files. To let other users use them too,
add `-o allow_other`.

    rurifs -o allow_other /dev/sr0 ~/bd

For users other than root to use this option, `/etc/fuse.conf` must contain the following line.

    user_allow_other

With `-o allow_other`, the owner and permissions of each file decide who can use it.
rurifs shows the owner and permissions recorded on the disc, and the kernel decides whether access is allowed.
To set the owner yourself instead of using the recorded values, use `-o uid=` / `-o gid=`.
To restrict permissions, use `-o umask=` / `-o fmask=` / `-o dmask=`.
The setuid, setgid, and sticky bits on the disc are always dropped.

## Sharing over NFS or Samba

You can share a mounted disc over NFS or Samba. In both cases, mount it with `-o allow_other`.

**For access from Windows, we recommend Samba.** The NFS client in Japanese Windows has the following limitations.

- Japanese names are garbled, and you cannot create files with Japanese names or rename files to them. You cannot create a new folder in Explorer either
- With the default settings, you cannot copy files larger than 256 MiB (the default of `dirty_limit`). You can copy them if you add `-o mtype=hard` to `mount`

Example Samba configuration (`/etc/samba/smb.conf`):

    [bd]
       path = /srv/bd
       read only = no
       valid users = <user name>
       vfs objects = acl_xattr
       ea support = yes
       store dos attributes = yes

Example NFS configuration (`/etc/exports`). `fsid=` is required.

    /srv/bd <client address>(rw,sync,no_subtree_check,fsid=1)

## Reading discs with other operating systems and drivers

Discs written with rurifs can also be read by the Linux kernel's UDF driver (`mount -t udf`) and by Windows.
The following features are not available there, but file contents can be read normally.

| Reader | Not available |
|--------|---------------|
| Linux kernel's UDF driver | Extended attributes (xattr), POSIX ACLs |
| Windows | Symbolic links (they appear as files but cannot be opened) |

## Known limitations

### Commands sent to the drive by other processes cannot be blocked

While a disc is mounted, rurifs keeps the drive's device node open exclusively.
This prevents other processes from mounting the same drive.
However, it cannot stop a process that has permission to open the device node from sending commands
directly to the drive (`ioctl(SG_IO)`). This does not require root privileges; membership in the drive's
group (such as `cdrom`) is enough.

If you do not want other users to touch the drive, restrict the owner and permissions of the device node
to the user who needs it.

### Copy protection

rurifs does not handle copy protection (such as AACS or BD+).
It returns the bytes recorded on the disc as they are, and decryption is up to the application.

## About this software

I think the culture of recording on optical discs, and on Blu-ray in particular, will eventually fade away.
That makes me a little sad, and I would like it to last even a little longer. So I made rurifs, drawing on
my own experience and with the help of AI (Claude).

By publishing the source code together with detailed design documents, I hope that the technology of
recording on optical discs will live on for as long as it can.

(January 1, 2027)

## Disclaimer

rurifs is provided "AS IS", without warranty of any kind, express or implied.
The author accepts no liability for any damage arising from the use of rurifs, including damage to or loss of
discs, drives, or data.
Always make a backup before you handle important data.

## Trademarks

rurifs is an independent project and is not affiliated with or endorsed by the Blu-ray Disc Association.
Blu-ray and Blu-ray Disc are trademarks of the Blu-ray Disc Association.

## License

MIT License. See [LICENSE](LICENSE) for the full text.
