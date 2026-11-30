//
// File-system system calls.
// Mostly argument checking, since we don't trust
// user code, and calls into file.c and fs.c.
//

#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "stat.h"
#include "spinlock.h"
#include "proc.h"
#include "fs.h"
#include "sleeplock.h"
#include "file.h"
#include "fcntl.h"

// Fetch the nth word-sized system call argument as a file descriptor
// and return both the descriptor and the corresponding struct file.
static int
argfd(int n, int *pfd, struct file **pf)
{
  int fd;
  struct file *f;

  argint(n, &fd);
  if (fd < 0 || fd >= NOFILE || (f = myproc()->ofile[fd]) == 0)
    return -1;
  if (pfd)
    *pfd = fd;
  if (pf)
    *pf = f;
  return 0;
}

// Allocate a file descriptor for the given file.
// Takes over file reference from caller on success.
static int
fdalloc(struct file *f)
{
  int fd;
  struct proc *p = myproc();

  for (fd = 0; fd < NOFILE; fd++) {
    if (p->ofile[fd] == 0) {
      p->ofile[fd] = f;
      return fd;
    }
  }
  return -1;
}

uint64
sys_dup(void)
{
  struct file *f;
  int fd;

  if (argfd(0, 0, &f) < 0)
    return -1;
  if ((fd = fdalloc(f)) < 0)
    return -1;
  filedup(f);
  return fd;
}

uint64
sys_read(void)
{
  struct file *f;
  int n;
  uint64 p;

  argaddr(1, &p);
  argint(2, &n);
  if (argfd(0, 0, &f) < 0)
    return -1;
  return fileread(f, p, n);
}

uint64
sys_write(void)
{
  struct file *f;
  int n;
  uint64 p;

  argaddr(1, &p);
  argint(2, &n);
  if (argfd(0, 0, &f) < 0)
    return -1;

  return filewrite(f, p, n);
}

uint64
sys_close(void)
{
  int fd;
  struct file *f;

  if (argfd(0, &fd, &f) < 0)
    return -1;
  myproc()->ofile[fd] = 0;
  fileclose(f);
  return 0;
}

uint64
sys_fstat(void)
{
  struct file *f;
  uint64 st; // user pointer to struct stat

  argaddr(1, &st);
  if (argfd(0, 0, &f) < 0)
    return -1;
  return filestat(f, st);
}

// Create the path new as a link to the same inode as old.
uint64
sys_link(void)
{
  char name[DIRSIZ], new[MAXPATH], old[MAXPATH];
  struct inode *dp, *ip;

  if (argstr(0, old, MAXPATH) < 0 || argstr(1, new, MAXPATH) < 0)
    return -1;

  begin_op();
  if ((ip = namei(old)) == 0) {
    end_op();
    return -1;
  }

  ilock(ip);
  if (ip->type == T_DIR) {
    iunlockput(ip);
    end_op();
    return -1;
  }

  if (ip->nlink >= NLINK_MAX) {
    iunlockput(ip);
    end_op();
    return -1;
  }

  ip->nlink++;
  iupdate(ip);
  iunlock(ip);

  if ((dp = nameiparent(new, name)) == 0)
    goto bad;
  ilock(dp);
  // dp may have been unlinked while we resolved it; linking into an
  // orphaned directory leaks ip (itrunc discards the record without
  // dropping ip->nlink).  create() has the same guard.
  if (dp->nlink == 0) {
    iunlockput(dp);
    goto bad;
  }
  if (dp->dev != ip->dev || dirlink(dp, name, ip->inum) < 0) {
    iunlockput(dp);
    goto bad;
  }
  iunlockput(dp);
  iput(ip);

  end_op();

  return 0;

bad:
  ilock(ip);
  ip->nlink--;
  iupdate(ip);
  iunlockput(ip);
  end_op();
  return -1;
}

