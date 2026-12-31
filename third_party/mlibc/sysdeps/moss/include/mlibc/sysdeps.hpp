#pragma once

#include <mlibc/sysdep-signatures.hpp>
#include <sys/sysinfo.h>

// Moss reuses this public structure without enabling the Linux syscall profile.
#if !__MLIBC_LINUX_OPTION
struct Sysinfo {};
#endif
namespace mlibc {
#if !__MLIBC_LINUX_OPTION
template <> struct SysdepImpl<Sysinfo> {
  static int operator()(struct ::sysinfo *info);
};
#endif
struct MossSysdepTags : LibcPanic,
                        LibcLog,
                        Write,
                        Isatty,
                        Tcgetattr,
                        Tcsetattr,
                        Tcflush,
                        Tcdrain,
                        TcbSet,
                        AnonAllocate,
                        AnonFree,
                        Seek,
                        Exit,
                        Close,
                        FutexWake,
                        FutexWait,
                        Read,
                        Pread,
                        Pwrite,
                        Pipe,
                        Poll,
                        Ppoll,
                        Pselect,
                        Dup,
                        Dup2,
                        Fcntl,
                        Open,
                        Stat,
                        Access,
                        Faccessat,
                        Chmod,
                        Fchmod,
                        Fchmodat,
                        Fchownat,
                        Umask,
                        Utimensat,
                        Link,
                        Symlink,
                        Readlink,
                        GetCwd,
                        Chdir,
                        Mkdir,
                        Rmdir,
                        Unlinkat,
                        Rename,
                        Truncate,
                        Ftruncate,
                        OpenDir,
                        ReadEntries,
                        VmMap,
                        VmUnmap,
                        VmProtect,
                        Madvise,
                        ClockGet,
                        ClockSet,
                        Sleep,
                        Uname,
                        Sysinfo,
                        Sysconf,
                        GetAffinity,
                        SetAffinity,
                        GetPid,
                        GetPpid,
                        GetPgid,
                        GetSid,
                        SetPgid,
                        SetSid,
                        GetUid,
                        GetEuid,
                        GetGid,
                        GetEgid,
                        GetGroups,
                        SetUid,
                        SetEuid,
                        SetGid,
                        SetEgid,
                        SetGroups,
                        Kill,
                        Sigaction,
                        Sigprocmask,
                        Sigpending,
                        Sigsuspend,
                        Pause,
                        Yield,
                        Fork,
                        Waitpid,
                        Execve {};
template <typename Tag> using Sysdeps = SysdepOf<MossSysdepTags, Tag>;
struct SysdepTraits {
  static constexpr bool usesRtNetlink = false;
};
} // namespace mlibc
