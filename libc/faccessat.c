/* Copyright (C) 2026 kqueue-kid

This program is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation; either version 3, or (at your option) any
later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; see the file COPYING. If not, see
<http://www.gnu.org/licenses/>.  */

/*
 * faccessat(2) and eaccess(2) with a fallback for kernels that do not have
 * them.
 *
 * Measured on the console (firmware 12.70): faccessat
 * (489, flag 0 and AT_EACCESS) and eaccess (376) answer ENOSYS in every
 * case tried (absolute paths, existing and missing, each of F/R/W/X),
 * although both are in FreeBSD 9.0's table. Sony's access()
 * works and checks the real ids, as FreeBSD's does. Programs started by the
 * loader run with real user 1 and effective user 0, so access() is not a
 * stand-in for the effective-id check (eaccess, AT_EACCESS) that bash's
 * test -r/-w/-x and command lookup ask for.
 *
 * Each function first makes the system call. Only when it answers ENOSYS
 * does it fall back to the check below, which follows FreeBSD 9.0:
 *   sys_faccessat, kern_accessat, vn_access   kern/vfs_syscalls.c
 *   ufs_accessx (read-only volume, immutable) ufs/ufs/ufs_vnops.c
 *   vaccess (owner, first matching group, other, privilege) kern/vfs_subr.c
 *
 * flag 0 (real ids) with AT_FDCWD or an absolute path is Sony's access()
 * itself: the kernel's own check. Everything else is worked out here from
 * fstatat(), the ids, getgroups() and statfs()/fstatfs().
 *
 * Where it can differ from the kernel's own answer:
 *   - ETXTBSY (W_OK on a program that is running) is not detected.
 *   - Access control lists and MAC policies are not consulted.
 *   - User 0 is granted what FreeBSD's privilege check grants it with no
 *     jail or MAC policy; whether Sony's kernel restricts it is not known.
 *   - flag 0 with a descriptor-relative path: the directories on the path
 *     are searched with the effective ids (fstatat), not the real ones.
 *   - W_OK with a descriptor-relative path that crosses into another
 *     mounted volume: whether the volume is read-only cannot be learnt
 *     without the full path, so the answer stays ENOSYS.
 *   - Group membership assumes getgroups() puts the effective group first,
 *     as FreeBSD's does; for the real-id check that entry is replaced by
 *     the real group (kern_accessat does the same with cr_groups[0]).
 */

#include <sys/types.h>
#include <sys/param.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#ifndef SDK_FACCESSAT_HOST_TEST
__attribute__((visibility("hidden")))
int __sdk_sys_faccessat(int, const char *, int, int);
__attribute__((visibility("hidden")))
int __sdk_sys_eaccess(const char *, int);
#endif

/* ufs_accessx: IMMUTABLE | SF_SNAPSHOT (the Mac test has no SF_SNAPSHOT). */
#ifdef SF_SNAPSHOT
#define FA_NOWRITE_FLAGS (UF_IMMUTABLE | SF_IMMUTABLE | SF_SNAPSHOT)
#else
#define FA_NOWRITE_FLAGS (UF_IMMUTABLE | SF_IMMUTABLE)
#endif

/* FreeBSD 9.0's NGROUPS_MAX (1023) plus the effective group. */
#define FA_MAX_GROUPS 1024


/*
 * vaccess() for one identity. Returns 0 or the error number. Owner bits
 * apply to the owner only, group bits to a member only, as in FreeBSD (no
 * falling through to the next class). User 0 gets read and write always,
 * search on a directory always, and execute on anything else when at least
 * one execute bit is set.
 */
static int
fa_vaccess(const struct stat *st, int amode, uid_t uid, int is_member) {
  mode_t m = st->st_mode;
  int granted = 0;

  if(uid == st->st_uid) {
    if(m & S_IXUSR) granted |= X_OK;
    if(m & S_IRUSR) granted |= R_OK;
    if(m & S_IWUSR) granted |= W_OK;
  } else if(is_member) {
    if(m & S_IXGRP) granted |= X_OK;
    if(m & S_IRGRP) granted |= R_OK;
    if(m & S_IWGRP) granted |= W_OK;
  } else {
    if(m & S_IXOTH) granted |= X_OK;
    if(m & S_IROTH) granted |= R_OK;
    if(m & S_IWOTH) granted |= W_OK;
  }
  if((amode & granted) == amode) {
    return 0;
  }

  if(uid == 0) {
    if(S_ISDIR(m) || (m & (S_IXUSR | S_IXGRP | S_IXOTH))) {
      granted |= X_OK;
    }
    granted |= R_OK | W_OK;
    if((amode & granted) == amode) {
      return 0;
    }
  }

  return EACCES;
}


