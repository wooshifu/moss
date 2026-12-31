// MOSS VFS ramfs — immutable initramfs files and mutable runtime-created files
//
// Builds an inode tree from the parsed InitramfsArchive.  File content
// is zero-copy for archive files: inode->data borrows the CPIO memory region.
// A mutable file has either a heap buffer or the frames retained by its mappings.
// The root "/" is the ramfs root; the production runtime appears as /busybox.elf.

export module moss.vfs:ramfs;

import moss.std;
import moss.types;
import moss.smart_ptr;
import moss.mm;
import moss.initramfs;
import moss.logging;
import :types;
import :buffer;
import :inode;
import :dcache;
import :file;

export namespace moss::kernel::vfs::ramfs {

/// Initialize ramfs from the global initramfs archive.
/// Creates a root directory inode + one regular file inode per archive entry.
/// Returns the ramfs SuperBlock on success, nullptr on failure.
[[nodiscard]] SuperBlock *ramfs_init() noexcept;

/// The reserved archive or the retained mutable-file snapshot survives close and unlink.
struct PrivateView {
  const u8 *data;
  usize size;
  shared_ptr<mm::FileImage> owner;
};

[[nodiscard]] long map_private(void *fd_table_ptr, long fd, usize offset, usize map_len, PrivateView &view) noexcept;

struct SharedView {
  shared_ptr<mm::SharedPages> memory;
  bool writable;
};

[[nodiscard]] long map_shared(void *fd_table_ptr, long fd, bool write, mm::SharedPages::Revoke &revoke,
                              SharedView &view) noexcept;

/// The caller holds namespace_lock. Byte zero is the start of the output buffer.
[[nodiscard]] usize read_locked(const Inode &inode, usize position, OutputBuffer buffer) noexcept;

/// The caller holds namespace_lock. Resizing leaves each open description's offset intact.
[[nodiscard]] long resize_locked(Inode &inode, usize length) noexcept;

} // namespace moss::kernel::vfs::ramfs
