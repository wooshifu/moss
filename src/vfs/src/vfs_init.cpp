// MOSS VFS initialization — implementation
// Mounts root ramfs, devfs, and sets up stdio for PID 1.

module moss.vfs;

import moss.abi;
import moss.arch;
import moss.mm;
import moss.smart_ptr;

// Validation can exhaust/restore the real heap around this fallible allocation.
extern "C" [[gnu::weak, gnu::noinline]] void moss_validation_fd_clone(bool /*unused*/) noexcept {}

namespace moss::kernel::vfs {

// -- MountTable implementation --

long MountTable::mount(const char *path, SuperBlock *sb, Dentry *root) noexcept {
  if (count_ >= MAX_MOUNTS) {
    return -static_cast<long>(VfsError::NoMemory);
  }

  auto &entry = mounts_[count_];
  // Copy path
  u32 len = 0;
  while (path[len] != '\0' && len < MAX_PATH_LEN - 1) {
    entry.path[len] = path[len];
    ++len;
  }
  entry.path[len] = '\0';
  entry.path_len = len;
  entry.parent = nullptr;
  entry.name_len = 0;
  if (len > 1) {
    u32 name_start = len;
    while (name_start && path[name_start - 1] != '/') {
      --name_start;
    }
    char parent_path[MAX_PATH_LEN];
    __builtin_memcpy(parent_path, path, name_start);
    parent_path[name_start] = 0;
    entry.parent = resolve_path_locked(parent_path);
    if (!entry.parent || !entry.parent->inode || !entry.parent->inode->is_directory()) {
      return -static_cast<long>(VfsError::NotDirectory);
    }
    entry.parent->ref();
    entry.name_len = len - name_start;
  }
  entry.sb = sb;
  entry.root = root;
  entry.active = true;
  ++count_;
  return 0;
}

bool MountTable::lookup(const char *path, MountLookupResult &result) noexcept {
  // Find the deepest (longest prefix) matching mount point
  u32 best_len = 0;
  MountEntry *best = nullptr;

  for (u32 i = 0; i < count_; ++i) {
    if (!mounts_[i].active) {
      continue;
    }

    auto &m = mounts_[i];
    // Check if path starts with mount path
    bool match = true;
    for (u32 j = 0; j < m.path_len; ++j) {
      if (path[j] == '\0' || path[j] != m.path[j]) {
        match = false;
        break;
      }
    }

    // Ensure the match is at a path boundary:
    // Root "/" matches everything; others need exact boundary (end of string or '/').
    if (match && m.path_len > best_len &&
        ((m.path_len == 1 && m.path[0] == '/') || path[m.path_len] == '\0' || path[m.path_len] == '/')) {
      best_len = m.path_len;
      best = &m;
    }
  }

  if (best == nullptr) {
    return false;
  }

  result.mount = best;
  // Compute residual: skip mount prefix and leading '/'
  const char *r = path + best_len;
  if (*r == '/') {
    ++r;
  }
  result.residual = r;
  u32 rlen = 0;
  while (r[rlen] != '\0') {
    ++rlen;
  }
  result.residual_len = rlen;
  return true;
}

// -- DentryCache implementation --

void DentryCache::init() noexcept {
  for (u32 i = 0; i < CACHE_SIZE; ++i) {
    slots_[i] = nullptr;
  }
}

u32 DentryCache::hash(const Dentry *parent, const char *name, u32 name_len) noexcept {
  // FNV-1a's 32-bit offset basis (2166136261) and prime (16777619).
  // Hash all eight bytes of the 64-bit parent identity, then name bytes;
  // 0xFF and shifts by 8 extract each byte without conflating equal names.
  u32 h = 2166136261U;
  // Mix in parent address
  auto addr = reinterpret_cast<u64>(parent);
  for (u32 i = 0; i < 8; ++i) {
    h ^= static_cast<u32>(addr & 0xFF);
    h *= 16777619U;
    addr >>= 8;
  }
  // Mix in name
  for (u32 i = 0; i < name_len; ++i) {
    h ^= static_cast<u32>(static_cast<u8>(name[i]));
    h *= 16777619U;
  }
  return h % CACHE_SIZE;
}

void DentryCache::insert(Dentry *dentry) noexcept {
  if (dentry == nullptr) {
    return;
  }
  u32 idx = hash(dentry->parent, dentry->name, dentry->name_len);
  // Simple open addressing: find next free slot
  for (u32 i = 0; i < CACHE_SIZE; ++i) {
    u32 slot = (idx + i) % CACHE_SIZE;
    if (slots_[slot] == nullptr) {
      slots_[slot] = dentry;
      return;
    }
  }
  // Cache full — silently drop (non-fatal)
}

Dentry *DentryCache::lookup(const Dentry *parent, const char *name, u32 name_len) noexcept {
  u32 idx = hash(parent, name, name_len);
  for (u32 i = 0; i < CACHE_SIZE; ++i) {
    u32 slot = (idx + i) % CACHE_SIZE;
    Dentry *d = slots_[slot];
    if (d == nullptr) {
      continue; // A deletion can leave a hole before a colliding live entry.
    }
    if (d->parent == parent && d->name_len == name_len) {
      // Compare names
      bool eq = true;
      for (u32 j = 0; j < name_len; ++j) {
        if (d->name[j] != name[j]) {
          eq = false;
          break;
        }
      }
      if (eq) {
        return d;
      }
    }
  }
  return nullptr;
}

void DentryCache::remove(Dentry *dentry) noexcept {
  // ponytail: scan the bounded 256-slot cache; use tombstones if miss cost matters.
  for (auto &slot : slots_) {
    if (slot == dentry) {
      slot = nullptr;
    }
  }
}

// -- Inode / Dentry / File pool allocators --

// Fixed 256-slot pools avoid allocating namespace metadata on tree updates.
// Their exact capacity derivation is not recorded; unlinked retained entries
// still occupy slots, so workload limits differ from visible directory size.
static constexpr u32 MAX_INODES = 256;
static constexpr u32 MAX_DENTRIES = 256;

static Inode g_inode_pool[MAX_INODES];
static bool g_inode_used[MAX_INODES];
static containers::IrqSpinLock inode_pool_lock;

static Dentry g_dentry_pool[MAX_DENTRIES];
static bool g_dentry_used[MAX_DENTRIES];
static Dentry *find_dentry_for_inode(Inode *inode) noexcept;

static File g_file_pool[MAX_FILES];
static bool g_file_used[MAX_FILES];
static bool g_file_pool_initialized = false;
static containers::IrqSpinLock file_pool_lock;

u32 file_pool_usage() noexcept {
  containers::LockGuard<containers::IrqSpinLock> guard(file_pool_lock);
  u32 files = 0;
  for (bool used : g_file_used) {
    if (used) {
      ++files;
    }
  }
  return files;
}

PoolUsage pool_usage() noexcept {
  containers::LockGuard<containers::IrqSpinLock> namespace_guard(namespace_lock);
  containers::LockGuard<containers::IrqSpinLock> inode_guard(inode_pool_lock);
  PoolUsage usage;
  for (bool used : g_inode_used) {
    if (used) {
      ++usage.inodes;
    }
  }
  for (bool used : g_dentry_used) {
    if (used) {
      ++usage.dentries;
    }
  }
  usage.files = file_pool_usage();
  return usage;
}

Inode *alloc_inode() noexcept {
  containers::LockGuard<containers::IrqSpinLock> guard(inode_pool_lock);
  u32 slot = 0;
  while (slot < MAX_INODES && g_inode_used[slot]) {
    ++slot;
  }
  if (slot == MAX_INODES) {
    return nullptr;
  }
  g_inode_used[slot] = true;
  auto *inode = &g_inode_pool[slot];
  // Zero-initialize
  inode->ino = INVALID_INO;
  inode->type = FileType::Regular;
  inode->mode = 0;
  inode->nlink = 1;
  inode->uid = inode->gid = 0;
  inode->size = 0;
  inode->rdev = NO_DEVICE;
  inode->sb = nullptr;
  inode->file_ops = nullptr;
  inode->inode_ops = nullptr;
  inode->data = nullptr;
  inode->private_data = nullptr;
  inode->data_capacity = 0;
  inode->ramfs_mutable = false;
  inode->child_count = 0;
  for (u32 i = 0; i < Inode::MAX_CHILDREN; ++i) {
    inode->children[i] = nullptr;
  }
  inode->ref_count = 1;
  return inode;
}

using SharedStorage = shared_ptr<mm::SharedPages>;

// Keep the static inode pool trivially destructible. Only mapped ramfs files need an owner.
static SharedStorage *shared_storage(const Inode &inode) noexcept {
  return inode.ramfs_mutable ? static_cast<SharedStorage *>(inode.private_data) : nullptr;
}

static void release_storage(Inode &inode) noexcept {
  if (auto *owner = shared_storage(inode)) {
    delete owner;
    inode.private_data = nullptr;
  } else if (inode.ramfs_mutable && inode.data) {
    (void)mm::RuntimeHeapAllocator::deallocate(const_cast<u8 *>(inode.data), inode.data_capacity);
    inode.data = nullptr;
    inode.data_capacity = 0;
  }
}

static void free_inode(Inode *inode) noexcept {
  containers::LockGuard<containers::IrqSpinLock> guard(inode_pool_lock);
  if (inode && inode->ref_count == 0) {
    release_storage(*inode);
    g_inode_used[static_cast<usize>(inode - g_inode_pool)] = false;
  }
}

Dentry *alloc_dentry(const char *name, u32 name_len, Inode *inode, Dentry *parent) noexcept {
  u32 slot = 0;
  while (slot < MAX_DENTRIES && g_dentry_used[slot]) {
    ++slot;
  }
  if (slot == MAX_DENTRIES) {
    return nullptr;
  }
  if (name_len > MAX_NAME_LEN) {
    return nullptr;
  }
  if (parent && (!parent->inode || parent->inode->child_count == Inode::MAX_CHILDREN)) {
    return nullptr;
  }

  g_dentry_used[slot] = true;
  auto *d = &g_dentry_pool[slot];
  // Copy name
  for (u32 i = 0; i < name_len; ++i) {
    d->name[i] = name[i];
  }
  d->name[name_len] = '\0';
  d->name_len = name_len;
  d->inode = inode;
  d->parent = parent;
  d->ref_count = 1;

  // Register in parent's children list
  if (parent != nullptr && parent->inode != nullptr) {
    parent->ref();
    auto *pi = parent->inode;
    if (pi->child_count < Inode::MAX_CHILDREN) {
      pi->children[pi->child_count++] = d;
    }
  }

  // Insert into dcache
  g_dcache.insert(d);

  return d;
}

void release_dentry(Dentry *dentry) noexcept {
  while (dentry) {
    dentry->unref();
    if (dentry->ref_count) {
      return;
    }
    auto *parent = dentry->parent;
    if (dentry->inode) {
      dentry->inode->unref();
      free_inode(dentry->inode);
    }
    g_dentry_used[static_cast<usize>(dentry - g_dentry_pool)] = false;
    dentry->inode = nullptr;
    dentry->parent = nullptr;
    dentry = parent;
  }
}

File *alloc_file() noexcept {
  containers::LockGuard<containers::IrqSpinLock> guard(file_pool_lock);
  if (!g_file_pool_initialized) {
    for (u32 i = 0; i < MAX_FILES; ++i) {
      g_file_used[i] = false;
    }
    g_file_pool_initialized = true;
  }
  for (u32 i = 0; i < MAX_FILES; ++i) {
    if (!g_file_used[i]) {
      g_file_used[i] = true;
      auto *f = &g_file_pool[i];
      f->inode = nullptr;
      f->dentry = nullptr;
      f->f_ops = nullptr;
      f->flags = 0;
      f->pos = 0;
      f->private_data = nullptr;
      f->ref_count = 1;
      return f;
    }
  }
  return nullptr;
}

void free_file(File *file) noexcept {
  containers::LockGuard<containers::IrqSpinLock> guard(file_pool_lock);
  if (file == nullptr) {
    return;
  }
  auto offset = static_cast<u32>(file - g_file_pool);
  if (offset < MAX_FILES) {
    g_file_used[offset] = false;
  }
}

// -- FdTable implementation --

void release_file(File *f) noexcept {
  if (f == nullptr) {
    return;
  }
  // Only the thread performing the 1 -> 0 transition may touch the endpoint
  // afterward. A separate count load could observe another closer's zero.
  if (f->unref()) {
    // Call filesystem release if available
    if (f->f_ops != nullptr && f->f_ops->release != nullptr) {
      f->f_ops->release(f);
    }
    {
      containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
      if (f->inode != nullptr) {
        f->inode->unref();
        free_inode(f->inode);
      }
      release_dentry(f->dentry);
    }
    free_file(f);
  }
}

FdTable *FdTable::clone() const noexcept {
  moss_validation_fd_clone(true);
  auto storage = mm::RuntimeHeapAllocator::allocate(sizeof(FdTable));
  moss_validation_fd_clone(false);
  if (!storage) {
    return nullptr;
  }
  auto *table = new (*storage) FdTable();
  table->init();
  {
    containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
    table->set_working_directory(cwd_);
  }
  containers::LockGuard<containers::IrqSpinLock> guard(lock_);
  for (u32 i = 0; i < MAX_FDS; ++i) {
    if (fds_[i] != nullptr) {
      table->fds_[i] = fds_[i];
      table->cloexec_[i] = cloexec_[i];
      fds_[i]->ref();
    }
  }
  return table;
}

FdTable::~FdTable() noexcept {
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  release_dentry(cwd_);
}

namespace {
struct IoWaiter {
  void *thread;
  IoWaiter *next;
};

// Keep IRQs masked across releasing the event lock and saving the sleeper's
// context. Each waiter lives on its owner's stack; blocking allocates nothing.
struct IoGuard {
  bool restore_irqs;
  containers::IrqSpinLock &lock;
  explicit IoGuard(containers::IrqSpinLock &event_lock) : restore_irqs(arch::interrupts_enabled()), lock(event_lock) {
    arch::disable_interrupts();
    lock.lock();
  }
  ~IoGuard() {
    lock.unlock();
    if (restore_irqs) {
      arch::enable_interrupts();
    }
  }
  long wait(IoWaiter *&head) {
    void *thread = moss::abi::bridge::moss_prepare_io_wait();
    if (!thread) {
      return -static_cast<long>(VfsError::NotSupported);
    }
    IoWaiter waiter{.thread = thread, .next = head};
    head = &waiter;
    lock.unlock();
    moss::abi::bridge::moss_commit_io_wait();
    lock.lock();
    // Wakeup borrows the node; only its sleeping owner removes it under the
    // lock before returning, so no list pointer can outlive this stack frame.
    auto **link = &head;
    while (*link != &waiter) {
      link = &(*link)->next;
    }
    *link = waiter.next;
    return moss::abi::bridge::moss_io_wait_interrupted() ? -static_cast<long>(VfsError::Interrupted) : 0;
  }
};

static void wake_waiters(IoWaiter *head) noexcept {
  for (auto *waiter = head; waiter; waiter = waiter->next) {
    moss::abi::bridge::moss_wake_io_waiter(waiter->thread);
  }
}

} // namespace

// ====================================================================
// pipefs implementation — anonymous pipes with 4KB ring buffer
// ====================================================================

namespace pipefs {

/// Pipe internal state — 4KB ring buffer shared between read and write ends.
struct PipeState {
  containers::IrqSpinLock lock;
  IoWaiter *read_waiters;
  IoWaiter *write_waiters;
  u8 buffer[PIPE_BUF_SIZE];
  u32 read_pos;
  u32 write_pos;
  u32 count;   // bytes currently in buffer
  u32 readers; // number of open read-end File objects
  u32 writers; // number of open write-end File objects
};

// 64 simultaneous pipe states reserve 256 KiB of ring payload statically.
// The exact slot budget is not documented; exhausting it returns ENOMEM.
static constexpr u32 MAX_PIPES = 64;
static PipeState g_pipe_pool[MAX_PIPES];
static bool g_pipe_used[MAX_PIPES];
static containers::IrqSpinLock g_pipe_pool_lock;

static PipeState *alloc_pipe_state() noexcept {
  containers::LockGuard<containers::IrqSpinLock> guard(g_pipe_pool_lock);
  for (u32 i = 0; i < MAX_PIPES; ++i) {
    if (!g_pipe_used[i]) {
      g_pipe_used[i] = true;
      auto *ps = &g_pipe_pool[i];
      ps->read_pos = 0;
      ps->write_pos = 0;
      ps->count = 0;
      ps->readers = 0;
      ps->writers = 0;
      ps->read_waiters = nullptr;
      ps->write_waiters = nullptr;
      return ps;
    }
  }
  return nullptr;
}

static void free_pipe_state(PipeState *ps) noexcept {
  if (ps == nullptr) {
    return;
  }
  auto offset = static_cast<u32>(ps - g_pipe_pool);
  containers::LockGuard<containers::IrqSpinLock> guard(g_pipe_pool_lock);
  if (offset < MAX_PIPES) {
    g_pipe_used[offset] = false;
  }
}

// -- Pipe read-end file operations --

static long pipe_read_release(File *file) noexcept {
  if (file == nullptr || file->private_data == nullptr) {
    return 0;
  }
  auto *ps = static_cast<PipeState *>(file->private_data);
  IoGuard guard(ps->lock);
  if (ps->readers > 0) {
    --ps->readers;
  }
  wake_waiters(ps->write_waiters);
  // Free PipeState when both ends are closed
  if (ps->readers == 0 && ps->writers == 0) {
    free_pipe_state(ps);
  }
  return 0;
}

static long pipe_read(File *file, OutputBuffer buffer) noexcept {
  if (file == nullptr || file->private_data == nullptr) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  auto *ps = static_cast<PipeState *>(file->private_data);
  IoGuard guard(ps->lock);
  if (buffer.size() == 0) {
    return 0;
  }

  while (ps->count == 0) {
    if (ps->writers == 0) {
      return 0;
    }
    if (file->flags & O_NONBLOCK) {
      return -static_cast<long>(VfsError::WouldBlock);
    }
    if (long error = guard.wait(ps->read_waiters)) {
      return error;
    }
  }

  // Read up to min(count, available)
  usize count = buffer.size();
  usize avail = ps->count;
  if (count > avail) {
    count = avail;
  }

  usize copied = 0;
  // Copy one byte before consuming it: a user fault must leave the unread
  // suffix in the ring and return any successfully delivered prefix.
  for (; copied < count; ++copied) {
    if (buffer.copy_from(copied, &ps->buffer[ps->read_pos], 1) != 1) {
      break;
    }
    ps->read_pos = (ps->read_pos + 1) % PIPE_BUF_SIZE;
  }
  ps->count -= static_cast<u32>(copied);
  if (copied) {
    wake_waiters(ps->write_waiters);
  }

  return !copied && count ? -static_cast<long>(VfsError::BadAddress) : static_cast<long>(copied);
}

static long pipe_read_write([[maybe_unused]] File *file, [[maybe_unused]] InputBuffer buffer) noexcept {
  return -static_cast<long>(VfsError::BadFd); // cannot write to read end
}

static long pipe_lseek([[maybe_unused]] File *file, [[maybe_unused]] i64 offset,
                       [[maybe_unused]] SeekWhence whence) noexcept {
  return -static_cast<long>(VfsError::IsPipe);
}

static const FileOps g_pipe_read_fops = {
    .open = nullptr,
    .release = pipe_read_release,
    .read = pipe_read,
    .write = pipe_read_write,
    .lseek = pipe_lseek,
    .ioctl = nullptr,
};

// -- Pipe write-end file operations --

static long pipe_write_release(File *file) noexcept {
  if (file == nullptr || file->private_data == nullptr) {
    return 0;
  }
  auto *ps = static_cast<PipeState *>(file->private_data);
  IoGuard guard(ps->lock);
  if (ps->writers > 0) {
    --ps->writers;
  }
  wake_waiters(ps->read_waiters);
  if (ps->readers == 0 && ps->writers == 0) {
    free_pipe_state(ps);
  }
  return 0;
}

static long pipe_write(File *file, InputBuffer buffer) noexcept {
  if (file == nullptr || file->private_data == nullptr) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  auto *ps = static_cast<PipeState *>(file->private_data);
  IoGuard guard(ps->lock);

  // Reserve the whole small write under the pipe lock. Larger writes can stream.
  const usize needed = buffer.size() <= PIPE_BUF_SIZE ? buffer.size() : 1;
  usize written = 0;
  while (written < buffer.size()) {
    if (ps->readers == 0) {
      moss::abi::bridge::moss_signal_broken_pipe();
      return written ? static_cast<long>(written) : -static_cast<long>(VfsError::BrokenPipe);
    }

    const usize free_space = PIPE_BUF_SIZE - ps->count;
    if (free_space < needed) {
      if (file->flags & O_NONBLOCK) {
        return written ? static_cast<long>(written) : -static_cast<long>(VfsError::WouldBlock);
      }
      if (long error = guard.wait(ps->write_waiters)) {
        return written ? static_cast<long>(written) : error;
      }
      continue;
    }

    // Publish both spans together on wrap, or just the valid prefix on a fault.
    const usize count = moss::min(buffer.size() - written, free_space);
    const usize first = moss::min<usize>(count, PIPE_BUF_SIZE - ps->write_pos);
    usize copied = buffer.copy_to(written, &ps->buffer[ps->write_pos], first);
    if (copied == first && first < count) {
      copied += buffer.copy_to(written + first, ps->buffer, count - first);
    }
    ps->write_pos = (ps->write_pos + static_cast<u32>(copied)) % PIPE_BUF_SIZE;
    ps->count += static_cast<u32>(copied);
    written += copied;
    if (copied) {
      wake_waiters(ps->read_waiters);
    }
    if (copied != count) {
      return written ? static_cast<long>(written) : -static_cast<long>(VfsError::BadAddress);
    }
  }
  return static_cast<long>(written);
}

static long pipe_write_read([[maybe_unused]] File *file, [[maybe_unused]] OutputBuffer buffer) noexcept {
  return -static_cast<long>(VfsError::BadFd); // cannot read from write end
}

static const FileOps g_pipe_write_fops = {
    .open = nullptr,
    .release = pipe_write_release,
    .read = pipe_write_read,
    .write = pipe_write,
    .lseek = pipe_lseek,
    .ioctl = nullptr,
};

// -- Pipe inode (shared between read/write ends) --

// Legacy namespace base for anonymous pipe identities; 10000 is not a
// capacity or wire tag. The reason for this exact starting value is unrecorded.
static constexpr InodeNumber PIPEFS_BASE_INO = 10000;
static InodeNumber g_pipefs_next_ino = PIPEFS_BASE_INO;

long create_pipe(File *&read_file, File *&write_file) noexcept {
  // 1. Allocate pipe state
  PipeState *ps = alloc_pipe_state();
  if (ps == nullptr) {
    return -static_cast<long>(VfsError::NoMemory);
  }

  // 2. Allocate shared pipe inode
  Inode *pipe_inode = alloc_inode();
  if (pipe_inode == nullptr) {
    free_pipe_state(ps);
    return -static_cast<long>(VfsError::NoMemory);
  }
  pipe_inode->ino = g_pipefs_next_ino++;
  pipe_inode->type = FileType::Fifo;
  pipe_inode->mode = S_IFIFO | S_IRUSR | S_IWUSR;
  pipe_inode->private_data = ps;
  // Anonymous inodes have no directory owner: only the two File endpoints
  // hold references. The final close returns their inode slot to the pool.
  pipe_inode->ref_count = 0;

  // 3. Allocate read-end File
  read_file = alloc_file();
  if (read_file == nullptr) {
    free_inode(pipe_inode);
    free_pipe_state(ps);
    return -static_cast<long>(VfsError::NoMemory);
  }
  read_file->inode = pipe_inode;
  read_file->f_ops = &g_pipe_read_fops;
  read_file->flags = O_RDONLY;
  read_file->private_data = ps;
  pipe_inode->ref();
  ps->readers = 1;

  // 4. Allocate write-end File
  write_file = alloc_file();
  if (write_file == nullptr) {
    pipe_inode->unref();
    free_inode(pipe_inode);
    free_file(read_file);
    read_file = nullptr;
    free_pipe_state(ps);
    return -static_cast<long>(VfsError::NoMemory);
  }
  write_file->inode = pipe_inode;
  write_file->f_ops = &g_pipe_write_fops;
  write_file->flags = O_WRONLY;
  write_file->private_data = ps;
  pipe_inode->ref();
  ps->writers = 1;

  return 0;
}

} // namespace pipefs

// ====================================================================
// devfs implementation — /dev/console, /dev/null, /dev/zero
// ====================================================================

namespace devfs {

namespace uart = moss::kernel::hal::uart;

// -- Inode number assignments --
// Fixed devfs identities distinguish the root and its three devices. The exact
// 100-based numbering is unrecorded; filesystem identity also includes st_dev.
static constexpr InodeNumber DEVFS_ROOT_INO = 100;
static constexpr InodeNumber DEVFS_CONSOLE_INO = 101;
static constexpr InodeNumber DEVFS_NULL_INO = 102;
static constexpr InodeNumber DEVFS_ZERO_INO = 103;

// -- /dev/console file operations --

static long console_open([[maybe_unused]] File *file, [[maybe_unused]] Inode *inode,
                         [[maybe_unused]] u32 flags) noexcept {
  return 0;
}

static long console_release([[maybe_unused]] File *file) noexcept { return 0; }

static long console_read(File *file, OutputBuffer buffer) noexcept {
  // Console input is line-buffered with echo. ARM64/x64 read from an RX ring
  // filled by UART interrupts; RISC-V polls the 16550 between idle waits.
  // Actual host CPU usage while waiting depends on the platform.
  const usize count = buffer.size();
  usize pos = 0;
  const bool nonblocking = (file->flags & O_NONBLOCK) != 0;
  while (pos < count) {
    int ch = nonblocking ? moss::abi::bridge::console_try_getc() : moss::abi::bridge::console_getc_blocking();
    if (ch < 0) {
      if (nonblocking) {
        return pos ? static_cast<long>(pos) : -static_cast<long>(VfsError::WouldBlock);
      }
      if (moss::abi::bridge::moss_io_wait_interrupted()) {
        return pos ? static_cast<long>(pos) : -static_cast<long>(VfsError::Interrupted);
      }
      continue;
    }

    // Handle backspace (DEL=0x7F or BS=0x08)
    if (ch == 0x7F || ch == 0x08) {
      if (pos > 0) {
        --pos;
        uart::putc('\b');
        uart::putc(' ');
        uart::putc('\b');
      }
      continue;
    }

    // Handle Ctrl+C → discard line, print "^C\n", restart
    if (ch == 0x03) {
      uart::putc('^');
      uart::putc('C');
      uart::putc('\r');
      uart::putc('\n');
      pos = 0;
      continue;
    }

    // Handle Enter (CR or LF)
    if (ch == '\r' || ch == '\n') {
      const u8 newline = '\n';
      if (buffer.copy_from(pos, &newline, 1) != 1) {
        return pos ? static_cast<long>(pos) : -static_cast<long>(VfsError::BadAddress);
      }
      ++pos;
      uart::putc('\r');
      uart::putc('\n');
      break;
    }

    // Echo printable characters and store in buffer
    const auto byte = static_cast<u8>(ch);
    if (buffer.copy_from(pos, &byte, 1) != 1) {
      return pos ? static_cast<long>(pos) : -static_cast<long>(VfsError::BadAddress);
    }
    uart::putc(static_cast<char>(ch));
    ++pos;
  }

  return static_cast<long>(pos);
}

static long console_write(File *file, InputBuffer buffer) noexcept {
  if (!buffer.size()) {
    return 0;
  }
  // All opens share the UART. Keep ownership while copying and transmitting, but
  // hold the event lock only for handoff so that RX interrupts can still run.
  static containers::IrqSpinLock writer_lock;
  static IoWaiter *waiters = nullptr;
  static bool writing = false;
  {
    IoGuard guard(writer_lock);
    while (writing) {
      if (file->flags & O_NONBLOCK) {
        return -static_cast<long>(VfsError::WouldBlock);
      }
      if (long error = guard.wait(waiters)) {
        return error;
      }
    }
    writing = true;
  }
  const bool restore_irqs = arch::interrupts_enabled();
  arch::enable_interrupts();
  const usize count = buffer.size();
  long result = static_cast<long>(count);
  for (usize i = 0; i < count; ++i) {
    char c = 0;
    if (buffer.copy_to(i, &c, 1) != 1) {
      result = i ? static_cast<long>(i) : -static_cast<long>(VfsError::BadAddress);
      break;
    }
    if (c == '\n') {
      uart::putc('\r');
    }
    uart::putc(c);
  }
  if (!restore_irqs) {
    arch::disable_interrupts();
  }
  {
    IoGuard guard(writer_lock);
    writing = false;
    wake_waiters(waiters);
  }
  return result;
}

static long console_lseek([[maybe_unused]] File *file, [[maybe_unused]] i64 offset,
                          [[maybe_unused]] SeekWhence whence) noexcept {
  return -static_cast<long>(VfsError::IsPipe); // not seekable
}

static long console_ioctl(File *file, u32 command, u64 argument) noexcept {
  if (command == MOSS_IOCTL_TRY_GETC) {
    if (argument) {
      return -static_cast<long>(VfsError::InvalidArg);
    }
    if ((file->flags & O_ACCMODE) == O_WRONLY) {
      return -static_cast<long>(VfsError::BadFd);
    }
    const int byte = moss::abi::bridge::console_try_getc();
    return byte < 0 ? -static_cast<long>(VfsError::WouldBlock) : byte;
  }
  if (command != MOSS_IOCTL_ISATTY) {
    return -static_cast<long>(VfsError::NotTerminal);
  }
  return argument ? -static_cast<long>(VfsError::InvalidArg) : 0;
}

static const FileOps g_console_fops = {
    .open = console_open,
    .release = console_release,
    .read = console_read,
    .write = console_write,
    .lseek = console_lseek,
    .ioctl = console_ioctl,
};

// -- /dev/null file operations --

static long null_read([[maybe_unused]] File *file, [[maybe_unused]] OutputBuffer buffer) noexcept {
  return 0; // EOF
}

static long null_write([[maybe_unused]] File *file, InputBuffer buffer) noexcept {
  return static_cast<long>(buffer.size()); // discard without accessing the source
}

static const FileOps g_null_fops = {
    .open = console_open,
    .release = console_release,
    .read = null_read,
    .write = null_write,
    .lseek = console_lseek,
    .ioctl = nullptr,
};

// -- /dev/zero file operations --

static long zero_read([[maybe_unused]] File *file, OutputBuffer buffer) noexcept {
  // Reuse a 128-byte zero chunk so a large read does not grow the kernel stack
  // with the request size. The exact chunk-size performance basis is unrecorded.
  const u8 zeros[128]{};
  usize copied = 0;
  const usize count = buffer.size();
  while (copied < count) {
    usize chunk = count - copied;
    if (chunk > sizeof(zeros)) {
      chunk = sizeof(zeros);
    }
    const usize done = buffer.copy_from(copied, zeros, chunk);
    copied += done;
    if (done != chunk) {
      break;
    }
  }
  return !copied && count ? -static_cast<long>(VfsError::BadAddress) : static_cast<long>(copied);
}

static const FileOps g_zero_fops = {
    .open = console_open,
    .release = console_release,
    .read = zero_read,
    .write = null_write, // discard writes
    .lseek = console_lseek,
    .ioctl = nullptr,
};

// -- devfs directory inode_ops --

static Dentry *devfs_lookup(Inode *dir, const char *name, u32 name_len) noexcept;

static const InodeOps g_devfs_dir_iops = {
    .lookup = devfs_lookup,
    .create = nullptr,
};

// -- Static storage for devfs objects --
static SuperBlock g_devfs_sb;
static bool g_devfs_initialized = false;

static Dentry *devfs_lookup(Inode *dir, const char *name, u32 name_len) noexcept {
  // Linear scan of children
  for (u32 i = 0; i < dir->child_count; ++i) {
    Dentry *d = dir->children[i];
    if (d != nullptr && d->name_len == name_len) {
      bool eq = true;
      for (u32 j = 0; j < name_len; ++j) {
        if (d->name[j] != name[j]) {
          eq = false;
          break;
        }
      }
      if (eq) {
        return d;
      }
    }
  }
  return nullptr;
}

SuperBlock *devfs_init() noexcept {
  if (g_devfs_initialized) {
    return &g_devfs_sb;
  }

  // Create devfs superblock
  g_devfs_sb.fs_name = "devfs";
  g_devfs_sb.device = 2; // Fixed filesystem ID distinct from ramfs (1), never a kernel pointer.
  g_devfs_sb.block_size = PAGE_SIZE;
  g_devfs_sb.fs_private = nullptr;

  // Root directory inode for /dev
  Inode *root_inode = alloc_inode();
  if (root_inode == nullptr) {
    return nullptr;
  }
  root_inode->ino = DEVFS_ROOT_INO;
  root_inode->type = FileType::Directory;
  root_inode->mode = S_IFDIR | S_IRWXU | S_IRGRP | S_IXGRP | S_IROTH | S_IXOTH;
  root_inode->sb = &g_devfs_sb;
  root_inode->inode_ops = &g_devfs_dir_iops;

  // Root dentry for /dev
  Dentry *root_dentry = alloc_dentry("dev", 3, root_inode, nullptr);
  if (root_dentry == nullptr) {
    return nullptr;
  }

  g_devfs_sb.root_inode = root_inode;

  // -- Create /dev/console --
  Inode *console_inode = alloc_inode();
  if (console_inode == nullptr) {
    return nullptr;
  }
  console_inode->ino = DEVFS_CONSOLE_INO;
  console_inode->type = FileType::CharDev;
  console_inode->mode = S_IFCHR | S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP;
  console_inode->sb = &g_devfs_sb;
  console_inode->file_ops = &g_console_fops;
  auto *console_d = alloc_dentry("console", 7, console_inode, root_dentry);
  if (console_d == nullptr) {
    return nullptr;
  }

  // -- Create /dev/null --
  Inode *null_inode = alloc_inode();
  if (null_inode == nullptr) {
    return nullptr;
  }
  null_inode->ino = DEVFS_NULL_INO;
  null_inode->type = FileType::CharDev;
  null_inode->mode = S_IFCHR | S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH | S_IWOTH;
  null_inode->sb = &g_devfs_sb;
  null_inode->file_ops = &g_null_fops;
  auto *null_d = alloc_dentry("null", 4, null_inode, root_dentry);
  if (null_d == nullptr) {
    return nullptr;
  }

  // -- Create /dev/zero --
  Inode *zero_inode = alloc_inode();
  if (zero_inode == nullptr) {
    return nullptr;
  }
  zero_inode->ino = DEVFS_ZERO_INO;
  zero_inode->type = FileType::CharDev;
  zero_inode->mode = S_IFCHR | S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH | S_IWOTH;
  zero_inode->sb = &g_devfs_sb;
  zero_inode->file_ops = &g_zero_fops;
  auto *zero_d = alloc_dentry("zero", 4, zero_inode, root_dentry);
  if (zero_d == nullptr) {
    return nullptr;
  }

  // RX must be ready before userspace can print a prompt. Lazy initialization
  // on the first read resets the PL011 FIFO and discards already-typed input.
  moss::abi::bridge::console_rx_init();
  g_devfs_initialized = true;
  return &g_devfs_sb;
}

const FileOps &console_file_ops() noexcept { return g_console_fops; }

} // namespace devfs

// ====================================================================
// ramfs implementation — immutable CPIO files and mutable runtime-created files
// ====================================================================

namespace ramfs {

namespace initramfs = moss::kernel::initramfs;
namespace log = moss::kernel::logging;

static constexpr InodeNumber RAMFS_ROOT_INO = 1;

// -- ramfs regular file operations --

static usize transfer_pages(const mm::SharedPages &storage, usize position, usize count, auto copy) noexcept {
  usize done = 0;
  while (done < count) {
    const usize offset = (position + done) % PAGE_SIZE;
    const usize page = (position + done) / PAGE_SIZE;
    const usize chunk = count - done < PAGE_SIZE - offset ? count - done : PAGE_SIZE - offset;
    auto *data = reinterpret_cast<u8 *>(phys_to_virt(storage.pages()[page]));
    const usize copied = copy(done, data + offset, chunk);
    done += copied;
    if (copied != chunk) {
      break;
    }
  }
  return done;
}

usize read_locked(const Inode &inode, usize position, OutputBuffer buffer) noexcept {
  if (position >= inode.size) {
    return 0;
  }
  const usize available = inode.size - position;
  const usize count = buffer.size() < available ? buffer.size() : available;
  if (const auto *owner = shared_storage(inode)) {
    return transfer_pages(**owner, position, count,
                          [&](usize done, const u8 *data, usize chunk) { return buffer.copy_from(done, data, chunk); });
  }
  return inode.data ? buffer.copy_from(0, inode.data + position, count) : 0;
}

static long ramfs_read(File *file, OutputBuffer buffer) noexcept {
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  if (file == nullptr || file->inode == nullptr) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  const auto pos = static_cast<usize>(file->pos);
  const usize copied = read_locked(*file->inode, pos, buffer);
  file->pos += static_cast<i64>(copied);
  return !copied && buffer.size() && pos < file->inode->size ? -static_cast<long>(VfsError::BadAddress)
                                                             : static_cast<long>(copied);
}

// Keep the old bytes published until allocation and any first user copy succeed.
static u8 *prepare_data(const Inode &inode, usize end, usize &capacity) noexcept {
  capacity = inode.data_capacity;
  if (end <= capacity) {
    return const_cast<u8 *>(inode.data);
  }
  // Both callers bound end to a signed file offset. Double only below half that limit.
  if (capacity <= 0x3fffffffffffffffULL) {
    capacity *= 2;
  }
  if (capacity < end) {
    capacity = end;
  }
  capacity = (capacity + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
  auto allocation = mm::RuntimeHeapAllocator::allocate(capacity);
  if (!allocation) {
    return nullptr;
  }
  auto *data = static_cast<u8 *>(*allocation);
  const usize keep = end < inode.size ? end : inode.size;
  if (keep && read_locked(inode, 0, OutputBuffer::kernel(data, keep)) != keep) {
    (void)mm::RuntimeHeapAllocator::deallocate(data, capacity);
    return nullptr;
  }
  return data;
}

static void commit_data(Inode &inode, u8 *data, usize capacity) noexcept {
  if (inode.data != data || shared_storage(inode)) {
    release_storage(inode);
  }
  inode.data = data;
  inode.data_capacity = capacity;
}

// Both endpoints lie in the last retained frame, or exactly at its end.
static void clear_shared_tail(const mm::SharedPages &pages, usize begin, usize end) noexcept {
  auto *data = reinterpret_cast<u8 *>(phys_to_virt(pages.pages()[pages.count() - 1]));
  __builtin_memset(data + begin % PAGE_SIZE, 0, end - begin);
}

long resize_locked(Inode &inode, usize length) noexcept {
  if (!inode.is_regular()) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  if (!inode.ramfs_mutable) {
    return -static_cast<long>(VfsError::PermDenied);
  }
  if (length == inode.size) {
    return 0;
  }
  auto *owner = shared_storage(inode);
  if (owner && length && (length - 1) / PAGE_SIZE + 1 == (*owner)->count()) {
    // Mapped stores past the old EOF must not become file contents on growth.
    if (length < inode.size) {
      clear_shared_tail(**owner, length, (*owner)->count() * PAGE_SIZE);
    } else {
      clear_shared_tail(**owner, inode.size, length);
    }
    inode.size = length;
    return 0;
  }
  // shortcut: changing the page count needs coordinated invalidation across address spaces.
  if (owner && owner->use_count() > 1) {
    return -static_cast<long>(VfsError::Busy);
  }
  if (length == 0) {
    commit_data(inode, nullptr, 0);
  } else if (length > inode.size || owner) {
    usize capacity = 0;
    auto *data = prepare_data(inode, length, capacity);
    if (!data) {
      return -static_cast<long>(VfsError::NoMemory);
    }
    // A prior shrink may have left stale bytes inside the retained allocation.
    if (length > inode.size) {
      __builtin_memset(data + inode.size, 0, length - inode.size);
    }
    commit_data(inode, data, capacity);
  }
  inode.size = length;
  return 0;
}

// User copies clear the uncopied suffix on fault. Only commit the reported prefix over live bytes.
static usize overwrite(InputBuffer buffer, usize offset, u8 *data, usize count) noexcept {
  u8 scratch[256];
  usize done = 0;
  while (done < count) {
    const usize chunk = moss::min<usize>(count - done, sizeof(scratch));
    const usize copied = buffer.copy_to(offset + done, scratch, chunk);
    __builtin_memcpy(data + done, scratch, copied);
    done += copied;
    if (copied != chunk) {
      break;
    }
  }
  return done;
}

static long ramfs_write(File *file, InputBuffer buffer) noexcept {
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  auto *inode = file->inode;
  if (!inode->ramfs_mutable) {
    return -static_cast<long>(VfsError::PermDenied);
  }
  if (file->pos < 0) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  if (!buffer.size()) {
    return 0;
  }
  const u64 position = file->flags & O_APPEND ? inode->size : static_cast<u64>(file->pos);
  // 2^63 - 1 is the largest representable signed file offset; keep successful
  // positions positive and separate from negative syscall error values.
  if (position > 0x7fffffffffffffffULL || buffer.size() > 0x7fffffffffffffffULL - position) {
    return -static_cast<long>(VfsError::FileTooLarge);
  }
  const usize end = position + buffer.size();
  if (const auto *owner = shared_storage(*inode)) {
    if (end <= (*owner)->count() * PAGE_SIZE) {
      const usize copied = transfer_pages(**owner, position, buffer.size(), [&](usize done, u8 *data, usize chunk) {
        return overwrite(buffer, done, data, chunk);
      });
      if (!copied) {
        return -static_cast<long>(VfsError::BadAddress);
      }
      // Do not clear a mapped hole until the first source byte has succeeded.
      if (position > inode->size) {
        clear_shared_tail(**owner, inode->size, position);
      }
      file->pos = static_cast<i64>(position + copied);
      if (position + copied > inode->size) {
        inode->size = position + copied;
      }
      return static_cast<long>(copied);
    }
    if (owner->use_count() > 1) {
      return -static_cast<long>(VfsError::Busy);
    }
  }
  usize capacity = 0;
  auto *data = prepare_data(*inode, end, capacity);
  if (!data) {
    return -static_cast<long>(VfsError::NoMemory);
  }
  if (position > inode->size) {
    __builtin_memset(data + inode->size, 0, position - inode->size);
  }
  const usize copied = position < inode->size ? overwrite(buffer, 0, data + position, buffer.size())
                                              : buffer.copy_to(0, data + position, buffer.size());
  if (!copied) {
    if (data != inode->data) {
      (void)mm::RuntimeHeapAllocator::deallocate(data, capacity);
    }
    return -static_cast<long>(VfsError::BadAddress);
  }
  // A failed first-byte copy rolls back the new allocation. Once a prefix
  // succeeds, publish only that prefix's offset/size as the partial-write result.
  commit_data(*inode, data, capacity);
  file->pos = static_cast<i64>(position + copied);
  if (position + copied > inode->size) {
    inode->size = position + copied;
  }
  return static_cast<long>(copied);
}

static long ramfs_open(File *file, Inode *inode, u32 flags) noexcept {
  (void)file;
  if (!(flags & O_TRUNC)) {
    return 0;
  }
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  return resize_locked(*inode, 0);
}

static long ramfs_lseek(File *file, i64 offset, SeekWhence whence) noexcept {
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  if (file == nullptr || file->inode == nullptr) {
    return -static_cast<long>(VfsError::InvalidArg);
  }

  i64 new_pos;
  switch (whence) {
  case SeekWhence::Set:
    new_pos = offset;
    break;
  case SeekWhence::Current:
    if (__builtin_add_overflow(file->pos, offset, &new_pos)) {
      return -static_cast<long>(VfsError::Overflow);
    }
    break;
  case SeekWhence::End:
    if (file->inode->size > 0x7fffffffffffffffULL ||
        __builtin_add_overflow(static_cast<i64>(file->inode->size), offset, &new_pos)) {
      return -static_cast<long>(VfsError::Overflow);
    }
    break;
  default:
    return -static_cast<long>(VfsError::InvalidArg);
  }
  if (new_pos < 0) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  file->pos = new_pos;
  return new_pos;
}

static const FileOps g_ramfs_file_fops = {
    .open = ramfs_open,
    .release = nullptr,
    .read = ramfs_read,
    .write = ramfs_write,
    .lseek = ramfs_lseek,
    .ioctl = nullptr,
};

long map_private(void *fd_table_ptr, long fd, usize offset, usize map_len, PrivateView &view) noexcept {
  auto *table = static_cast<FdTable *>(fd_table_ptr);
  auto file = table ? table->acquire_file(fd) : FileRef{};
  if (!file) {
    return -static_cast<long>(VfsError::BadFd);
  }
  const auto access = file->flags & O_ACCMODE;
  if (access != O_RDONLY && access != O_RDWR) {
    return -static_cast<long>(VfsError::PermDenied);
  }

  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  const auto *inode = file->inode;
  if (file->f_ops != &g_ramfs_file_fops || !inode || !inode->is_regular()) {
    return -static_cast<long>(VfsError::NoDevice);
  }
  if (!map_len || map_len % PAGE_SIZE || offset % PAGE_SIZE) {
    return -static_cast<long>(VfsError::InvalidArg);
  }
  if (offset >= inode->size) {
    view = {};
    return 0;
  }
  const usize size = moss::min<usize>(map_len, inode->size - offset);
  if (!inode->ramfs_mutable) {
    view = {.data = inode->data + offset, .size = size, .owner = {}};
    return 0;
  }
  auto image = shared_ptr<mm::FileImage>::try_make(moss::abi::bridge::moss_heap_allocate);
  if (!image) {
    return -static_cast<long>(VfsError::NoMemory);
  }
  auto storage = mm::RuntimeHeapAllocator::allocate(size);
  if (!storage) {
    return -static_cast<long>(VfsError::NoMemory);
  }
  image->data = static_cast<u8 *>(*storage);
  image->size = size;
  if (read_locked(*inode, offset, OutputBuffer::kernel(image->data, size)) != size) {
    return -static_cast<long>(VfsError::IoError);
  }
  view = {.data = image->data, .size = size, .owner = moss::move(image)};
  return 0;
}

long map_shared(void *fd_table_ptr, long fd, bool write, SharedView &view) noexcept {
  auto *table = static_cast<FdTable *>(fd_table_ptr);
  auto file = table ? table->acquire_file(fd) : FileRef{};
  if (!file) {
    return -static_cast<long>(VfsError::BadFd);
  }
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  auto *inode = file->inode;
  if (file->f_ops != &g_ramfs_file_fops || !inode || !inode->is_regular() || !inode->ramfs_mutable) {
    return -static_cast<long>(VfsError::NoDevice);
  }
  const auto access = file->flags & O_ACCMODE;
  if (access != O_RDWR && (write || access != O_RDONLY)) {
    return -static_cast<long>(VfsError::PermDenied);
  }
  auto *owner = shared_storage(*inode);
  if (!owner) {
    auto pages = mm::SharedPages::create(inode->size, inode->data);
    if (!pages) {
      return -static_cast<long>(VfsError::NoMemory);
    }
    auto *storage = moss::abi::bridge::moss_heap_allocate(sizeof(SharedStorage), alignof(SharedStorage));
    if (!storage) {
      return -static_cast<long>(VfsError::NoMemory);
    }
    owner = new (storage) SharedStorage(moss::move(pages));
    release_storage(*inode);
    inode->private_data = owner;
  }
  view = {.memory = *owner, .writable = access == O_RDWR};
  return 0;
}

// -- ramfs directory inode_ops --

static Dentry *ramfs_dir_lookup(Inode *dir, const char *name, u32 name_len) noexcept {
  for (u32 i = 0; i < dir->child_count; ++i) {
    Dentry *d = dir->children[i];
    if (d != nullptr && d->name_len == name_len) {
      bool eq = true;
      for (u32 j = 0; j < name_len; ++j) {
        if (d->name[j] != name[j]) {
          eq = false;
          break;
        }
      }
      if (eq) {
        return d;
      }
    }
  }
  return nullptr;
}

static long ramfs_create(Inode *dir, const char *name, u32 length, FileType type, u32 mode) noexcept;
static long ramfs_remove(Inode *dir, Dentry *child) noexcept;
static long ramfs_rename(Dentry *source, Dentry *parent, const char *name, u32 name_len) noexcept;
static const InodeOps g_ramfs_dir_iops = {
    .lookup = ramfs_dir_lookup,
    .create = ramfs_create,
    .remove = ramfs_remove,
    .rename = ramfs_rename,
};

// -- ramfs superblock --
static SuperBlock g_ramfs_sb;
static bool g_ramfs_initialized = false;
static InodeNumber g_ramfs_next_ino = RAMFS_ROOT_INO + 1;

static long ramfs_create(Inode *dir, const char *name, u32 length, FileType type, u32 mode) noexcept {
  // Called with namespace_lock held. Published directory entries remain owned
  // by the namespace until the removal path drops that ownership.
  if (type != FileType::Directory && type != FileType::Regular) {
    return -static_cast<long>(VfsError::NotSupported);
  }
  if (!dir || !dir->is_directory()) {
    return -static_cast<long>(VfsError::NotDirectory);
  }
  if (ramfs_dir_lookup(dir, name, length)) {
    return -static_cast<long>(VfsError::FileExists);
  }
  Dentry *parent = find_dentry_for_inode(dir);
  if (!parent) {
    return -static_cast<long>(VfsError::NoEntry);
  }
  Inode *inode = alloc_inode();
  if (!inode) {
    return -static_cast<long>(VfsError::NoMemory);
  }
  inode->ino = g_ramfs_next_ino++;
  inode->type = type;
  // 0777 retains only the three rwx triplets; file type comes from the validated
  // argument. A new directory starts with its parent name and "." links (2).
  inode->mode = (type == FileType::Directory ? S_IFDIR : S_IFREG) | (mode & 0777U);
  inode->nlink = type == FileType::Directory ? 2 : 1;
  inode->sb = dir->sb;
  inode->inode_ops = type == FileType::Directory ? &g_ramfs_dir_iops : nullptr;
  inode->file_ops = type == FileType::Regular ? &g_ramfs_file_fops : nullptr;
  inode->ramfs_mutable = type == FileType::Regular;
  if (!alloc_dentry(name, length, inode, parent)) {
    inode->unref();
    free_inode(inode);
    return -static_cast<long>(VfsError::NoMemory);
  }
  if (type == FileType::Directory) {
    ++dir->nlink;
  }
  return 0;
}

static long ramfs_detach(Inode *dir, Dentry *child) noexcept {
  u32 index = 0;
  while (index < dir->child_count && dir->children[index] != child) {
    ++index;
  }
  if (index == dir->child_count) {
    return -static_cast<long>(VfsError::NoEntry);
  }
  for (u32 i = index + 1; i < dir->child_count; ++i) {
    dir->children[i - 1] = dir->children[i];
  }
  dir->children[--dir->child_count] = nullptr;
  if (child->inode->is_directory()) {
    --dir->nlink;
  }
  g_dcache.remove(child);
  return 0;
}

static long ramfs_remove(Inode *dir, Dentry *child) noexcept {
  if (!child || !child->inode) {
    return -static_cast<long>(VfsError::NoEntry);
  }
  if (child->inode->child_count) {
    return -static_cast<long>(VfsError::NotEmpty);
  }
  if (long result = ramfs_detach(dir, child); result < 0) {
    return result;
  }
  child->inode->nlink = 0;
  release_dentry(child);
  return 0;
}

static long ramfs_rename(Dentry *source, Dentry *parent, const char *name, u32 name_len) noexcept {
  // The VFS holds namespace_lock throughout validation and commit. Reuse the
  // source dentry so open files and child entries retain the same identity.
  auto *old_parent = source->parent;
  auto *old_dir = old_parent->inode;
  auto *new_dir = parent->inode;
  if (ramfs_dir_lookup(old_dir, source->name, source->name_len) != source) {
    return -static_cast<long>(VfsError::NoEntry);
  }
  for (auto *ancestor = parent; ancestor; ancestor = ancestor->parent) {
    if (ancestor == source) {
      return -static_cast<long>(VfsError::InvalidArg);
    }
  }
  auto *target = ramfs_dir_lookup(new_dir, name, name_len);
  if (target == source) {
    return 0;
  }
  if (target) {
    if (source->inode->is_directory() != target->inode->is_directory()) {
      return -static_cast<long>(target->inode->is_directory() ? VfsError::IsDirectory : VfsError::NotDirectory);
    }
    if (target->inode->child_count) {
      return -static_cast<long>(VfsError::NotEmpty);
    }
  } else if (old_parent != parent && new_dir->child_count == Inode::MAX_CHILDREN) {
    return -static_cast<long>(VfsError::NoMemory);
  }
  // No allocations or fallible copy operations after this point. All removed
  // entries were checked above while the namespace was exclusively held.
  if (target) {
    (void)ramfs_remove(new_dir, target);
  }
  (void)ramfs_detach(old_dir, source);
  parent->ref();
  source->parent = parent;
  __builtin_memcpy(source->name, name, name_len);
  source->name[name_len] = 0;
  source->name_len = name_len;
  new_dir->children[new_dir->child_count++] = source;
  if (source->inode->is_directory()) {
    ++new_dir->nlink;
  }
  g_dcache.insert(source);
  release_dentry(old_parent);
  return 0;
}

static Dentry *make_root(SuperBlock &sb, DeviceNumber device, const char *name, u32 mode) noexcept {
  auto *inode = alloc_inode();
  if (!inode) {
    return nullptr;
  }
  inode->ino = RAMFS_ROOT_INO;
  inode->type = FileType::Directory;
  inode->nlink = 2;
  inode->mode = S_IFDIR | mode;
  inode->sb = &sb;
  inode->inode_ops = &g_ramfs_dir_iops;
  auto *root = alloc_dentry(name, static_cast<u32>(__builtin_strlen(name)), inode, nullptr);
  if (!root) {
    inode->unref();
    free_inode(inode);
    return nullptr;
  }
  sb = {.fs_name = "ramfs", .root_inode = inode, .block_size = PAGE_SIZE, .fs_private = nullptr, .device = device};
  return root;
}

static void mount_shared_memory() noexcept {
  static constinit SuperBlock shm{};
  auto *root = shm.root_inode ? find_dentry_for_inode(shm.root_inode)
                              : make_root(shm, 3, "shm", S_ISVTX | S_IRWXU | S_IRWXG | S_IRWXO);
  if (!root || g_mount_table.mount("/dev/shm", &shm, root) < 0) {
    if (root) {
      g_dcache.remove(root);
      release_dentry(root);
      shm.root_inode = nullptr;
    }
    log::klog::warn("vfs: shared memory mount unavailable");
  }
}

SuperBlock *ramfs_init() noexcept {
  if (g_ramfs_initialized) {
    return &g_ramfs_sb;
  }

  auto &archive = initramfs::g_initramfs;
  if (!archive.is_initialized()) {
    log::klog::warn("ramfs: initramfs not initialized, skipping");
    // Still create an empty root
  }

  auto *root_dentry = make_root(g_ramfs_sb, 1, "/", S_IRWXU | S_IRGRP | S_IXGRP | S_IROTH | S_IXOTH);
  if (!root_dentry) {
    return nullptr;
  }
  auto *root_inode = g_ramfs_sb.root_inode;

  // Populate from initramfs entries
  if (archive.is_initialized()) {
    archive.for_each([&](const initramfs::InitramfsEntry &entry) {
      Inode *file_inode = alloc_inode();
      if (file_inode == nullptr) {
        return;
      }

      file_inode->ino = g_ramfs_next_ino++;
      file_inode->type = FileType::Regular;
      // Preserve archive rwx permission triplets (0777); archive content stays
      // borrowed and immutable even if its permission bits include write.
      file_inode->mode = S_IFREG | (entry.mode & 0777U);
      file_inode->size = entry.data_size;
      file_inode->data = entry.data;
      file_inode->sb = &g_ramfs_sb;
      file_inode->file_ops = &g_ramfs_file_fops;

      // Compute name length
      u32 nlen = 0;
      while (entry.name[nlen] != '\0' && nlen < MAX_NAME_LEN) {
        ++nlen;
      }

      auto *d = alloc_dentry(entry.name, nlen, file_inode, root_dentry);
      if (d == nullptr) {
        return;
      }

      log::klog::info("ramfs: mounted '{}' ({} bytes, ino={})", entry.name, entry.data_size, file_inode->ino);
    });
  }

  g_ramfs_initialized = true;
  log::klog::info("ramfs: initialized with {} children", root_inode->child_count);
  return &g_ramfs_sb;
}

} // namespace ramfs

// ====================================================================
// VFS initialization — mount root + devfs + stdio
// ====================================================================

namespace log = moss::kernel::logging;

/// Helper: find a dentry in the pool by scanning for matching inode.
static Dentry *find_dentry_for_inode(Inode *inode) noexcept {
  for (u32 i = 0; i < MAX_DENTRIES; ++i) {
    if (g_dentry_used[i] && g_dentry_pool[i].inode == inode) {
      return &g_dentry_pool[i];
    }
  }
  return nullptr;
}

void vfs_init() noexcept {
  g_mount_table.init();
  g_dcache.init();

  // 1. Mount ramfs as root filesystem "/"
  auto *ramfs_sb = ramfs::ramfs_init();
  if (ramfs_sb != nullptr && ramfs_sb->root_inode != nullptr) {
    Dentry *ramfs_root = find_dentry_for_inode(ramfs_sb->root_inode);
    if (ramfs_root != nullptr) {
      g_mount_table.mount("/", ramfs_sb, ramfs_root);
      log::klog::info("vfs: mounted ramfs at /");
    }
  } else {
    log::klog::warn("vfs: ramfs_init failed, no root filesystem");
  }

  // 2. Mount devfs at "/dev"
  auto *devfs_sb = devfs::devfs_init();
  if (devfs_sb != nullptr && devfs_sb->root_inode != nullptr) {
    Dentry *devfs_root = find_dentry_for_inode(devfs_sb->root_inode);
    if (devfs_root != nullptr) {
      if (g_mount_table.mount("/dev", devfs_sb, devfs_root) == 0) {
        log::klog::info("vfs: mounted devfs at /dev");
        ramfs::mount_shared_memory();
      }
    }
  }

  log::klog::info("vfs: initialization complete");
}

void vfs_init_stdio(void *fd_table) noexcept {
  if (fd_table == nullptr) {
    return;
  }

  auto *fdt = static_cast<FdTable *>(fd_table);

  // Use the ordinary open path so stdio retains the same inode/dentry owners.
  for (int i = 0; i < 3; ++i) {
    if (syscall::do_open(fdt, "/dev/console", O_RDWR, 0) < 0) {
      log::klog::warn("vfs: cannot open /dev/console for stdio");
      break;
    }
  }

  log::klog::info("vfs: stdio initialized (fd 0/1/2 -> /dev/console)");
}

} // namespace moss::kernel::vfs
