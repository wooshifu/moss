// MOSS VFS syscall handler — implementation
// Bridges kernel syscall dispatch to VFS operations.

module moss.vfs;

import moss.abi;

// Validation can pause the caller after descriptor publication, with no table
// lock held. The production image keeps this observation point empty.
extern "C" [[gnu::weak, gnu::noinline]] void moss_validation_pipe_published(void * /*unused*/) noexcept {}
// Observe copyout while both slots remain reserved, without the FD lock held.
extern "C" [[gnu::weak, gnu::noinline]] void moss_validation_pipe_copyout(void * /*unused*/, long /*unused*/,
                                                                          long /*unused*/) noexcept {}
extern "C" [[gnu::weak, gnu::noinline]] void moss_validation_dup_selected(void * /*unused*/) noexcept {}

namespace moss::kernel::vfs::syscall {

static long create_node_locked(const char *path, FileType type, u32 mode, AccessIdentity identity, Dentry *&created,
                               Dentry *base) noexcept;

static Dentry *working_directory(void *table) noexcept {
  return table ? static_cast<FdTable *>(table)->working_directory() : nullptr;
}

// Linux keeps S_ISGID without group execute, where it marks mandatory locking instead of set-group-ID.
static void clear_setid_locked(Inode &inode) noexcept {
  const u32 cleared = inode.mode & ~(S_ISUID | ((inode.mode & S_IXGRP) ? S_ISGID : 0U));
  if (cleared != inode.mode) {
    inode.mode = cleared;
    inode.mark_changed();
  }
}

static long chmod_locked(Inode &inode, u32 mode, AccessIdentity identity) noexcept {
  if (identity.uid != 0 && identity.uid != inode.uid) {
    return -static_cast<long>(VfsError::NotPermitted);
  }
  if (identity.uid != 0 && !identity.in_group(inode.gid)) {
    mode &= ~S_ISGID;
  }
  inode.mode = (inode.mode & S_IFMT) | (mode & 07777U);
  inode.mark_changed();
  return 0;
}

static long chown_locked(Inode &inode, u32 uid, u32 gid, AccessIdentity identity) noexcept {
  constexpr u32 keep = 0xFFFFFFFFU;
  uid = uid == keep ? inode.uid : uid;
  gid = gid == keep ? inode.gid : gid;
  if (identity.uid != 0 &&
      (identity.uid != inode.uid || uid != inode.uid || (gid != inode.gid && !identity.in_group(gid)))) {
    return -static_cast<long>(VfsError::NotPermitted);
  }
  inode.uid = uid;
  inode.gid = gid;
  inode.mark_changed();
  if (!inode.is_directory()) {
    clear_setid_locked(inode);
  }
  return 0;
}

static long utimens_locked(Inode &inode, const u64 *times, AccessIdentity identity) noexcept {
  const u64 access = times ? times[0] : UTIME_NOW;
  const u64 modify = times ? times[1] : UTIME_NOW;
  if (access == UTIME_OMIT && modify == UTIME_OMIT) {
    return 0;
  }
  // As on Linux, write access only authorizes setting both times to now; anything else needs the owner.
  if (identity.uid != 0 && identity.uid != inode.uid) {
    if (access != UTIME_NOW || modify != UTIME_NOW) {
      return -static_cast<long>(VfsError::NotPermitted);
    }
    if (!can_access(inode, identity, 2)) {
      return -static_cast<long>(VfsError::PermDenied);
    }
  }
  const u64 now = timestamp_now();
  if (access != UTIME_OMIT) {
    inode.atime_ns = access == UTIME_NOW ? now : access;
  }
  if (modify != UTIME_OMIT) {
    inode.mtime_ns = modify == UTIME_NOW ? now : modify;
  }
  inode.ctime_ns = now;
  return 0;
}

static long change_path(void *fd_table_ptr, const char *path, AccessIdentity identity, auto change,
                        bool follow = true) noexcept {
  if (!path) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  VfsError error = VfsError::NoEntry;
  auto *entry = resolve_path_locked(path, &error, working_directory(fd_table_ptr), identity, follow);
  return entry && entry->inode ? change(*entry->inode) : -static_cast<long>(error);
}

static long change_fd(void *fd_table_ptr, long fd, auto change) noexcept {
  auto *fdt = static_cast<FdTable *>(fd_table_ptr);
  auto file = fdt ? fdt->acquire_file(fd) : FileRef{};
  if (!file) {
    return -static_cast<long>(VfsError::BadFd);
  }
  if (!file->inode) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  return change(*file->inode);
}

long do_chmod(void *fd_table_ptr, const char *path, u32 mode, AccessIdentity identity) noexcept {
  return change_path(fd_table_ptr, path, identity, [&](Inode &inode) { return chmod_locked(inode, mode, identity); });
}

long do_fchmod(void *fd_table_ptr, long fd, u32 mode, AccessIdentity identity) noexcept {
  return change_fd(fd_table_ptr, fd, [&](Inode &inode) { return chmod_locked(inode, mode, identity); });
}

long do_chown(void *fd_table_ptr, const char *path, u32 uid, u32 gid, AccessIdentity identity, bool follow) noexcept {
  return change_path(
      fd_table_ptr, path, identity, [&](Inode &inode) { return chown_locked(inode, uid, gid, identity); }, follow);
}

long do_fchown(void *fd_table_ptr, long fd, u32 uid, u32 gid, AccessIdentity identity) noexcept {
  return change_fd(fd_table_ptr, fd, [&](Inode &inode) { return chown_locked(inode, uid, gid, identity); });
}

long do_utimens(void *fd_table_ptr, const char *path, const u64 *times, AccessIdentity identity, bool follow) noexcept {
  return change_path(
      fd_table_ptr, path, identity, [&](Inode &inode) { return utimens_locked(inode, times, identity); }, follow);
}

long do_futimens(void *fd_table_ptr, long fd, const u64 *times, AccessIdentity identity) noexcept {
  return change_fd(fd_table_ptr, fd, [&](Inode &inode) { return utimens_locked(inode, times, identity); });
}

long do_fsync(void *fd_table_ptr, long fd) noexcept {
  return change_fd(fd_table_ptr, fd, [](const Inode &inode) {
    return inode.is_regular() || inode.is_directory() ? 0L : -static_cast<long>(VfsError::InvalidArg);
  });
}

void do_clear_setid(void *fd_table_ptr, long fd, AccessIdentity identity) noexcept {
  auto *fdt = static_cast<FdTable *>(fd_table_ptr);
  auto file = identity.uid != 0 && fdt ? fdt->acquire_file(fd) : FileRef{};
  if (file && file->inode && file->inode->is_regular() && (file->flags & O_ACCMODE) != O_RDONLY) {
    containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
    clear_setid_locked(*file->inode);
  }
}

long do_access(void *fd_table_ptr, const char *path, long mode, AccessIdentity identity) noexcept {
  if (mode < 0 || mode > 7) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  VfsError error = VfsError::NoEntry;
  auto *entry = resolve_path_locked(path, &error, working_directory(fd_table_ptr), identity);
  if (!entry || !entry->inode) {
    return -static_cast<long>(error);
  }
  const auto &inode = *entry->inode;
  // Immutable initramfs regular files cannot be modified, even by root.
  if ((mode & 2) && inode.is_regular() && !inode.ramfs_mutable) {
    return -static_cast<long>(VfsError::PermDenied);
  }
  return can_access(inode, identity, static_cast<u32>(mode)) ? 0 : -static_cast<long>(VfsError::PermDenied);
}

long do_chdir(void *fd_table_ptr, const char *path, AccessIdentity identity) noexcept {
  if (!fd_table_ptr) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  VfsError error = VfsError::NoEntry;
  auto *directory = resolve_path_locked(path, &error, working_directory(fd_table_ptr), identity);
  if (!directory) {
    return -static_cast<long>(error);
  }
  if (!directory->inode || !directory->inode->is_directory()) {
    return -static_cast<long>(VfsError::NotDirectory);
  }
  if (!can_search(*directory->inode, identity)) {
    return -static_cast<long>(VfsError::PermDenied);
  }
  static_cast<FdTable *>(fd_table_ptr)->set_working_directory(directory);
  return 0;
}

long do_getcwd(void *fd_table_ptr, OutputBuffer buffer) noexcept {
  if (!fd_table_ptr || !buffer.size()) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  char path[MAX_PATH_LEN];
  usize begin = sizeof(path) - 1;
  path[begin] = 0;
  {
    containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
    auto *cwd = static_cast<FdTable *>(fd_table_ptr)->working_directory();
    if (!cwd) {
      cwd = resolve_path_locked("/");
    }
    while (cwd && cwd->parent) {
      if (!cwd->inode || !cwd->inode->nlink) {
        return -static_cast<long>(VfsError::NoEntry);
      }
      if (cwd->name_len + 1 > begin) {
        return -static_cast<long>(VfsError::NameTooLong);
      }
      begin -= cwd->name_len;
      __builtin_memcpy(path + begin, cwd->name, cwd->name_len);
      path[--begin] = '/';
      cwd = cwd->parent;
    }
    const char *prefix = g_mount_table.root_path(cwd);
    if (!prefix) {
      return -static_cast<long>(VfsError::NoEntry);
    }
    usize length = __builtin_strlen(prefix);
    if (length == 1 && begin < sizeof(path) - 1) {
      length = 0; // The first component already has the root slash.
    }
    if (length > begin) {
      return -static_cast<long>(VfsError::NameTooLong);
    }
    begin -= length;
    __builtin_memcpy(path + begin, prefix, length);
  }
  const usize size = sizeof(path) - begin;
  if (buffer.size() < size) {
    return -static_cast<long>(VfsError::Range); // Includes the terminating NUL.
  }
  return buffer.copy_from(0, path + begin, size) != size ? -static_cast<long>(VfsError::BadAddress) : 0;
}

static constexpr u32 OPEN_FLAGS =
    O_ACCMODE | O_CREAT | O_EXCL | O_TRUNC | O_APPEND | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW;

// A dangling final link names the regular file that O_CREAT makes (ADR-0076).
static long create_through_links_locked(const char *path, u32 mode, AccessIdentity identity, Dentry *&created,
                                        Dentry *base) noexcept {
  char target[MAX_PATH_LEN];
  for (u32 links = 0;; ++links) {
    auto *link = resolve_path_locked(path, nullptr, base, identity, false);
    if (!link || !link->inode || link->inode->type != FileType::Symlink) {
      return create_node_locked(path, FileType::Regular, mode, identity, created, base);
    }
    if (links == MAX_SYMLINK_DEPTH) {
      return -static_cast<long>(VfsError::Loop);
    }
    __builtin_memcpy(target, link->inode->data, link->inode->size);
    target[link->inode->size] = '\0';
    path = target;
    base = link->parent;
  }
}

long do_open(void *fd_table_ptr, const char *path, u32 flags, u32 mode, AccessIdentity identity) noexcept {
  if (fd_table_ptr == nullptr || path == nullptr) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  if ((flags & O_ACCMODE) == O_ACCMODE) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  if (flags & ~OPEN_FLAGS) {
    return -static_cast<long>(VfsError::NotSupported);
  }
  if ((flags & O_TRUNC) && (flags & O_ACCMODE) == O_RDONLY) {
    return -static_cast<long>(VfsError::InvalidArg);
  }

  auto *fdt = static_cast<FdTable *>(fd_table_ptr);
  // Reserve before creation/truncation; a concurrent allocator cannot turn a
  // completed filesystem mutation into an EMFILE failure at publication.
  FdTable::Reservation slot(*fdt);
  if (slot.fd() < 0) {
    return slot.fd();
  }

  // Allocate a File object
  File *file = alloc_file();
  if (file == nullptr) {
    return -static_cast<long>(VfsError::NoMemory);
  }

  {
    containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
    VfsError error = VfsError::NoEntry;
    // O_EXCL treats an existing final link as an existing name; O_NOFOLLOW refuses to open one.
    const bool exclusive = (flags & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL);
    Dentry *dentry =
        resolve_path_locked(path, &error, fdt->working_directory(), identity, !exclusive && !(flags & O_NOFOLLOW));
    if (!dentry && error != VfsError::NoEntry) {
      free_file(file);
      return -static_cast<long>(error);
    }
    if (dentry && exclusive) {
      free_file(file);
      return -static_cast<long>(VfsError::FileExists);
    }
    if (dentry && dentry->inode && dentry->inode->type == FileType::Symlink) {
      free_file(file);
      return -static_cast<long>(VfsError::Loop);
    }
    // Existing files require the requested access before a driver can truncate
    // them. A newly created file's mode does not restrict its initial open.
    // Native access masks: read=4, write=2, read+write=6, independent of O_* bits.
    u32 requested = 6;
    if ((flags & O_ACCMODE) == O_RDONLY) {
      requested = 4;
    } else if ((flags & O_ACCMODE) == O_WRONLY) {
      requested = 2;
    }
    if (dentry && dentry->inode && !can_access(*dentry->inode, identity, requested)) {
      free_file(file);
      return -static_cast<long>(VfsError::PermDenied);
    }
    if (!dentry && (flags & O_CREAT)) {
      const long result = create_through_links_locked(path, mode, identity, dentry, fdt->working_directory());
      if (result < 0) {
        free_file(file);
        return result;
      }
    }
    if (!dentry || !dentry->inode) {
      free_file(file);
      return -static_cast<long>(VfsError::NoEntry);
    }
    if (dentry->inode->is_directory() && (flags & O_ACCMODE) != O_RDONLY) {
      free_file(file);
      return -static_cast<long>(VfsError::IsDirectory);
    }
    file->inode = dentry->inode;
    file->dentry = dentry;
    file->f_ops = dentry->inode->file_ops;
    file->inode->ref();
    dentry->ref();
  }
  file->flags = flags;
  file->pos = 0;
  file->private_data = nullptr;

  // Call file_ops->open if provided
  if (file->f_ops != nullptr && file->f_ops->open != nullptr) {
    long ret = file->f_ops->open(file, file->inode, flags);
    if (ret < 0) {
      file->f_ops = nullptr; // Failed open did not establish a driver endpoint.
      release_file(file);
      return ret;
    }
  }

  // Install into fd table
  long fd = slot.install(file, (flags & O_CLOEXEC) != 0);
  release_file(file); // Drop the opener's reference, whether installed or not.
  return fd;
}

long do_close(void *fd_table_ptr, long fd) noexcept {
  if (fd_table_ptr == nullptr) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  auto *fdt = static_cast<FdTable *>(fd_table_ptr);
  return fdt->close_fd(fd);
}

u16 do_poll(void *fd_table_ptr, int fd, u16 events, bool &periodic) noexcept {
  using enum moss::abi::PollEvent;
  if (fd < 0) {
    return 0;
  }
  auto *table = static_cast<FdTable *>(fd_table_ptr);
  auto file = table ? table->acquire_file(fd) : FileRef{};
  if (!file) {
    return MOSS_POLLNVAL;
  }

  // Regular files, directories, /dev/null and /dev/zero never wait for I/O.
  u16 ready = MOSS_POLLIN | MOSS_POLLRDNORM | MOSS_POLLOUT | MOSS_POLLWRNORM;
  if (file->f_ops && file->f_ops->poll) {
    ready = file->f_ops->poll(file.get(), events, periodic);
  }
  return static_cast<u16>(ready & (events | MOSS_POLLERR | MOSS_POLLHUP | MOSS_POLLNVAL));
}

long do_read(void *fd_table_ptr, long fd, OutputBuffer buffer, containers::Optional<i64> offset) noexcept {
  if (!fd_table_ptr || (offset && *offset < 0) || ((!offset || buffer.size()) && !buffer.valid())) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  auto *fdt = static_cast<FdTable *>(fd_table_ptr);
  auto file = fdt->acquire_file(fd);
  if (!file) {
    return -static_cast<long>(VfsError::BadFd);
  }
  if ((file->flags & O_ACCMODE) == O_WRONLY) {
    return -static_cast<long>(VfsError::BadFd);
  }
  if (offset) {
    if (file->inode && file->inode->is_directory()) {
      return -static_cast<long>(VfsError::IsDirectory);
    }
    return file->f_ops && file->f_ops->pread ? file->f_ops->pread(file.get(), buffer, static_cast<usize>(*offset))
                                             : -static_cast<long>(VfsError::IsPipe);
  }
  if (file->f_ops == nullptr || file->f_ops->read == nullptr) {
    return -static_cast<long>(VfsError::NotSupported);
  }
  return file->f_ops->read(file.get(), buffer);
}

long do_write(void *fd_table_ptr, long fd, InputBuffer buffer, containers::Optional<i64> offset) noexcept {
  if (!fd_table_ptr || (offset && *offset < 0) || ((!offset || buffer.size()) && !buffer.valid())) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  auto *fdt = static_cast<FdTable *>(fd_table_ptr);
  auto file = fdt->acquire_file(fd);
  if (!file) {
    return -static_cast<long>(VfsError::BadFd);
  }
  if ((file->flags & O_ACCMODE) == O_RDONLY) {
    return -static_cast<long>(VfsError::BadFd);
  }
  if (offset) {
    return file->f_ops && file->f_ops->pwrite ? file->f_ops->pwrite(file.get(), buffer, static_cast<usize>(*offset))
                                              : -static_cast<long>(VfsError::IsPipe);
  }
  if (file->f_ops == nullptr || file->f_ops->write == nullptr) {
    return -static_cast<long>(VfsError::NotSupported);
  }
  return file->f_ops->write(file.get(), buffer);
}

long do_lseek(void *fd_table_ptr, long fd, i64 offset, u32 whence) noexcept {
  if (fd_table_ptr == nullptr) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  auto *fdt = static_cast<FdTable *>(fd_table_ptr);
  auto file = fdt->acquire_file(fd);
  if (!file) {
    return -static_cast<long>(VfsError::BadFd);
  }
  if (file->f_ops == nullptr || file->f_ops->lseek == nullptr) {
    return -static_cast<long>(VfsError::NotSupported);
  }
  return file->f_ops->lseek(file.get(), offset, static_cast<SeekWhence>(whence));
}

long do_truncate(void *fd_table_ptr, const char *path, i64 length, AccessIdentity identity) noexcept {
  if (length < 0) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  VfsError error = VfsError::NoEntry;
  auto *entry = resolve_path_locked(path, &error, working_directory(fd_table_ptr), identity);
  if (!entry || !entry->inode) {
    return -static_cast<long>(error);
  }
  auto &inode = *entry->inode;
  if (inode.is_directory()) {
    return -static_cast<long>(VfsError::IsDirectory);
  }
  if (inode.is_regular() && !can_access(inode, identity, 2)) {
    return -static_cast<long>(VfsError::PermDenied);
  }
  if (inode.is_regular() && identity.uid != 0) {
    clear_setid_locked(inode);
  }
  return ramfs::resize_locked(inode, static_cast<usize>(length));
}

long do_ftruncate(void *fd_table_ptr, long fd, i64 length) noexcept {
  auto *fdt = static_cast<FdTable *>(fd_table_ptr);
  auto file = fdt ? fdt->acquire_file(fd) : FileRef{};
  if (!file) {
    return -static_cast<long>(VfsError::BadFd);
  }
  const auto access = file->flags & O_ACCMODE;
  if (length < 0 || !file->inode || (access != O_WRONLY && access != O_RDWR)) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  return ramfs::resize_locked(*file->inode, static_cast<usize>(length));
}

static void inode_stat(const Inode &inode, Stat &st) noexcept {
  st = {};
  st.st_ino = inode.ino;
  st.st_mode = inode.mode;
  st.st_nlink = inode.nlink;
  st.st_size = inode.size;
  st.st_rdev = inode.rdev;
  st.st_uid = inode.uid;
  st.st_gid = inode.gid;
  st.st_dev = inode.sb ? inode.sb->device : NO_DEVICE;
  st.st_atime_ns = inode.atime_ns;
  st.st_mtime_ns = inode.mtime_ns;
  st.st_ctime_ns = inode.ctime_ns;
}

long do_stat(const char *path, void *stat_buf, void *fd_table_ptr, AccessIdentity identity, bool follow) noexcept {
  if (!path || !stat_buf) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  VfsError error = VfsError::NoEntry;
  auto *dentry = resolve_path_locked(path, &error, working_directory(fd_table_ptr), identity, follow);
  if (!dentry || !dentry->inode) {
    return -static_cast<long>(error);
  }
  inode_stat(*dentry->inode, *static_cast<Stat *>(stat_buf));
  return 0;
}

static long resolve_parent_locked(const char *path, Dentry *&parent, char *name, u32 &name_length, bool &trailing_slash,
                                  Dentry *base, AccessIdentity identity) noexcept {
  if (!path || !*path) {
    return -static_cast<long>(VfsError::NoEntry);
  }
  char parent_path[MAX_PATH_LEN];
  usize length = 0;
  while (path[length]) {
    if (length == sizeof(parent_path) - 1) {
      return -static_cast<long>(VfsError::NameTooLong);
    }
    parent_path[length] = path[length];
    ++length;
  }
  trailing_slash = parent_path[length - 1] == '/';
  while (length > 1 && parent_path[length - 1] == '/') {
    --length;
  }
  parent_path[length] = 0;
  usize name_start = length;
  while (name_start && parent_path[name_start - 1] != '/') {
    --name_start;
  }
  name_length = static_cast<u32>(length - name_start);
  if (!name_length) {
    return -static_cast<long>(VfsError::Busy);
  }
  if (name_length > MAX_NAME_LEN) {
    return -static_cast<long>(VfsError::NameTooLong);
  }
  __builtin_memcpy(name, parent_path + name_start, name_length + 1);
  parent_path[name_start] = 0;
  VfsError error = VfsError::NoEntry;
  parent = resolve_path_locked(name_start ? parent_path : ".", &error, base, identity);
  if (!parent || !parent->inode) {
    return -static_cast<long>(error);
  }
  auto *dir = parent->inode;
  if (!dir->nlink) {
    return -static_cast<long>(VfsError::NoEntry);
  }
  if (!dir->is_directory()) {
    return -static_cast<long>(VfsError::NotDirectory);
  }
  // Both callers modify a child entry: creation and rename require W+X here.
  if (!can_access(*dir, identity, 3)) {
    return -static_cast<long>(VfsError::PermDenied);
  }
  if ((name_length == 1 && name[0] == '.') || (name_length == 2 && name[0] == '.' && name[1] == '.')) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  return 0;
}

static long create_node_locked(const char *path, FileType type, u32 mode, AccessIdentity identity, Dentry *&created,
                               Dentry *base) noexcept {
  Dentry *parent = nullptr;
  char name[MAX_NAME_LEN + 1];
  u32 name_length = 0;
  bool trailing_slash = false;
  long resolved = resolve_parent_locked(path, parent, name, name_length, trailing_slash, base, identity);
  if (resolved == -static_cast<long>(VfsError::Busy) || resolved == -static_cast<long>(VfsError::InvalidArg)) {
    return -static_cast<long>(VfsError::FileExists);
  }
  if (resolved < 0) {
    return resolved;
  }
  if (trailing_slash && type != FileType::Directory) {
    return -static_cast<long>(VfsError::IsDirectory);
  }
  auto *dir = parent->inode;
  if (!dir->inode_ops || !dir->inode_ops->create) {
    return -static_cast<long>(VfsError::NotSupported);
  }
  long result = dir->inode_ops->create(dir, name, name_length, type, mode);
  if (!result) {
    created = dir->inode_ops->lookup(dir, name, name_length);
    created->inode->uid = identity.uid;
    created->inode->gid = identity.gid;
  }
  return result;
}

static bool sticky_allows_removal(const Dentry &entry, u32 uid) noexcept {
  const auto &dir = *entry.parent->inode;
  return !(dir.mode & S_ISVTX) || uid == 0 || uid == dir.uid || uid == entry.inode->uid;
}

long do_rename(const char *old_path, const char *new_path, void *fd_table_ptr, AccessIdentity identity) noexcept {
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  Dentry *old_parent = nullptr, *new_parent = nullptr;
  char old_name[MAX_NAME_LEN + 1], new_name[MAX_NAME_LEN + 1];
  u32 old_length = 0, new_length = 0;
  bool old_slash = false, new_slash = false;
  auto *base = working_directory(fd_table_ptr);
  long result = resolve_parent_locked(old_path, old_parent, old_name, old_length, old_slash, base, identity);
  if (result < 0) {
    return result;
  }
  result = resolve_parent_locked(new_path, new_parent, new_name, new_length, new_slash, base, identity);
  if (result < 0) {
    return result;
  }
  // A trailing slash requires a directory and never selects the target of a final link (ADR-0076).
  const auto slashed_link = [](bool slash, Dentry *parent, const char *name, u32 length) {
    auto *entry = slash ? lookup_child_locked(parent, name, length) : nullptr;
    return entry && entry->inode && entry->inode->type == FileType::Symlink;
  };
  if (slashed_link(old_slash, old_parent, old_name, old_length) ||
      slashed_link(new_slash, new_parent, new_name, new_length)) {
    return -static_cast<long>(VfsError::NotDirectory);
  }
  VfsError error = VfsError::NoEntry;
  auto *source = resolve_path_locked(old_path, &error, base, identity, false);
  if (!source || !source->inode) {
    return -static_cast<long>(error);
  }
  auto *target = resolve_path_locked(new_path, &error, base, identity, false);
  if (!target && error != VfsError::NoEntry) {
    return -static_cast<long>(error);
  }
  // Mount roots are not directory entries owned by the apparent path parent.
  if (source->parent != old_parent || (target && target->parent != new_parent)) {
    return -static_cast<long>(VfsError::Busy);
  }
  if ((old_slash && !source->inode->is_directory()) || (new_slash && (!target || !target->inode->is_directory()))) {
    return -static_cast<long>(VfsError::NotDirectory);
  }
  if (source->inode->sb != new_parent->inode->sb) {
    return -static_cast<long>(VfsError::CrossDevice);
  }
  if (!sticky_allows_removal(*source, identity.uid) || (target && !sticky_allows_removal(*target, identity.uid))) {
    return -static_cast<long>(VfsError::PermDenied);
  }
  const auto *ops = old_parent->inode->inode_ops;
  if (!ops || !ops->rename) {
    return -static_cast<long>(VfsError::NotSupported);
  }
  return ops->rename(source, new_parent, new_name, new_length);
}

long do_mkdir(const char *path, u32 mode, AccessIdentity identity, void *fd_table_ptr) noexcept {
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  Dentry *created = nullptr;
  return create_node_locked(path, FileType::Directory, mode, identity, created, working_directory(fd_table_ptr));
}

static long remove_node(const char *path, bool directory, void *fd_table_ptr, AccessIdentity identity) noexcept {
  if (!path || !*path) {
    return -static_cast<long>(VfsError::NoEntry);
  }
  if (directory) {
    const char *end = path + __builtin_strlen(path);
    while (end > path && end[-1] == '/') {
      --end;
    }
    const char *last = end;
    while (last > path && last[-1] != '/') {
      --last;
    }
    if ((end - last == 1 && *last == '.') || (end - last == 2 && last[0] == '.' && last[1] == '.')) {
      return -static_cast<long>(VfsError::InvalidArg);
    }
  }
  // Examine the final name itself, even when it is a link; a trailing slash still requires a directory.
  char name[MAX_PATH_LEN];
  usize length = __builtin_strlen(path);
  if (length >= sizeof(name)) {
    return -static_cast<long>(VfsError::NameTooLong);
  }
  const bool slash = length > 1 && path[length - 1] == '/';
  while (length > 1 && path[length - 1] == '/') {
    --length;
  }
  __builtin_memcpy(name, path, length);
  name[length] = '\0';
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  VfsError error = VfsError::NoEntry;
  auto *dentry = resolve_path_locked(name, &error, working_directory(fd_table_ptr), identity, false);
  if (!dentry || !dentry->inode) {
    return -static_cast<long>(error);
  }
  if (slash && !dentry->inode->is_directory()) {
    return -static_cast<long>(VfsError::NotDirectory);
  }
  if (dentry->inode->is_directory() != directory) {
    return -static_cast<long>(directory ? VfsError::NotDirectory : VfsError::IsDirectory);
  }
  if (!dentry->parent) {
    return -static_cast<long>(VfsError::Busy);
  }
  auto *dir = dentry->parent->inode;
  if (!dir || !dir->inode_ops || !dir->inode_ops->remove) {
    return -static_cast<long>(VfsError::NotSupported);
  }
  if (!can_access(*dir, identity, 3) || !sticky_allows_removal(*dentry, identity.uid)) {
    return -static_cast<long>(VfsError::PermDenied);
  }
  return dir->inode_ops->remove(dir, dentry);
}

long do_rmdir(const char *path, void *fd_table_ptr, AccessIdentity identity) noexcept {
  return remove_node(path, true, fd_table_ptr, identity);
}
long do_unlink(const char *path, void *fd_table_ptr, AccessIdentity identity) noexcept {
  return remove_node(path, false, fd_table_ptr, identity);
}

// Resolve the parent of a new name; "/" and final "." or ".." name existing entries.
static long new_name_locked(const char *path, Dentry *&parent, char *name, u32 &length, Dentry *base,
                            AccessIdentity identity) noexcept {
  bool trailing_slash = false;
  const long resolved = resolve_parent_locked(path, parent, name, length, trailing_slash, base, identity);
  if (resolved == -static_cast<long>(VfsError::Busy) || resolved == -static_cast<long>(VfsError::InvalidArg)) {
    return -static_cast<long>(VfsError::FileExists);
  }
  if (resolved < 0) {
    return resolved;
  }
  if (lookup_child_locked(parent, name, length)) {
    return -static_cast<long>(VfsError::FileExists);
  }
  return trailing_slash ? -static_cast<long>(VfsError::NoEntry) : 0;
}

long do_symlink(const char *target, const char *path, AccessIdentity identity, void *fd_table_ptr) noexcept {
  const usize target_length = target ? __builtin_strlen(target) : 0;
  if (!target_length || !path) {
    return -static_cast<long>(VfsError::NoEntry);
  }
  if (target_length >= MAX_PATH_LEN) {
    return -static_cast<long>(VfsError::NameTooLong);
  }
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  Dentry *parent = nullptr;
  char name[MAX_NAME_LEN + 1];
  u32 length = 0;
  if (long error = new_name_locked(path, parent, name, length, working_directory(fd_table_ptr), identity)) {
    return error;
  }
  auto *dir = parent->inode;
  if (!dir->inode_ops || !dir->inode_ops->symlink) {
    return -static_cast<long>(VfsError::NotPermitted);
  }
  const long result = dir->inode_ops->symlink(dir, name, length, target, static_cast<u32>(target_length));
  if (!result) {
    auto *created = lookup_child_locked(parent, name, length);
    created->inode->uid = identity.uid;
    created->inode->gid = identity.gid;
  }
  return result;
}

long do_readlink(void *fd_table_ptr, const char *path, char *target, AccessIdentity identity) noexcept {
  if (!path || !target) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  VfsError error = VfsError::NoEntry;
  auto *entry = resolve_path_locked(path, &error, working_directory(fd_table_ptr), identity, false);
  if (!entry || !entry->inode) {
    return -static_cast<long>(error);
  }
  const auto &inode = *entry->inode;
  if (inode.type != FileType::Symlink) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  __builtin_memcpy(target, inode.data, inode.size);
  return static_cast<long>(inode.size);
}

long do_link(const char *old_path, const char *new_path, AccessIdentity identity, void *fd_table_ptr) noexcept {
  if (!old_path || !new_path) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  auto *base = working_directory(fd_table_ptr);
  VfsError error = VfsError::NoEntry;
  // Like Linux link(), a final link in the existing path is linked itself.
  auto *source = resolve_path_locked(old_path, &error, base, identity, false);
  if (!source || !source->inode) {
    return -static_cast<long>(error);
  }
  if (source->inode->is_directory()) {
    return -static_cast<long>(VfsError::NotPermitted);
  }
  Dentry *parent = nullptr;
  char name[MAX_NAME_LEN + 1];
  u32 length = 0;
  if (long result = new_name_locked(new_path, parent, name, length, base, identity)) {
    return result;
  }
  auto *dir = parent->inode;
  if (source->inode->sb != dir->sb) {
    return -static_cast<long>(VfsError::CrossDevice);
  }
  if (!dir->inode_ops || !dir->inode_ops->link) {
    return -static_cast<long>(VfsError::NotPermitted);
  }
  return dir->inode_ops->link(dir, name, length, source->inode);
}

long do_getdents(void *fd_table_ptr, long fd, OutputBuffer buffer) noexcept {
  auto *table = static_cast<FdTable *>(fd_table_ptr);
  auto file = table ? table->acquire_file(fd) : FileRef{};
  if (!file) {
    return -static_cast<long>(VfsError::BadFd);
  }
  if (!buffer.valid()) {
    return -static_cast<long>(VfsError::BadAddress);
  }
  if (buffer.size() < sizeof(DirEntry)) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  auto *dir = file->inode;
  if (!dir || !dir->is_directory() || !file->dentry) {
    return -static_cast<long>(VfsError::NotDirectory);
  }
  if (file->pos < 0) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  // Reserve the final cookies for static mounts. Inodes from separate filesystems can coincide.
  constexpr i64 mount_base = 0x7fffffffffffffffLL - MAX_MOUNTS;
  DirEntry entry{};
  Dentry *child = nullptr;
  if (file->pos < 2) {
    child = file->dentry;
    entry.name[0] = '.';
    if (file->pos == 1) {
      auto *parent = child->parent ? child->parent : g_mount_table.parent_of_root(child);
      child = parent ? parent : child;
      entry.name[1] = '.';
    }
    entry.offset = file->pos + 1;
  } else if (file->pos < mount_base) {
    // Inode cookies survive compaction of the children array after a removal.
    const auto first_ino = static_cast<u64>(file->pos - 2);
    for (u32 index = 0; index < dir->child_count; ++index) {
      auto *candidate = dir->children[index];
      if (candidate->inode->ino >= first_ino && (!child || candidate->inode->ino < child->inode->ino) &&
          !g_mount_table.child_mount(file->dentry, candidate->name, candidate->name_len)) {
        child = candidate;
      }
    }
    if (child) {
      if (child->inode->ino > static_cast<u64>(mount_base - 3)) {
        return -static_cast<long>(VfsError::Overflow);
      }
      entry.offset = static_cast<i64>(child->inode->ino + 3);
      __builtin_memcpy(entry.name, child->name, child->name_len + 1);
    }
  }
  if (!child) {
    u32 slot = file->pos < mount_base ? 0 : static_cast<u32>(file->pos - mount_base);
    const auto *mount = g_mount_table.next_child(file->dentry, slot);
    if (!mount) {
      return 0;
    }
    if (mount->name_len > MAX_NAME_LEN) {
      return -static_cast<long>(VfsError::Overflow);
    }
    child = mount->root;
    entry.offset = mount_base + slot;
    __builtin_memcpy(entry.name, mount->path + mount->path_len - mount->name_len, mount->name_len);
  }
  entry.ino = child->inode->ino;
  entry.record_size = sizeof(entry);
  // DT_* wire values match the pinned mlibc dirent prefix; the internal
  // FileType enum has different ordinals and must be translated explicitly.
  switch (child->inode->type) {
  case FileType::Regular:
    entry.type = 8;
    break;
  case FileType::Directory:
    entry.type = 4;
    break;
  case FileType::CharDev:
    entry.type = 2;
    break;
  case FileType::BlockDev:
    entry.type = 6;
    break;
  case FileType::Fifo:
    entry.type = 1;
    break;
  case FileType::Socket:
    entry.type = 12;
    break;
  case FileType::Symlink:
    entry.type = 10;
    break;
  default:
    return -static_cast<long>(VfsError::IoError);
  }
  if (buffer.copy_from(0, &entry, sizeof(entry)) != sizeof(entry)) {
    return -static_cast<long>(VfsError::BadAddress);
  }
  file->pos = entry.offset; // A failed copyout leaves the entry available for retry.
  return sizeof(entry);
}

long do_fstat(void *fd_table_ptr, long fd, void *stat_buf) noexcept {
  if (fd_table_ptr == nullptr || stat_buf == nullptr) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  auto *fdt = static_cast<FdTable *>(fd_table_ptr);
  auto file = fdt->acquire_file(fd);
  if (!file) {
    return -static_cast<long>(VfsError::BadFd);
  }

  Inode *inode = file->inode;
  if (inode == nullptr) {
    return -static_cast<long>(VfsError::InvalidArg);
  }

  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  inode_stat(*inode, *static_cast<Stat *>(stat_buf));
  return 0;
}

long do_ioctl(void *fd_table_ptr, long fd, long command, u64 argument) noexcept {
  auto *fdt = static_cast<FdTable *>(fd_table_ptr);
  auto file = fdt ? fdt->acquire_file(fd) : FileRef{};
  if (!file) {
    return -static_cast<long>(VfsError::BadFd);
  }
  // Device operations accept a u32 command; reject high bits instead of silently
  // truncating a different userspace request into a supported 32-bit command.
  if (command < 0 || static_cast<u64>(command) > 0xffffffffULL) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  if (!file->f_ops || !file->f_ops->ioctl) {
    return -static_cast<long>(VfsError::NotTerminal);
  }
  return file->f_ops->ioctl(file.get(), static_cast<u32>(command), argument);
}

long do_fcntl(void *fd_table_ptr, long fd, long command, long argument) noexcept {
  auto *fdt = static_cast<FdTable *>(fd_table_ptr);
  // F_* command numbers use the Linux-style native ABI shared with mlibc;
  // 1030 requests the duplicate with FD_CLOEXEC already installed atomically.
  if (command == 0 || command == 1030) { // F_DUPFD / F_DUPFD_CLOEXEC
    const long result = fdt ? fdt->duplicate(fd, argument, command == 1030) : -static_cast<long>(VfsError::BadFd);
    if (result >= 0) {
      moss_validation_dup_selected(fdt);
    }
    return result;
  }
  auto file = fdt ? fdt->acquire_file(fd) : FileRef{};
  if (!file) {
    return -static_cast<long>(VfsError::BadFd);
  }
  switch (command) {
  case 1: // F_GETFD
    return fdt->descriptor_flags(fd);
  case 2: // F_SETFD
    return fdt->set_descriptor_flags(fd, argument);
  case 3: // F_GETFL
    return file->flags & (O_ACCMODE | O_APPEND | O_NONBLOCK);
  case 4: { // F_SETFL
    constexpr u32 mutable_flags = O_APPEND | O_NONBLOCK;
    if (argument & ~static_cast<long>(OPEN_FLAGS)) {
      return -static_cast<long>(VfsError::InvalidArg);
    }
    const u32 immutable = file->flags.load(memory_order_relaxed) & ~mutable_flags;
    file->flags.store(immutable | (static_cast<u32>(argument) & mutable_flags), memory_order_relaxed);
    return 0;
  }
  default:
    return -static_cast<long>(VfsError::NotImplemented);
  }
}

long do_dup(void *fd_table_ptr, long oldfd) noexcept {
  if (fd_table_ptr == nullptr) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  auto *fdt = static_cast<FdTable *>(fd_table_ptr);
  const long result = fdt->duplicate(oldfd);
  if (result >= 0) {
    moss_validation_dup_selected(fdt);
  }
  return result;
}

long do_dup2(void *fd_table_ptr, long oldfd, long newfd) noexcept {
  if (fd_table_ptr == nullptr) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  auto *fdt = static_cast<FdTable *>(fd_table_ptr);
  const long result = fdt->duplicate_to(oldfd, newfd);
  if (result >= 0) {
    moss_validation_dup_selected(fdt);
  }
  return result;
}

long do_pipe(void *fd_table_ptr, long *pipefd) noexcept {
  if (!pipefd) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  return do_pipe(fd_table_ptr, OutputBuffer::kernel(pipefd, 2 * sizeof(long)));
}

template <typename Descriptor> static long make_pipe(void *fd_table_ptr, OutputBuffer buffer, long flags) noexcept {
  if ((flags & ~static_cast<long>(O_NONBLOCK | O_CLOEXEC)) || !fd_table_ptr || buffer.size() < 2 * sizeof(Descriptor)) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  if (!buffer.valid()) {
    return -static_cast<long>(VfsError::BadAddress);
  }

  auto *fdt = static_cast<FdTable *>(fd_table_ptr);
  FdTable::Reservation first(*fdt);
  if (first.fd() < 0) {
    return first.fd();
  }
  FdTable::Reservation second(*fdt);
  if (second.fd() < 0) {
    return second.fd();
  }

  File *read_file = nullptr;
  File *write_file = nullptr;
  long ret = pipefs::create_pipe(read_file, write_file);
  if (ret < 0) {
    return ret;
  }
  if (flags & O_NONBLOCK) {
    read_file->flags |= O_NONBLOCK;
    write_file->flags |= O_NONBLOCK;
  }

  // A partial copy may expose numbers in user memory but installs neither fd.
  const Descriptor ends[2] = {static_cast<Descriptor>(first.fd()), static_cast<Descriptor>(second.fd())};
  moss_validation_pipe_copyout(fdt, ends[0], ends[1]);
  ret = buffer.copy_from(0, ends, sizeof(ends)) == sizeof(ends)
            ? first.install_pair(second, read_file, write_file, (flags & O_CLOEXEC) != 0)
            : -static_cast<long>(VfsError::BadAddress);
  release_file(read_file);
  release_file(write_file);
  if (ret == 0) {
    moss_validation_pipe_published(fdt);
  }
  return ret;
}

long do_pipe(void *fd_table_ptr, OutputBuffer buffer, long flags) noexcept {
  return make_pipe<long>(fd_table_ptr, buffer, flags);
}

long do_pipe2(void *fd_table_ptr, OutputBuffer buffer, long flags) noexcept {
  return make_pipe<int>(fd_table_ptr, buffer, flags);
}

} // namespace moss::kernel::vfs::syscall
