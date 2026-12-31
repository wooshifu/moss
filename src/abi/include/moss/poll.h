#pragma once

#include <stdint.h>

// Slot 108 uses the same record layout and event bits as the Moss mlibc target.
struct moss_pollfd {
  int32_t fd;
  int16_t events;
  int16_t revents;
};

enum { MOSS_PPOLL_SELECT = 1 };

enum moss_poll_event {
  MOSS_POLLIN = 0x0001,
  MOSS_POLLPRI = 0x0002,
  MOSS_POLLOUT = 0x0004,
  MOSS_POLLERR = 0x0008,
  MOSS_POLLHUP = 0x0010,
  MOSS_POLLNVAL = 0x0020,
  MOSS_POLLRDNORM = 0x0040,
  MOSS_POLLWRNORM = 0x0100,
};