// Is the directory dp empty except for "." and ".." ?
static int
isdirempty(struct inode *dp)
{
  int off;
  struct dirent de;

  for (off = 2 * sizeof(de); off < dp->size; off += sizeof(de)) {
    if (readi(dp, 0, (uint64)&de, off, sizeof(de)) != sizeof(de))
      panic("isdirempty: readi");
    if (de.inum != 0)
      return 0;
  }
  return 1;
}

uint64
sys_unlink(void)
{
  struct inode *ip, *dp;
  struct dirent de;
  char name[DIRSIZ], path[MAXPATH];
  uint off;

  if (argstr(0, path, MAXPATH) < 0)
    return -1;

  begin_op();
  if ((dp = nameiparent(path, name)) == 0) {
    end_op();
    return -1;
  }

  ilock(dp);

  // Cannot unlink "." or "..".
  if (namecmp(name, ".") == 0 || namecmp(name, "..") == 0)
    goto bad;

  if ((ip = dirlookup(dp, name, &off)) == 0)
    goto bad;
  ilock(ip);

  if (ip->nlink < 1)
    panic("unlink: nlink < 1");
  if (ip->type == T_DIR && !isdirempty(ip)) {
    iunlockput(ip);
    goto bad;
  }

  memset(&de, 0, sizeof(de));
  if (writei(dp, 0, (uint64)&de, off, sizeof(de)) != sizeof(de))
    panic("unlink: writei");
  if (ip->type == T_DIR) {
    dp->nlink--;
    iupdate(dp);
  }
  iunlockput(dp);

  ip->nlink--;
  iupdate(ip);
  iunlockput(ip);

  end_op();

  return 0;

bad:
  iunlockput(dp);
  end_op();
  return -1;
}

static struct inode *
create(char *path, short type, short major, short minor)
{
  struct inode *ip, *dp;
  char name[DIRSIZ];

  if ((dp = nameiparent(path, name)) == 0)
    return 0;

  ilock(dp);

  if (dp->nlink == 0) {
    iunlockput(dp);
    return 0;
  }

  // a new directory's ".." would push dp->nlink past its maximum
  if (type == T_DIR && dp->nlink >= NLINK_MAX) {
    iunlockput(dp);
    return 0;
  }

  if ((ip = dirlookup(dp, name, 0)) != 0) {
    iunlockput(dp);
    ilock(ip);
    if (type == T_FILE && (ip->type == T_FILE || ip->type == T_DEVICE))
      return ip;
    iunlockput(ip);
    return 0;
  }

  if ((ip = ialloc(dp->dev, type)) == 0) {
    iunlockput(dp);
    return 0;
  }

  ilock(ip);
  ip->major = major;
  ip->minor = minor;
  ip->nlink = 1;
  iupdate(ip);

  if (type == T_DIR) { // Create . and .. entries.
    // No ip->nlink++ for ".": avoid cyclic ref count.
    if (dirlink(ip, ".", ip->inum) < 0 || dirlink(ip, "..", dp->inum) < 0)
      goto fail;
  }

  if (dirlink(dp, name, ip->inum) < 0)
    goto fail;

  if (type == T_DIR) {
    // now that success is guaranteed:
    dp->nlink++; // for ".."
    iupdate(dp);
  }

  iunlockput(dp);

  return ip;

fail:
  // something went wrong. de-allocate ip.
  ip->nlink = 0;
  iupdate(ip);
  iunlockput(ip);
  iunlockput(dp);
  return 0;
}

