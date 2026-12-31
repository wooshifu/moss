#pragma once

// SET_MODE commands replace the complete word. All other commands take zero.
enum moss_terminal_ioctl {
  MOSS_IOCTL_GET_MODE = 0x4d03,
  MOSS_IOCTL_SET_MODE = 0x4d04,
  MOSS_IOCTL_FLUSH_INPUT = 0x4d05,
  MOSS_IOCTL_DRAIN_OUTPUT = 0x4d06,
  MOSS_IOCTL_SET_MODE_DRAIN = 0x4d07,
  MOSS_IOCTL_SET_MODE_FLUSH = 0x4d08
};
enum moss_terminal_flag { MOSS_TTY_ECHO = 1, MOSS_TTY_ICANON = 2, MOSS_TTY_ICRNL = 4 };
enum moss_terminal_character { MOSS_TTY_VEOF = 0x04, MOSS_TTY_VKILL = 0x15 };
