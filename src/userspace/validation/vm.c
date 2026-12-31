#include "validation/internal.h"

__attribute__((noinline)) static void vm_text(void) { asm volatile("" ::: "memory"); }

enum vm_fault_access {
  VM_FAULT_READ,
  VM_FAULT_WRITE,
  VM_FAULT_EXECUTE,
};

static int vm_pin_cpu(unsigned cpu) {
  const unsigned mask = 1U << cpu; // Native affinity uses one bit per CPU.
  return syscall3(SYS_SCHED_SETAFFINITY, 0, sizeof(mask), (long)&mask) == 0 && current_cpu() == (long)cpu;
}

static int instruction_on_cpu(long entry, long expected, unsigned cpu) {
  return vm_pin_cpu(cpu) && ((long (*)(void))entry)() == expected;
}

unsigned long vm_instruction_publication(void) {
  // Private controls 65/66 install/refill/release an RX VMA. The kernel checks
  // that refill reuses exactly the first fetch's physical frame.
  enum { INSTRUCTION_PREPARE = 65, INSTRUCTION_RELEASE = 66 };
  long entry = control(INSTRUCTION_PREPARE, 37, 0);
  if (!entry) {
    return 1;
  }
  unsigned long errors = ((long (*)(void))entry)() != 37;
  struct TopInfo topology;
  const int topology_ok = topinfo(&topology) == 0;
  errors |= (unsigned long)!topology_ok << 4;
  const int remote = topology_ok && topology.nr_cpus > 1;
  if (remote) {
    // Warm CPU1's old instructions, then refill on CPU0. Both cores must see
    // the new bytes, including after a task returns to a previously used CPU.
    errors |= (unsigned long)!instruction_on_cpu(entry, 37, 1) << 5;
    errors |= (unsigned long)!instruction_on_cpu(entry, 37, 0) << 6;
  }
  long replacement = control(INSTRUCTION_PREPARE, 41, 0);
  errors |= (unsigned long)(replacement != entry) << 1;
  if (replacement == entry) {
    errors |= (unsigned long)(((long (*)(void))entry)() != 41) << 2;
    if (remote) {
      errors |= (unsigned long)!instruction_on_cpu(entry, 41, 1) << 7;
      errors |= (unsigned long)!instruction_on_cpu(entry, 41, 0) << 8;
    }
  }
  errors |= (unsigned long)(control(INSTRUCTION_RELEASE, 0, 0) != 1) << 3;
  return errors;
}

static int vm_fault_signal(long address, enum vm_fault_access access, int signo) {
  long child = syscall0(SYS_FORK);
  if (child == 0) {
    if (access == VM_FAULT_EXECUTE) {
      ((void (*)(void))address)();
    } else if (access == VM_FAULT_WRITE) {
      // An architectural write attempt, including to text/const data: do not
      // rely on undefined C writes to const objects surviving optimization.
#if defined(__aarch64__)
      asm volatile("strb wzr, [%0]" : : "r"(address) : "memory");
#elif defined(__x86_64__)
      asm volatile("movb $0, (%0)" : : "r"(address) : "memory");
#else
      asm volatile("sb zero, 0(%0)" : : "r"(address) : "memory");
#endif
    } else {
      unsigned char value = *(volatile unsigned char *)address;
      asm volatile("" : : "r"(value) : "memory");
    }
    _exit(94); // A forbidden access must fault, not reach this exit.
  }
  return wait_signal(child, signo);
}

static int vm_fault(long address, enum vm_fault_access access) { return vm_fault_signal(address, access, SIGSEGV); }

static int vm_eof_faults(long address) {
  // Permissions take precedence over EOF. Restoring access must preserve the file boundary.
  return vm_fault_signal(address, VM_FAULT_READ, SIGBUS) && syscall3(SYS_MPROTECT, address, 4096, 0) == 0 &&
         vm_fault(address, VM_FAULT_READ) && syscall3(SYS_MPROTECT, address, 4096, 3) == 0 &&
         vm_fault_signal(address, VM_FAULT_WRITE, SIGBUS);
}

enum { O_RDWR = 2, O_CREAT = 0x40, O_EXCL = 0x80 };