uint64
sys_open(void)
{
  char path[MAXPATH];
  int fd, omode;
  struct file *f;
  struct inode *ip;
  int n;

  argint(1, &omode);
  if ((n = argstr(0, path, MAXPATH)) < 0)
    return -1;

  begin_op();

  if (omode & O_CREATE) {
    ip = create(path, T_FILE, 0, 0);
    if (ip == 0) {
      end_op();
      return -1;
    }
  } else {
    if ((ip = namei(path)) == 0) {
      end_op();
      return -1;
    }
    ilock(ip);
    if (ip->type == T_DIR && omode != O_RDONLY) {
      iunlockput(ip);
      end_op();
      return -1;
    }
  }

  if (ip->type == T_DEVICE && (ip->major < 0 || ip->major >= NDEV)) {
    iunlockput(ip);
    end_op();
    return -1;
  }

  if ((f = filealloc()) == 0 || (fd = fdalloc(f)) < 0) {
    if (f)
      fileclose(f);
    iunlockput(ip);
    end_op();
    return -1;
  }

  if (ip->type == T_DEVICE) {
    f->type = FD_DEVICE;
    f->major = ip->major;
  } else {
    f->type = FD_INODE;
    f->off = 0;
  }
  f->ip = ip;
  f->readable = !(omode & O_WRONLY);
  f->writable = (omode & O_WRONLY) || (omode & O_RDWR);
  f->append = (omode & O_APPEND) != 0;

  if ((omode & O_TRUNC) && ip->type == T_FILE) {
    itrunc(ip);
  }

  iunlock(ip);
  end_op();

  return fd;
}

uint64
sys_mkdir(void)
{
  char path[MAXPATH];
  struct inode *ip;

  begin_op();
  if (argstr(0, path, MAXPATH) < 0 || (ip = create(path, T_DIR, 0, 0)) == 0) {
    end_op();
    return -1;
  }
  iunlockput(ip);
  end_op();
  return 0;
}

uint64
sys_mknod(void)
{
  struct inode *ip;
  char path[MAXPATH];
  int major, minor;

  begin_op();
  argint(1, &major);
  argint(2, &minor);
  if ((argstr(0, path, MAXPATH)) < 0 ||
      (ip = create(path, T_DEVICE, major, minor)) == 0) {
    end_op();
    return -1;
  }
  iunlockput(ip);
  end_op();
  return 0;
}

uint64
sys_chdir(void)
{
  char path[MAXPATH];
  struct inode *ip;
  struct proc *p = myproc();

  begin_op();
  if (argstr(0, path, MAXPATH) < 0 || (ip = namei(path)) == 0) {
    end_op();
    return -1;
  }
  ilock(ip);
  if (ip->type != T_DIR) {
    iunlockput(ip);
    end_op();
    return -1;
  }
  iunlock(ip);
  iput(p->cwd);
  end_op();
  p->cwd = ip;
  return 0;
}

uint64
sys_exec(void)
{
  char path[MAXPATH], *argv[MAXARG];
  int i;
  uint64 uargv, uarg;

  argaddr(1, &uargv);
  if (argstr(0, path, MAXPATH) < 0) {
    return -1;
  }
  memset(argv, 0, sizeof(argv));
  for (i = 0;; i++) {
    if (i >= NELEM(argv)) {
      goto bad;
    }
    if (fetchaddr(uargv + sizeof(uint64) * i, (uint64 *)&uarg) < 0) {
      goto bad;
    }
    if (uarg == 0) {
      argv[i] = 0;
      break;
    }
    argv[i] = kalloc();
    if (argv[i] == 0)
      goto bad;
    if (fetchstr(uarg, argv[i], PGSIZE) < 0)
      goto bad;
  }

  int ret = kexec(path, argv);

  for (i = 0; i < NELEM(argv) && argv[i] != 0; i++)
    kfree(argv[i]);

  return ret;

bad:
  for (i = 0; i < NELEM(argv) && argv[i] != 0; i++)
    kfree(argv[i]);
  return -1;
}

