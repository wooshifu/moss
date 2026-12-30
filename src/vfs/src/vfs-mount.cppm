// MOSS VFS Mount Layer — MountEntry, MountTable, vfs_init declarations
//
// The MountTable records all mounted filesystems and provides
// longest-prefix matching for path resolution across mount boundaries.

export module moss.vfs:mount;

import moss.std;
import moss.types;
import :types;
import :inode;
import :dcache;

export namespace moss::kernel::vfs {

// ============================================================================
// MountEntry — a single mount point
// ============================================================================

struct MountEntry {
  char path[MAX_PATH_LEN]; // mount point path (e.g. "/", "/dev")
  u32 path_len;            // strlen(path)
  SuperBlock *sb;          // filesystem superblock
  Dentry *root;            // root dentry of mounted fs
  Dentry *parent;          // namespace parent, retained by this static mount
  u32 name_len;
  bool active; // slot in use?
};

// ============================================================================
// LookupResult — result of mount-table path lookup
// ============================================================================

struct MountLookupResult {
  MountEntry *mount;    // deepest matching mount
  const char *residual; // remaining path after mount prefix
  u32 residual_len;     // strlen(residual)
};

// ============================================================================
// MountTable — global table of mount points
// ============================================================================

class MountTable {
public:
  /// Initialize all mount slots.
  void init() noexcept {
    for (u32 i = 0; i < MAX_MOUNTS; ++i) {
      mounts_[i].active = false;
    }
    count_ = 0;
  }

  /// Mount a filesystem at the given path.
  /// Returns 0 on success, negative error on failure.
  long mount(const char *path, SuperBlock *sb, Dentry *root) noexcept;

  /// Find the deepest mount point matching the given path.
  /// Returns true on success (result is filled in), false if no match.
  [[nodiscard]] bool lookup(const char *path, MountLookupResult &result) noexcept;
  [[nodiscard]] const char *root_path(const Dentry *root) const noexcept {
    for (u32 i = 0; i < count_; ++i) {
      if (mounts_[i].active && mounts_[i].root == root) {
        return mounts_[i].path;
      }
    }
    return nullptr;
  }
  [[nodiscard]] Dentry *parent_of_root(const Dentry *root) const noexcept {
    for (u32 i = 0; i < count_; ++i) {
      if (mounts_[i].active && mounts_[i].root == root) {
        return mounts_[i].parent;
      }
    }
    return nullptr;
  }
  [[nodiscard]] Dentry *child_mount(const Dentry *parent, const char *name, u32 length) const noexcept {
    for (u32 i = 0; i < count_; ++i) {
      const auto &mount = mounts_[i];
      if (mount.active && mount.parent == parent && mount.name_len == length &&
          !__builtin_memcmp(mount.path + mount.path_len - length, name, length)) {
        return mount.root;
      }
    }
    return nullptr;
  }

  // Static slots stay valid across calls, even when the parent loses ordinary children.
  [[nodiscard]] const MountEntry *next_child(const Dentry *parent, u32 &slot) const noexcept {
    while (slot < count_) {
      const auto &mount = mounts_[slot++];
      if (mount.active && mount.parent == parent) {
        return &mount;
      }
    }
    return nullptr;
  }

private:
  MountEntry mounts_[MAX_MOUNTS];
  u32 count_;
};

// Global mount table instance
inline MountTable g_mount_table;

// ============================================================================
// VFS initialization — implemented in vfs_init.cpp
// ============================================================================

/// Mount the root ramfs, devfs and the shared memory ramfs.
/// Called once from kernel_main after memory subsystem is ready.
void vfs_init() noexcept;

/// Open stdin/stdout/stderr (fd 0/1/2) on /dev/console for a process.
/// `fd_table` is actually a vfs::FdTable* passed as void* from Process.
void vfs_init_stdio(void *fd_table) noexcept;

} // namespace moss::kernel::vfs