static int vm_private_ramfs_cow(int promote) {
  const long page = 4096, right = 2 * page, past_eof = 3 * page, length = 4 * page;
  const char *path = "/vm-private", *renamed = "/vm-renamed";
  const long fd = syscall3(SYS_OPEN, (long)path, O_RDWR | O_CREAT | O_EXCL, 0600);
  if (fd < 0 || syscall3(SYS_LSEEK, fd, page, 0) != page || write((int)fd, "L", 1) != 1 ||
      syscall3(SYS_LSEEK, fd, 3 * page - 1, 0) != 3 * page - 1 || write((int)fd, "MRE", 3) != 3 ||
      syscall3(SYS_LSEEK, fd, page, 0) != page) {
    return 1;
  }

  long shared = 0;
  if (promote) {
    shared = syscall6(SYS_MMAP, 0, page, 3, 1 /* MAP_SHARED */, fd, 3 * page);
    if (shared <= 0) {
      return 2;
    }
    volatile unsigned char *const tail = (volatile unsigned char *)shared;
    tail[1] = 'S';
    tail[2] = '!'; // A dirty byte past EOF must stay out of the snapshot.
  }
  const long area = syscall6(SYS_MMAP, 0, length, 3, 2 /* MAP_PRIVATE */, fd, page);
  if (area <= 0 || syscall3(SYS_LSEEK, fd, 0, 1) != page || (promote && syscall2(SYS_MUNMAP, shared, page) != 0)) {
    return 3;
  }

  // Change the source before the first fault, then check isolation in the opposite direction.
  volatile unsigned char *const data = (volatile unsigned char *)area;
  if (write((int)fd, "W", 1) != 1 || data[0] != 'L') {
    return 4;
  }
  data[0] = 'P';
  unsigned char byte;
  if (syscall3(SYS_LSEEK, fd, page, 0) != page || read((int)fd, &byte, 1) != 1 || byte != 'W') {
    return 5;
  }
  // Grow through the mapped range without extending the snapshot.
  if (syscall2(SYS_RENAME, (long)path, (long)renamed) != 0 || syscall1(SYS_UNLINK, (long)renamed) != 0 ||
      syscall2(SYS_FTRUNCATE, fd, 0) != 0 || syscall2(SYS_FTRUNCATE, fd, 5 * page) != 0 ||
      syscall3(SYS_LSEEK, fd, 3 * page, 0) != 3 * page || read((int)fd, &byte, 1) != 1 || byte != 0 ||
      close((int)fd) != 0 || open("/fixture.bin", 0) != fd) {
    return 6;
  }

  const unsigned char last = promote ? 'S' : 'E';
  const long child = fork();
  if (child == 0) {
    if (syscall2(SYS_MUNMAP, area + page, page) != 0 || data[0] != 'P') {
      _exit(1);
    }
    data[0] = 'C';
    data[right] = 'D'; // First-touch write must preserve the last file byte and zero tail.
    if (data[0] != 'C' || data[right] != 'D' || data[right + 1] != last || data[right + 2] != 0 ||
        !vm_fault(area + page, VM_FAULT_READ)) {
      _exit(2);
    }
    _exit(syscall2(SYS_MUNMAP, area, length) == 0 ? 0 : 3);
  }
  if (!wait_exit(child, 0) || data[0] != 'P' || syscall3(SYS_MPROTECT, area + page, page, 1) != 0 ||
      data[right - 1] != 'M' || syscall2(SYS_MUNMAP, area, right) != 0) {
    return 7;
  }
  // Only the untouched right fragment still owns the snapshot.
  if (data[right] != 'R' || data[right + 1] != last || data[right + 2] != 0 || data[past_eof - 1] != 0) {
    return 8;
  }
  if (!vm_eof_faults(area + past_eof) || syscall2(SYS_MUNMAP, area + right, length - right) != 0 ||
      close((int)fd) != 0) {
    return 9;
  }
  return 0;
}

static unsigned long vm_private_file_cow(void) {
  // Keep faults and mmap cursor changes out of the suite driver.
  const long probe = fork();
  if (probe != 0) {
    int status = -1;
    return probe > 0 && waitpid(probe, &status, 0) == probe ? (unsigned long)status : 1UL << 16;
  }

  // gen_validation_initramfs.py marks the last three pages with A1, B2 and C3 on every ISA.
  const long page = 4096;
  const char *path = "/boundary_load.elf";
  const long fd = open(path, 0);
  const long last = fd < 0 ? -1 : syscall3(SYS_LSEEK, fd, -1, 2);
  if (last < 3 * page) {
    _exit(1);
  }
  const long offset = (last / page - 2) * page, length = last - offset + 1;
  const long area = syscall6(SYS_MMAP, 0, length, 3, 2 /* MAP_PRIVATE */, fd, offset);
  if (area <= 0 || syscall3(SYS_LSEEK, fd, 0, 1) != last || close((int)fd) != 0 || open("/fixture.bin", 0) != fd) {
    _exit(2);
  }
  volatile unsigned char *const data = (volatile unsigned char *)area;
  if (data[0] != 0xa1) {
    _exit(3);
  }
  data[0] = 11;

  // Split independently in each process. Only the dirty first page is resident at fork.
  const long child = fork();
  if (child == 0) {
    if (syscall3(SYS_MPROTECT, area + page, page, 1) != 0 || data[0] != 11 || data[page] != 0xb2) {
      _exit(1);
    }
    data[0] = 22;
    data[2 * page] = 33; // A first-touch write must still populate the rest of the file page.
    if (data[0] != 22 || data[2 * page] != 33 || data[length - 1] != 0xd4) {
      _exit(2);
    }
    _exit(vm_fault(area + page, VM_FAULT_WRITE) ? 0 : 3);
  }
  if (!wait_exit(child, 0)) {
    _exit(4);
  }
  if (syscall2(SYS_MUNMAP, area + page, page) != 0 || data[0] != 11 || data[2 * page] != 0xc3 ||
      !vm_fault(area + page, VM_FAULT_READ)) {
    _exit(5);
  }

  // Read both modified bytes from the archive after releasing the private pages.
  if (syscall2(SYS_MUNMAP, area, length) != 0 || close((int)fd) != 0) {
    _exit(6);
  }
  const long archive = open(path, 0);
  unsigned char byte;
  if (archive < 0 || syscall3(SYS_LSEEK, archive, offset, 0) != offset || read((int)archive, &byte, 1) != 1 ||
      byte != 0xa1 || syscall3(SYS_LSEEK, archive, offset + 2 * page, 0) != offset + 2 * page ||
      read((int)archive, &byte, 1) != 1 || byte != 0xc3 || close((int)archive) != 0) {
    _exit(7);
  }
  for (int promote = 0; promote <= 1; ++promote) {
    const int error = vm_private_ramfs_cow(promote);
    if (error) {
      _exit((promote ? 20 : 10) + error);
    }
  }
  _exit(0);
}

unsigned long vm_private_cow(void) {
  long area = syscall6(SYS_MMAP, 0, 8192, 3, 0x22, -1, 0);
  if (area <= 0) {
    return 1;
  }
  volatile unsigned char *data = (volatile unsigned char *)area;
  unsigned long errors = 0;
  for (unsigned i = 0; i < 8192; ++i) {
    errors |= (unsigned long)(data[i] != 0) << 4;
  }
  data[0] = 11;
  data[4096] = 22;
  data[8191] = 33;
  long child = syscall0(SYS_FORK);
  if (child == 0) {
    if (data[0] != 11 || data[4096] != 22 || data[8191] != 33) {
      _exit(91);
    }
    data[0] = 44;
    long grandchild = syscall0(SYS_FORK);
    if (grandchild == 0) {
      data[4096] = 55;
      _exit(data[0] == 44 && data[4096] == 55 && data[8191] == 33 ? 31 : 92);
    }
    if (!wait_exit(grandchild, 31) || data[0] != 44 || data[4096] != 22 || data[8191] != 33) {
      _exit(93);
    }
    // The second page still shares the parent's frame. Discard only the child's copy.
    if (syscall3(SYS_MADVISE, area + 4096, 1, 4 /* MADV_DONTNEED */) != 0 || data[0] != 44) {
      _exit(94);
    }
    for (unsigned i = 4096; i < 8192; ++i) {
      if (data[i] != 0) {
        _exit(95);
      }
    }
    data[4096] = 66;
    _exit(data[4096] == 66 ? 33 : 96);
  }
  errors |= !wait_exit(child, 33);
  errors |= (unsigned long)!(data[0] == 11 && data[4096] == 22 && data[8191] == 33) << 1;
  data[0] = 77; // Last-reference COW after descendants have exited.
  errors |= (unsigned long)(data[0] != 77) << 2;
  errors |= (unsigned long)(syscall2(SYS_MUNMAP, area, 8192) != 0) << 3;
  return errors | (vm_private_file_cow() << 8);
}

