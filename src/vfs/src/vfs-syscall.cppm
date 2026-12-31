// MOSS VFS Syscall Layer — VFS system call handler declarations
//
// Each do_xxx function is the VFS-level implementation called from
// the architecture-specific syscall dispatch table.

export module moss.vfs:syscall;

import moss.std;
import moss.types;
import moss.containers;
import :types;
import :buffer;

export namespace moss::kernel::vfs::syscall {

/// Open a file by path.  Returns fd on success, negative error on failure.
/// `fd_table_ptr` is a void* to the current process's FdTable.
long do_open(void *fd_table_ptr, const char *path, u32 flags, u32 mode, AccessIdentity identity = {}) noexcept;

/// Close a file descriptor.
long do_close(void *fd_table_ptr, long fd) noexcept;

/// Probe one descriptor without consuming input. Only set periodic, never clear it.
[[nodiscard]] u16 do_poll(void *fd_table_ptr, int fd, u16 events, bool &periodic) noexcept;

/// An explicit offset leaves the open description's position untouched.
long do_read(void *fd_table_ptr, long fd, OutputBuffer buffer, containers::Optional<i64> offset = {}) noexcept;

/// Only sequential writes honor O_APPEND.
long do_write(void *fd_table_ptr, long fd, InputBuffer buffer, containers::Optional<i64> offset = {}) noexcept;

/// Seek within a file.
long do_lseek(void *fd_table_ptr, long fd, i64 offset, u32 whence) noexcept;

/// Resize a file without changing any open description's offset.
long do_truncate(void *fd_table_ptr, const char *path, i64 length, AccessIdentity identity = {}) noexcept;
long do_ftruncate(void *fd_table_ptr, long fd, i64 length) noexcept;

/// Dispatch a native device command. Payloads are command-specific.
long do_ioctl(void *fd_table_ptr, long fd, long command, u64 argument) noexcept;

/// Get file status.
long do_fstat(void *fd_table_ptr, long fd, void *stat_buf) noexcept;
long do_stat(const char *path, void *stat_buf, void *fd_table_ptr = nullptr, AccessIdentity identity = {},
             bool follow = true) noexcept;
long do_access(void *fd_table_ptr, const char *path, long mode, AccessIdentity identity) noexcept;
long do_mkdir(const char *path, u32 mode, AccessIdentity identity, void *fd_table_ptr = nullptr) noexcept;
long do_rmdir(const char *path, void *fd_table_ptr = nullptr, AccessIdentity identity = {}) noexcept;
long do_unlink(const char *path, void *fd_table_ptr = nullptr, AccessIdentity identity = {}) noexcept;
long do_rename(const char *old_path, const char *new_path, void *fd_table_ptr = nullptr,
               AccessIdentity identity = {}) noexcept;
long do_getdents(void *fd_table_ptr, long fd, OutputBuffer buffer) noexcept;
/// Return the current absolute directory path, including its NUL terminator.
long do_getcwd(void *fd_table_ptr, OutputBuffer buffer) noexcept;
long do_chdir(void *fd_table_ptr, const char *path, AccessIdentity identity = {}) noexcept;

/// Change permission bits or ownership with effective credentials; 0xFFFFFFFF keeps an ID.
long do_chmod(void *fd_table_ptr, const char *path, u32 mode, AccessIdentity identity) noexcept;
long do_fchmod(void *fd_table_ptr, long fd, u32 mode, AccessIdentity identity) noexcept;
long do_chown(void *fd_table_ptr, const char *path, u32 uid, u32 gid, AccessIdentity identity,
              bool follow = true) noexcept;
long do_fchown(void *fd_table_ptr, long fd, u32 uid, u32 gid, AccessIdentity identity) noexcept;
/// A non-root writer removes set-ID bits from a regular file open for writing.
void do_clear_setid(void *fd_table_ptr, long fd, AccessIdentity identity) noexcept;
/// Set access and modification times; null times or UTIME_NOW use the current time (ADR-0075).
long do_utimens(void *fd_table_ptr, const char *path, const u64 *times, AccessIdentity identity,
                bool follow = true) noexcept;
long do_futimens(void *fd_table_ptr, long fd, const u64 *times, AccessIdentity identity) noexcept;

/// Volatile files have nothing to write back (ADR-0077); pipes and devices reject the request.
long do_fsync(void *fd_table_ptr, long fd) noexcept;

/// Symbolic and hard links (ADR-0076). readlink copies the target without a terminator into a
/// MAX_PATH_LEN buffer and returns its length.
long do_symlink(const char *target, const char *path, AccessIdentity identity, void *fd_table_ptr) noexcept;
long do_readlink(void *fd_table_ptr, const char *path, char *target, AccessIdentity identity) noexcept;
long do_link(const char *old_path, const char *new_path, AccessIdentity identity, void *fd_table_ptr) noexcept;

/// Native duplication and descriptor/status flag operations.
long do_fcntl(void *fd_table_ptr, long fd, long command, long argument = 0) noexcept;

/// Duplicate a file descriptor.
long do_dup(void *fd_table_ptr, long oldfd) noexcept;

/// Duplicate a file descriptor to a specific fd number.
long do_dup2(void *fd_table_ptr, long oldfd, long newfd) noexcept;

/// Create a pipe.  pipefd[0] = read end, pipefd[1] = write end.
long do_pipe(void *fd_table_ptr, long *pipefd) noexcept;
/// Copy two native longs before publishing the pair. Failed output cancels it.
long do_pipe(void *fd_table_ptr, OutputBuffer buffer, long flags = 0) noexcept;
/// SYS_PIPE2 uses the same transaction with two 32-bit ints.
long do_pipe2(void *fd_table_ptr, OutputBuffer buffer, long flags) noexcept;

} // namespace moss::kernel::vfs::syscall