uint64
sys_pipe(void)
{
  uint64 fdarray; // user pointer to array of two integers
  struct file *rf, *wf;
  int fd0, fd1;
  struct proc *p = myproc();

  argaddr(0, &fdarray);
  if (pipealloc(&rf, &wf) < 0)
    return -1;
  fd0 = -1;
  if ((fd0 = fdalloc(rf)) < 0 || (fd1 = fdalloc(wf)) < 0) {
    if (fd0 >= 0)
      p->ofile[fd0] = 0;
    fileclose(rf);
    fileclose(wf);
    return -1;
  }
  if (copyout(p->pagetable, p->sz, fdarray, (char *)&fd0, sizeof(fd0)) < 0 ||
      copyout(p->pagetable, p->sz, fdarray + sizeof(fd0), (char *)&fd1,
              sizeof(fd1)) < 0) {
    p->ofile[fd0] = 0;
    p->ofile[fd1] = 0;
    fileclose(rf);
    fileclose(wf);
    return -1;
  }
  return 0;
}


// One rename at a time. Only rename changes which directory another
// directory lives in, so while this lock is held the shape of the
// directory tree (who is whose ancestor) cannot change.
// Always taken AFTER begin_op() and BEFORE any inode lock.
static struct sleeplock renamelock = {
  .lk = { .name = "renamelock" },
  .name = "renamelock",
};

// Return 1 if a is d itself or an ancestor of d, by walking ".." from
// d up to the root. Caller holds renamelock (so the tree can't be
// restructured during the walk) and NO inode locks: we lock one
// directory at a time, like namex.
static int
isancestor(struct inode *a, struct inode *d)
{
  struct inode *x, *next;

  x = idup(d);
  for (;;) {
    if (x == a) {
      iput(x);
      return 1;
    }
    if (x->inum == ROOTINO) {
      iput(x);
      return 0;
    }
    ilock(x);
    next = dirlookup(x, "..", 0);
    iunlock(x);
    iput(x);
    if (next == 0)
      return 0;
    x = next;
  }
}