unsigned long vm_shared_anonymous(void) {
  const long page = 4096, length = 3 * page;
  const long area = syscall6(SYS_MMAP, 0, length, 3, 0x21, -1, 0);
  if (area <= 0) {
    return 1;
  }
  volatile unsigned char *const data = (volatile unsigned char *)area;
  unsigned long errors = 0;
  // Leave the last page untouched until the child faults in the right fragment.
  for (unsigned i = 0; i < 2 * page; ++i) {
    errors |= (unsigned long)(data[i] != 0) << 16;
  }
  data[0] = 11;
  data[page] = 22;

  const long child = fork();
  if (child == 0) {
    if (syscall6(SYS_MMAP, 0, page, 5, 0x21, -1, 0) != -13) { // PROT_EXEC
      _exit(1);
    }
    if (syscall6(SYS_MMAP, 0, page, 3, 0x23, -1, 0) != -22) { // MAP_SHARED | MAP_PRIVATE
      _exit(2);
    }
    if (data[0] != 11 || data[page] != 22) {
      _exit(3);
    }
    if (syscall2(SYS_MUNMAP, area + page, page) != 0) {
      _exit(4);
    }
    for (unsigned i = 2 * page; i < length; ++i) {
      if (data[i] != 0) {
        _exit(5);
      }
    }
    data[0] = 33;
    data[2 * page] = 44;
    (void)data[page]; // The writer's own translation must be gone.
    _exit(6);
  }

  int status = -1;
  if (child < 0 || waitpid(child, &status, 0) != child) {
    errors |= 1UL << 17;
  } else if (status != SIGSEGV) {
    errors |= (1UL << 18) | (unsigned long)status;
  } else {
    // Both writes must be visible to rule out an earlier fault in the child.
    errors |= (unsigned long)(data[0] != 33) << 19;
    errors |= (unsigned long)(data[page] != 22) << 20;
    errors |= (unsigned long)(data[2 * page] != 44) << 21;
  }
  errors |= (unsigned long)(syscall2(SYS_MUNMAP, area, length) != 0) << 22;
  return errors;
}

static int vm_zeroed(const volatile unsigned char *data, long length) {
  for (long i = 0; i < length; ++i) {
    if (data[i] != 0) {
      return 0;
    }
  }
  return 1;
}

static int vm_wait_stopped(long child) {
  int status = 0;
  return child > 1 && waitpid(child, &status, 2 /* WUNTRACED */) == child && status == ((SIGSTOP << 8) | 0x7f);
}

