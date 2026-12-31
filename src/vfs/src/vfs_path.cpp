// MOSS VFS path resolution — implementation
// Resolves absolute paths through mount table + dentry cache.

module;

module moss.vfs;

namespace moss::kernel::vfs {

static_assert([] {
  Inode dir{};
  dir.type = FileType::Directory;
  dir.mode = S_IXGRP | S_IROTH;
  dir.uid = 1;
  dir.gid = 20;
  constexpr u32 groups[]{10, 20};
  const AccessIdentity member{.uid = 2, .gid = 3, .groups = groups, .group_count = 2};
  const AccessIdentity owner{.uid = dir.uid, .gid = 3, .groups = groups, .group_count = 2};
  const AccessIdentity outsider{.uid = 2, .gid = 3, .groups = groups, .group_count = 1};
  return can_search(dir, member) && !can_access(dir, member, 4) && !can_search(dir, owner) &&
         !can_search(dir, outsider) && can_access(dir, outsider, 4);
}());

Dentry *resolve_path(const char *path) noexcept {
  containers::LockGuard<containers::IrqSpinLock> guard(namespace_lock);
  return resolve_path_locked(path);
}

Dentry *lookup_child_locked(Dentry *dir, const char *name, u32 name_len) noexcept {
  if (auto *mounted = g_mount_table.child_mount(dir, name, name_len)) {
    return mounted;
  }
  if (auto *cached = g_dcache.lookup(dir, name, name_len)) {
    return cached;
  }
  auto *inode = dir->inode;
  if (inode->inode_ops && inode->inode_ops->lookup) {
    if (auto *found = inode->inode_ops->lookup(inode, name, name_len)) {
      return found;
    }
  }
  // Fall back to the bounded child array if neither cache nor filesystem lookup found the entry.
  for (u32 i = 0; i < inode->child_count; ++i) {
    Dentry *d = inode->children[i];
    if (d && d->name_len == name_len && !__builtin_memcmp(d->name, name, name_len)) {
      return d;
    }
  }
  return nullptr;
}

Dentry *resolve_path_locked(const char *path, VfsError *error, Dentry *start, AccessIdentity identity,
                            bool follow) noexcept {
  if (error) {
    *error = VfsError::NoEntry;
  }
  if (path == nullptr || !*path) {
    return nullptr;
  }

  // Walk from the namespace root or the retained process directory. Choosing
  // a mount by the original string prefix would mishandle /dir/../dev and /dev/.. .
  MountLookupResult mount_result{};
  if (!g_mount_table.lookup("/", mount_result)) {
    return nullptr;
  }
  Dentry *const root = mount_result.mount->root;

  // Start from the mount's root dentry
  Dentry *current = *path == '/' || !start ? root : start;
  if (current == nullptr) {
    return nullptr;
  }

  // A link splices its target in front of the unresolved suffix. Alternating buffers keep that suffix intact.
  char expanded[2][MAX_PATH_LEN];
  u32 links = 0;
  const char *base = path;
  const char *p = path;
  while (*p != '\0') {
    // Skip leading '/'
    while (*p == '/') {
      ++p;
    }
    if (*p == '\0') {
      break;
    }

    // Extract component name
    const char *name_start = p;
    u32 name_len = 0;
    while (p[name_len] != '\0' && p[name_len] != '/') {
      ++name_len;
    }
    p += name_len;

    if (current->inode == nullptr || !current->inode->is_directory()) {
      if (error) {
        *error = VfsError::NotDirectory;
      }
      return nullptr; // not a directory
    }
    if (!can_search(*current->inode, identity)) {
      if (error) {
        *error = VfsError::PermDenied;
      }
      return nullptr;
    }

    if (name_len > MAX_NAME_LEN) {
      if (error) {
        *error = VfsError::NameTooLong;
      }
      return nullptr;
    }
    if (name_len == 1 && *name_start == '.') {
      continue;
    }
    if (name_len == 2 && name_start[0] == '.' && name_start[1] == '.') {
      auto *parent = current->parent ? current->parent : g_mount_table.parent_of_root(current);
      if (parent) {
        current = parent;
      }
      continue;
    }

    Dentry *child = lookup_child_locked(current, name_start, name_len);
    if (!child) {
      return nullptr;
    }
    if (child->inode && child->inode->type == FileType::Symlink) {
      const char *rest = p;
      while (*rest == '/') {
        ++rest;
      }
      // POSIX follows a final link that a trailing slash requires to be a directory.
      if (*rest || follow || *p == '/') {
        const usize target = child->inode->size;
        const usize suffix = __builtin_strlen(p);
        VfsError failure = VfsError::None;
        if (++links > MAX_SYMLINK_DEPTH) {
          failure = VfsError::Loop;
        } else if (!target) {
          failure = VfsError::NoEntry;
        } else if (target + suffix >= MAX_PATH_LEN) {
          failure = VfsError::NameTooLong;
        }
        if (failure != VfsError::None) {
          if (error) {
            *error = failure;
          }
          return nullptr;
        }
        char *next = expanded[links & 1];
        __builtin_memcpy(next, child->inode->data, target);
        __builtin_memcpy(next + target, p, suffix + 1);
        if (*next == '/') {
          current = root;
        }
        base = p = next;
        continue;
      }
    }
    current = child;
  }

  if (p > base && p[-1] == '/' && (!current->inode || !current->inode->is_directory())) {
    if (error) {
      *error = VfsError::NotDirectory;
    }
    return nullptr;
  }
  return current;
}

} // namespace moss::kernel::vfs