uint64
sys_rename(void)
{
  char old[MAXPATH], new[MAXPATH];
  char oname[DIRSIZ], nname[DIRSIZ];
  struct inode *odp = 0, *ndp = 0;    // parent directories of old and new
  struct inode *ip = 0, *tp = 0;      // the inode being moved, the target (or 0)
  struct inode *first = 0, *second = 0;
  struct inode *ip2, *tp2;
  struct dirent de;
  uint ooff, noff;
  int isdir, r = -1;
  int firstl = 0, secondl = 0, ipl = 0, tpl = 0; // which locks we hold

  if (argstr(0, old, MAXPATH) < 0 || argstr(1, new, MAXPATH) < 0)
    return -1;

  begin_op();                   // one transaction: crash-atomic
  acquiresleep(&renamelock);    // then the global rename lock

  if ((odp = nameiparent(old, oname)) == 0 ||
      (ndp = nameiparent(new, nname)) == 0)
    goto out;                   // a parent directory doesn't exist
  if (namecmp(oname, ".") == 0 || namecmp(oname, "..") == 0 ||
      namecmp(nname, ".") == 0 || namecmp(nname, "..") == 0)
    goto out;

again:
  // ---- Phase 1: look up and check, holding one inode lock at a time ----
  ilock(odp);
  ip = dirlookup(odp, oname, 0);
  iunlock(odp);
  if (ip == 0)
    goto out;                   // old doesn't exist
  ilock(ndp);
  tp = dirlookup(ndp, nname, 0);
  iunlock(ndp);
  if (tp == ip) {               // same name, or two hard links: no-op
    r = 0;
    goto out;
  }
  ilock(ip);
  isdir = (ip->type == T_DIR);
  iunlock(ip);

  if (isdir && isancestor(ip, ndp))
    goto out;                   // moving a directory into its own subtree
  if (tp && isancestor(tp, odp))
    goto out;                   // target is an ancestor of old, e.g.
                                // rename("d/e/f", "d"): non-empty dir

  // Lock order for the two parents: ancestor before descendant
  // (the same parent-before-child rule create/unlink/namex follow).
  if (odp == ndp) {
    first = odp;
  } else if (isancestor(ndp, odp)) {
    first = ndp;
    second = odp;
  } else {
    first = odp;
    second = ndp;
  }

  // ---- Phase 2: take the locks, then repeat the lookups ----
  ilock(first);
  firstl = 1;
  if (second) {
    ilock(second);
    secondl = 1;
  }
  if (odp->nlink < 1 || ndp->nlink < 1)
    goto out;                   // a parent was removed meanwhile

  ip2 = dirlookup(odp, oname, &ooff);
  tp2 = dirlookup(ndp, nname, &noff);
  if (ip2 != ip || tp2 != tp) {
    // An unlink or create changed a name between the phases. Drop
    // everything except the parents and renamelock, and start over.
    if (ip2) iput(ip2);
    if (tp2) iput(tp2);
    if (secondl) iunlock(second);
    iunlock(first);
    firstl = secondl = 0;
    first = second = 0;
    iput(ip);
    if (tp) iput(tp);
    ip = tp = 0;
    if (ip2 == 0)
      goto out;                 // old is gone: fail
    goto again;
  }
  iput(ip2);                    // same inodes as ip/tp: drop the extra refs
  if (tp2) iput(tp2);

  // Children after both parents. ip and tp are not ancestors of each
  // other or of the parents (checked above), so this can't form a
  // cycle with anyone else's parent-then-child locking.
  ilock(ip);
  ipl = 1;
  if (tp) {
    ilock(tp);
    tpl = 1;
    if (isdir && tp->type != T_DIR)
      goto out;                 // directory onto a file
    if (!isdir && tp->type == T_DIR)
      goto out;                 // file onto a directory
    if (tp->type == T_DIR && !isdirempty(tp))
      goto out;                 // directory onto a non-empty directory
  }

  // ---- Phase 3: modify. Every check has passed. ----
  if (tp == 0) {
    if (dirlink(ndp, nname, ip->inum) < 0)
      goto out;                 // out of space: nothing changed yet
  } else {
    memset(&de, 0, sizeof(de)); // overwrite the target's entry in place
    de.inum = ip->inum;
    strncpy(de.name, nname, DIRSIZ);
    if (writei(ndp, 0, (uint64)&de, noff, sizeof(de)) != sizeof(de))
      panic("rename: writei new");
  }
  memset(&de, 0, sizeof(de));   // remove the old entry
  if (writei(odp, 0, (uint64)&de, ooff, sizeof(de)) != sizeof(de))
    panic("rename: writei old");

  if (tp) {
    if (tp->type == T_DIR) {    // tp's ".." no longer links to ndp
      ndp->nlink--;
      iupdate(ndp);
    }
    tp->nlink--;                // replaced inode loses its name
    iupdate(tp);
  }

  if (isdir && odp != ndp) {
    // moved directory: point its ".." at the new parent
    if (readi(ip, 0, (uint64)&de, sizeof(de), sizeof(de)) != sizeof(de) ||
        namecmp(de.name, "..") != 0)
      panic("rename: ..");
    de.inum = ndp->inum;
    if (writei(ip, 0, (uint64)&de, sizeof(de), sizeof(de)) != sizeof(de))
      panic("rename: writei ..");
    odp->nlink--;               // old parent lost a subdirectory
    iupdate(odp);
    ndp->nlink++;               // new parent gained one
    iupdate(ndp);
  }
  // ip->nlink does not change: one name removed, one added.
  r = 0;

out:
  if (tpl) iunlock(tp);
  if (ipl) iunlock(ip);
  if (secondl) iunlock(second);
  if (firstl) iunlock(first);
  if (tp) iput(tp);   // may free tp (nlink 0, not open): inside the transaction
  if (ip) iput(ip);
  if (ndp) iput(ndp);
  if (odp) iput(odp);
  releasesleep(&renamelock);
  end_op();           // commit: all writes reach the disk together, or none
  return r;
}