static int vm_shared_file_unmap(void) {
  const long page = 4096, past_eof = 3 * page, length = 5 * page;
  const char *path = "/vm-shared";
  const long fd = syscall3(SYS_OPEN, (long)path, O_RDWR | O_CREAT | O_EXCL, 0600);
  if (fd < 0 || syscall1(SYS_UNLINK, (long)path) != 0 || syscall2(SYS_FTRUNCATE, fd, 3 * page + 2) != 0 ||
      syscall3(SYS_LSEEK, fd, 3 * page, 0) != 3 * page || write((int)fd, "R", 1) != 1) {
    return 12;
  }
  const long area = syscall6(SYS_MMAP, 0, length, 3, 1 /* MAP_SHARED */, fd, page);
  if (area <= 0) {
    return 13;
  }
  volatile unsigned char *const data = (volatile unsigned char *)area;
  data[0] = 'A';
  if (syscall2(SYS_MUNMAP, area + page, page) != 0 || !vm_fault(area + page, VM_FAULT_READ)) {
    return 14;
  }

  // The left page is resident. The child's first fault on the right must still select file page three.
  const long child = fork();
  if (child == 0) {
    if (close((int)fd) != 0 || data[0] != 'A' || data[2 * page] != 'R') {
      _exit(1);
    }
    data[0] = 'B';
    data[2 * page] = 'C';
    _exit(syscall2(SYS_MUNMAP, area, length) == 0 ? 0 : 2);
  }
  if (!wait_exit(child, 0) || data[0] != 'B' || data[2 * page] != 'C') {
    return 15;
  }
  unsigned char byte;
  if (syscall3(SYS_LSEEK, fd, 3 * page, 0) != 3 * page || read((int)fd, &byte, 1) != 1 || byte != 'C') {
    return 16;
  }

  // Shrink into the left fragment. The hole stays unmapped and the resident right page crosses EOF.
  data[page - 1] = '!';
  if (syscall2(SYS_FTRUNCATE, fd, page + 1) != 0 || syscall3(SYS_LSEEK, fd, 0, 1) != 3 * page + 1 ||
      syscall3(SYS_LSEEK, fd, 0, 2) != page + 1 || data[0] != 'B' || !vm_zeroed(data + 1, page - 1) ||
      !vm_fault(area + page, VM_FAULT_READ) || !vm_fault_signal(area + 2 * page, VM_FAULT_READ, SIGBUS)) {
    return 28;
  }
  if (syscall2(SYS_FTRUNCATE, fd, 3 * page + 2) != 0 || data[0] != 'B' || !vm_zeroed(data + 2 * page, page) ||
      !vm_fault(area + page, VM_FAULT_READ) || syscall2(SYS_MUNMAP, area, page) != 0) {
    return 29;
  }
  if (syscall3(SYS_LSEEK, fd, 3 * page, 0) != 3 * page || write((int)fd, "CD", 2) != 2 || data[2 * page] != 'C' ||
      data[2 * page + 1] != 'D') {
    return 17;
  }
  if (data[2 * page + 2] != 0 || data[past_eof - 1] != 0 || !vm_eof_faults(area + past_eof)) {
    return 18;
  }

  // Stop after shrink so the parent can check the removed byte and dirty the tail before regrowth.
  const long resize = fork();
  if (resize == 0) {
    if (syscall2(SYS_FTRUNCATE, fd, 3 * page + 1) != 0 || kill(getpid(), SIGSTOP) != 0) {
      _exit(1);
    }
    _exit(syscall2(SYS_FTRUNCATE, fd, 3 * page + 3) == 0 ? 0 : 2);
  }
  if (!vm_wait_stopped(resize)) {
    return 21;
  }
  volatile unsigned char *const tail = data + 2 * page;
  const int shrunk = syscall3(SYS_LSEEK, fd, 0, 2) == 3 * page + 1 && tail[0] == 'C' && tail[1] == 0;
  tail[1] = 'X';
  tail[2] = 'Y';
  if (!shrunk || kill(resize, SIGCONT) != 0) {
    kill(resize, SIGKILL);
    waitpid(resize, 0, 0);
    return 22;
  }
  if (!wait_exit(resize, 0) || syscall3(SYS_LSEEK, fd, 0, 2) != 3 * page + 3 || tail[0] != 'C' || tail[1] != 0 ||
      tail[2] != 0 || !vm_fault_signal(area + past_eof, VM_FAULT_READ, SIGBUS)) {
    return 23;
  }

  // Grow in the child. Both split views must resolve the former SIGBUS page to file page four.
  volatile unsigned char *const added = data + past_eof;
  tail[page - 1] = '!';
  const long grow = fork();
  if (grow == 0) {
    if (syscall2(SYS_FTRUNCATE, fd, 4 * page + 1) != 0 || close((int)fd) != 0 || !vm_zeroed(tail + 3, 2 * page - 3)) {
      _exit(1);
    }
    added[0] = 'E';
    _exit(0);
  }
  if (!wait_exit(grow, 0) || tail[0] != 'C' || tail[page - 1] != 0 || added[0] != 'E') {
    return 24;
  }
  if (syscall3(SYS_LSEEK, fd, -1, 2) != 4 * page || read((int)fd, &byte, 1) != 1 || byte != 'E' ||
      write((int)fd, "F", 1) != 1 || added[1] != 'F' || !vm_eof_faults(area + 4 * page)) {
    return 25;
  }

  // Only the fragment at file page five survives. Grow into it, then revoke it by shrinking to zero.
  const long fragment = area + 4 * page;
  if (syscall2(SYS_MUNMAP, area + 2 * page, 2 * page) != 0 || syscall2(SYS_FTRUNCATE, fd, 2 * page) != 0 ||
      syscall3(SYS_LSEEK, fd, 0, 2) != 2 * page || !vm_fault_signal(fragment, VM_FAULT_READ, SIGBUS) ||
      syscall3(SYS_LSEEK, fd, 5 * page, 0) != 5 * page || write((int)fd, "I", 1) != 1 || data[4 * page] != 'I' ||
      syscall2(SYS_FTRUNCATE, fd, 0) != 0 || !vm_fault_signal(fragment, VM_FAULT_READ, SIGBUS) ||
      syscall2(SYS_MUNMAP, fragment, page) != 0) {
    return 19;
  }

  // Both views start on an empty file. The second must retain its offset across both extensions.
  const long empty = syscall6(SYS_MMAP, 0, 2 * page, 3, 1 /* MAP_SHARED */, fd, 0);
  const long beyond = syscall6(SYS_MMAP, 0, 2 * page, 3, 1 /* MAP_SHARED */, fd, 2 * page);
  volatile unsigned char *const first = (volatile unsigned char *)empty;
  volatile unsigned char *const last = (volatile unsigned char *)beyond;
  if (empty <= 0 || beyond <= 0 || !vm_eof_faults(empty) || syscall2(SYS_FTRUNCATE, fd, page) != 0 ||
      syscall3(SYS_LSEEK, fd, 0, 2) != page || !vm_zeroed(first, page) ||
      !vm_fault_signal(beyond, VM_FAULT_READ, SIGBUS)) {
    return 20;
  }
  first[0] = 'G';
  if (syscall3(SYS_LSEEK, fd, 2 * page + 1, 0) != 2 * page + 1 || write((int)fd, "H", 1) != 1 ||
      syscall3(SYS_LSEEK, fd, 0, 2) != 2 * page + 2 || first[0] != 'G' || !vm_zeroed(first + page, page) ||
      last[0] != 0 || last[1] != 'H' || !vm_zeroed(last + 2, page - 2) ||
      !vm_fault_signal(beyond + page, VM_FAULT_READ, SIGBUS)) {
    return 26;
  }
  if (syscall3(SYS_LSEEK, fd, 0, 0) != 0 || read((int)fd, &byte, 1) != 1 || byte != 'G') {
    return 27;
  }

  // Stop only after the peer has read the offset view. Its next load must fault in the same address space.
  struct TopInfo topology;
  if (topinfo(&topology) != 0 || !vm_pin_cpu(0)) {
    return 30;
  }
  first[page] = 'J';
  last[page - 1] = '!';
  const long reader = fork();
  if (reader == 0) {
    if (close((int)fd) != 0 || !vm_pin_cpu(topology.nr_cpus > 1 ? 1 : 0) || last[1] != 'H' ||
        kill(getpid(), SIGSTOP) != 0) {
      _exit(1);
    }
    (void)last[1];
    _exit(2);
  }
  if (!vm_wait_stopped(reader)) {
    return 31;
  }
  if (syscall3(SYS_MPROTECT, empty + page, page, 0) != 0 || syscall2(SYS_FTRUNCATE, fd, page) != 0 ||
      kill(reader, SIGCONT) != 0) {
    kill(reader, SIGKILL);
    waitpid(reader, 0, 0);
    return 32;
  }
  if (!wait_signal(reader, SIGBUS) || syscall3(SYS_LSEEK, fd, 0, 2) != page || first[0] != 'G' ||
      !vm_fault(empty + page, VM_FAULT_READ) || syscall3(SYS_MPROTECT, empty + page, page, 3) != 0 ||
      !vm_fault_signal(empty + page, VM_FAULT_READ, SIGBUS) || !vm_fault_signal(beyond, VM_FAULT_WRITE, SIGBUS)) {
    return 33;
  }

  // Neither the removed file bytes nor dirty bytes beyond the old EOF may reappear.
  if (syscall2(SYS_FTRUNCATE, fd, 3 * page) != 0 || first[0] != 'G' || !vm_zeroed(first + page, page) ||
      !vm_zeroed(last, page) || !vm_fault_signal(beyond + page, VM_FAULT_READ, SIGBUS)) {
    return 34;
  }
  last[1] = 'K';
  if (syscall3(SYS_LSEEK, fd, 2 * page + 1, 0) != 2 * page + 1 || read((int)fd, &byte, 1) != 1 || byte != 'K' ||
      syscall2(SYS_MUNMAP, empty, 2 * page) != 0 || syscall2(SYS_MUNMAP, beyond, 2 * page) != 0 ||
      syscall2(SYS_FTRUNCATE, fd, page) != 0 || close((int)fd) != 0) {
    return 35;
  }
  return 0;
}