/*
 * Whether the volume holding the object is mounted read-only: 1 or 0, or
 * -1 with errno set.
 */
static int
fa_readonly(int fd, const char *path, const struct stat *st) {
  /*
   * The spare room keeps a larger kernel structure (a later FreeBSD's) from
   * running past the buffer, and the version check below turns a layout
   * other than the 9.0 one into ENOSYS instead of a misread f_flags.
   */
  union {
    struct statfs s;
    char room[4096];
  } u;
  struct statfs *sfp = &u.s;
  struct stat dir;

  memset(&u, 0, sizeof(u));

  if(fd == AT_FDCWD || path[0] == '/') {
    if(statfs(path, sfp) == -1) {
      return -1;
    }
  } else {
    if(fstatat(fd, ".", &dir, 0) == -1) {
      return -1;
    }
    if(dir.st_dev != st->st_dev) {
      errno = ENOSYS;
      return -1;
    }
    if(fstatfs(fd, sfp) == -1) {
      return -1;
    }
  }

#ifdef STATFS_VERSION
  if(sfp->f_version != STATFS_VERSION) {
    errno = ENOSYS;
    return -1;
  }
#endif

  return (sfp->f_flags & MNT_RDONLY) != 0;
}


static int
fa_fallback(int fd, const char *path, int mode, int flag) {
  gid_t groups[FA_MAX_GROUPS];
  int amode = mode & (R_OK | W_OK | X_OK);
  int effective = (flag & AT_EACCESS) != 0;
  int is_member = 0;
  struct stat st;
  uid_t uid;
  gid_t gid;
  int ngroups;
  int error;
  int ro;

  /* sys_faccessat */
  if(flag & ~AT_EACCESS) {
    errno = EINVAL;
    return -1;
  }

  /* kern_access: the kernel's own real-id check. */
  if(!effective && path && (fd == AT_FDCWD || path[0] == '/')) {
    return access(path, mode);
  }

  /* namei, following a final symbolic link, as kern_accessat does. */
  if(fstatat(fd, path, &st, 0) == -1) {
    return -1;
  }

  /* vn_access: mode 0 (F_OK) only asks whether the name resolves. */
  if(amode == 0) {
    return 0;
  }

  /* ufs_accessx */
  if(amode & W_OK) {
    if(S_ISDIR(st.st_mode) || S_ISREG(st.st_mode) || S_ISLNK(st.st_mode)) {
      if((ro = fa_readonly(fd, path, &st)) == -1) {
        return -1;
      }
      if(ro) {
        errno = EROFS;
        return -1;
      }
    }
    if(st.st_flags & FA_NOWRITE_FLAGS) {
      errno = EPERM;
      return -1;
    }
  }

  /* kern_accessat: the real ids replace the effective ones for flag 0. */
  if(effective) {
    uid = geteuid();
    gid = getegid();
  } else {
    uid = getuid();
    gid = getgid();
  }

  if(gid == st.st_gid) {
    is_member = 1;
  } else if((ngroups = getgroups(FA_MAX_GROUPS, groups)) > 0) {
    /* groups[0] is the effective group; the real-id check skips it. */
    for(int i = effective ? 0 : 1; i < ngroups; i++) {
      if(groups[i] == st.st_gid) {
        is_member = 1;
        break;
      }
    }
  }

  if((error = fa_vaccess(&st, amode, uid, is_member))) {
    errno = error;
    return -1;
  }

  return 0;
}


#ifndef SDK_FACCESSAT_HOST_TEST
int
faccessat(int fd, const char *path, int mode, int flag) {
  int saved = errno;

  if(__sdk_sys_faccessat(fd, path, mode, flag) == 0) {
    return 0;
  }
  if(errno != ENOSYS) {
    return -1;
  }
  errno = saved;

  return fa_fallback(fd, path, mode, flag);
}


int
eaccess(const char *path, int mode) {
  int saved = errno;

  if(__sdk_sys_eaccess(path, mode) == 0) {
    return 0;
  }
  if(errno != ENOSYS) {
    return -1;
  }
  errno = saved;

  return fa_fallback(AT_FDCWD, path, mode, AT_EACCESS);
}
#endif