unsigned long vm_partial_unmap(void) {
  const long page = 4096, pages = 8, length = pages * page - 1;
  const long area = syscall6(SYS_MMAP, 0, length, 3, 0x22, -1, 0);
  if (area <= 0) {
    return 1;
  }
  volatile unsigned char *const data = (volatile unsigned char *)area;
  for (unsigned i = 0; i < pages; ++i) {
    data[i * page] = (unsigned char)(i + 1);
  }

  const long child = fork();
  if (child != 0) {
    // Keep the child's signal or exit code in the low 16 bits.
    int status = -1;
    unsigned long errors = child > 0 && waitpid(child, &status, 0) == child ? (unsigned long)status : 1UL << 16;
    for (unsigned i = 0; i < pages; ++i) {
      errors |= (unsigned long)(data[i * page] != i + 1) << 17;
    }
    errors |= (unsigned long)(syscall2(SYS_MUNMAP, area, length) != 0) << 18;
    return errors;
  }

  // Round the length up to remove pages 3 and 4. Exercise COW before the fault probes fork again.
  const long hole = area + 3 * page;
  if (syscall2(SYS_MUNMAP, hole + 1, page) != -22 || syscall2(SYS_MUNMAP, hole, 0) != -22 || data[3 * page] != 4 ||
      data[4 * page] != 5) {
    _exit(1);
  }
  if (syscall2(SYS_MUNMAP, hole, page + 1) != 0 || data[2 * page] != 3 || data[5 * page] != 6) {
    _exit(2);
  }
  data[2 * page] = 33;
  data[5 * page] = 66;
  // ENOMEM must leave the dirty pages on both sides of the hole intact.
  const long span = area + 2 * page;
  if (syscall3(SYS_MADVISE, span, 4 * page, 4 /* MADV_DONTNEED */) != -12 || data[2 * page] != 33 ||
      data[5 * page] != 66) {
    _exit(11);
  }
  if (!vm_fault(hole, VM_FAULT_READ) || !vm_fault(hole + page, VM_FAULT_READ)) {
    _exit(3);
  }

  // Trim the outer edges, leaving pages [1, 3) and [5, 7).
  if (syscall2(SYS_MUNMAP, area, page) != 0 || syscall2(SYS_MUNMAP, area + 7 * page, page) != 0 ||
      !vm_fault(area, VM_FAULT_READ) || !vm_fault(area + 7 * page, VM_FAULT_READ)) {
    _exit(4);
  }
  if (syscall2(SYS_MUNMAP, hole, page + 1) != 0 || data[2 * page] != 33 || data[5 * page] != 66) {
    _exit(5);
  }

  // Refill with a distinct read-only VMA and unmap across all three mappings.
  if (syscall6(SYS_MMAP, hole, 2 * page, 1, 0x22, -1, 0) != hole || data[3 * page] || data[4 * page]) {
    _exit(6);
  }
  if (syscall2(SYS_MUNMAP, span, 4 * page) != 0 || data[page] != 2 || data[6 * page] != 7) {
    _exit(7);
  }
  data[page] = 22;
  data[6 * page] = 77;
  for (unsigned i = 2; i < 6; ++i) {
    if (!vm_fault(area + i * page, VM_FAULT_READ)) {
      _exit(8);
    }
  }
  // One request must revoke both COW pages despite the leading, middle and trailing holes.
  if (data[page] != 22 || data[6 * page] != 77 || syscall2(SYS_MUNMAP, area, length) != 0 ||
      !vm_fault(area + page, VM_FAULT_READ) || !vm_fault(area + 6 * page, VM_FAULT_READ)) {
    _exit(9);
  }
  const long next = syscall6(SYS_MMAP, 0, page, 3, 0x22, -1, 0);
  if (next != area + pages * page || syscall2(SYS_MUNMAP, next, page) != 0) {
    _exit(10);
  }
  _exit(vm_shared_file_unmap());
}

unsigned long vm_readonly_cow(void) {
  unsigned long errors = *(const volatile unsigned char *)vm_rodata != 0x5a;
  vm_text(); // Both mappings are resident before fork.
  errors |= (unsigned long)!vm_fault((long)vm_rodata, VM_FAULT_WRITE) << 1;
  errors |= (unsigned long)!vm_fault((long)vm_text, VM_FAULT_WRITE) << 2;
  errors |= (unsigned long)(*(const volatile unsigned char *)vm_rodata != 0x5a) << 3;
  return errors;
}

static unsigned long vm_private_mprotect(void) {
  // An unexpected fault on a permitted access must not kill the suite driver.
  const long probe = fork();
  if (probe != 0) {
    int status = -1;
    return probe > 0 && waitpid(probe, &status, 0) == probe ? (unsigned long)status : 1UL << 16;
  }

  const long page = 4096, length = 4 * page;
  const long area = syscall6(SYS_MMAP, 0, length, 3, 0x22, -1, 0);
  if (area <= 0) {
    _exit(1);
  }
  volatile unsigned char *const data = (volatile unsigned char *)area;
  const long middle = area + page, last = 3 * page - 1;
  data[page] = 11;
  data[last] = 22;

  // One extra byte makes both interior pages read-only, right through the last byte.
  if (syscall3(SYS_MPROTECT, middle, page + 1, 1) != 0 || data[page] != 11 || data[last] != 22) {
    _exit(2);
  }
  if (!vm_fault(middle, VM_FAULT_WRITE) || !vm_fault(area + last, VM_FAULT_WRITE)) {
    _exit(3);
  }
  if (syscall3(SYS_MPROTECT, middle + page, 1, 0) != 0 || data[page] != 11) {
    _exit(4);
  }
  data[page - 1] = 33;
  data[last + 1] = 44;

  // The child's RW restore and writes must leave the parent's read-only and PROT_NONE pages intact.
  const long child = fork();
  if (child != 0) {
    if (!wait_exit(child, 0)) {
      _exit(5);
    }
    if (!vm_fault(middle, VM_FAULT_WRITE) || !vm_fault(area + last, VM_FAULT_READ) ||
        !vm_fault(area + last, VM_FAULT_WRITE)) {
      _exit(6);
    }
  }
  if (syscall3(SYS_MPROTECT, middle, page + 1, 3) != 0 || data[page] != 11 || data[last] != 22 ||
      data[page - 1] != 33 || data[last + 1] != 44) {
    _exit(7);
  }
  data[page] = 55;
  data[last] = 66;
  if (data[page] != 55 || data[last] != 66) {
    _exit(8);
  }
  if (child != 0) {
    // Discard across a read-only page and a resident page retained under PROT_NONE.
    if (syscall3(SYS_MPROTECT, middle, page, 1) != 0 || syscall3(SYS_MPROTECT, middle + page, page, 0) != 0 ||
        syscall3(SYS_MADVISE, middle, page + 1, 4 /* MADV_DONTNEED */) != 0) {
      _exit(9);
    }
    if (data[page] != 0 || !vm_fault(middle, VM_FAULT_WRITE) || !vm_fault(area + last, VM_FAULT_READ) ||
        !vm_fault(area + last, VM_FAULT_WRITE)) {
      _exit(10);
    }
    if (syscall3(SYS_MPROTECT, middle, page + 1, 3) != 0 || data[last] != 0 || data[page - 1] != 33 ||
        data[last + 1] != 44) {
      _exit(11);
    }
    data[last] = 77;
    if (data[last] != 77) {
      _exit(12);
    }
  }
  _exit(syscall2(SYS_MUNMAP, area, length) == 0 ? 0 : 8);
}

unsigned long vm_access_permissions(void) {
  long none = syscall6(SYS_MMAP, 0, 4096, 0, 0x22, -1, 0);
  long nx = syscall6(SYS_MMAP, 0, 4096, 3, 0x22, -1, 0);
  long rx = syscall6(SYS_MMAP, 0, 4096, 5, 0x22, -1, 0);
  long wx = syscall6(SYS_MMAP, 0, 4096, 7, 0x22, -1, 0);
  unsigned long errors = none <= 0 || nx <= 0;
  // Native EACCES is 13 (kernel-syscall_table.cppm). Even a read-only
  // executable anonymous mapping lacks code approval.
  errors |= (unsigned long)(rx != -13) << 6;
  errors |= (unsigned long)(wx != -13) << 7;
  if (none > 0) {
    errors |= (unsigned long)!vm_fault(none, VM_FAULT_READ) << 1;
    errors |= (unsigned long)!vm_fault(none, VM_FAULT_WRITE) << 2;
    errors |= (unsigned long)(syscall2(SYS_MUNMAP, none, 4096) != 0) << 3;
  }
  if (nx > 0) {
    // Keep this page absent: an instruction miss must check EXEC before any
    // demand allocation. Otherwise it can allocate then fault indefinitely.
    errors |= (unsigned long)!vm_fault(nx, VM_FAULT_EXECUTE) << 4;
    errors |= (unsigned long)(syscall2(SYS_MUNMAP, nx, 4096) != 0) << 5;
  }
  return errors | (vm_private_mprotect() << 8);
}

unsigned long vm_kernel_isolation(long target) {
  // Private validation controls 50/51 prepare an actual kernel mapping and
  // check its contents after the child is reaped; keep validation.cpp in sync.
  enum { ISOLATION_PREPARE = 50, ISOLATION_VERIFY = 51 };
  // One native base page proves legal user loads/stores survive every attack.
  const long page_bytes = 4096;
  long area = syscall6(SYS_MMAP, 0, page_bytes, 3, 0x22, -1, 0);
  if (area <= 0) {
    return 1;
  }
  volatile unsigned *user = (volatile unsigned *)area;
  const unsigned canary = 0x5a39c681; // Nonzero mixed bytes expose clobbering and demand-zero replacement.
  *user = canary;
  const long parent = getpid();
  unsigned long errors = 0;
  // Exercise both the identity mapping and its high direct-map alias. Each
  // operation gets a separate child so a rejected read cannot hide an allowed write.
  for (long alias = 0; alias < 2; ++alias) {
    for (long write = 0; write < 2; ++write) {
      long address = control(ISOLATION_PREPARE, target, alias);
      if (!address) {
        errors |= 1;
        continue;
      }
      long child = fork();
      if (child == 0) {
        // Use aligned 32-bit accesses for the read-only MMIO registers
        // as well as RAM. Inline assembly keeps forbidden writes to text/RO
        // objects from being optimized away as undefined C behavior.
        if (write) {
#if defined(__aarch64__)
          asm volatile("str wzr, [%0]" : : "r"(address) : "memory");
#elif defined(__x86_64__)
          asm volatile("movl $0, (%0)" : : "r"(address) : "memory");
#else
          asm volatile("sw zero, 0(%0)" : : "r"(address) : "memory");
#endif
        } else {
          unsigned value = *(volatile unsigned *)address;
          asm volatile("" : : "r"(value) : "memory");
        }
        _exit(94); // A completed forbidden access must never share the fault exit marker.
      }
      errors |= (unsigned long)!wait_signal(child, SIGSEGV) << 1;
      errors |= (unsigned long)!control(ISOLATION_VERIFY, target, alias) << 2;
      errors |= (unsigned long)(getpid() != parent || *user != canary) << 3;
      *user = canary ^ 1U;
      errors |= (unsigned long)(*user != (canary ^ 1U)) << 4;
      *user = canary;
    }
  }
  errors |= (unsigned long)(syscall2(SYS_MUNMAP, area, page_bytes) != 0) << 5;
  return errors;
}

unsigned long vm_brk_lifecycle(void) {
  // Moss exposes 4 KiB user pages; three pages make one fully released page
  // remain after shrinking to a deliberately non-page-aligned break.
  enum {
    PAGE_BYTES = 4096,
    GROW_PAGES = 3,
    // 37 is an arbitrary non-power-of-two offset; any value in this page would
    // exercise the same partial-page ABI without resembling an alignment.
    PARTIAL_BYTES = 37,
  };
  // Page four leaves one unmapped guard page after the three-page heap. Growing
  // through page five must therefore collide with, rather than skip, the mmap.
  enum { COLLISION_PAGE = 4, COLLISION_GROW_PAGES = 5 };
  enum {
    MMAP_PROT_READ = 1U << 0,
    MMAP_PROT_WRITE = 1U << 1,
    MAP_PRIVATE_ANONYMOUS = 0x22, // Moss's supported MAP_PRIVATE | MAP_ANONYMOUS pair.
  };
  // Complementary nonzero bytes distinguish retained heap data, mmap data and
  // the zero-fill required after a fully released page is grown again.
  enum { STALE_PATTERN = 0x5a, COLLISION_PATTERN = 0xa5 };
  // One bit per observation keeps the serial failure mask independently decodable.
  enum {
    ERR_BASE = 1UL << 0,
    ERR_INITIAL_VISIBLE = 1UL << 1,
    ERR_GROW = 1UL << 2,
    ERR_SHRINK = 1UL << 3,
    ERR_RELEASED_VISIBLE = 1UL << 4,
    ERR_REGROW = 1UL << 5,
    ERR_STALE_CONTENT = 1UL << 6,
    ERR_COLLISION_MAP = 1UL << 7,
    ERR_COLLISION_GROW = 1UL << 8,
    ERR_PARTIAL_COMMIT = 1UL << 9,
    ERR_COLLISION_CONTENT = 1UL << 10,
    ERR_GAP_VISIBLE = 1UL << 11,
    ERR_COLLISION_UNMAP = 1UL << 12,
    ERR_RESET = 1UL << 13,
    ERR_RESET_VISIBLE = 1UL << 14,
    ERR_FINAL_REGROW = 1UL << 15,
    ERR_FINAL_CONTENT = 1UL << 16,
    ERR_FINAL_RESET = 1UL << 17,
  };

  const long base = syscall1(SYS_BRK, 0);
  if (base <= 0 || (base & (PAGE_BYTES - 1)) != 0) {
    return ERR_BASE;
  }

  unsigned long errors = (unsigned long)!vm_fault(base, VM_FAULT_READ) * ERR_INITIAL_VISIBLE;
  const long grown = base + (long)GROW_PAGES * PAGE_BYTES;
  if (syscall1(SYS_BRK, grown) != grown) {
    return errors | ERR_GROW;
  }
  volatile unsigned char *const first = (volatile unsigned char *)base;
  // The third page is wholly beyond the partially retained second page.
  volatile unsigned char *const released = (volatile unsigned char *)(base + 2L * PAGE_BYTES);
  *first = STALE_PATTERN;
  *released = STALE_PATTERN;

  const long partial = base + PAGE_BYTES + PARTIAL_BYTES;
  errors |= (unsigned long)(syscall1(SYS_BRK, partial) != partial) * ERR_SHRINK;
  errors |= (unsigned long)!vm_fault((long)released, VM_FAULT_READ) * ERR_RELEASED_VISIBLE;
  errors |= (unsigned long)(syscall1(SYS_BRK, grown) != grown) * ERR_REGROW;
  errors |= (unsigned long)(*released != 0) * ERR_STALE_CONTENT;

  const long collision_address = base + (long)COLLISION_PAGE * PAGE_BYTES;
  long collision =
      syscall6(SYS_MMAP, collision_address, PAGE_BYTES, MMAP_PROT_READ | MMAP_PROT_WRITE, MAP_PRIVATE_ANONYMOUS, -1, 0);
  errors |= (unsigned long)(collision != collision_address) * ERR_COLLISION_MAP;
  if (collision == collision_address) {
    volatile unsigned char *const collision_byte = (volatile unsigned char *)collision;
    *collision_byte = COLLISION_PATTERN;
    const long rejected = base + (long)COLLISION_GROW_PAGES * PAGE_BYTES;
    errors |= (unsigned long)(syscall1(SYS_BRK, rejected) != grown) * ERR_COLLISION_GROW;
    errors |= (unsigned long)(syscall1(SYS_BRK, 0) != grown) * ERR_PARTIAL_COMMIT;
    errors |= (unsigned long)(*collision_byte != COLLISION_PATTERN) * ERR_COLLISION_CONTENT;
    errors |= (unsigned long)!vm_fault(base + (long)GROW_PAGES * PAGE_BYTES, VM_FAULT_READ) * ERR_GAP_VISIBLE;
    errors |= (unsigned long)(syscall2(SYS_MUNMAP, collision, PAGE_BYTES) != 0) * ERR_COLLISION_UNMAP;
  } else if (collision > 0) {
    (void)syscall2(SYS_MUNMAP, collision, PAGE_BYTES);
  }

  errors |= (unsigned long)(syscall1(SYS_BRK, base) != base) * ERR_RESET;
  errors |= (unsigned long)!vm_fault(base, VM_FAULT_READ) * ERR_RESET_VISIBLE;
  const long one_page = base + PAGE_BYTES;
  errors |= (unsigned long)(syscall1(SYS_BRK, one_page) != one_page) * ERR_FINAL_REGROW;
  errors |= (unsigned long)(*first != 0) * ERR_FINAL_CONTENT;
  errors |= (unsigned long)(syscall1(SYS_BRK, base) != base) * ERR_FINAL_RESET;
  return errors;
}

// Only the disposable processes change their thread pointer. Moss targets RV64IMAC without F/D.
static void set_fork_state(const unsigned *tls) {
#if defined(__aarch64__)
  asm volatile("msr tpidr_el0, %0" : : "r"(tls) : "memory");
#elif defined(__x86_64__)
  if (syscall2(SYS_ARCH_PRCTL, 0x1002, (long)tls)) { // ARCH_SET_FS
    _exit(11);
  }
  // Load the marker as an exact x87 integer and as the SSE rounding control.
  asm volatile("fninit; fildl %0; ldmxcsr %0" : : "m"(*tls) : "st", "memory");
#else
  asm volatile("mv tp, %0" : : "r"(tls) : "memory");
#endif
}

static void check_fork_state(const unsigned *tls) {
  long base = 0;
#if defined(__aarch64__)
  asm volatile("mrs %0, tpidr_el0" : "=r"(base) : : "memory");
#elif defined(__x86_64__)
  unsigned value, mxcsr;
  asm volatile("fistl %0; stmxcsr %1" : "=m"(value), "=m"(mxcsr) : : "memory");
  if (value != *tls || mxcsr != *tls) {
    _exit(12);
  }
  if (syscall2(SYS_ARCH_PRCTL, 0x1003, (long)&base)) { // ARCH_GET_FS
    _exit(13);
  }
#else
  asm volatile("mv %0, tp" : "=r"(base) : : "memory");
#endif
  if (base != (long)tls) {
    _exit(14);
  }
}

unsigned long vm_fork_inheritance(void) {
  // munmap does not rewind mmap_next. Keep both sides of the probe disposable.
  const long probe = fork();
  if (probe != 0) {
    int status = -1;
    return probe > 0 && waitpid(probe, &status, 0) == probe ? (unsigned long)status : 1;
  }

  enum { PAGE_BYTES = 4096, PARTIAL_BYTES = 37, FIXTURE_OFFSET = 7 };
  const long base = syscall1(SYS_BRK, 0);
  const long partial = base + PARTIAL_BYTES;
  if (base <= 0 || (base & (PAGE_BYTES - 1)) != 0 || syscall1(SYS_BRK, partial) != partial) {
    _exit(1);
  }
  volatile unsigned char *const heap = (volatile unsigned char *)(partial - 1);
  *heap = 0x5a;

  // Leave a hole so recomputing the cursor from live VMAs cannot pass.
  const long hole = syscall6(SYS_MMAP, 0, PAGE_BYTES, 3, 0x22, -1, 0);
  if (hole <= 0 || syscall2(SYS_MUNMAP, hole, PAGE_BYTES) != 0) {
    _exit(2);
  }
  // The fixture stores each offset's low byte. Its first read also seeds a stack canary.
  const long fd = open("/fixture.bin", 0);
  unsigned char byte = 0;
  if (fd < 0 || syscall3(SYS_LSEEK, fd, FIXTURE_OFFSET, 0) != FIXTURE_OFFSET || read((int)fd, &byte, 1) != 1 ||
      byte != FIXTURE_OFFSET) {
    _exit(3);
  }

  const long parent = getpid();
  // Distinct TLS slots also select masked round-down and round-up on x64.
  const unsigned parent_tls = 0x3f80, child_tls = 0x5f80;
  set_fork_state(&parent_tls);
  const long child = fork();
  if (child != 0) {
    int status = -1;
    if (child < 0 || waitpid(child, &status, 0) != child || (status & 255) != 0) {
      _exit(4);
    }
    if (status != 0) {
      _exit(0x80 | (status >> 8)); // Mark failures in the child rather than the parent.
    }
    check_fork_state(&parent_tls);
  } else {
    check_fork_state(&parent_tls);
    set_fork_state(&child_tls);
    if (sched_yield() != 0) {
      _exit(15);
    }
    check_fork_state(&child_tls);
    const long self = getpid();
    if (parent <= 0 || self <= 0 || self == parent || getppid() != parent) {
      _exit(5);
    }
  }

  // The parent repeats the same checks only after the child changed its private state.
  if (syscall1(SYS_BRK, 0) != partial || *heap != 0x5a || byte != FIXTURE_OFFSET) {
    _exit(6);
  }
  const long grown = partial + PAGE_BYTES;
  if (syscall1(SYS_BRK, grown) != grown || syscall1(SYS_BRK, 0) != grown || *(volatile unsigned char *)(grown - 1)) {
    _exit(7);
  }
  const long next = syscall6(SYS_MMAP, 0, PAGE_BYTES, 3, 0x22, -1, 0);
  if (next != hole + PAGE_BYTES || syscall2(SYS_MUNMAP, next, PAGE_BYTES) != 0) {
    _exit(8);
  }

  // The file position is shared, but closing the child's descriptor must not close the parent's.
  const long position = FIXTURE_OFFSET + (child == 0 ? 1 : 2);
  if (syscall3(SYS_LSEEK, fd, 0, 1) != position || read((int)fd, &byte, 1) != 1 || byte != position || close((int)fd)) {
    _exit(9);
  }
  *heap = byte;
  _exit(*heap == position ? 0 : 10);
}
